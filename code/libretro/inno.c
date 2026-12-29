/* This file is distributed under the terms of the GNU General Public License,
 * version 2 or later. */

/* An Inno Setup installer is a program with two things after it: what is to be
 * installed, and a list of that. The program has a table that says where both
 * are. The list is two blocks, packed: one is all that the installer's author
 * wrote down, the other where each file is.
 *
 * How the first is laid out differs from version to version, by a few bytes in
 * dozens of tables. Only that of the files is of use here, so it is looked for
 * by what it is: entries one after another that each have a name, eight more
 * strings and the number of a file, with the same few bytes after each.
 *
 * GOG's newer installers ("Galaxy") have each file in parts of some megabytes,
 * deflated and called by their checksums. What they are parts of is in two of
 * the strings, which are calls of the installer's own script:
 * before_install('checksum', 'base\pak000.pk4', parts) with the first of them,
 * after_install('checksum', packed, unpacked) with each. */

#include <stdlib.h>
#include <string.h>

#include <encodings/deflate.h>
#include <7z/r7z_lzma2.h>
#include <7z/r7z_lzma_stream.h>

#include "inno.h"

#define INPUT		65536
#define OUTPUT		(256 * 1024)
#define BLOCK_MOST	(32 * 1024 * 1024)	/* unpacked, of the list */
#define DICT_MOST	(256u * 1024 * 1024)
#define PROGRAM_MOST	(4 * 1024 * 1024)	/* the table is in there */
#define FILES_MOST	32768
#define TRIES_MOST	(16 * 1024 * 1024)
#define NAME_MOST	240
#define STRINGS_AFTER	8
#define SLICE_HEAD	12
#define PLACE		36			/* bytes that are read of where one is */
#define VERSIONS	20			/* of Windows, that a file is for */

typedef struct
{
	uint32_t chunk;
	int slice;			/* that the chunk begins in */
	int64_t begin, size;
	bool packed;
} place_t;

typedef struct
{
	char *name;
	int64_t size;
	int part, numparts;		/* in parts */
	bool deflated;			/* each of them */
} ifile_t;

struct inno_s
{
	inno_in_t from;
	int64_t size, data;

	/* the slices, one after the other as one run of bytes */
	bool sliced;
	int numslices;
	int64_t slices[INNO_SLICES + 1];	/* where each begins in that */

	place_t *places;
	int *parts;			/* the place of each */
	ifile_t *files;
	int numfiles;

	/* what is unpacked now, and how far */
	bool going, packed, two;
	int64_t chunk;
	int64_t in, out;		/* in the data; of the chunk */
	size_t given_to, dict_size;
	rlzma_stream_t lzma;
	rlzma2_dec_t lzma2;
	uint16_t *probs;
	uint8_t *dict, *input;
	size_t given, used;

	void *inflate;
	uint8_t *output;
};

static uint32_t Le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int64_t Le64(const uint8_t *p)
{
	return (int64_t)(((uint64_t)Le32(p + 4) << 32) | Le32(p));
}

/* ----------------------------------------------------------- the data */

/* The place in the data of one in a slice, -1: it is not there. A slice has
 * SLICE_HEAD bytes of its own before that, and is counted with those. */
static int64_t Data_Place(inno_t *inno, int slice, uint32_t at)
{
	uint8_t head[SLICE_HEAD];
	int64_t size;

	if (!inno->sliced)
		return slice ? -1 : inno->data + at;
	if (at < SLICE_HEAD)
		return -1;
	while (inno->numslices <= slice)
	{
		const int n = inno->numslices;

		if (n == INNO_SLICES || (size = inno->from.slice(inno->from.of, n)) < SLICE_HEAD
			|| !inno->from.read(inno->from.of, n, head, 0, SLICE_HEAD) || memcmp(head, "idska32\x1a", 8))
			return -1;
		inno->slices[n + 1] = inno->slices[n] + size - SLICE_HEAD;
		inno->numslices++;
	}
	return inno->slices[slice] + at - SLICE_HEAD;
}

