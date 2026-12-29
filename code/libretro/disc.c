/*
 * This file is distributed under the terms of the GNU General Public License,
 * version 2 or later. It is the same in vitaquake3 and boom3, but for the table
 * of games (disc_games.h). DISC_APART, there: it is not put in front of the
 * frontend's files, the core asks for its own (Disc_Files).
 */

/* The images of a game's discs, or an archive, as a directory of files.
 *
 * Three layers. A source is a run of bytes that can be read from anywhere
 * in it: a file, the data of a raw image's sectors, what a member of a ZIP
 * unpacks to, the volumes of a split RAR as one, or memory. A file is a part
 * of a source - or, out of InstallShield's cabinet, a row of blocks that are
 * deflated each by itself. And the core's own files are put in front of the
 * frontend's, so that all of the core sees "disc:/baseq3/pak0.pk3".
 *
 * All that takes long is done as the game is loaded, and nothing of it is
 * changed after that: each open file has a reader of its own, with the images
 * opened for it, so that several threads can read at once and none waits for
 * another. What a ZIP or a cabinet has packed is never unpacked whole: it is
 * gone through once, noting where it can be gone on from. A RAR's or a 7z's is
 * in memory, as those can only be unpacked from their beginning; and an
 * installer's (inno.c), if there is nowhere to keep it.
 *
 * Every number here is from a file that may be damaged or made to harm, and
 * is held against the size of what it points into. */

#include <retro_posix_source.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <compat/strl.h>
#include <encodings/crc32.h>
#include <encodings/deflate.h>
#include <file/file_path.h>
#include <retro_atomic.h>
#include <retro_dirent.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>
#ifdef HAVE_RAR
#include <rar/rrar_archive.h>
#endif
#ifdef HAVE_7ZIP
#include <7z/r7z_archive.h>
#endif

#include "disc.h"
#include "disc_games.h"
#ifdef HAVE_7ZIP
#include "inno.h"
#endif

typedef struct retro_vfs_file_handle vfile_t;

#define SECTOR		2048
#define RAW_SECTOR	2352
#define RAW_AT_ONCE	32
#define MAX_FILES	32768
#define MAX_SOURCES	8192
#define MAX_TRACKS	99
#define MAX_VOLUMES	100
#define NAME_ROOM	256
#define MAX_DIRS	4096	/* (one that leads back to itself comes to an end) */
#define MAX_DIRBYTES	(16 * 1024 * 1024)
#define WINDOW		32768
#define INPUT		65536
#define POINT_EVERY	(512 * 1024)
#define MAX_HANDLES	512
#define MAX_DISCS	9
#define BLOCK_MOST	65536	/* (a cabinet's: before and after) */
#define BLOCK_ROOM	(BLOCK_MOST + 1024)	/* (what cannot be packed is longer) */

/* ------------------------------------------------------------- sources */

typedef enum { FROM_FILE, FROM_MEMORY, FROM_SECTORS, FROM_DEFLATE, FROM_PARTS } from_t;

typedef struct
{
	int64_t at, size, begin;	/* here; and in the source, or in memory */
	int source;
	const uint8_t *memory;
} part_t;

typedef struct { int64_t out, bits; } point_t;

typedef struct
{
	from_t from;
	int64_t size;
	char *path;			/* of a file */
	uint8_t *memory;
	int parent;
	int64_t begin, stored;		/* in the parent */
	int sector, skip;		/* bytes of one, and what is before its data */
	part_t *parts;
	int numparts;
	bool scrambled;			/* InstallShield's cipher, by the place alone */

	point_t *points;		/* where the unpacking can go on from */
	uint8_t *windows;		/* and what is before each */
	int numpoints, room;
} source_t;

/* What a reader has of a source: a file open, or how far it is unpacked */
typedef struct state_s
{
	struct state_s *next;
	int source;
	vfile_t *file;
	void *inflate;
	uint8_t *input;
	int64_t in, out, given;
	bool ended;
} state_t;

typedef struct { state_t *states; uint8_t *raw; } reader_t;

/* A file: the part of a source, or not taken out of its archive yet */
typedef struct
{
	char *name;			/* small letters, '/' */
	unsigned hash;
	int source;			/* -1: with the archive still */
	int64_t begin, size, stored;
	uint32_t *blocks;		/* where each begins, from begin on */
	int block;			/* what one is unpacked, 0: not packed */
	int lead;			/* bytes of its length, before each: 2, or none */
	uint32_t crc;
	int method;
	uint32_t index;			/* in a RAR or 7z */
	int disc;
} dfile_t;

typedef enum { ARCHIVE_NONE, ARCHIVE_ZIP, ARCHIVE_RAR, ARCHIVE_7Z, ARCHIVE_INNO } archive_t;

static struct retro_vfs_interface inner, outer;
static struct retro_vfs_interface_info frontends, outer_info;
static bool mounted;
static retro_log_printf_t disc_log;

static source_t *sources;
static int numsources;
static dfile_t *files;
static int numfiles, roomfiles;
static reader_t loader;			/* what is read while a game is loaded */
static int fresh;			/* the files from here on are the disc's that is gone through */

/* The discs of a game that is on several, each with its archive if it is in one */
typedef struct
{
	archive_t archive;
	void *reader;
	int source, first;
#ifdef HAVE_7ZIP
	int slices[INNO_SLICES];	/* of an installer, */
	char installer[NAME_ROOM];	/* and what it is called */
#endif
} disc_t;

static disc_t discs[MAX_DISCS];
static int numdiscs;
#define DISC_NOW	discs[numdiscs - 1]

static char pack[NAME_ROOM + 8];	/* "disc:/baseq3/pak0.pk3" */
static char beside[1024];		/* the directory of the image */
static bool beside_game, beside_with;	/* it has a directory of the game's */
static int mounted_game;
static char home[1024];			/* where what is written goes */
static char keep[1024];			/* where what is unpacked from an installer stays */
static bool home_beside;		/* and that is the game's directory beside the image */

static char said[512];
static char absent[NAME_ROOM];		/* a part of an installer that is not there */

static int64_t Reader_Read(reader_t *r, int n, void *out, int64_t at, int64_t size);
#define Source_Read(n, out, at, size) Reader_Read(&loader, n, out, at, size)

static uint32_t Le16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t Le32(const uint8_t *p) { return Le16(p) | (Le16(p + 2) << 16); }

static void Put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void Disc_Say(const char *what, const char *name)
{
	if (absent[0])
		what = absent;
	snprintf(said, sizeof(said), "%s: %s", path_basename(name), what);
	if (disc_log)
		disc_log(RETRO_LOG_WARN, DISC_CORE ": %s: %s\n", name, what);
}

/* A new one, or -1. (The others may be somewhere else then.) */
static int Source_New(from_t from, int parent, int64_t begin, int64_t size)
{
	source_t *s;

	if (numsources == MAX_SOURCES || size < 0)
		return -1;
	if (!(numsources & 63))
	{
		s = (source_t *)realloc(sources, (size_t)(numsources + 64) * sizeof(*s));
		if (!s)
			return -1;
		sources = s;
	}
	s = &sources[numsources];
	memset(s, 0, sizeof(*s));
	s->from = from;
	s->parent = parent;
	s->begin = begin;
	s->size = size;
	return numsources++;
}

/* What the reader has of source n, which it gets here if it has not; NULL: that
 * cannot be had */
