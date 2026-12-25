/* Regression tests for the renderer's JPEG paths (rjpeg and rjpeg_encode),
 * run against the real renderer objects.
 *
 * - RE_SaveJPGToBuffer reads bottom-up RGB rows with padding: the decoded
 *   picture's first row is the last row in memory, and colours survive.
 * - R_LoadJPG returns RGBA with opaque alpha, at the file's size.
 * - A greyscale JPEG expands to grey RGB at every pixel, not only one.
 * - Damaged or foreign files and a too small output buffer fail cleanly:
 *   no picture, no error exit, no leak. */

#include "tr_local.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <formats/rjpeg_encode.h>

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static const byte *file_data;
static long        file_len;
static byte       *written;
static int         written_len;
static int         n_errors;

/* What the loaders ask of the engine (--wrap, Makefile) */
#define m_read_file __wrap_FS_ReadFile
#define m_free_file __wrap_FS_FreeFile
#define m_write_file __wrap_FS_WriteFile
#define m_free __wrap_Z_Free
#define m_hunk_free __wrap_Hunk_FreeTempMemory
#define m_hunk_malloc __wrap_Hunk_AllocateTempMemory
#define m_malloc __wrap_Z_TagMalloc
#define m_malloc_debug __wrap_Z_TagMallocDebug
#define m_printf __wrap_Com_RefPrintf
#define m_error __wrap_Com_Error