/* Up to size bytes of it, as many as are in one piece. 0: there is no more */
static size_t Data_Read(inno_t *inno, uint8_t *out, int64_t at, size_t size)
{
	int64_t end = inno->size, begin = 0;
	int slice = -1;

	if (inno->sliced)
	{
		for (slice = 0 ; slice < inno->numslices && at >= inno->slices[slice + 1] ; slice++)
			;
		if (slice == inno->numslices && Data_Place(inno, slice, SLICE_HEAD) < 0)
			return 0;
		begin = inno->slices[slice] - SLICE_HEAD;
		end = inno->slices[slice + 1];
	}
	if (at < 0 || at >= end)
		return 0;
	if ((int64_t)size > end - at)
		size = (size_t)(end - at);
	return inno->from.read(inno->from.of, slice, out, at - begin, (int64_t)size) ? size : 0;
}

/* ---------------------------------------------------------- unpacking */

static void Chunk_End(inno_t *inno)
{
	free(inno->probs);
	free(inno->dict);
	free(inno->input);
	inno->probs = NULL;
	inno->dict = inno->input = NULL;
	inno->going = false;
}

static bool Lzma_Begin(inno_t *inno, const uint8_t *props)
{
	uint32_t size = Le32(props + 1), lc, lp;

	if (props[0] >= 9 * 5 * 5 || size > DICT_MOST)
		return false;
	lc = props[0] % 9;
	lp = props[0] / 9 % 5;
	inno->dict_size = size < 65536 ? 65536 : size;
	inno->probs = (uint16_t *)malloc(RLZMA_STREAM_NUM_PROBS(lc, lp) * sizeof(uint16_t));
	inno->dict = (uint8_t *)malloc(inno->dict_size);
	if (!inno->probs || !inno->dict
		|| rlzma_stream_init(&inno->lzma, props, inno->probs, inno->dict, inno->dict_size) != RLZMA_OK)
		return false;
	rlzma_stream_reset(&inno->lzma);
	return true;
}

static bool Lzma2_Begin(inno_t *inno, uint8_t prop)
{
	uint32_t size;

	if (rlzma2_dec_dic_size_from_prop(prop, &size) != RLZMA_OK || size > DICT_MOST)
		return false;
	inno->dict_size = size < 65536 ? 65536 : size;
	inno->probs = (uint16_t *)malloc(RLZMA2_NUM_PROBS * sizeof(uint16_t));
	inno->dict = (uint8_t *)malloc(inno->dict_size);
	if (!inno->probs || !inno->dict
		|| rlzma2_dec_init(&inno->lzma2, prop, inno->probs, inno->dict, inno->dict_size) != RLZMA_OK)
		return false;
	rlzma2_dec_reset(&inno->lzma2);
	return true;
}

static bool Chunk_Begin(inno_t *inno, int64_t chunk, bool packed)
{
	uint8_t head[4 + 7];
	const uint8_t *p = head + 4;
	size_t n, got;

	Chunk_End(inno);
	for (n = 0 ; n < sizeof(head) ; n += got)
		if (!(got = Data_Read(inno, head + n, chunk + (int64_t)n, sizeof(head) - n)))
			break;
	if (chunk < 0 || n < (packed ? sizeof(head) : 4) || memcmp(head, "zlb\x1a", 4))
		return false;
	inno->chunk = chunk;
	inno->packed = packed;
	inno->in = chunk + 4;
	inno->out = 0;
	inno->given_to = inno->given = inno->used = 0;
	inno->going = true;
	inno->input = (uint8_t *)malloc(INPUT);
	if (!packed)
		return inno->input != NULL;
	/* Which of the two is not said here. The first of LZMA2's own bytes
	 * empties the dictionary (1, or 0xe0 and up); LZMA has its dictionary's
	 * size there, the lower part of it, and after it a byte that is 0 */
	inno->two = *p <= 40 && (p[1] == 1 || p[1] >= 0xe0);
	if (!inno->input || !(inno->two ? Lzma2_Begin(inno, *p) : p[5] == 0 && Lzma_Begin(inno, p)))
	{
		Chunk_End(inno);
		return false;
	}
	inno->in += inno->two ? 1 : 5;
	return true;
}