static state_t *Reader_State(reader_t *r, int n)
{
	const source_t *s = &sources[n];
	state_t *t;

	for (t = r->states ; t ; t = t->next)
		if (t->source == n)
			return t;
	t = (state_t *)calloc(1, sizeof(*t));
	if (!t)
		return NULL;
	t->source = n;
	if (s->from == FROM_FILE)
		t->file = inner.open(s->path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
	else
	{
		t->inflate = rinflate_new(-15);
		t->input = (uint8_t *)malloc(INPUT);
	}
	if (!t->file && (!t->inflate || !t->input))
	{
		if (t->inflate)
			rinflate_free(t->inflate);
		free(t->input);
		free(t);
		return NULL;
	}
	t->out = INT64_C(0x7fffffffffffffff);	/* (not begun) */
	t->next = r->states;
	r->states = t;
	return t;
}

/* All that it takes to read source n: nothing is to be had for it later */
static bool Reader_Ready(reader_t *r, int n)
{
	const source_t *s = &sources[n];
	int i;

	switch (s->from)
	{
		case FROM_MEMORY:
			return true;
		case FROM_FILE:
			return Reader_State(r, n) != NULL;
		case FROM_DEFLATE:
			return Reader_State(r, n) != NULL && Reader_Ready(r, s->parent);
		case FROM_PARTS:
			for (i = 0 ; i < s->numparts ; i++)
				if (!s->parts[i].memory && !Reader_Ready(r, s->parts[i].source))
					return false;
			return true;
		default:
			if (s->sector != SECTOR && !r->raw)
				r->raw = (uint8_t *)malloc(RAW_AT_ONCE * RAW_SECTOR);
			return (s->sector == SECTOR || r->raw) && Reader_Ready(r, s->parent);
	}
}

static void Reader_Free(reader_t *r)
{
	state_t *t, *next;

	for (t = r->states ; t ; t = next)
	{
		next = t->next;
		if (t->file)
			inner.close(t->file);
		if (t->inflate)
			rinflate_free(t->inflate);
		free(t->input);
		free(t);
	}
	free(r->raw);
	r->states = NULL;
	r->raw = NULL;
}

static int Source_Open(const char *path)
{
	const int n = Source_New(FROM_FILE, -1, 0, 0);
	state_t *t;

	if (n < 0)
		return -1;
	sources[n].path = strdup(path);
	t = sources[n].path ? Reader_State(&loader, n) : NULL;
	if (!t || (sources[n].size = inner.size(t->file)) < 0)
	{
		sources[n].size = 0;
		return -1;
	}
	return n;
}

/* One more piece of a source that is of several */
static bool Parts_Add(source_t *s, int64_t size, int source, int64_t begin, const uint8_t *memory)
{
	part_t *p;

	if (!(s->numparts & 63))
	{
		p = (part_t *)realloc(s->parts, (size_t)(s->numparts + 64) * sizeof(*p));
		if (!p)
			return false;
		s->parts = p;
	}
	p = &s->parts[s->numparts++];
	p->at = s->size;
	p->size = size;
	p->source = source;
	p->begin = begin;
	p->memory = memory;
	s->size += size;
	return true;
}

#if defined(HAVE_RAR) || defined(HAVE_7ZIP)
static int Source_Memory(uint8_t *memory, int64_t size)
{
	int n = memory ? Source_New(FROM_MEMORY, -1, 0, size) : -1;

	if (n < 0)
		free(memory);
	else
		sources[n].memory = memory;
	return n;
}
#endif

static int64_t Sectors_Read(reader_t *r, const source_t *s, uint8_t *out, int64_t at, int64_t size)
{
	int64_t got = 0, n, bytes;
	int skip, i;

	/* (nothing but data: it is read to where it goes) */
	if (s->sector == SECTOR && !s->skip)
		return Reader_Read(r, s->parent, out, s->begin + at, size);
	if (!r->raw)
		r->raw = (uint8_t *)malloc(RAW_AT_ONCE * RAW_SECTOR);
	if (!r->raw)
		return 0;

	while (got < size)
	{
		skip = (int)((at + got) % SECTOR);
		bytes = SECTOR - skip;
		if (bytes > size - got)
			bytes = size - got;
		n = (at + got) / SECTOR;
		/* (what is in one of them is read as it is) */
		if (size - got <= SECTOR && bytes == size - got)
			return got + Reader_Read(r, s->parent, out + got, s->begin + n * s->sector + s->skip + skip, bytes);
		i = (int)((skip + size - got + SECTOR - 1) / SECTOR < RAW_AT_ONCE
			? (skip + size - got + SECTOR - 1) / SECTOR : RAW_AT_ONCE);
		n = Reader_Read(r, s->parent, r->raw, s->begin + n * s->sector, (int64_t)i * s->sector) / s->sector;
		if (n <= 0)
			break;
		for (i = 0 ; i < n && got < size ; i++, skip = 0)
		{
			bytes = SECTOR - skip;
			if (bytes > size - got)
				bytes = size - got;
			memcpy(out + got, r->raw + i * s->sector + s->skip + skip, (size_t)bytes);
			got += bytes;
		}
	}
	return got;
}

static bool Deflate_Begin(const source_t *s, state_t *t, int point)
{
	const int64_t bits = point >= 0 ? s->points[point].bits : 0;

	if (!t)
		return false;
	rinflate_reset(t->inflate, -15);
	if (point >= 0)
		rinflate_set_dictionary(t->inflate, s->windows + (size_t)point * WINDOW, WINDOW);
	if (bits & 7)
		rinflate_set_start_bit(t->inflate, (int)(bits & 7));
	rinflate_set_in(t->inflate, t->input, 0);
	t->in = bits >> 3;
	t->out = point >= 0 ? s->points[point].out : 0;
	t->given = 0;
	t->ended = false;
	return true;
}

/* Unpacks up to size bytes from where it is */
static int64_t Deflate_Next(reader_t *r, const source_t *s, state_t *t, uint8_t *out, int64_t size, int *how)
{
	int64_t got = 0, n;
	size_t used, wrote;

	*how = RDEFLATE_PROCESS_NEXT;
	rinflate_set_out(t->inflate, out, (size_t)size);
	while (got < size && !t->ended)
	{
		used = wrote = 0;
		*how = rinflate_process(t->inflate, &used, &wrote);
		got += (int64_t)wrote;
		if (*how == RDEFLATE_PROCESS_END)
			t->ended = true;
		else if (*how != RDEFLATE_PROCESS_NEXT)
			break;
		else if (got < size)
		{
			n = s->stored - t->in < INPUT ? s->stored - t->in : INPUT;
			n = n > 0 ? Reader_Read(r, s->parent, t->input, s->begin + t->in, n) : 0;
			if (n <= 0)
			{
				*how = RDEFLATE_PROCESS_ERROR;
				break;
			}
			rinflate_set_in(t->inflate, t->input, (size_t)n);
			t->in += n;
			t->given = n;
		}
	}
	t->out += got;
	return got;
}

/* Goes through it once, and notes the places to go on from; its sum is
 * checked on the way. */
static bool Deflate_Index(int source, uint32_t crc)
{
	source_t *s = &sources[source];
	state_t *t = Reader_State(&loader, source);
	const size_t room = WINDOW + 262144;
	uint8_t *buf = (uint8_t *)malloc(room);
	uint32_t sum = 0;
	size_t have = 0;
	int64_t n;
	int how;
	bool ok = buf && Deflate_Begin(s, t, -1);

	s->room = (int)(s->size / POINT_EVERY) + 1;
	s->points = (point_t *)malloc((size_t)s->room * sizeof(*s->points));
	s->windows = (uint8_t *)malloc((size_t)s->room * WINDOW);
	ok = ok && s->points && s->windows;
	if (ok)
		rinflate_set_stop_at_block(t->inflate, 1);
	while (ok && !t->ended)
	{
		if (room - have < 65536)
		{
			memmove(buf, buf + have - WINDOW, WINDOW);
			have = WINDOW;
		}
		n = Deflate_Next(&loader, s, t, buf + have, (int64_t)(room - have), &how);
		if (how == RDEFLATE_PROCESS_ERROR || t->out > s->size)
			ok = false;
		sum = encoding_crc32(sum, buf + have, (size_t)n);
		have += (size_t)n;
		if (ok && how == RDEFLATE_PROCESS_BLOCK && have >= WINDOW && s->numpoints < s->room
			&& t->out >= (s->numpoints ? s->points[s->numpoints - 1].out : 0) + POINT_EVERY)
		{
			s->points[s->numpoints].out = t->out;
			s->points[s->numpoints].bits = (t->in - t->given) * 8 + (int64_t)rinflate_tell_bits(t->inflate);
			memcpy(s->windows + (size_t)s->numpoints * WINDOW, buf + have - WINDOW, WINDOW);
			s->numpoints++;
		}
	}
	free(buf);
	if (t)
		rinflate_set_stop_at_block(t->inflate, 0);
	ok = ok && t->out == s->size && sum == crc;
	if (t)
		t->out = INT64_C(0x7fffffffffffffff);
	return ok;
}

static int64_t Deflate_Read(reader_t *r, int source, uint8_t *out, int64_t at, int64_t size)
{
	const source_t *s = &sources[source];
	state_t *t = Reader_State(r, source);
	int low = -1, high = s->numpoints - 1, mid, how;
	uint8_t skipped[4096];
	int64_t n;

	while (low < high)	/* the last place not behind it */
	{
		mid = (low + high + 1) / 2;
		if (s->points[mid].out <= at)
			low = mid;
		else
			high = mid - 1;
	}
	if (!t)
		return 0;
	if ((t->out > at || (low >= 0 && s->points[low].out > t->out)) && !Deflate_Begin(s, t, low))
		return 0;
	while (t->out < at)
	{
		n = at - t->out < (int64_t)sizeof(skipped) ? at - t->out : (int64_t)sizeof(skipped);
		if (Deflate_Next(r, s, t, skipped, n, &how) != n)
			return 0;
	}
	return Deflate_Next(r, s, t, out, size, &how);
}

static int64_t Reader_Read(reader_t *r, int n, void *out, int64_t at, int64_t size)
{
	const source_t *s = n >= 0 && n < numsources ? &sources[n] : NULL;
	int64_t got = 0, some;
	state_t *t;
	int i;

	if (!s || at < 0 || at >= s->size)
		return 0;
	if (size > s->size - at)
		size = s->size - at;
	switch (s->from)
	{
		case FROM_MEMORY:
			memmove(out, s->memory + at, (size_t)size);	/* (Memory_Pack's) */
			return size;
		case FROM_SECTORS:
			return Sectors_Read(r, s, (uint8_t *)out, at, size);
		case FROM_DEFLATE:
			return Deflate_Read(r, n, (uint8_t *)out, at, size);
		case FROM_PARTS:
			for (i = 0 ; i < s->numparts && got < size ; i++)
			{
				const part_t *p = &s->parts[i];

				if (at + got < p->at || at + got >= p->at + p->size)
					continue;
				some = p->at + p->size - at - got;
				if (some > size - got)
					some = size - got;
				if (p->memory)
					memcpy((uint8_t *)out + got, p->memory + (at + got - p->at), (size_t)some);
				else if (Reader_Read(r, p->source, (uint8_t *)out + got, p->begin + at + got - p->at, some) != some)
					break;
				got += some;
			}
			for (some = 0 ; s->scrambled && some < got ; some++)
			{
				const unsigned c = ((uint8_t *)out)[some] ^ 0xd5u;

				((uint8_t *)out)[some] = (uint8_t)(((c >> 2) | (c << 6)) - (unsigned)((at + some) % 0x47));
			}
			return got;
		default:
			t = Reader_State(r, n);
			if (!t || inner.seek(t->file, at, RETRO_VFS_SEEK_POSITION_START) < 0)
				return 0;
			while (got < size)
			{
				some = inner.read(t->file, (uint8_t *)out + got, (uint64_t)(size - got));
				if (some <= 0)
					break;
				got += some;
			}
			return got;
	}
}

static bool Source_All(int n, void *out, int64_t at, int64_t size)
{
	return Source_Read(n, out, at, size) == size;
}

/* A small file whole, with a 0 behind it */
static char *Source_Text(int n, int64_t begin, int64_t size)
{
	char *text = size > 0 && size < 256 * 1024 ? (char *)malloc((size_t)size + 1) : NULL;

	if (text && !Source_All(n, text, begin, size))
	{
		free(text);
		text = NULL;
	}
	if (text)
		text[size] = 0;
	return text;
}

/* --------------------------------------------------------------- names */

static unsigned Name_Clean(const char *in, char *out, size_t size)
{
	unsigned hash = 5381;
	size_t n = 0;
	char c;

	while (*in && n + 1 < size)
	{
		c = *in++;
		if (c == '\\')
			c = '/';
		if (c >= 'A' && c <= 'Z')
			c += 'a' - 'A';
		if (c == '/' && (!n || out[n - 1] == '/'))
			continue;
		out[n++] = c;
	}
	while (n && out[n - 1] == '/')
		n--;
	out[n] = 0;
	for (n = 0 ; out[n] ; n++)
		hash = hash * 33u + (uint8_t)out[n];
	return hash;
}

static dfile_t *File_FindFrom(const char *path, int first)
{
	char name[NAME_ROOM];
	const unsigned hash = Name_Clean(path, name, sizeof(name));
	int i;

	for (i = first ; i < numfiles ; i++)
		if (files[i].hash == hash && !strcmp(files[i].name, name))
			return &files[i];
	return NULL;
}

/* One of the disc that is gone through; and one that has been taken for the game */
static dfile_t *File_Find(const char *path) { return File_FindFrom(path, fresh); }

/* (the others may be somewhere else then) */
static dfile_t *File_Add(const char *path, int source, int64_t begin, int64_t size)
{
	char name[NAME_ROOM];
	const unsigned hash = Name_Clean(path, name, sizeof(name));
	dfile_t *f;

	if (numfiles == MAX_FILES || !name[0] || size < 0 || begin < 0
		|| (source >= 0 && (begin > sources[source].size || size > sources[source].size - begin)))
		return NULL;
	if (numfiles == roomfiles)
	{
		f = (dfile_t *)realloc(files, (size_t)(roomfiles + 512) * sizeof(*f));
		if (!f)
			return NULL;
		files = f;
		roomfiles += 512;
	}
	f = &files[numfiles];
	memset(f, 0, sizeof(*f));
	f->name = strdup(name);
	if (!f->name)
		return NULL;
	f->hash = hash;
	f->source = source;
	f->begin = begin;
	f->size = f->stored = size;
	f->disc = numdiscs - 1;
	numfiles++;
	return f;
}

static const char *Name_Base(const char *name)
{
	const char *slash = strrchr(name, '/');

	return slash ? slash + 1 : name;
}

static bool Name_Ends(const char *name, const char *end)
{
	const size_t n = strlen(name), m = strlen(end);

	return n >= m && !strcasecmp(name + n - m, end);
}

/* ------------------------------------------- InstallShield's cabinet */

/* The older way: a block has no length before it, and ends with the four
 * bytes of an empty one. How long the one at "at" is, 0: there is none;
 * *wrote: unpacked. */
static uint32_t Cab_Marked(const dfile_t *f, void *z, int64_t at, uint8_t *in, uint8_t *out, uint32_t *wrote)
{
	const int64_t n = f->stored - at < BLOCK_ROOM ? f->stored - at : BLOCK_ROOM;
	size_t used, some, end;
	uint64_t bits;
	int how;

	*wrote = 0;
	if (n < 4 || !Source_All(f->source, in, f->begin + at, n))
		return 0;
	rinflate_reset(z, -15);
	rinflate_set_stop_at_block(z, 1);
	rinflate_set_in(z, in, (size_t)n);
	rinflate_set_out(z, out, BLOCK_MOST);
	do
	{
		used = some = 0;
		how = rinflate_process(z, &used, &some);
		*wrote += (uint32_t)some;
		bits = rinflate_tell_bits(z);
		end = (size_t)(bits >> 3);
		if (how == RDEFLATE_PROCESS_BLOCK && *wrote && !(bits & 7) && end >= 4 && end <= (size_t)n
			&& Le32(in + end - 4) == 0xffff0000u)
			return (uint32_t)end;
	} while (how == RDEFLATE_PROCESS_BLOCK);
	return 0;
}

static bool Cab_MarkedBlocks(dfile_t *f)
{
	uint8_t *in = (uint8_t *)malloc(BLOCK_ROOM + BLOCK_MOST);
	void *z = rinflate_new(-15);
	uint32_t n = 0, wrote = 0, all = 0, count = 0;
	int64_t at = 0;

	free(f->blocks);
	f->blocks = NULL;
	f->lead = 0;
	if (in && z)
		n = Cab_Marked(f, z, 0, in, in + BLOCK_ROOM, &wrote);
	if (n)
	{
		f->block = (int)wrote;
		all = (uint32_t)((f->size + f->block - 1) / f->block);
		if (all <= f->stored / 4)
			f->blocks = (uint32_t *)malloc(((size_t)all + 1) * sizeof(*f->blocks));
	}
	while (f->blocks && n && count < all && wrote == (count + 1 < all ? (uint32_t)f->block
		: (uint32_t)(f->size - (int64_t)count * f->block)))
	{
		f->blocks[count++] = (uint32_t)at;
		at += n;
		n = count < all ? Cab_Marked(f, z, at, in, in + BLOCK_ROOM, &wrote) : 0;
	}
	if (z)
		rinflate_free(z);
	free(in);
	if (!f->blocks || count != all)
		return false;
	f->blocks[all] = (uint32_t)at;
	return true;
}

/* Where a file's blocks are: each has its length before it (16 bits), and
 * all but the last are as long unpacked as the first. */
static bool Cab_Blocks(dfile_t *f)
{
	uint8_t head[2], *in = (uint8_t *)malloc(BLOCK_MOST * 2);
	uint32_t count = 0, all = 0;
	void *z = rinflate_new(-15);
	size_t used, wrote = 0;
	int64_t at = 0;
	uint32_t n = 0;
	bool ok = false;

	f->lead = 2;
	if (in && z && Source_All(f->source, head, f->begin, 2) && (n = Le16(head)) != 0
		&& Source_All(f->source, in, f->begin + 2, n))
	{
		rinflate_set_in(z, in, n);
		rinflate_set_out(z, in + BLOCK_MOST, BLOCK_MOST);
		if (rinflate_process(z, &used, &wrote) != RDEFLATE_PROCESS_END)
			wrote = 0;
	}
	if (z)
		rinflate_free(z);
	free(in);
	if (f->stored > 0xffffffffu)
		return false;
	if (!wrote)
		return Cab_MarkedBlocks(f);
	if (f->size > (int64_t)wrote * 0x1000000)
		return false;
	f->block = (int)wrote;
	all = (uint32_t)((f->size + f->block - 1) / f->block);
	f->blocks = (uint32_t *)malloc(((size_t)all + 1) * sizeof(*f->blocks));
	while (f->blocks && count < all && at < f->stored && Source_All(f->source, head, f->begin + at, 2))
	{
		f->blocks[count++] = (uint32_t)at;
		at += 2 + Le16(head);
	}
	ok = f->blocks && count == all && at == f->stored;
	if (ok)
		f->blocks[all] = (uint32_t)at;
	return ok || Cab_MarkedBlocks(f);
}

#define CAB_MAGIC	0x28635349u
#define CAB_VOLUMES	32
#define CAB_LIST_MOST	(16 * 1024 * 1024)

/* A cabinet: data1.cab, or one of those after it. A file may go on from one
 * into the next: "first" is what the first of it is, "last" the last */
typedef struct { int64_t at, size, stored; } piece_t;
typedef struct { int file; uint32_t first, last; piece_t begins, ends; } volume_t;

/* What its list says of a file */
typedef struct
{
	uint32_t name, dir, flags;
	int64_t size, stored, at;
	int volume, linked;		/* linked: another file is the same */
} cabfile_t;

/* (a number of 64 bits that is none of ours) */
static int64_t Le64(const uint8_t *p)
{
	return Le32(p + 4) ? -1 : (int64_t)Le32(p);
}

static bool Cab_File(const uint8_t *table, uint32_t room, bool five, uint32_t dirs, uint32_t more, uint32_t i, cabfile_t *c)
{
	const uint8_t *f;
	uint64_t at;

	memset(c, 0, sizeof(*c));
	c->linked = -1;
	if (five)
	{
		at = Le32(table + (dirs + i) * 4);
		if (at + 0x2a > room)
			return false;
		f = table + at;
		c->name = Le32(f);
		c->dir = Le16(f + 4);
		c->flags = Le16(f + 8);
		c->size = Le32(f + 10);
		c->stored = Le32(f + 14);
		c->at = Le32(f + 38);
	}
	else
	{
		at = (uint64_t)more + (uint64_t)i * 0x57;
		if (at + 0x57 > room)
			return false;
		f = table + at;
		c->flags = Le16(f);
		c->size = Le64(f + 2);
		c->stored = Le64(f + 10);
		c->at = Le64(f + 18);
		c->name = Le32(f + 58);
		c->dir = Le16(f + 62);
		if (f[84] & 1)
			c->linked = (int)(Le32(f + 76) & 0x7fffffff);
		c->volume = (int)Le16(f + 85);
	}
	return c->size >= 0 && c->stored >= 0 && c->at >= 0;
}

static void Cab_Piece(piece_t *p, const uint8_t *v, bool five)
{
	p->at = five ? (int64_t)Le32(v) : Le64(v);
	p->size = five ? (int64_t)Le32(v + 4) : Le64(v + 8);
	p->stored = five ? (int64_t)Le32(v + 8) : Le64(v + 16);
}

/* The source of file i, of all the cabinets it is in, and where in that it
 * begins; -1: it is not whole */
static int Cab_Parts(const volume_t *volumes, int count, bool five, uint32_t i, const cabfile_t *c, int64_t stored,
	int64_t *begin)
{
	const bool packed = (c->flags & 4) != 0;
	int64_t left = stored, at, n;
	int whole, k = five ? 0 : c->volume - 1;
	bool parted = (c->flags & 1) != 0, begun = false;

	while (five && k < count && (i < volumes[k].first || i > volumes[k].last))
		k++;
	if (k < 0 || k >= count || (whole = Source_New(FROM_PARTS, -1, 0, 0)) < 0)
		return -1;
	sources[whole].scrambled = (c->flags & 2) != 0;
	for ( ; left > 0 && k < count ; k++, begun = true)
	{
		const volume_t *v = &volumes[k];
		const dfile_t *d = &files[v->file];

		at = c->at;
		n = left;
		if (begun || parted || n > d->size - at)
		{
			const piece_t *p = i == v->last && v->ends.at > 0 ? &v->ends : &v->begins;

			if (i != v->first && i != v->last)
				return -1;
			at = p->at;
			n = packed ? p->stored : p->size;
			if (n > left)
				n = left;
		}
		if (at < 0 || n <= 0 || at > d->size || n > d->size - at
			|| !Parts_Add(&sources[whole], n, d->source, d->begin + at, NULL))
			return -1;
		left -= n;
	}
	*begin = 0;
	if (left || whole != numsources - 1)
		return -1;
	/* (nearly all are in one piece: that is a part of the cabinet itself) */
	if (sources[whole].numparts == 1 && !sources[whole].scrambled)
	{
		*begin = sources[whole].parts[0].begin;
		n = sources[whole].parts[0].source;
		free(sources[whole].parts);
		numsources--;
		return (int)n;
	}
	return whole;
}

/* header: data1.hdr; or data1.cab, that has its list in it */
static void Cab_List(int header)
{
	const dfile_t h = files[header];
	const uint8_t *table;
	uint8_t *cd = NULL, start[20], v[84];
	uint32_t cdo, size, table_at, dirs, num, more, room, i, k;
	volume_t *volumes = (volume_t *)calloc(CAB_VOLUMES, sizeof(*volumes));
	char path[NAME_ROOM * 3];
	const size_t dirlen = (size_t)(Name_Base(h.name) - h.name);
	int count = 0, version, source, n;
	cabfile_t c, same;
	int64_t stored, begin;
	bool five;
	dfile_t *d;

	if (!volumes || !Source_All(h.source, start, h.begin, sizeof(start)) || Le32(start) != CAB_MAGIC)
		goto done;
	cdo = Le32(start + 12);
	size = Le32(start + 16);
	/* (5, and what came before it and is like it; then 6 and up to 16, whose
	 * names are not of 16 bits yet) */
	version = start[7] == 1 ? (int)((Le32(start + 4) >> 12) & 15) : (int)(Le16(start + 4) / 100);
	five = version <= 5;
	if (version > 16)
	{
		Disc_Say("a cabinet of a version that is not read", h.name);
		goto done;
	}
	if (cdo > h.size)
		goto done;
	if (!size || size > h.size - cdo)
		size = (uint32_t)(h.size - cdo);
	if (size < 64 || size > CAB_LIST_MOST || !(cd = (uint8_t *)malloc((size_t)size + 1))
		|| !Source_All(h.source, cd, h.begin + cdo, size))
		goto done;
	cd[size] = 0;
	table_at = Le32(cd + 12);
	dirs = Le32(cd + 28);
	num = Le32(cd + 40);
	more = Le32(cd + 44);
	if (table_at > size)
		goto done;
	table = cd + table_at;
	room = size - table_at;
	if (dirs > 65536 || num > 65536 || (dirs + (five ? num : 0)) * 4 > room)
		goto done;

	for (n = 1 ; n <= CAB_VOLUMES ; n++)
	{
		snprintf(path, sizeof(path), "%.*sdata%d.cab", (int)dirlen, h.name, n);
		d = File_Find(path);
		if (!d || d->source < 0 || !Source_All(d->source, v, d->begin, five ? 60 : 84) || Le32(v) != CAB_MAGIC)
			break;
		volumes[count].file = (int)(d - files);
		volumes[count].first = Le32(v + 28);
		volumes[count].last = Le32(v + 32);
		Cab_Piece(&volumes[count].begins, v + 36, five);
		Cab_Piece(&volumes[count++].ends, v + (five ? 48 : 60), five);
	}
	for (i = 0 ; i < num ; i++)
	{
		const char *name, *dir;

		if (!Cab_File(table, room, five, dirs, more, i, &c) || c.dir >= dirs || !c.name || c.name >= room
			|| Le32(table + c.dir * 4) >= room)
			continue;
		name = (const char *)table + c.name;
		dir = (const char *)table + Le32(table + c.dir * 4);
		/* (8: it is not there) */
		if ((c.flags & 8) || !strlen(name) || strlen(name) + strlen(dir) >= NAME_ROOM)
			continue;
		k = i;
		for (n = 0 ; c.linked >= 0 && n < 8 ; n++)
		{
			k = (uint32_t)c.linked;
			if (k >= num || !Cab_File(table, room, five, dirs, more, k, &same) || same.size != c.size)
				break;
			c = same;
		}
		stored = c.flags & 4 ? c.stored : c.size;
		snprintf(path, sizeof(path), "%.*scab/%s/%s", (int)dirlen, h.name, dir, name);
		if (c.linked >= 0 || !stored || File_Find(path))
			continue;
		source = Cab_Parts(volumes, count, five, k, &c, stored, &begin);
		if (source < 0)
			continue;
		d = File_Add(path, source, begin, stored);
		if (!d)
			break;
		d->size = c.size;
		if (c.flags & 4)
			d->block = 1;		/* (which it turns out to be: Cab_Blocks) */
	}
done:
	free(volumes);
	free(cd);
}

/* --------------------------------------------------------- the discs */

static int isodirs, isobytes;		/* gone through on this disc */
static bool isolong;			/* two bytes a letter */

static void Iso_Directory(int source, const char *path, uint32_t sector, uint32_t size, int depth)
{
	uint8_t *dir;
	uint32_t at = 0, len, n;
	char name[NAME_ROOM];
	size_t k;

	if (depth > 8 || !size || size > 4 * 1024 * 1024 || isodirs >= MAX_DIRS || isobytes > MAX_DIRBYTES
		|| !(dir = (uint8_t *)malloc(size)))
		return;
	isodirs++;
	isobytes += (int)size;
	if (Source_All(source, dir, (int64_t)sector * SECTOR, size))
		while (at + 34 < size)
		{
			len = dir[at];
			n = dir[at + 32];
			if (!len)	/* the rest of a sector is left empty */
			{
				at = (at + SECTOR) & ~(uint32_t)(SECTOR - 1);
				continue;
			}
			if (len < 34 || at + len > size || n > len - 33)
				break;
			k = strlcpy(name, path, sizeof(name));
			if ((n > 1 || dir[at + 33] > 1) && k + n + 2 < sizeof(name))
			{
				name[k++] = '/';
				if (isolong)
				{
					uint32_t letter;

					for (letter = 0 ; letter < n / 2 ; letter++)
						name[k + letter] = dir[at + 33 + letter * 2] ? '_' : (char)dir[at + 34 + letter * 2];
					name[k + letter] = 0;
				}
				else
				{
					memcpy(name + k, dir + at + 33, n);
					name[k + n] = 0;
				}
				if (strchr(name + k, ';'))
					*strchr(name + k, ';') = 0;
				if (!name[k])
				{
					at += len;
					continue;
				}
				k = strlen(name);
				if (name[k - 1] == '.')
					name[k - 1] = 0;
				if (dir[at + 25] & 2)
					Iso_Directory(source, name, Le32(dir + at + 2), Le32(dir + at + 10), depth + 1);
				else if (!File_Find(name))
					File_Add(name, source, (int64_t)Le32(dir + at + 2) * SECTOR, Le32(dir + at + 10));
			}
			at += len;
		}
	free(dir);
}

/* The data of a track, whose sectors say themselves what they are like;
 * -1: that is no file system. */
static int Iso_Source(int image, int64_t begin, int sector)
{
	static const uint8_t sync[12] = { 0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0 };
	uint8_t head[16];
	int n, skip = 0;

	if (!Source_All(image, head, begin, sizeof(head)))
		return -1;
	if (!memcmp(head, sync, sizeof(sync)))
	{
		sector = RAW_SECTOR;
		skip = head[15] == 2 ? 24 : 16;
	}
	else if (sector == 2336)
		skip = 8;
	else
		sector = SECTOR;
	n = Source_New(FROM_SECTORS, image, begin, (sources[image].size - begin) / sector * SECTOR);
	if (n < 0)
		return -1;
	sources[n].sector = sector;
	sources[n].skip = skip;
	if (!Source_All(n, head, 16 * SECTOR, 6) || head[0] != 1 || memcmp(head + 1, "CD001", 5))
		return -1;
	return n;
}

static bool Iso_List(int image, int64_t begin, int sector)
{
	const int n = Iso_Source(image, begin, sector);
	uint8_t root[34], head[91];
	int i;

	if (n < 0 || !Source_All(n, root, 16 * SECTOR + 156, sizeof(root)))
		return false;
	isodirs = isobytes = 0;
	/* (a second list, with the names as long as they are) */
	isolong = false;
	for (i = 17 ; i < 32 && Source_All(n, head, (int64_t)i * SECTOR, sizeof(head)) && !memcmp(head + 1, "CD001", 5)
		&& head[0] != 255 ; i++)
		if (head[0] == 2 && head[88] == '%' && head[89] == '/' && strchr("@CE", head[90]) && head[90])
			isolong = Source_All(n, root, (int64_t)i * SECTOR + 156, sizeof(root));
	Iso_Directory(n, "cd", Le32(root + 2), Le32(root + 10), 0);
	return true;
}

typedef struct
{
	int number, image, sector;
	bool audio;
	int64_t begin, end;
} track_t;

/* A word of a line, or what is between its quotes */
static const char *Cue_Word(const char *s, char *word, size_t size)
{
	size_t n = 0;
	const char *end;

	while (*s == ' ' || *s == '\t')
		s++;
	end = *s == '"' ? strchr(++s, '"') : NULL;
	while (*s && (end ? s < end : *s != ' ' && *s != '\t'))
	{
		if (n + 1 < size)
			word[n++] = *s;
		s++;
	}
	word[n] = 0;
	return end ? end + 1 : s;
}

static int File_Source(dfile_t *f);

/* A file beside the sheet: on the disk, or in the archive that has both */
static int Cue_Open(const char *sheet, const char *name)
{
	char path[2048];
	const char *a = strrchr(name, '/'), *b = strrchr(name, '\\');
	dfile_t *f;

	name = a > b ? a + 1 : b ? b + 1 : name;
	if (DISC_NOW.archive != ARCHIVE_NONE)
	{
		snprintf(path, sizeof(path), "%.*s%s", (int)(Name_Base(sheet) - sheet), sheet, name);
		f = File_Find(path);
		return f ? File_Source(f) : -1;
	}
	fill_pathname_basedir(path, sheet, sizeof(path));
	strlcat(path, name, sizeof(path));
	return Source_Open(path);
}

/* The image called as the sheet is: CloneCD's names none, and one may have
 * been renamed since */
static int Cue_Namesake(const char *sheet)
{
	static const char *ends[] = { "bin", "img", "iso", "BIN", "IMG", "ISO" };
	char name[1024];
	size_t n;
	int i, source;

	strlcpy(name, path_basename(sheet), sizeof(name) - 4);
	n = strlen(name) - strlen(path_get_extension(name));
	for (i = 0 ; i < 6 ; i++)
	{
		strcpy(name + n, ends[i]);
		source = Cue_Open(sheet, name);
		if (source >= 0)
			return source;
	}
	return -1;
}

static int Cue_Read(const char *path, char *text, track_t *tracks)
{
	char word[64], name[1024], *line, *next;
	const char *rest, *slash;
	int count = 0, image = -1, index, m, s, fr, i;
	int64_t at = 0, from = 0, frame;
	track_t *t = NULL;
	bool same;

	for (line = text ; line && *line ; line = next)
	{
		next = line + strcspn(line, "\r\n");
		while (*next == '\r' || *next == '\n')
			*next++ = 0;
		if (!strncmp(line, "\357\273\277", 3))	/* (a mark some editors make) */
			line += 3;
		rest = Cue_Word(line, word, sizeof(word));
		if (!strcasecmp(word, "FILE"))
		{
			rest = Cue_Word(rest, name, sizeof(name));
			Cue_Word(rest, word, sizeof(word));
			image = strcasecmp(word, "BINARY") ? -1 : Cue_Open(path, name);
			if (image < 0 && !count && !strcasecmp(word, "BINARY"))
				image = Cue_Namesake(path);
			if (image < 0)
				Disc_Say("not found, or not to be played", name);
			t = NULL;
			at = from = 0;
		}
		else if (!strcasecmp(word, "TRACK") && image >= 0 && count < MAX_TRACKS)
		{
			t = &tracks[count++];
			memset(t, 0, sizeof(*t));
			rest = Cue_Word(rest, word, sizeof(word));
			t->number = atoi(word);
			Cue_Word(rest, word, sizeof(word));
			t->audio = !strcasecmp(word, "AUDIO");
			slash = strchr(word, '/');
			t->sector = !t->audio && slash ? atoi(slash + 1) : RAW_SECTOR;
			if (t->sector < SECTOR || t->sector > RAW_SECTOR)
				t->sector = RAW_SECTOR;
			t->image = image;
			t->begin = -1;
		}
		else if (!strcasecmp(word, "INDEX") && t && t->begin < 0
			&& sscanf(rest, "%d %d:%d:%d", &index, &m, &s, &fr) == 4
			&& m >= 0 && m < 1000 && s >= 0 && s < 60 && fr >= 0 && fr < 75)
		{
			frame = (m * 60 + s) * 75 + fr;
			if (frame < from)
				continue;
			/* (up to here the sectors are as long as the last track's) */
			same = t > tracks && t[-1].image == t->image;
			at += (frame - from) * (same && !t[-1].end ? t[-1].sector : t->sector);
			from = frame;
			if (same && !t[-1].end)
				t[-1].end = at;
			if (index == 1)
				t->begin = at;
		}
	}
	for (i = 0 ; i < count ; i++)
	{
		if (!tracks[i].end || tracks[i].end > sources[tracks[i].image].size)
			tracks[i].end = sources[tracks[i].image].size;
		if (tracks[i].begin < 0 || tracks[i].begin >= tracks[i].end)
			tracks[i].number = 0;
	}
	return count;
}

/* The file system of a sheet's disc */
static bool Cue_List(const char *path, char *text)
{
	track_t *tracks = (track_t *)calloc(MAX_TRACKS, sizeof(*tracks));
	int count = tracks ? Cue_Read(path, text, tracks) : 0, i;
	bool ok = false;

	for (i = 0 ; i < count && !ok ; i++)
		if (!tracks[i].audio && tracks[i].number)
			ok = Iso_List(tracks[i].image, tracks[i].begin, tracks[i].sector);
	free(tracks);
	return ok;
}

/* ------------------------------------------------------- the archives */

static bool Zip_List(int source)
{
	const int64_t size = sources[source].size;
	int64_t room = size < 22 + 65535 ? size : 22 + 65535, i;
	uint8_t *tail, *dir = NULL;
	uint32_t length = 0, at = 0, all, len;
	char name[NAME_ROOM];
	dfile_t *f;

	if (room < 22 || !(tail = (uint8_t *)malloc((size_t)room)))
		return false;
	if (Source_All(source, tail, size - room, room))
		for (i = room - 22 ; i >= 0 && !dir ; i--)
			if (Le32(tail + i) == 0x06054b50u)
			{
				length = Le32(tail + i + 12);
				if (length && (int64_t)Le32(tail + i + 16) + length <= size
					&& (dir = (uint8_t *)malloc(length)) != NULL
					&& !Source_All(source, dir, Le32(tail + i + 16), length))
					length = 0;
				break;
			}
	free(tail);
	if (!dir)
		return false;
	while (length - at >= 46 && Le32(dir + at) == 0x02014b50u)
	{
		const uint8_t *e = dir + at;

		len = Le16(e + 28);
		all = 46 + len + Le16(e + 30) + Le16(e + 32);
		if (all > length - at)
			break;
		at += all;
		/* neither one with a password, nor one packed some other way */
		if ((Le16(e + 8) & 1) || (Le16(e + 10) && Le16(e + 10) != 8) || !len || len >= sizeof(name) - 8
			|| e[46 + len - 1] == '/' || e[46 + len - 1] == '\\')
			continue;
		strcpy(name, "in/");
		memcpy(name + 3, e + 46, len);
		name[3 + len] = 0;
		f = File_Add(name, -1, Le32(e + 42), Le32(e + 24));
		if (!f)
			break;
		f->stored = Le32(e + 20);
		f->crc = Le32(e + 16);
		f->method = (int)Le16(e + 10);
	}
	free(dir);
	return true;
}

#if defined(HAVE_RAR) || defined(HAVE_7ZIP)
static int64_t Archive_Read(void *of, uint64_t at, void *out, size_t size)
{
	return at > INT64_C(0x7fffffffffffffff) ? 0 : Source_Read(*(const int *)of, out, (int64_t)at, (int64_t)size);
}
#endif

#ifdef HAVE_RAR
static const uint8_t rar5[8] = { 'R', 'a', 'r', '!', 0x1a, 7, 1, 0 };

/* RAR 5 has its numbers seven bits a byte */
static uint64_t Rar_Number(const uint8_t **p, const uint8_t *end)
{
	uint64_t v = 0;
	int shift = 0;
	uint8_t c = 0x80;

	while ((c & 0x80) && *p < end && shift < 63)
	{
		c = *(*p)++;
		v |= (uint64_t)(c & 0x7f) << shift;
		shift += 7;
	}
	if (c & 0x80)
		*p = end + 1;		/* (it does not end) */
	return v;
}

static size_t Rar_Put(uint8_t *p, uint64_t v)
{
	size_t n = 0;

	do
	{
		p[n++] = (uint8_t)((v & 0x7f) | (v > 0x7f ? 0x80 : 0));
		v >>= 7;
	} while (v);
	return n;
}

/* What is behind a header's length: its sum and length are put before it */
static size_t Rar_Header(uint8_t *out, const uint8_t *body, size_t size)
{
	const size_t n = Rar_Put(out + 4, size);

	memcpy(out + 4 + n, body, size);
	Put32(out, encoding_crc32(0, out + 4, n + size));
	return 4 + n + size;
}

/* The volumes of a split RAR 5 ("x.part1.rar" and so on) as the one archive
 * that they were cut from: its headers are made anew, what they are of is
 * read where it lies. -1: it is none, or one is missing. */
static int Rar_Volumes(const char *path)
{
	char name[2048], format[16];
	const char *part = NULL, *p;
	uint8_t head[4096], body[4096], *made = NULL;
	size_t used = 0, n, k;
	int digits = 0, volume, whole = -1, source;
	int64_t at, gone = 0;
	bool more = true, ok = true;
	/* what a file has had of itself so far */
	struct { int source; int64_t begin, size; } pieces[MAX_VOLUMES];
	int count = 0;

	for (p = path ; *p ; p++)
	{
		if (strncasecmp(p, "part", 4))
			continue;
		n = strspn(p + 4, "0123456789");
		if (n && n < 5 && !strcasecmp(p + 4 + n, ".rar"))
		{
			part = p + 4;
			digits = (int)n;
		}
	}
	if (!part || strlen(path) >= sizeof(name) - 8)
		return -1;
	made = (uint8_t *)malloc(1024 * 1024);
	whole = Source_New(FROM_PARTS, -1, 0, 0);
	if (!made || whole < 0)
	{
		free(made);
		return -1;
	}
	sources[whole].memory = made;
	memcpy(made, rar5, 8);
	n = 0;
	body[n++] = 1;				/* the archive's own */
	body[n++] = 0;
	body[n++] = 0;
	used = 8 + Rar_Header(made + 8, body, n);
	ok = Parts_Add(&sources[whole], (int64_t)used, -1, 0, made);
	snprintf(format, sizeof(format), "%%.*s%%0%dd%%s", digits);

	for (volume = 1 ; ok && more && volume <= MAX_VOLUMES ; volume++)
	{
		snprintf(name, sizeof(name), format, (int)(part - path), path, volume, part + digits);
		source = Source_Open(name);
		if (source < 0 || !Source_All(source, head, 0, 8) || memcmp(head, rar5, 8))
		{
			Disc_Say("this volume is missing, or no RAR 5", name);
			ok = false;
			break;
		}
		more = false;
		for (at = 8 ; ok ; )
		{
			const int64_t got = Source_Read(source, head, at, sizeof(head));
			const uint8_t *h = head + 4, *end = head + (got > 0 ? got : 0), *fields;
			uint64_t length, type, flags, extra = 0, data = 0, size, attributes, packing, system, letters, fileflags;
			uint32_t crc = 0;

			if (got < 8)
				break;
			length = Rar_Number(&h, end);
			if (h > end || length > (uint64_t)(end - h) || length < 2)
			{
				ok = false;
				break;
			}
			end = h + length;
			at += end - head;
			type = Rar_Number(&h, end);
			flags = Rar_Number(&h, end);
			if (flags & 1)
				extra = Rar_Number(&h, end);
			if (flags & 2)
				data = Rar_Number(&h, end);
			if (h > end || extra > (uint64_t)(end - h) || type == 4 || data > (uint64_t)sources[source].size)
			{
				ok = false;		/* (4: it is in a cipher) */
				break;
			}
			if (type == 5)
			{
				more = (Rar_Number(&h, end) & 1) != 0;
				break;
			}
			if (type == 1 && (Rar_Number(&h, end) & 4))
			{
				Disc_Say("a solid RAR is not read", name);
				ok = false;
			}
			if (type == 2)
			{
				fields = h;
				fileflags = Rar_Number(&h, end);
				size = Rar_Number(&h, end);
				attributes = Rar_Number(&h, end);
				if ((fileflags & 2) && end - h >= 4)
					h += 4;
				if ((fileflags & 4) && end - h >= 4)
				{
					crc = Le32(h);
					h += 4;
				}
				packing = Rar_Number(&h, end);
				system = Rar_Number(&h, end);
				letters = Rar_Number(&h, end);
				if (h > end || letters > (uint64_t)(end - h) || letters > 1024 || fields == h)
				{
					ok = false;
					break;
				}
				if (!(flags & 8))
					count = 0;
				if (count == MAX_VOLUMES)
				{
					ok = false;
					break;
				}
				if (!count)
					gone = 0;
				pieces[count].source = source;
				pieces[count].begin = at;
				pieces[count++].size = (int64_t)data;
				gone += (int64_t)data;
				if (!(flags & 16) && used + 2048 < 1024 * 1024)
				{
					n = 0;
					body[n++] = 2;
					body[n++] = 2;
					n += Rar_Put(body + n, (uint64_t)gone);
					n += Rar_Put(body + n, fileflags & (1 | 4 | 8));
					n += Rar_Put(body + n, size);
					n += Rar_Put(body + n, attributes);
					if (fileflags & 4)
					{
						Put32(body + n, crc);
						n += 4;
					}
					n += Rar_Put(body + n, packing);
					n += Rar_Put(body + n, system);
					n += Rar_Put(body + n, letters);
					memcpy(body + n, h, (size_t)letters);
					n = Rar_Header(made + used, body, n + (size_t)letters);
					ok = Parts_Add(&sources[whole], (int64_t)n, -1, 0, made + used);
					used += n;
					for (k = 0 ; ok && k < (size_t)count ; k++)
						ok = Parts_Add(&sources[whole], pieces[k].size, pieces[k].source, pieces[k].begin, NULL);
				}
			}
			at += (int64_t)data;
		}
	}
	if (!ok || more)
		return -1;
	body[0] = 5;
	body[1] = body[2] = 0;
	n = Rar_Header(made + used, body, 3);
	return Parts_Add(&sources[whole], (int64_t)n, -1, 0, made + used) ? whole : -1;
}

static bool Rar_List(void)
{
	rrar_archive_t *a = NULL;
	const rrar_entry_t *e;
	char name[NAME_ROOM];
	uint32_t i;
	dfile_t *f;

	if (rrar_archive_open_read(&a, (uint64_t)sources[DISC_NOW.source].size, Archive_Read, &DISC_NOW.source) != RRAR_OK)
		return false;
	DISC_NOW.reader = a;
	for (i = 0 ; i < rrar_archive_num_entries(a) ; i++)
	{
		e = rrar_archive_entry(a, i);
		if (e->is_dir || !e->supported || e->size > 0x7fffffff || e->name_len >= sizeof(name) - 4)
			continue;
		snprintf(name, sizeof(name), "in/%s", e->name);
		f = File_Add(name, -1, 0, (int64_t)e->size);
		if (!f)
			break;
		f->index = i;
	}
	return true;
}
#endif

#ifdef HAVE_7ZIP
static bool Seven_List(void)
{
	r7z_archive_t *a = NULL;
	const r7z_entry_t *e;
	char name[NAME_ROOM];
	uint32_t i, k;
	dfile_t *f;

	if (r7z_archive_open_read(&a, (uint64_t)sources[DISC_NOW.source].size, Archive_Read, &DISC_NOW.source) != R7Z_OK)
		return false;
	DISC_NOW.reader = a;
	for (i = 0 ; i < r7z_archive_num_entries(a) ; i++)
	{
		e = r7z_archive_entry(a, i);
		if (e->is_dir || !e->name || e->size > 0x7fffffff)
			continue;
		strcpy(name, "in/");
		for (k = 0 ; e->name[k] && k + 4 < sizeof(name) ; k++)
			name[3 + k] = e->name[k] < 128 ? (char)e->name[k] : '_';
		name[3 + k] = 0;
		if (e->name[k])
			continue;
		f = File_Add(name, -1, 0, (int64_t)e->size);
		if (!f)
			break;
		f->index = i;
	}
	return true;
}

static bool Inno_ReadAt(void *of, int slice, void *out, int64_t at, int64_t size)
{
	disc_t *d = (disc_t *)of;

	return Source_Read(slice < 0 ? d->source : d->slices[slice], out, at, size) == size;
}

/* What did not fit in the .exe: "setup-1.bin" and on, beside "setup.exe" */
static int64_t Inno_Slice(void *of, int slice)
{
	disc_t *d = (disc_t *)of;
	const char *path = sources[d->source].path;
	char name[2048];
	int n;

	if (!path || slice >= INNO_SLICES || strlen(path) + 8 > sizeof(name))
		return -1;
	snprintf(name, sizeof(name), "%.*s-%d.bin", (int)strlen(path) - 4, path, slice + 1);
	n = Source_Open(name);
	if (n < 0)
	{
		snprintf(absent, sizeof(absent), "%s has to be beside it", path_basename(name));
		return -1;
	}
	d->slices[slice] = n;
	return sources[n].size;
}

/* An installer */
static bool Inno_List(void)
{
	inno_in_t in = { Inno_ReadAt, Inno_Slice, NULL };
	inno_t *a;
	char name[NAME_ROOM];
	int i;
	dfile_t *f;

	in.of = &DISC_NOW;
	a = Inno_Open(&in, sources[DISC_NOW.source].size);
	if (!a)
		return false;
	DISC_NOW.reader = a;
	DISC_NOW.archive = ARCHIVE_INNO;
	for (i = 0 ; i < Inno_Count(a) ; i++)
	{
		/* (none that would be kept anywhere else) */
		if (Inno_Size(a, i) > 0x7fffffff || strlen(Inno_Name(a, i)) >= sizeof(name) - 4
			|| strstr(Inno_Name(a, i), "..") || strchr(Inno_Name(a, i), ':'))
			continue;
		snprintf(name, sizeof(name), "in/%s", Inno_Name(a, i));
		f = File_Add(name, -1, 0, Inno_Size(a, i));
		if (!f)
			break;
		f->index = (uint32_t)i;
	}
	return true;
}
#endif

#ifdef HAVE_7ZIP
/* The directories of a path, from its byte at on */
static void Keep_Dirs(char *path, size_t at)
{
	char *p;

	for (p = path + at ; (p = strchr(p, '/')) != NULL ; p++)
	{
		*p = 0;
		inner.mkdir(path);
		*p = '/';
	}
}

/* A file of an installer. To unpack it takes long, and nothing in it can be
 * read before all of it is: it is done once. (It is written under another
 * name, so that one that has its name is whole. Where it cannot be written, it
 * is in memory.) */
typedef struct { uint8_t *memory; vfile_t *file; } unpacked_t;

static bool Inno_Out(void *of, const uint8_t *data, size_t size)
{
	unpacked_t *u = (unpacked_t *)of;
	int64_t n;

	if (u->memory)
	{
		memcpy(u->memory, data, size);
		u->memory += size;
		return true;
	}
	for ( ; size ; data += n, size -= (size_t)n)
		if ((n = inner.write(u->file, data, size)) <= 0)
			return false;
	return true;
}

static int Kept_Source(dfile_t *f)
{
	inno_t *a = (inno_t *)discs[f->disc].reader;
	char path[sizeof(keep) + NAME_ROOM * 2 + 8], part[sizeof(path) + 8];
	uint8_t *memory;
	unpacked_t to = { NULL, NULL };
	bool whole;
	int source;

	if (keep[0])
	{
		snprintf(path, sizeof(path), "%s/%s/%s", keep, discs[f->disc].installer, f->name + 3);
		if ((source = Source_Open(path)) >= 0 && sources[source].size == f->size)
			return source;
		Keep_Dirs(path, strlen(keep) + 1);
		snprintf(part, sizeof(part), "%s.part", path);
		to.file = inner.open(part, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
	}
	if (to.file)
	{
		whole = Inno_Extract(a, (int)f->index, Inno_Out, &to);
		if (inner.close(to.file))
			whole = false;
		if (whole)
		{
			inner.remove(path);
			if (!inner.rename(part, path) && (source = Source_Open(path)) >= 0)
				return source;
		}
		inner.remove(part);
		to.file = NULL;
	}
	to.memory = memory = (uint8_t *)malloc((size_t)f->size + 1);
	if (!memory || !Inno_Extract(a, (int)f->index, Inno_Out, &to))
	{
		free(memory);
		return -1;
	}
	return Source_Memory(memory, f->size);
}
#endif

/* The source of a file that is with the archive still; -1: it is damaged.
 * (Of all but a ZIP it is then in memory.) */
static int File_Source(dfile_t *f)
{
	int n = -1;
	uint8_t head[30], *memory = NULL;
	int64_t begin;

	if (f->source >= 0)
		return f->source;
	switch (discs[f->disc].archive)
	{
		case ARCHIVE_ZIP:
			if (!Source_All(discs[f->disc].source, head, f->begin, sizeof(head)) || Le32(head) != 0x04034b50u)
				break;
			begin = f->begin + 30 + Le16(head + 26) + Le16(head + 28);
			if (begin > sources[discs[f->disc].source].size || f->stored > sources[discs[f->disc].source].size - begin
				|| (!f->method && f->stored != f->size))
				break;
			/* (one that is only stored is a sectors' source of nothing but data) */
			n = Source_New(f->method ? FROM_DEFLATE : FROM_SECTORS, discs[f->disc].source, begin, f->size);
			if (n < 0)
				break;
			sources[n].sector = SECTOR;
			sources[n].stored = f->stored;
			if (f->method && !Deflate_Index(n, f->crc))
				n = -1;
			break;
#ifdef HAVE_RAR
		case ARCHIVE_RAR:
			memory = (uint8_t *)malloc((size_t)f->size + 1);
			if (memory && rrar_archive_extract_to((rrar_archive_t *)discs[f->disc].reader, f->index, memory,
				(size_t)f->size, NULL) != RRAR_OK)
			{
				free(memory);
				memory = NULL;
			}
			n = Source_Memory(memory, f->size);
			break;
#endif
#ifdef HAVE_7ZIP
		case ARCHIVE_7Z:
			{
				size_t size = 0;

				if (r7z_archive_extract_detach((r7z_archive_t *)discs[f->disc].reader, f->index, &memory, &size) != R7Z_OK)
					memory = NULL;
				else if (size != (size_t)f->size)
				{
					free(memory);
					memory = NULL;
				}
				n = Source_Memory(memory, f->size);
			}
			break;
		case ARCHIVE_INNO:
			n = Kept_Source(f);
			break;
#endif
		default:
			(void)memory;
			break;
	}
	if (n < 0)
	{
		Disc_Say("damaged, or too large for the memory", f->name);
		return -1;
	}
	f->source = n;
	f->begin = 0;
	f->stored = f->size;
	return n;
}

/* ------------------------------------------------ which game is in it */

#define NUM_GAMES ((int)(sizeof(disc_games) / sizeof(disc_games[0])))

/* Is file i in a directory called dir */
static bool File_In(int i, const char *dir)
{
	const char *base = Name_Base(files[i].name), *at;
	const size_t n = strlen(dir);

	at = base - 1 - n;
	return base - files[i].name > (int)n && !strncmp(at, dir, n) && (at == files[i].name || at[-1] == '/');
}

/* A pack of this game on a disc, -1: there is none. A disc may have a demo's
 * beside the game's: it is one of the directory whose packs are the largest */
static int Game_Find(int disc, int game, int last)
{
	int i, k, best = -1;
	int64_t size, most = 0;
	size_t n;

	for (i = discs[disc].first ; i < last && files[i].disc == disc ; i++)
	{
		if (!Name_Ends(files[i].name, DISC_PACK) || !File_In(i, disc_games[game].dir))
			continue;
		n = (size_t)(Name_Base(files[i].name) - files[i].name);
		if (best >= 0 && !strncmp(files[best].name, files[i].name, n) && !strchr(files[best].name + n, '/'))
			continue;	/* (counted) */
		for (k = i, size = 0 ; k < last && files[k].disc == disc ; k++)
			if (Name_Ends(files[k].name, DISC_PACK) && !strncmp(files[k].name, files[i].name, n) && !strchr(files[k].name + n, '/'))
				size += files[k].size;
		if (best < 0 || size > most)
		{
			best = i;
			most = size;
		}
	}
	return best;
}

/* File i under another name, which is the one that is kept */
static bool File_As(int i, const char *path)
{
	dfile_t *f = File_Add(path, files[i].source, files[i].begin, files[i].stored);

	if (!f)
		return false;
	f->size = files[i].size;
	f->block = files[i].block;
	f->blocks = files[i].blocks;
	f->lead = files[i].lead;
	files[i].blocks = NULL;
	files[i].block = 0;
	return true;
}

/* All that is in a pack's directory, in the game's own now. (What another
 * disc had already goes before.) */
static bool Game_Take(int found, const char *dir, int last)
{
	const size_t n = (size_t)(Name_Base(files[found].name) - files[found].name);
	const int disc = files[found].disc;
	char path[NAME_ROOM * 2], from[NAME_ROOM];
	int i;

	memcpy(from, files[found].name, n);
	for (i = discs[disc].first ; i < last && files[i].disc == disc ; i++)
	{
		if (strncmp(files[i].name, from, n))
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, files[i].name + n);
		if (strlen(path) >= NAME_ROOM || File_FindFrom(path, last))
			continue;
		if (files[i].source < 0 && File_Source(&files[i]) < 0)
			continue;
		if (files[i].block && !files[i].blocks && !Cab_Blocks(&files[i]))
		{
			Disc_Say("damaged on the disc", files[i].name);
			continue;
		}
		if (!File_As(i, path))
			return false;
	}
	return true;
}

/* A game from all of its discs. How many of them have a part of it */
static int Game_TakeAll(int game, int last)
{
	int disc, found, count = 0;

	for (disc = 0 ; disc < numdiscs ; disc++)
	{
		found = Game_Find(disc, game, last);
		if (found >= 0 && Game_Take(found, disc_games[game].dir, last))
			count++;
	}
	return count;
}

/* A disc that is in memory: what is not the game's is let go. The files are
 * moved to its beginning, one after the other as they lie. */
static int File_ByPlace(const void *a, const void *b)
{
	const dfile_t *x = *(dfile_t *const *)a, *y = *(dfile_t *const *)b;

	return x->begin < y->begin ? -1 : x->begin > y->begin;
}

static void Memory_Pack(int disc)
{
	const int image = sources[disc].parent;
	dfile_t **order;
	uint8_t *memory;
	int64_t at = 0, end = 0, begin = 0;
	int i, n = 0;

	if (image < 0 || sources[image].from != FROM_MEMORY)
		return;
	for (i = 0 ; i < numfiles ; i++)
		if (files[i].source == image)	/* (its music is there, as it is) */
			return;
	for (i = 0 ; i < numsources ; i++)	/* (nor is what is in several pieces moved) */
		for (n = 0 ; n < sources[i].numparts ; n++)
			if (sources[i].from == FROM_PARTS && sources[i].parts[n].source == disc)
				return;
	n = 0;
	order = (dfile_t **)malloc((size_t)numfiles * sizeof(*order) + 1);
	if (!order)
		return;
	for (i = 0 ; i < numfiles ; i++)
		if (files[i].source == disc)
			order[n++] = &files[i];
	qsort(order, (size_t)n, sizeof(*order), File_ByPlace);
	memory = sources[image].memory;
	for (i = 0 ; i < n ; i++)
	{
		dfile_t *f = order[i];

		if (!i || f->begin >= end)
		{
			begin = f->begin;
			end = begin + f->stored;
			Source_Read(disc, memory + at, begin, f->stored);
			f->begin = at;
			at += f->stored;
		}
		else				/* (two names of one) */
			f->begin = at - (end - f->begin);
	}
	free(order);
	sources[disc].from = FROM_SECTORS;
	sources[disc].begin = 0;
	sources[disc].sector = SECTOR;
	sources[disc].skip = 0;
	sources[disc].size = sources[image].size = at;
	memory = (uint8_t *)realloc(memory, (size_t)at + 1);
	if (memory)
		sources[image].memory = memory;
}

/* ------------------------------------------------------ as the core's files */

/* A handle of a disc's file is one of these; any other is the frontend's, and
 * goes there as it is (it may be older than the disc). */
typedef struct
{
	retro_atomic_int_t taken;
	const dfile_t *file;
	int64_t pos;
	int root;			/* it lies as it is in this source, from here on; -1: in none */
	int64_t root_at;
	reader_t reader;
	void *inflate;			/* of one in blocks, and the last that a part of was asked for */
	uint8_t *packed, *block;
	int64_t number;
} handle_t;

static handle_t handles[MAX_HANDLES];

static handle_t *Handle_Of(vfile_t *f)
{
	const uintptr_t at = (uintptr_t)(void *)f;

	return at >= (uintptr_t)handles && at < (uintptr_t)(handles + MAX_HANDLES) ? (handle_t *)(void *)f : NULL;
}

static bool Is_Name(const char *a, size_t n, const char *b)
{
	return strlen(b) == n && !strncasecmp(a, b, n);
}

static bool Is_Disc(const char *path)
{
	return path && !strncmp(path, DISC_ROOT, sizeof(DISC_ROOT) - 1);
}

/* What is behind that. "disc://./base" is "disc:/base": some take only what has
 * a "://" in it for no file of the disk's, whatever they join names with */
static const char *Disc_Path(const char *path)
{
	path += sizeof(DISC_ROOT) - 1;
	for (;;)
	{
		if (*path == '/' || *path == '\\')
			path++;
		else if (*path == '.' && (!path[1] || path[1] == '/' || path[1] == '\\'))
			path++;
		else
			return path;
	}
}

/* Where a path of the disc's is on the disk: with what the game has written,
 * which goes before all else, or beside the image. NULL: nowhere */
static const char *Real_Path(const char *path, bool written, char *out, size_t size)
{
	char clean[1024];
	size_t n, i;

	path = Disc_Path(path);
	if (strlcpy(clean, path, sizeof(clean)) >= sizeof(clean) || strstr(clean, ".."))
		return NULL;
	for (i = 0 ; clean[i] ; i++)
		if (clean[i] == '\\')
			clean[i] = '/';
	n = strcspn(clean, "/");
	if (!clean[0])
		return NULL;
	if (written)
	{
		/* (a directory of the disc's own, that is another game's, is not in it) */
		if (!home[0] || (clean[n] && !Is_Name(clean, n, disc_games[mounted_game].dir)))
			return NULL;
		strlcpy(out, home, size);
		if (Is_Name(clean, strlen(clean), disc_games[mounted_game].dir))
			return out;
		if (!clean[n])		/* a file at the top, beside the games' directories */
			strlcat(out, "/", size);
		return strlcat(out, clean[n] ? clean + n : clean, size) < size ? out : NULL;
	}
	if (home_beside && Is_Name(clean, n, disc_games[mounted_game].dir))
		return NULL;		/* (the same) */
	if (!(beside_game && Is_Name(clean, n, disc_games[mounted_game].dir))
		&& !(beside_with && Is_Name(clean, n, disc_games[mounted_game].with)))
		return NULL;
	strlcpy(out, beside, size);
	strlcat(out, "/", size);
	return strlcat(out, clean, size) < size ? out : NULL;
}

/* A block into out, which is as long as it is */
static bool Block_Read(handle_t *h, int64_t number, uint8_t *out)
{
	const dfile_t *f = h->file;
	const uint32_t at = f->blocks[number], size = f->blocks[number + 1] - at - f->lead;
	const int64_t left = f->size - number * f->block;
	size_t used, wrote = 0;

	if (size > BLOCK_ROOM || Reader_Read(&h->reader, f->source, h->packed, f->begin + at + f->lead, size) != (int64_t)size)
		return false;
	rinflate_reset(h->inflate, -15);
	rinflate_set_in(h->inflate, h->packed, size);
	rinflate_set_out(h->inflate, out, (size_t)(left < f->block ? left : f->block));
	return rinflate_process(h->inflate, &used, &wrote) != RDEFLATE_PROCESS_ERROR
		&& (int64_t)wrote == (left < f->block ? left : f->block);
}

static int64_t Blocks_Read(handle_t *h, uint8_t *out, int64_t at, int64_t size)
{
	const dfile_t *f = h->file;
	int64_t got = 0, number, n;
	int skip;

	while (got < size)
	{
		number = (at + got) / f->block;
		skip = (int)((at + got) % f->block);
		n = f->size - number * f->block;
		if (n > f->block)
			n = f->block;
		n -= skip;
		if (!skip && size - got >= n && number != h->number)
		{
			if (!Block_Read(h, number, out + got))
				break;
		}
		else
		{
			if (n > size - got)
				n = size - got;
			if (number != h->number)
			{
				h->number = -1;
				if (!Block_Read(h, number, h->block))
					break;
				h->number = number;
			}
			memcpy(out + got, h->block + skip, (size_t)n);
		}
		got += n;
	}
	return got;
}

/* Where a run of a source lies as it is: in memory or in one file of the
 * frontend's. False: it does not */
static bool Source_Plain(int n, int64_t *at, int64_t size)
{
	const source_t *s = &sources[n];
	int i;

	switch (s->from)
	{
		case FROM_MEMORY:
		case FROM_FILE:
			return true;
		case FROM_SECTORS:
			return s->sector == SECTOR && !s->skip;
		case FROM_PARTS:
			for (i = 0 ; i < s->numparts && !s->scrambled ; i++)
				if (*at >= s->parts[i].at && size <= s->parts[i].at + s->parts[i].size - *at)
					return !s->parts[i].memory;
			return false;
		default:
			return false;
	}
}

static int Source_Root(int n, int64_t *at, int64_t size)
{
	const source_t *s;
	int i;

	while (Source_Plain(n, at, size))
	{
		s = &sources[n];
		if (s->from == FROM_MEMORY || s->from == FROM_FILE)
			return n;
		if (s->from == FROM_SECTORS)
		{
			*at += s->begin;
			n = s->parent;
			continue;
		}
		for (i = 0 ; *at >= s->parts[i].at + s->parts[i].size ; i++)
			;
		*at += s->parts[i].begin - s->parts[i].at;
		n = s->parts[i].source;
	}
	return -1;
}

static void Handle_Free(handle_t *h)
{
	Reader_Free(&h->reader);
	if (h->inflate)
		rinflate_free(h->inflate);
	free(h->packed);
	free(h->block);
	h->inflate = NULL;
	h->packed = h->block = NULL;
	h->file = NULL;
	retro_atomic_store_release_int(&h->taken, 0);
}

static handle_t *Handle_New(const dfile_t *f)
{
	handle_t *h = NULL;
	int i;

	for (i = 0 ; i < MAX_HANDLES && !h ; i++)
		if (!retro_atomic_load_acquire_int(&handles[i].taken) && retro_atomic_cas_int(&handles[i].taken, 0, 1))
			h = &handles[i];
	if (!h)
		return NULL;
	h->file = f;
	h->pos = 0;
	h->number = -1;
	h->root_at = f->begin;
	h->root = f->block || !f->size ? -1 : Source_Root(f->source, &h->root_at, f->size);
	if (f->block)
	{
		h->inflate = rinflate_new(-15);
		h->packed = (uint8_t *)malloc(BLOCK_ROOM);
		h->block = (uint8_t *)malloc((size_t)f->block);
	}
	if (!Reader_Ready(&h->reader, f->source) || (f->block && (!h->inflate || !h->packed || !h->block)))
	{
		Handle_Free(h);
		return NULL;
	}
	return h;
}

static int RETRO_CALLCONV Disc_Close(vfile_t *stream)
{
	handle_t *h = Handle_Of(stream);

	if (!h)
		return stream ? inner.close(stream) : -1;
	Handle_Free(h);
	return 0;
}

static vfile_t * RETRO_CALLCONV Disc_Open(const char *path, unsigned mode, unsigned hints)
{
	const bool write = (mode & RETRO_VFS_FILE_ACCESS_WRITE) != 0;
	char real[2048];
	const char *p;
	const dfile_t *f;
	vfile_t *theirs;

	if (!path || !Is_Disc(path))
		return inner.open(path, mode, hints);
	p = Real_Path(path, true, real, sizeof(real));
	theirs = p ? inner.open(p, mode, hints) : NULL;
	if (theirs || write)
		return theirs;
	p = Real_Path(path, false, real, sizeof(real));
	theirs = p ? inner.open(p, mode, hints) : NULL;
	if (theirs)
		return theirs;
	f = File_FindFrom(Disc_Path(path), 0);
	return f ? (vfile_t *)(void *)Handle_New(f) : NULL;
}

static const char * RETRO_CALLCONV Disc_GetPath(vfile_t *stream)
{
	const handle_t *h = Handle_Of(stream);

	return h ? h->file->name : inner.get_path(stream);
}

static int64_t RETRO_CALLCONV Disc_Size(vfile_t *stream)
{
	const handle_t *h = Handle_Of(stream);

	return h ? h->file->size : inner.size(stream);
}

static int64_t RETRO_CALLCONV Disc_Tell(vfile_t *stream)
{
	const handle_t *h = Handle_Of(stream);

	return h ? h->pos : inner.tell(stream);
}

static int64_t RETRO_CALLCONV Disc_Seek(vfile_t *stream, int64_t offset, int from)
{
	handle_t *h = Handle_Of(stream);
	int64_t to;

	if (!h)
		return inner.seek(stream, offset, from);
	to = offset + (from == RETRO_VFS_SEEK_POSITION_CURRENT ? h->pos
		: from == RETRO_VFS_SEEK_POSITION_END ? h->file->size : 0);
	if (to < 0)
		return -1;
	h->pos = to;
	return to;
}

static int64_t RETRO_CALLCONV Disc_Read(vfile_t *stream, void *out, uint64_t len)
{
	handle_t *h = Handle_Of(stream);
	const dfile_t *f;
	int64_t n;

	if (!h)
		return inner.read(stream, out, len);
	f = h->file;
	n = f->size - h->pos;
	if (n <= 0)
		return 0;
	if ((uint64_t)n > len)
		n = (int64_t)len;
	n = f->block ? Blocks_Read(h, (uint8_t *)out, h->pos, n)
		: Reader_Read(&h->reader, f->source, out, f->begin + h->pos, n);
	h->pos += n;
	return n;
}

static int64_t RETRO_CALLCONV Disc_Write(vfile_t *stream, const void *s, uint64_t len)
{
	return Handle_Of(stream) ? -1 : inner.write(stream, s, len);
}

static int RETRO_CALLCONV Disc_Flush(vfile_t *stream)
{
	return Handle_Of(stream) ? 0 : inner.flush(stream);
}

static int64_t RETRO_CALLCONV Disc_Truncate(vfile_t *stream, int64_t length)
{
	return Handle_Of(stream) ? -1 : inner.truncate(stream, length);
}

/* From a place in the file, for any thread and with no word to the handle; -1:
 * that cannot be done with this one */
static int64_t RETRO_CALLCONV Disc_ReadAt(vfile_t *stream, void *out, uint64_t len, int64_t offset)
{
	handle_t *h = Handle_Of(stream);
	const state_t *t;
	int64_t at, n;

	if (!h)
		return inner.read_at ? inner.read_at(stream, out, len, offset) : -1;
	if (h->root < 0 || offset < 0)
		return -1;
	n = h->file->size - offset;
	if (n <= 0)
		return 0;
	if ((uint64_t)n > len)
		n = (int64_t)len;
	at = h->root_at + offset;
	if (sources[h->root].from == FROM_MEMORY)
	{
		memcpy(out, sources[h->root].memory + at, (size_t)n);
		return n;
	}
	for (t = h->reader.states ; t && t->source != h->root ; t = t->next)
		;
	return t && inner.read_at ? inner.read_at(t->file, out, (uint64_t)n, at) : -1;
}

static const uint8_t * RETRO_CALLCONV Disc_Map(vfile_t *stream, int64_t *len)
{
	handle_t *h = Handle_Of(stream);
	const uint8_t *whole = NULL;
	const state_t *t;
	int64_t size = 0;

	if (!h)
		return inner.map ? inner.map(stream, len) : NULL;
	if (len)
		*len = 0;
	if (h->root < 0)
		return NULL;
	if (sources[h->root].from == FROM_MEMORY)
	{
		whole = sources[h->root].memory;
		size = sources[h->root].size;
	}
	for (t = h->reader.states ; t && !whole ; t = t->next)
		if (t->source == h->root && inner.map)
		{
			whole = inner.map(t->file, &size);
			break;
		}
	if (!whole || h->root_at + h->file->size > size)
		return NULL;
	if (len)
		*len = h->file->size;
	return whole + h->root_at;
}

/* (what is written, by the name it has there) */
static const char *Written(const char *path, char *real, size_t size)
{
	return Is_Disc(path) ? Real_Path(path, true, real, size) : path;
}

static int RETRO_CALLCONV Disc_Remove(const char *path)
{
	char real[2048];

	path = Written(path, real, sizeof(real));
	return path ? inner.remove(path) : -1;
}

static int RETRO_CALLCONV Disc_Rename(const char *from, const char *to)
{
	char real[2048], other[2048];

	from = Written(from, real, sizeof(real));
	to = Written(to, other, sizeof(other));
	return from && to ? inner.rename(from, to) : -1;
}

static int RETRO_CALLCONV Disc_Mkdir(const char *path)
{
	char real[2048];

	path = Written(path, real, sizeof(real));
	if (!path)
		return -1;
	/* (it may be there from the last time: that is not seen on the disc) */
	if (path == (const char *)real && (inner.stat(path, NULL) & RETRO_VFS_STAT_IS_DIRECTORY))
		return 0;
	return inner.mkdir(path);
}

/* (is there a file in it) */
static bool Disc_IsDir(const char *path)
{
	char name[NAME_ROOM];
	size_t n;
	int i;

	Name_Clean(path, name, sizeof(name));
	n = strlen(name);
	for (i = 0 ; i < numfiles ; i++)
		if (!n || (!strncmp(files[i].name, name, n) && files[i].name[n] == '/'))
			return true;
	return false;
}

static int Inner_Stat64(const char *path, int64_t *size)
{
	int32_t small_size = 0;
	int found;

	if (inner.stat_64)
		return inner.stat_64(path, size);
	found = inner.stat(path, &small_size);
	if (size)
		*size = small_size;
	return found;
}

static int RETRO_CALLCONV Disc_Stat64(const char *path, int64_t *size)
{
	char real[2048];
	const dfile_t *f;
	int found, i;

	if (!Is_Disc(path))
		return Inner_Stat64(path, size);
	for (i = 0 ; i < 2 ; i++)
		if (Real_Path(path, !i, real, sizeof(real)))
		{
			found = Inner_Stat64(real, size);
			if (found & RETRO_VFS_STAT_IS_VALID)
				return found;
		}
	path = Disc_Path(path);
	f = File_FindFrom(path, 0);
	if (size)
		*size = f ? f->size : 0;
	return f ? RETRO_VFS_STAT_IS_VALID : Disc_IsDir(path)
		? RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_DIRECTORY : 0;
}

static int RETRO_CALLCONV Disc_Stat(const char *path, int32_t *size)
{
	int64_t large = 0;
	const int found = Disc_Stat64(path, &large);

	if (size)
		*size = large < 0x7fffffff ? (int32_t)large : 0x7fffffff;
	return found;
}

/* Is there a file in this pack (a ZIP) whose name begins so */
static bool Pack_Has(int i, const char *mark)
{
	uint8_t end[22 + 1024], *dir;
	int64_t room = files[i].size < (int64_t)sizeof(end) ? files[i].size : (int64_t)sizeof(end), k;
	uint32_t at, length, all;
	const size_t n = strlen(mark);
	bool has = false;

	if (files[i].block || File_Source(&files[i]) < 0
		|| !Source_All(files[i].source, end, files[i].begin + files[i].size - room, room))
		return false;
	for (k = room - 22 ; k >= 0 && Le32(end + k) != 0x06054b50u ; k--)
		;
	if (k < 0)
		return false;
	length = Le32(end + k + 12);
	if (length < 46 || length > 64 * 1024 * 1024 || (int64_t)Le32(end + k + 16) + length > files[i].size
		|| !(dir = (uint8_t *)malloc(length)))
		return false;
	if (Source_All(files[i].source, dir, files[i].begin + Le32(end + k + 16), length))
		for (at = 0 ; length - at >= 46 && !has ; at += all)
		{
			all = 46 + Le16(dir + at + 28) + Le16(dir + at + 30) + Le16(dir + at + 32);
			if (Le32(dir + at) != 0x02014b50u || all > length - at)
				break;
			has = Le16(dir + at + 28) >= n && !strncasecmp((const char *)dir + at + 46, mark, n);
		}
	free(dir);
	return has;
}

/* Packs in no directory of a game's name, as an archive may have that has
 * nothing but them: which game it is; -1: none */
static int Game_Guess(const char *ask, int last)
{
	int i, game;

	for (i = 0 ; i < last ; i++)
		if (Name_Ends(files[i].name, DISC_PACK))
			for (game = 0 ; game < NUM_GAMES ; game++)
				if (disc_games[game].mark && (!ask[0] || !strcasecmp(ask, disc_games[game].dir))
					&& Pack_Has(i, disc_games[game].mark))
					return Game_Take(i, disc_games[game].dir, last) ? game : -1;
	return -1;
}

/* A directory: what the game has written to it, what is in it beside the image,
 * and then what is on the disc */
typedef struct
{
	struct retro_vfs_dir_handle *theirs[2];
	int at;				/* the one of these it is in; 2: the disc's */
	bool disc, isdir;
	char dir[NAME_ROOM], name[NAME_ROOM];
	int next;
} dir_t;

static dir_t *Dir_Of(struct retro_vfs_dir_handle *d) { return (dir_t *)(void *)d; }

static struct retro_vfs_dir_handle * RETRO_CALLCONV Disc_Opendir(const char *path, bool hidden)
{
	dir_t *d = (dir_t *)calloc(1, sizeof(*d));
	char real[2048];
	int i;

	if (!d)
		return NULL;
	if (Is_Disc(path))
	{
		for (i = 0 ; i < 2 ; i++)
			if (Real_Path(path, !i, real, sizeof(real)))
				d->theirs[i] = inner.opendir(real, hidden);
		path = Disc_Path(path);
		Name_Clean(path, d->dir, sizeof(d->dir));
		d->disc = Disc_IsDir(path);
	}
	else
		d->theirs[0] = inner.opendir(path, hidden);
	if (!d->theirs[0] && !d->theirs[1] && !d->disc)
	{
		free(d);
		return NULL;
	}
	return (struct retro_vfs_dir_handle *)(void *)d;
}

/* (a directory in one on the disc is told of once for each file it has:
 * nobody here minds) */
static bool RETRO_CALLCONV Disc_Readdir(struct retro_vfs_dir_handle *stream)
{
	dir_t *d = Dir_Of(stream);
	const size_t len = strlen(d->dir);
	const char *n, *slash;

	for ( ; d->at < 2 ; d->at++)
		if (d->theirs[d->at] && inner.readdir(d->theirs[d->at]))
			return true;
	while (d->disc && d->next < numfiles)
	{
		n = files[d->next++].name;
		if (len && (strncmp(n, d->dir, len) || n[len] != '/'))
			continue;
		n += len ? len + 1 : 0;
		slash = strchr(n, '/');
		d->isdir = slash != NULL;
		strlcpy(d->name, n, slash ? (size_t)(slash - n) + 1 : sizeof(d->name));
		return true;
	}
	return false;
}

static const char * RETRO_CALLCONV Disc_DirentName(struct retro_vfs_dir_handle *stream)
{
	dir_t *d = Dir_Of(stream);

	return d->at < 2 ? inner.dirent_get_name(d->theirs[d->at]) : d->name;
}

static bool RETRO_CALLCONV Disc_DirentIsDir(struct retro_vfs_dir_handle *stream)
{
	dir_t *d = Dir_Of(stream);

	return d->at < 2 ? inner.dirent_is_dir(d->theirs[d->at]) : d->isdir;
}

static int RETRO_CALLCONV Disc_Closedir(struct retro_vfs_dir_handle *stream)
{
	dir_t *d = Dir_Of(stream);
	int r = 0, i;

	for (i = 0 ; i < 2 ; i++)
		if (d->theirs[i] && inner.closedir(d->theirs[i]))
			r = -1;
	free(d);
	return r;
}

/* ----------------------------------------------------------- the disc */

bool Disc_IsImage(const char *path)
{
	static const char *ends[] = { "iso", "img", "bin", "cue", "ccd", "m3u", "zip"
#ifdef HAVE_RAR
		, "rar"
#endif
#ifdef HAVE_7ZIP
		, "7z", "exe"
#endif
	};
	const char *end = strrchr(path, '#');
	size_t n;
	int i;

	/* (or a game in one) */
	n = end && !strpbrk(end, "./\\") ? (size_t)(end - path) : strlen(path);
	for (i = 0 ; i < (int)(sizeof(ends) / sizeof(ends[0])) ; i++)
	{
		const size_t m = strlen(ends[i]);

		if (n > m && path[n - m - 1] == '.' && !strncasecmp(path + n - m, ends[i], m))
			return true;
	}
	return false;
}

const char *Disc_Pack(void) { return pack; }
const char *Disc_Beside(void) { return beside; }
const char *Disc_Problem(void) { return said; }
struct retro_vfs_interface *Disc_Files(void) { return &outer; }

void Disc_SetKeep(const char *path) { strlcpy(keep, path ? path : "", sizeof(keep)); }

void Disc_SetHome(const char *path)
{
	char beside_dir[1024 + 32];

	strlcpy(home, path, sizeof(home));
	fill_pathname_join(beside_dir, beside, disc_games[mounted_game].dir, sizeof(beside_dir));
	home_beside = !strcmp(home, beside_dir);
}

static void Disc_Inner(const struct retro_vfs_interface_info *frontend)
{
	memset(&frontends, 0, sizeof(frontends));
	memset(&inner, 0, sizeof(inner));
	if (frontend && frontend->iface && frontend->required_interface_version >= 3)
	{
		frontends = *frontend;
		/* (an older one ends where its version does) */
		memcpy(&inner, frontend->iface, frontend->required_interface_version >= 7
			? offsetof(struct retro_vfs_interface, identity) : frontend->required_interface_version == 6
			? offsetof(struct retro_vfs_interface, view) : frontend->required_interface_version == 5
			? offsetof(struct retro_vfs_interface, read_at) : frontend->required_interface_version == 4
			? offsetof(struct retro_vfs_interface, set_readonly) : offsetof(struct retro_vfs_interface, stat_64));
		return;
	}
	inner.get_path = (retro_vfs_get_path_t)retro_vfs_file_get_path_impl;
	inner.open = (retro_vfs_open_t)retro_vfs_file_open_impl;
	inner.close = (retro_vfs_close_t)retro_vfs_file_close_impl;
	inner.size = (retro_vfs_size_t)retro_vfs_file_size_impl;
	inner.tell = (retro_vfs_tell_t)retro_vfs_file_tell_impl;
	inner.seek = (retro_vfs_seek_t)retro_vfs_file_seek_impl;
	inner.read = (retro_vfs_read_t)retro_vfs_file_read_impl;
	inner.write = (retro_vfs_write_t)retro_vfs_file_write_impl;
	inner.flush = (retro_vfs_flush_t)retro_vfs_file_flush_impl;
	inner.truncate = (retro_vfs_truncate_t)retro_vfs_file_truncate_impl;
	inner.remove = retro_vfs_file_remove_impl;
	inner.rename = retro_vfs_file_rename_impl;
	inner.stat = retro_vfs_stat_impl;
	inner.mkdir = retro_vfs_mkdir_impl;
	inner.opendir = (retro_vfs_opendir_t)retro_vfs_opendir_impl;
	inner.readdir = (retro_vfs_readdir_t)retro_vfs_readdir_impl;
	inner.dirent_get_name = (retro_vfs_dirent_get_name_t)retro_vfs_dirent_get_name_impl;
	inner.dirent_is_dir = (retro_vfs_dirent_is_dir_t)retro_vfs_dirent_is_dir_impl;
	inner.closedir = (retro_vfs_closedir_t)retro_vfs_closedir_impl;
	inner.stat_64 = retro_vfs_stat_64_impl;
	inner.read_at = (retro_vfs_read_at_t)retro_vfs_file_read_at_impl;
	inner.map = (retro_vfs_map_t)retro_vfs_file_map_impl;
}

#ifndef DISC_APART
/* In front of the frontend's files, or away from there */
static void Disc_Install(const struct retro_vfs_interface_info *info)
{
	filestream_vfs_init(info);
	dirent_vfs_init(info);
	path_vfs_init(info);
}
#endif

static void Disc_Outer(void)
{
	memset(&outer, 0, sizeof(outer));
	outer.get_path = Disc_GetPath;
	outer.open = Disc_Open;
	outer.close = Disc_Close;
	outer.size = Disc_Size;
	outer.tell = Disc_Tell;
	outer.seek = Disc_Seek;
	outer.read = Disc_Read;
	outer.write = Disc_Write;
	outer.flush = Disc_Flush;
	outer.truncate = Disc_Truncate;
	outer.remove = Disc_Remove;
	outer.rename = Disc_Rename;
	outer.stat = Disc_Stat;
	outer.mkdir = Disc_Mkdir;
	outer.opendir = Disc_Opendir;
	outer.readdir = Disc_Readdir;
	outer.dirent_get_name = Disc_DirentName;
	outer.dirent_is_dir = Disc_DirentIsDir;
	outer.closedir = Disc_Closedir;
	outer.stat_64 = Disc_Stat64;
	outer.read_at = Disc_ReadAt;
	outer.map = Disc_Map;
	/* (of versions 5 and on it has no more than these) */
	outer_info.required_interface_version = 7;
	outer_info.iface = &outer;
#ifndef DISC_APART
	Disc_Install(&outer_info);
#endif
	mounted = true;
}

static void Archives_Close(void)
{
	int i;

	for (i = 0 ; i < numdiscs ; i++)
	{
#ifdef HAVE_RAR
		if (discs[i].archive == ARCHIVE_RAR)
			rrar_archive_close((rrar_archive_t *)discs[i].reader);
#endif
#ifdef HAVE_7ZIP
		if (discs[i].archive == ARCHIVE_7Z)
			r7z_archive_close((r7z_archive_t *)discs[i].reader);
		if (discs[i].archive == ARCHIVE_INNO)
			Inno_Close((inno_t *)discs[i].reader);
#endif
		discs[i].reader = NULL;
		discs[i].archive = ARCHIVE_NONE;
	}
	numdiscs = 0;
}

static void Disc_Free(void)
{
	int i;

	for (i = 0 ; i < MAX_HANDLES ; i++)	/* (none should be) */
		if (retro_atomic_load_acquire_int(&handles[i].taken))
			Handle_Free(&handles[i]);
	Archives_Close();
	Reader_Free(&loader);
	for (i = 0 ; i < numfiles ; i++)
	{
		free(files[i].name);
		free(files[i].blocks);
	}
	free(files);
	files = NULL;
	numfiles = roomfiles = fresh = 0;
	for (i = 0 ; i < numsources ; i++)
	{
		free(sources[i].path);
		free(sources[i].memory);
		free(sources[i].parts);
		free(sources[i].points);
		free(sources[i].windows);
	}
	free(sources);
	sources = NULL;
	numsources = 0;
	pack[0] = beside[0] = home[0] = 0;
	beside_game = beside_with = false;
}

void Disc_Unmount(void)
{
	if (!mounted)
		return;
	mounted = false;
#ifndef DISC_APART
	Disc_Install(&frontends);
#endif
	Disc_Free();
}

/* The cabinets among what is there now */
static void Cabs_List(void)
{
	const int last = numfiles;
	int i;

	for (i = fresh ; i < last ; i++)
	{
		const char *base = Name_Base(files[i].name);
		char name[NAME_ROOM];

		if (files[i].source < 0)
			continue;
		if (!strcmp(base, "data1.hdr"))
			Cab_List(i);
		else if (!strcmp(base, "data1.cab"))	/* (which may be there alone) */
		{
			snprintf(name, sizeof(name), "%.*shdr", (int)strlen(files[i].name) - 3, files[i].name);
			if (!File_Find(name))
				Cab_List(i);
		}
	}
}

static bool Disc_AnyGame(void)
{
	int i;

	for (i = 0 ; i < NUM_GAMES ; i++)
		if (Game_Find(numdiscs - 1, i, numfiles) >= 0)
			return true;
	return false;
}

/* An archive that has the disc in it, and not the game's directory */
static void Archive_Disc(void)
{
	const int last = numfiles;
	int i, n, best = -1;
	char *text;
	bool ok = false;

	for (i = fresh ; i < last && !ok ; i++)
		if (Name_Ends(files[i].name, ".cue") && File_Source(&files[i]) >= 0
			&& (text = Source_Text(files[i].source, 0, files[i].size)) != NULL)
		{
			char name[NAME_ROOM];

			strcpy(name, files[i].name);
			ok = Cue_List(name, text);
			free(text);
		}
	for (i = fresh ; i < last && !ok ; i++)
		if ((Name_Ends(files[i].name, ".iso") || Name_Ends(files[i].name, ".img") || Name_Ends(files[i].name, ".bin"))
			&& files[i].size > 64 * SECTOR && (best < 0 || files[i].size > files[best].size))
			best = i;
	if (best >= 0)
	{
		n = File_Source(&files[best]);
		if (n >= 0)
			Iso_List(n, 0, SECTOR);
	}
}

/* Its files are there: all of them, by any name */
static bool Disc_List(const char *path)
{
	uint8_t head[8];
	int n = -1;
	char *text;
	bool ok;

	if (Name_Ends(path, ".ccd"))
	{
		n = Cue_Namesake(path);
		return n >= 0 && Iso_List(n, 0, SECTOR);
	}
#ifdef HAVE_RAR
	if (Name_Ends(path, ".rar"))
		n = Rar_Volumes(path);
#endif
	if (n < 0)
		n = Source_Open(path);
	if (n < 0 || !Source_All(n, head, 0, sizeof(head)))
		return false;
	if (Name_Ends(path, ".cue"))
	{
		text = Source_Text(n, 0, sources[n].size);
		ok = text && Cue_List(path, text);
		free(text);
		return ok;
	}
	DISC_NOW.source = n;
	if (!memcmp(head, "PK\3\4", 4))
	{
		DISC_NOW.archive = ARCHIVE_ZIP;
		ok = Zip_List(n);
	}
#ifdef HAVE_RAR
	else if (!memcmp(head, "Rar!", 4))
	{
		DISC_NOW.archive = ARCHIVE_RAR;
		ok = Rar_List();
	}
#endif
#ifdef HAVE_7ZIP
	else if (!memcmp(head, "7z\274\257", 4))
	{
		DISC_NOW.archive = ARCHIVE_7Z;
		ok = Seven_List();
	}
	else if (!memcmp(head, "MZ", 2))
	{
		strlcpy(DISC_NOW.installer, path_basename(path), sizeof(DISC_NOW.installer));
		path_remove_extension(DISC_NOW.installer);
		ok = Inno_List();
	}
#endif
	else
		return Iso_List(n, 0, SECTOR);
	if (ok && !Disc_AnyGame())
		Archive_Disc();
	return ok;
}

static bool Beside_Has(const char *dir, const char *file)
{
	char path[2048];
	int32_t size = 0;
	int found;

	snprintf(path, sizeof(path), "%s/%s%s%s", beside, dir, file ? "/" : "", file ? file : "");
	found = inner.stat(path, &size);
	return (found & RETRO_VFS_STAT_IS_VALID) && !file == ((found & RETRO_VFS_STAT_IS_DIRECTORY) != 0);
}

/* One disc more: the files on it */
static bool Disc_Add(const char *path)
{
	if (numdiscs == MAX_DISCS)
		return false;
	memset(&discs[numdiscs], 0, sizeof(discs[0]));
	discs[numdiscs++].first = fresh = numfiles;
	if (!Disc_List(path))
		return false;
	Cabs_List();
	return true;
}

static bool Is_There(const char *path)
{
	return (inner.stat(path, NULL) & (RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_DIRECTORY)) == RETRO_VFS_STAT_IS_VALID;
}

/* The discs that an .m3u lists */
static int Discs_Listed(const char *path)
{
	char image[2048], *text, *line, *next;
	const int n = Source_Open(path);
	int count = 0;

	text = n >= 0 ? Source_Text(n, 0, sources[n].size) : NULL;
	for (line = text ; line && *line ; line = next)
	{
		next = line + strcspn(line, "\r\n");
		while (*next == '\r' || *next == '\n')
			*next++ = 0;
		if (!strncmp(line, "\357\273\277", 3))
			line += 3;
		if (!*line || *line == '#')
			continue;
		if (path_is_absolute(line))
			strlcpy(image, line, sizeof(image));
		else
		{
			fill_pathname_basedir(image, path, sizeof(image));
			strlcat(image, line, sizeof(image));
		}
		if (Disc_IsImage(image) && !Name_Ends(image, ".m3u") && Disc_Add(image))
			count++;
		else
			Disc_Say("not a disc or an archive that can be read", image);
	}
	free(text);
	return count;
}

/* The disc that is asked for, and those that are called as it is but for their
 * number: "game (Disc 1).cue" and "game (Disc 2).cue". They are counted from 1,
 * with none left out. */
static int Discs_Around(const char *path)
{
	char image[2048];
	const char *base = path_basename(path);
	size_t at = strlen(path), number = 0;
	int i, asked, count = 0;

	strlcpy(image, path, sizeof(image));
	while (at > (size_t)(base - path) && !number)
	{
		at--;
		if (path[at] < '1' || path[at] > '9' || (path[at + 1] >= '0' && path[at + 1] <= '9')
			|| (at && path[at - 1] >= '0' && path[at - 1] <= '9')
			|| (at >= 4 && !strncasecmp(path + at - 4, "part", 4)))	/* (a volume of a RAR) */
			continue;
		image[at] = path[at] == '1' ? '2' : '1';
		if (Is_There(image))
			number = at;
		image[at] = path[at];
	}
	if (!number)
		return Disc_Add(path);
	asked = path[number] - '0';
	for (i = 1 ; i < asked ; i++)
	{
		image[number] = (char)('0' + i);
		if (!Is_There(image))
			return Disc_Add(path);
	}
	for (i = 1 ; i <= 9 ; i++)
	{
		image[number] = (char)('0' + i);
		if (i > asked && !Is_There(image))
			break;
		if (Disc_Add(image))
			count++;
		else if (i == asked)
			return 0;
	}
	return count;
}

bool Disc_Mount(const char *path, const struct retro_vfs_interface_info *frontend, retro_log_printf_t log)
{
	char image[2048], ask[64], text[128];
	char *mark;
	int game = -1, with = -1, last, i, n;

	Disc_Unmount();
	disc_log = log;
	said[0] = absent[0] = 0;
	Disc_Inner(frontend);
	strlcpy(image, path, sizeof(image));
	ask[0] = 0;
	mark = strrchr(image, '#');
	if (mark && !strpbrk(mark, "./\\"))
	{
		strlcpy(ask, mark + 1, sizeof(ask));
		*mark = 0;
	}
	if (!(Name_Ends(image, ".m3u") ? Discs_Listed(image) : Discs_Around(image)))
	{
		Disc_Say("not a disc or an archive that can be read", image);
		Disc_Free();
		return false;
	}
	strlcpy(beside, image, sizeof(beside));
	path_basedir(beside);
	n = (int)strlen(beside);
	while (n > 1 && (beside[n - 1] == '/' || beside[n - 1] == '\\'))
		beside[--n] = 0;

	/* the first of the games that any of the discs has, from all of them */
	fresh = last = numfiles;
	for (i = 0 ; i < NUM_GAMES && game < 0 ; i++)
		if ((!ask[0] || !strcasecmp(ask, disc_games[i].dir)) && Game_TakeAll(i, last))
			game = i;
	if (game < 0)
		game = Game_Guess(ask, last);
	if (game < 0)
	{
		Disc_Say("there is no game of this core's in it", image);
		Disc_Free();
		return false;
	}
	for (i = 0 ; i < NUM_GAMES && disc_games[game].with ; i++)
		if (!strcmp(disc_games[i].dir, disc_games[game].with))
			with = i;
	if (with >= 0)
		Game_TakeAll(with, last);
	mounted_game = game;
	beside_game = Beside_Has(disc_games[game].dir, NULL);
	beside_with = with >= 0 && Beside_Has(disc_games[with].dir, NULL);

	/* Without this one it does not start. It is on another disc then */
	for (i = 0, n = 0 ; i < 2 && disc_games[game].need[i] && !n ; i++)
	{
		snprintf(text, sizeof(text), "%s/%s", disc_games[game].dir, disc_games[game].need[i]);
		n = File_Find(text) || Beside_Has(disc_games[game].dir, disc_games[game].need[i]);
	}
	if (disc_games[game].need[0] && !n)
	{
		snprintf(text, sizeof(text), "%s is not on it: that is on another of the game's discs", disc_games[game].need[0]);
		Disc_Say(text, image);
		Disc_Free();
		return false;
	}

	if (with >= 0 && !beside_with)
	{
		for (i = last, n = 0 ; i < numfiles && !n ; i++)
			n = File_In(i, disc_games[with].dir) && Name_Ends(files[i].name, DISC_PACK);
		if (!n)
		{
			snprintf(text, sizeof(text), "it adds to %s, which has to be beside it", disc_games[with].dir);
			Disc_Say(text, image);
			Disc_Free();
			return false;
		}
	}

	/* What is not the game's is forgotten, and the archives with it */
	Archives_Close();
	for (i = 0 ; i < last ; i++)
	{
		free(files[i].name);
		free(files[i].blocks);
	}
	numfiles -= last;
	memmove(files, files + last, (size_t)numfiles * sizeof(*files));
	fresh = 0;
	n = numsources;
	for (i = 0 ; i < n ; i++)
		if (sources[i].from == FROM_SECTORS)
			Memory_Pack(i);
	Reader_Free(&loader);

	for (i = 0 ; i < numfiles && !(Name_Ends(files[i].name, DISC_PACK) && File_In(i, disc_games[game].dir)) ; i++)
		;
	snprintf(pack, sizeof(pack), "%s/%s", DISC_ROOT, i < numfiles ? files[i].name : disc_games[game].dir);
	Disc_Outer();
	return true;
}
