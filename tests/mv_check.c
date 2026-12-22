/*
 * Checks a frame's motion vectors (retro_headless HEADLESS_UPSCALER): the
 * frame before, warped by them, must look like the frame more than the frame
 * before as it is does.
 *   mv_check <before.ppm> <frame.ppm> <frame.mv> [ratio]
 * The vectors go from each pixel to where it was, in halves of normalized
 * device coordinates times the scale the file names. Prints the mean colour
 * difference of the pixels with both, warped and not, and fails when the
 * warped one is not below ratio (default 0.75) times the other, or when
 * nothing moved.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char *read_ppm(const char *path, unsigned *w, unsigned *h)
{
	FILE *f = fopen(path, "rb");
	unsigned char *px;
	unsigned max;

	if (!f || fscanf(f, "P6 %u %u %u", w, h, &max) != 3 || fgetc(f) == EOF) {
		fprintf(stderr, "mv_check: cannot read %s\n", path);
		exit(2);
	}
	px = malloc((size_t)*w * *h * 3);
	if (fread(px, 3, (size_t)*w * *h, f) != (size_t)*w * *h) {
		fprintf(stderr, "mv_check: %s is short\n", path);
		exit(2);
	}
	fclose(f);
	return px;
}

static float half_to_float(unsigned short h)
{
	unsigned e = (h >> 10) & 31, m = h & 1023;
	float v = e == 0 ? ldexpf((float)m, -24) : e == 31 ? INFINITY : ldexpf((float)(m | 1024), (int)e - 25);
	return (h & 0x8000) ? -v : v;
}

/* the frame before's colour at (x, y), bilinear; 0 outside */
static int sample(const unsigned char *px, unsigned w, unsigned h, float x, float y, float *rgb)
{
	int x0 = (int)floorf(x - 0.5f), y0 = (int)floorf(y - 0.5f), c;
	float fx = x - 0.5f - (float)x0, fy = y - 0.5f - (float)y0;

	if (x0 < 0 || y0 < 0 || x0 + 1 >= (int)w || y0 + 1 >= (int)h)
		return 0;
	for (c = 0; c < 3; c++) {
		const unsigned char *p = px + ((size_t)y0 * w + (size_t)x0) * 3 + c;
		float top = p[0] * (1 - fx) + p[3] * fx;
		float bot = p[w * 3] * (1 - fx) + p[w * 3 + 3] * fx;
		rgb[c] = top * (1 - fy) + bot * fy;
	}
	return 1;
}

int main(int argc, char **argv)
{
	unsigned w, h, w2, h2, mw, mh, flags, x, y;
	unsigned char *before, *now;
	unsigned short *mv;
	float jx, jy, sx, sy, ratio = argc > 4 ? (float)atof(argv[4]) : 0.75f;
	double warped = 0, still = 0, moved = 0;
	size_t n = 0, nmoved = 0;
	FILE *f;

	if (argc < 4) {
		fprintf(stderr, "usage: mv_check <before.ppm> <frame.ppm> <frame.mv> [ratio]\n");
		return 2;
	}
	before = read_ppm(argv[1], &w, &h);
	now = read_ppm(argv[2], &w2, &h2);
	f = fopen(argv[3], "rb");
	if (!f || fscanf(f, "%u %u %f %f %f %f %u", &mw, &mh, &jx, &jy, &sx, &sy, &flags) != 7 || fgetc(f) == EOF
			|| w != w2 || h != h2 || mw != w || mh != h) {
		fprintf(stderr, "mv_check: the images and vectors do not match\n");
		return 2;
	}
	mv = malloc((size_t)w * h * 4);
	if (fread(mv, 4, (size_t)w * h, f) != (size_t)w * h) {
		fprintf(stderr, "mv_check: %s is short\n", argv[3]);
		return 2;
	}
	fclose(f);

	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			size_t i = (size_t)y * w + x;
			float dx = half_to_float(mv[i * 2]) * sx, dy = half_to_float(mv[i * 2 + 1]) * sy;
			float a[3], b[3];
			int c;

			if (!sample(before, w, h, x + 0.5f + dx, y + 0.5f + dy, a) ||
				!sample(before, w, h, x + 0.5f, y + 0.5f, b))
				continue;
			for (c = 0; c < 3; c++) {
				warped += fabs(a[c] - now[i * 3 + c]);
				still  += fabs(b[c] - now[i * 3 + c]);
			}
			n++;
			if (fabsf(dx) > 0.25f || fabsf(dy) > 0.25f) {
				nmoved++;
				moved += sqrt(dx * dx + dy * dy);
			}
		}
	warped /= (double)(n ? n : 1) * 3;
	still /= (double)(n ? n : 1) * 3;
	printf("mv_check %s: %.1f%% of pixels move, %.2f px on average; colour difference %.2f warped, %.2f not%s\n",
		argv[3], 100.0 * nmoved / (n ? n : 1), nmoved ? moved / nmoved : 0.0, warped, still,
		(flags & 8) ? " (reset)" : "");
	if (!nmoved || warped >= still * ratio) {
		printf("FAIL the vectors do not explain the frame\n");
		return 1;
	}
	return 0;
}