/* size bytes more of it, to nowhere if out is NULL */
static bool Chunk_Next(inno_t *inno, inno_out_t out, void *of, int64_t size)
{
	if (!inno->packed && !out)
	{
		inno->in += size;
		inno->out += size;
		return true;
	}
	while (size > 0 && !inno->packed)
	{
		const size_t n = Data_Read(inno, inno->input, inno->in, size < INPUT ? (size_t)size : INPUT);

		if (!n || !out(of, inno->input, n))
			return false;
		inno->in += (int64_t)n;
		inno->out += (int64_t)n;
		size -= (int64_t)n;
	}
	while (size > 0)
	{
		size_t *pos = inno->two ? &inno->lzma2.lzma.dic_pos : &inno->lzma.dic_pos;
		size_t got, limit, n;
		int status, r;

		if (inno->used == inno->given)
		{
			inno->given = Data_Read(inno, inno->input, inno->in, INPUT);
			inno->used = 0;
			inno->in += (int64_t)inno->given;
		}
		limit = inno->dict_size - *pos;
		if ((int64_t)limit > size)
			limit = (size_t)size;
		n = inno->given - inno->used;
		r = inno->two ? rlzma2_dec_decode(&inno->lzma2, *pos + limit, inno->input + inno->used, &n, 0, &status)
			: rlzma_stream_decode(&inno->lzma, *pos + limit, inno->input + inno->used, &n, 0, &status);
		if (r != RLZMA_OK)
			return false;
		inno->used += n;
		got = *pos - inno->given_to;
		if (!got && !n)
			return false;		/* (it is at its end) */
		if (out && got && !out(of, inno->dict + inno->given_to, got))
			return false;
		inno->out += (int64_t)got;
		size -= (int64_t)got;
		inno->given_to = *pos;
		if (*pos == inno->dict_size)
			inno->given_to = *pos = 0;
	}
	return true;
}

/* ------------------------------------------------------------ the list */

/* One of its blocks: the bytes are in pieces of 4096, each with a checksum.
 * Where it ends is in *at. */
static uint8_t *Block_Read(inno_t *inno, int64_t *at, size_t *size)
{
	uint8_t head[9], *raw = NULL, *out = NULL, *more;
	uint32_t stored, i, n, room, len = 0, used, piece;
	int status = 0, r;
	size_t took;

	if (*at > inno->size - 9 || !inno->from.read(inno->from.of, -1, head, *at, 9))
		return NULL;
	stored = Le32(head + 4);
	*at += 9;
	if (stored < 5 || stored > BLOCK_MOST || stored > inno->size - *at || !(raw = (uint8_t *)malloc(stored))
		|| !inno->from.read(inno->from.of, -1, raw, *at, stored))
		goto fail;
	*at += stored;
	for (i = 0, n = 0 ; stored - i > 4 ; i += 4 + piece, n += piece)
	{
		piece = stored - i - 4 < 4096 ? stored - i - 4 : 4096;
		memmove(raw + n, raw + i + 4, piece);
	}
	if (!head[8])
	{
		*size = n;
		return raw;
	}
	if (n < 6 || !Lzma_Begin(inno, raw))
		goto fail;
	for (used = 5, room = 0 ; ; )
	{
		size_t *pos = &inno->lzma.dic_pos, from = *pos, limit = inno->dict_size - from;

		took = n - used;
		r = rlzma_stream_decode(&inno->lzma, from + limit, raw + used, &took, 0, &status);
		if (r != RLZMA_OK)
			goto fail;
		used += (uint32_t)took;
		if (*pos == from && !took)
			break;
		if (len + (*pos - from) > room)
		{
			room = (len + (uint32_t)(*pos - from)) * 2;
			if (room > BLOCK_MOST || !(more = (uint8_t *)realloc(out, room)))
				goto fail;
			out = more;
		}
		memcpy(out + len, inno->dict + from, *pos - from);
		len += (uint32_t)(*pos - from);
		if (*pos == inno->dict_size)
			*pos = 0;
	}
	Chunk_End(inno);
	free(raw);
	*size = len;
	return out;

fail:
	Chunk_End(inno);
	free(raw);
	free(out);
	return NULL;
}