long m_read_file(const char *name, void **buf)
{
	(void)name;
	if (!file_data)
	{
		*buf = NULL;
		return -1;
	}
	*buf = malloc(file_len ? file_len : 1);
	memcpy(*buf, file_data, file_len);
	return file_len;
}
void m_free_file(void *buf) { free(buf); }
void m_write_file(const char *name, const void *buf, int size)
{
	(void)name;
	free(written);
	written     = malloc(size);
	written_len = size;
	memcpy(written, buf, size);
}
void *m_malloc(int n, int tag) { (void)tag; return malloc(n); }
void *m_malloc_debug(int n, int tag, char *label, char *file, int line)
{
	(void)label; (void)file; (void)line;
	return m_malloc(n, tag);
}
void *m_hunk_malloc(int n) { return malloc(n); }
void m_free(void *p) { free(p); }
void m_hunk_free(void *p) { free(p); }
void m_printf(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void QDECL m_error(int code, const char *fmt, ...)
{
	(void)code; (void)fmt;
	n_errors++;
}

/* A smooth picture whose top half leans red and bottom half blue */
static byte src_rgb(unsigned x, unsigned y, unsigned h, unsigned c)
{
	unsigned top = y < h / 2;
	switch (c)
	{
		case 0:  return (byte)(top ? 180 + x : 20 + x / 2);
		case 1:  return (byte)(60 + 2 * y);
		default: return (byte)(top ? 30 : 220 - x);
	}
}

static byte *load(const byte *data, long len, int *w, int *h)
{
	byte *pic = NULL;
	file_data = data;
	file_len  = len;
	*w = *h = 0;
	R_LoadJPG("test.jpg", &pic, w, h);
	return pic;
}

static void test_roundtrip(int quality, int max_err)
{
	enum { W = 37, H = 21, PAD = 3 };
	size_t stride = W * 3 + PAD;
	byte  *img    = calloc(stride * H, 1);
	size_t cap    = rjpeg_encode_bound(W, H);
	byte  *jpg    = malloc(cap);
	byte  *pic;
	size_t n;
	int    w, h, x, y, c, worst = 0, opaque = 1;
	long   bias[3] = { 0, 0, 0 }, counted = 0;

	/* bottom-up: memory row 0 is the picture's last row */
	for (y = 0; y < H; y++)
		for (x = 0; x < W; x++)
			for (c = 0; c < 3; c++)
				img[(H - 1 - y) * stride + x * 3 + c] = src_rgb(x, y, H, c);

	n = RE_SaveJPGToBuffer(jpg, cap, quality, W, H, img, PAD);
	CHECK(n > 0, "q%d: encode wrote nothing", quality);

	pic = load(jpg, (long)n, &w, &h);
	CHECK(pic != NULL, "q%d: decode failed", quality);
	if (pic)
	{
		CHECK(w == W && h == H, "q%d: size %dx%d, want %dx%d", quality, w, h, W, H);
		for (y = 0; y < H; y++)
			for (x = 0; x < W; x++)
			{
				const byte *p = pic + (y * W + x) * 4;
				for (c = 0; c < 3; c++)
				{
					int e = (int)p[c] - (int)src_rgb(x, y, H, c);
					/* upsampled chroma bleeds across the colour split */
					if (y >= H / 2 - 3 && y < H / 2 + 3)
						continue;
					bias[c] += e;
					counted += !c;
					if (abs(e) > worst)
						worst = abs(e);
				}
				if (p[3] != 255)
					opaque = 0;
			}
		CHECK(worst <= max_err, "q%d: a channel is off by %d (allowed %d)", quality, worst, max_err);
		CHECK(opaque, "q%d: alpha is not 255 everywhere", quality);
		/* a wrong colour matrix shows as a shift of a whole channel */
		for (c = 0; c < 3; c++)
			CHECK(labs(bias[c]) <= 2L * counted, "q%d: channel %d is shifted by %ld/%ld",
					quality, c, bias[c], counted);
		/* orientation: the first decoded row is red, the last blue */
		CHECK(pic[0] > 150 && pic[2] < 80, "q%d: top row is not the top of the picture", quality);
		CHECK(pic[((H - 1) * W) * 4 + 2] > 150, "q%d: bottom row is not the bottom of the picture", quality);
		m_free(pic);
	}

	/* a buffer too small fails without an error exit */
	n_errors = 0;
	CHECK(RE_SaveJPGToBuffer(jpg, 64, quality, W, H, img, PAD) == 0, "q%d: overflow not reported", quality);
	CHECK(n_errors == 0, "q%d: overflow raised an error exit", quality);

	/* RE_SaveJPG writes a file that loads */
	RE_SaveJPG("shot.jpg", quality, W, H, img, PAD);
	CHECK(written && written_len > 0, "q%d: RE_SaveJPG wrote nothing", quality);
	if (written)
	{
		pic = load(written, written_len, &w, &h);
		CHECK(pic && w == W && h == H, "q%d: RE_SaveJPG's file does not load", quality);
		if (pic)
			m_free(pic);
	}

	free(jpg);
	free(img);
}

/* Flat fields come back within rounding: the colour matrix is JFIF's */
static void test_flat(void)
{
	static const byte cols[][3] = {
		{ 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 200, 120, 40 },
		{ 255, 255, 255 }, { 0, 0, 0 }, { 128, 128, 128 }
	};
	enum { W = 24, H = 16 };
	byte   img[W * H * 3];
	byte   jpg[16384];
	size_t k;

	for (k = 0; k < sizeof(cols) / sizeof(cols[0]); k++)
	{
		byte  *pic;
		size_t n;
		int    i, c, w, h, worst = 0;

		for (i = 0; i < W * H; i++)
			memcpy(img + i * 3, cols[k], 3);
		n   = RE_SaveJPGToBuffer(jpg, sizeof(jpg), 90, W, H, img, 0);
		pic = load(jpg, (long)n, &w, &h);
		CHECK(pic != NULL, "flat %d: decode failed", (int)k);
		if (!pic)
			continue;
		for (i = 0; i < W * H; i++)
			for (c = 0; c < 3; c++)
			{
				int e = abs((int)pic[i * 4 + c] - (int)cols[k][c]);
				if (e > worst)
					worst = e;
			}
		CHECK(worst <= 3, "flat %d,%d,%d: off by %d", cols[k][0], cols[k][1], cols[k][2], worst);
		m_free(pic);
	}
}

static void grey_block(void *user, unsigned c, unsigned x, unsigned y, uint8_t *px)
{
	unsigned i, j;
	(void)user; (void)c;
	for (j = 0; j < 8; j++)
		for (i = 0; i < 8; i++)
			*px++ = (uint8_t)(((x + i) * 7 + (y + j) * 3) & 0xff);
}

static void test_grey(void)
{
	enum { W = 19, H = 13 };
	rjpeg_encoder_t            e;
	struct rjpeg_encode_source src;
	size_t                     cap = rjpeg_encode_bound(W, H);
	byte                      *jpg = malloc(cap);
	byte                      *pic;
	size_t                     n;
	int                        w, h, i, grey = 1, opaque = 1;

	rjpeg_encoder_init(&e, 95);
	memset(&src, 0, sizeof(src));
	src.block = grey_block;
	src.grey  = 1;
	n = rjpeg_encode_blocks(&e, jpg, cap, W, H, &src);
	CHECK(n > 0, "grey: encode wrote nothing");

	pic = load(jpg, (long)n, &w, &h);
	CHECK(pic != NULL && w == W && h == H, "grey: decode failed");
	if (pic)
	{
		for (i = 0; i < W * H; i++)
		{
			const byte *p = pic + i * 4;
			if (p[0] != p[1] || p[1] != p[2])
				grey = 0;
			if (p[3] != 255)
				opaque = 0;
		}
		CHECK(grey, "grey: a pixel is not grey");
		CHECK(opaque, "grey: alpha is not 255 everywhere");
		/* the first pixel carries the picture, not leftover bytes */
		CHECK(abs((int)pic[0] - 0) <= 8 && abs((int)pic[(W - 1) * 4] - (W - 1) * 7) <= 8,
				"grey: first row is %d..%d", pic[0], pic[(W - 1) * 4]);
		m_free(pic);
	}

	/* truncated: no picture */
	n_errors = 0;
	pic = load(jpg, (long)n / 2, &w, &h);
	CHECK(pic == NULL, "truncated: gave a picture");
	CHECK(n_errors == 0, "truncated: raised an error exit");

	free(jpg);
}

static void test_foreign(void)
{
	static const byte png_sig[16] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
	int   w, h;
	byte *pic;

	n_errors = 0;
	pic = load(png_sig, sizeof(png_sig), &w, &h);
	CHECK(pic == NULL, "foreign: gave a picture");
	pic = load(png_sig, 0, &w, &h);
	CHECK(pic == NULL, "empty: gave a picture");
	file_data = NULL;
	pic = load(NULL, 0, &w, &h);
	CHECK(pic == NULL, "missing: gave a picture");
	CHECK(n_errors == 0, "foreign: raised an error exit");
}

int main(void)
{

	test_roundtrip(90, 6);
	test_roundtrip(50, 28);
	test_flat();
	test_grey();
	test_foreign();

	R_ShutdownJPG();
	free(written);

	if (failures)
	{
		printf("jpeg_test: %d failure(s)\n", failures);
		return 1;
	}
	printf("ok   jpeg_test\n");
	return 0;
}