/* What is after a string, 0: there is none */
static size_t String_End(const uint8_t *b, size_t size, size_t at)
{
	if (!at || at > size - 4 || Le32(b + at) > size - 4 - at)
		return 0;
	return at + 4 + Le32(b + at);
}

/* The entry of a file. What is after its number, 0: it is none */
static size_t Entry_End(const uint8_t *b, size_t size, size_t at, uint32_t count, size_t *name, uint32_t *number)
{
	int i;

	*name = at = String_End(b, size, at);
	if (!at || size - at < 5 || Le32(b + at) < 4 || b[at + 4] != '{')
		return 0;
	for (i = 0 ; i <= STRINGS_AFTER ; i++)
		at = String_End(b, size, at);
	if (!at || size - at < VERSIONS + 4)
		return 0;
	*number = Le32(b + at + VERSIONS);
	return *number < count || *number == 0xffffffffu ? at + VERSIONS + 4 : 0;
}

/* The table of the files: the longest row of entries with as much after each.
 * Where it begins, 0: it has none */
static size_t Entries_Find(const uint8_t *b, size_t size, uint32_t count, size_t *between, int *entries)
{
	size_t at, first, end, name, best = 0, gap;
	uint32_t number;
	int n, tried = 0;

	*entries = 0;
	/* (each file has an entry at least, so that it is mostly done with the
	 * first. One that is made to take long does not) */
	for (at = 1 ; at + 8 < size && tried < TRIES_MOST ; at++)
	{
		first = Entry_End(b, size, at, count, &name, &number);
		if (!first)
			continue;
		for (gap = 14 ; gap < 32 ; gap++)
		{
			for (n = 1, end = first ; n < FILES_MOST ; n++)
				if (!(end = Entry_End(b, size, end + gap, count, &name, &number)))
					break;
			tried += n;
			if (n > *entries)
			{
				*entries = n;
				*between = gap;
				best = at;
			}
		}
		if (*entries >= (int)count)
			break;
	}
	return best;
}

static bool Is_Length(const uint8_t *p) { return Le64(p) >= 0 && Le64(p) < (int64_t)1 << 40; }

/* The second block: how long an entry is differs too (by the checksum's kind).
 * The last may be cut: LZMA does not say where it ends, and what it has left
 * then is not given. But it has all that is read of it. */
static size_t Places_Entry(const uint8_t *b, size_t size, bool cut)
{
	size_t entry, i;

	for (entry = 56 ; entry <= 96 ; entry++)
	{
		if (cut ? size % entry < PLACE : size % entry != 0)
			continue;
		for (i = 0 ; i < size ; i += entry)
		{
			const uint8_t *p = b + i;

			/* (with the numbers in order) */
			if (Le32(p) > Le32(p + 4) || Le32(p + 4) >= INNO_SLICES || (i ? Le32(p) < Le32(p - entry) : Le32(p) != 0)
				|| !Is_Length(p + 12) || !Is_Length(p + 20) || !Is_Length(p + 28)
				|| (i && Le32(p + 8) == Le32(p - entry + 8) && Le32(p) == Le32(p - entry)
				&& Le64(p + 12) != Le64(p - entry + 12) + Le64(p - entry + 20))
				|| (i && Le32(p) == Le32(p - entry) && Le32(p + 8) < Le32(p - entry + 8)))
				break;
		}
		if (i >= size)
			return entry;
	}
	return 0;
}

/* A string, in letters of one byte or two, as one that ends with 0. false: it
 * is too long */
static bool Text_Of(const uint8_t *b, size_t at, char *text, size_t room)
{
	const size_t n = Le32(b + at), step = n > 1 && !b[at + 5] ? 2 : 1;
	size_t i, k;

	b += at + 4;
	for (i = k = 0 ; i + step <= n && k + 1 < room ; i += step)
		text[k++] = b[i] < 32 || b[i] > 126 || (step == 2 && b[i + 1]) ? '_' : (char)b[i];
	text[k] = 0;
	return i + step > n;
}

/* "{app}\baseq3\pak0.pk3" */
static char *Name_Of(const char *text)
{
	const char *p = *text == '{' ? strchr(text, '}') : NULL;
	char *name, *c;

	text = p ? p + 1 : text;
	if (*text == '\\')
		text++;
	if (!*text || strlen(text) > NAME_MOST || !(name = strdup(text)))
		return NULL;
	for (c = name ; *c ; c++)
		if (*c == '\\')
			*c = '/';
	return name;
}

#define ARGS	3

/* The arguments of a call of this function (or of its name with _dependency
 * after it). How many there are; the text is cut up. */
static int Call_Of(char *text, const char *function, char **args)
{
	const size_t n = strlen(function);
	char *p = text + strspn(text, " \t"), *out;
	int count = 0;

	if (strncmp(p, function, n))
		return 0;
	p += n;
	if (!strncmp(p, "_dependency", 11))
		p += 11;
	p += strspn(p, " \t");
	if (*p++ != '(')
		return 0;
	while (count < ARGS)
	{
		p += strspn(p, " \t");
		args[count++] = out = p;
		if (*p == '\'')		/* (one in it is there twice) */
		{
			for (p++ ; *p && (*p != '\'' || p[1] == '\'') ; p++)
			{
				if (*p == '\'')
					p++;
				*out++ = *p;
			}
			if (!*p++)
				return 0;
			p += strspn(p, " \t");
		}
		else
		{
			p += strcspn(p, ",) \t");
			out = p;
			p += strspn(p, " \t");
		}
		if (*p != ',')
		{
			*out = 0;
			return count;
		}
		p++;
		*out = 0;
	}
	return count;
}

static const int *sort_parts;

static int Files_ByPlace(const void *a, const void *b)
{
	const int x = sort_parts[((const ifile_t *)a)->part], y = sort_parts[((const ifile_t *)b)->part];

	return x < y ? -1 : x > y;
}

/* Where each is. Stored, a chunk is as long as all that is in it. (Packed, it
 * is that long only by chance.) */
static bool Places_Read(inno_t *inno, const uint8_t *b, size_t entry, uint32_t count)
{
	uint32_t i, k, n;

	inno->places = (place_t *)calloc(count, sizeof(place_t));
	if (!inno->places)
		return false;
	for (i = 0 ; i < count ; i++)
	{
		const uint8_t *p = b + (size_t)i * entry;
		place_t *at = &inno->places[i];

		at->slice = (int)Le32(p);
		at->chunk = Le32(p + 8);
		at->begin = Le64(p + 12);
		at->size = Le64(p + 20);
	}
	for (i = 0 ; i < count ; i = n)
	{
		const place_t *first = &inno->places[i], *last;

		for (n = i + 1 ; n < count && inno->places[n].chunk == first->chunk && inno->places[n].slice == first->slice ; n++)
			;
		last = &inno->places[n - 1];
		for (k = i ; k < n ; k++)
			inno->places[k].packed = last->begin + last->size != Le64(b + (size_t)(n - 1) * entry + 28);
	}
	return true;
}

static bool Files_Read(inno_t *inno, const uint8_t *b, size_t size, size_t at, size_t between, int entries, uint32_t count)
{
	char text[1024], *args[ARGS];
	uint8_t *taken = (uint8_t *)calloc(count, 1);
	size_t name, end, string;
	ifile_t *f = NULL;
	uint32_t number;
	int i, k, n, parts = 0, awaited = 0;

	inno->files = (ifile_t *)calloc((size_t)entries, sizeof(ifile_t));
	inno->parts = (int *)calloc((size_t)entries, sizeof(int));
	if (!taken || !inno->files || !inno->parts)
	{
		free(taken);
		return false;
	}
	for (i = 0 ; i < entries && (end = Entry_End(b, size, at, count, &name, &number)) != 0 ; i++, at = end + between)
	{
		if (number >= count)
			continue;
		for (k = 0, string = name ; k < STRINGS_AFTER - 1 ; k++)
			string = String_End(b, size, string);
		/* (that is after_install, and before_install is after it) */
		if (Text_Of(b, String_End(b, size, string), text, sizeof(text)) && (n = Call_Of(text, "before_install", args)) > 1
			&& (f = &inno->files[inno->numfiles], f->name = Name_Of(args[1])) != NULL)
		{
			inno->numfiles++;
			f->part = parts;
			f->deflated = true;
			awaited = n > 2 ? atoi(args[2]) : 1;
			if (awaited < 1)
				awaited = 1;
		}
		if (Text_Of(b, string, text, sizeof(text)) && Call_Of(text, "after_install", args) == ARGS)
		{
			/* (without the first of them it is of no use) */
			if (awaited)
			{
				const int64_t whole = (int64_t)strtoul(args[2], NULL, 10);

				f->size += whole;
				f->numparts++;
				inno->parts[parts++] = (int)number;
				awaited--;
			}
			continue;
		}
		if (awaited)		/* one that is not whole */
		{
			f->size = -1;
			awaited = 0;
			continue;
		}
		/* (one that is installed under two names is there once) */
		if (taken[number] || !Text_Of(b, name, text, sizeof(text)))
			continue;
		f = &inno->files[inno->numfiles];
		f->name = Name_Of(text);
		if (!f->name)
			continue;
		inno->numfiles++;
		taken[number] = 1;
		f->size = inno->places[number].size;
		f->part = parts;
		f->numparts = 1;
		inno->parts[parts++] = (int)number;
	}
	if (awaited && f)
		f->size = -1;
	free(taken);
	for (i = k = 0 ; i < inno->numfiles ; i++)
		if (inno->files[i].size >= 0 && inno->files[i].numparts)
			inno->files[k++] = inno->files[i];
		else
			free(inno->files[i].name);
	inno->numfiles = k;
	/* as they lie in it */
	sort_parts = inno->parts;
	qsort(inno->files, (size_t)k, sizeof(ifile_t), Files_ByPlace);
	return k > 0;
}

static bool List_Read(inno_t *inno, int64_t at)
{
	size_t size = 0, psize = 0, entry, begin, between = 0;
	uint8_t *b, *places = NULL;
	uint32_t count = 0;
	int n;
	bool ok = false;

	b = Block_Read(inno, &at, &size);
	if (b)
		places = Block_Read(inno, &at, &psize);
	entry = places && size && psize ? Places_Entry(places, psize, false) : 0;
	if (places && !entry && size && psize)
		entry = Places_Entry(places, psize, true);
	if (entry)
		count = (uint32_t)((psize + entry - 1) / entry);
	if (count && count <= FILES_MOST && (begin = Entries_Find(b, size, count, &between, &n)) != 0)
		ok = Places_Read(inno, places, entry, count) && Files_Read(inno, b, size, begin, between, n, count);
	free(b);
	free(places);
	return ok;
}

inno_t *Inno_Open(const inno_in_t *in, int64_t size)
{
	const size_t room = (size_t)(size < PROGRAM_MOST ? size : PROGRAM_MOST);
	inno_t *inno;
	uint8_t *program, head[64];
	size_t i;
	int64_t list = 0, data = 0;

	if (size < 1024 || !(program = (uint8_t *)malloc(room)))
		return NULL;
	if (in->read(in->of, -1, program, 0, (int64_t)room))
		for (i = 0 ; i + 44 <= room && !list ; i++)
			if (program[i] == 'r' && !memcmp(program + i, "rDlPtS", 6) && Le32(program + i + 12) == 1)
			{
				list = Le32(program + i + 32);
				data = Le32(program + i + 36);
			}
	free(program);
	/* (no place for the data: it is in slices) */
	if (!list || list > size - 64 || data > size || !in->read(in->of, -1, head, list, sizeof(head))
		|| memcmp(head, "Inno Setup Setup Data (", 23) || (head[23] != '5' && head[23] != '6') || !(inno = (inno_t *)calloc(1, sizeof(*inno))))
		return NULL;
	inno->from = *in;
	inno->size = size;
	inno->data = data;
	inno->sliced = !data;
	if (!List_Read(inno, list + 64))
	{
		Inno_Close(inno);
		return NULL;
	}
	return inno;
}

void Inno_Close(inno_t *inno)
{
	int i;

	if (!inno)
		return;
	Chunk_End(inno);
	for (i = 0 ; i < inno->numfiles ; i++)
		free(inno->files[i].name);
	free(inno->files);
	free(inno->parts);
	free(inno->places);
	free(inno->output);
	if (inno->inflate)
		rinflate_free(inno->inflate);
	free(inno);
}

int Inno_Count(const inno_t *inno) { return inno->numfiles; }
const char *Inno_Name(const inno_t *inno, int i) { return inno->files[i].name; }
int64_t Inno_Size(const inno_t *inno, int i) { return inno->files[i].size; }

static bool Place_Unpack(inno_t *inno, const place_t *p, inno_out_t out, void *of)
{
	const int64_t chunk = Data_Place(inno, p->slice, p->chunk);

	if (((inno->going && inno->chunk == chunk && inno->out <= p->begin) || Chunk_Begin(inno, chunk, p->packed))
		&& Chunk_Next(inno, NULL, NULL, p->begin - inno->out) && Chunk_Next(inno, out, of, p->size))
		return true;
	Chunk_End(inno);
	return false;
}

typedef struct
{
	inno_t *inno;
	inno_out_t out;
	void *of;
	int64_t left;
	bool ended;
} inflated_t;

/* Between the two: what is unpacked is deflated once more */
static bool Inflate_Out(void *of, const uint8_t *data, size_t size)
{
	inflated_t *t = (inflated_t *)of;
	inno_t *inno = t->inno;

	rinflate_set_in(inno->inflate, data, size);
	while (!t->ended)
	{
		size_t used = 0, wrote = 0;
		int how;

		rinflate_set_out(inno->inflate, inno->output, OUTPUT);
		how = rinflate_process(inno->inflate, &used, &wrote);
		if ((how != RDEFLATE_PROCESS_NEXT && how != RDEFLATE_PROCESS_END) || (int64_t)wrote > t->left
			|| (wrote && !t->out(t->of, inno->output, wrote)))
			return false;
		t->left -= (int64_t)wrote;
		t->ended = how == RDEFLATE_PROCESS_END;
		if (wrote < OUTPUT)
			break;		/* (it has all of the input) */
	}
	return true;
}

bool Inno_Extract(inno_t *inno, int i, inno_out_t out, void *of)
{
	const ifile_t *f = &inno->files[i];
	inflated_t t;
	int k;

	if (!f->deflated)
		return Place_Unpack(inno, &inno->places[inno->parts[f->part]], out, of);
	if (!inno->inflate)
		inno->inflate = rinflate_new(15);
	if (!inno->output)
		inno->output = (uint8_t *)malloc(OUTPUT);
	if (!inno->inflate || !inno->output)
		return false;
	t.inno = inno;
	t.out = out;
	t.of = of;
	t.left = f->size;
	for (k = 0 ; k < f->numparts ; k++)
	{
		rinflate_reset(inno->inflate, 15);
		t.ended = false;
		if (!Place_Unpack(inno, &inno->places[inno->parts[f->part + k]], Inflate_Out, &t) || !t.ended)
			return false;
	}
	return t.left == 0;
}
