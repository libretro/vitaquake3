/* Regression tests for the zone half of savestates (Z_StateWrite,
 * Z_StateCheck, Z_StateRestore), run against the real zone allocator.
 *
 * - A load brings back the game's blocks, allocated and with their contents,
 *   and drops game blocks allocated since, in both zones.
 * - TAG_SYSTEM blocks (file system, sound streams) are left as they are: one
 *   allocated since the save survives the load with its contents, one freed
 *   since stays free.
 * - A state whose game blocks would overlap a live system block is refused
 *   before anything is touched.
 * - The heap is consistent after every load and keeps allocating and
 *   freeing. */

#include "q_shared.h"
#include "qcommon.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void Com_InitSmallZoneMemory( void );
void Com_InitZoneMemory( void );
void Z_CheckHeap( void );

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static void fill(void *p, int len, int seed)
{
	int i;
	for (i = 0; i < len; i++)
		((byte *)p)[i] = (byte)(seed * 31 + i);
}

static int filled(const void *p, int len, int seed)
{
	int i;
	for (i = 0; i < len; i++)
		if (((const byte *)p)[i] != (byte)(seed * 31 + i))
			return 0;
	return 1;
}

static byte *save(ssStream_t *s)
{
	memset(s, 0, sizeof(*s));
	s->size = (size_t)-1;
	Z_StateWrite(s, qfalse);
	Z_StateWrite(s, qtrue);
	s->data = malloc(s->pos);
	s->size = s->pos;
	s->pos = 0;
	Z_StateWrite(s, qfalse);
	Z_StateWrite(s, qtrue);
	CHECK(!s->failed && s->pos == s->size, "writing the zones");
	return s->data;
}

static qboolean load(ssStream_t *s)
{
	s->pos = 0;
	s->failed = qfalse;
	if (!Z_StateCheck(s, qfalse) || !Z_StateCheck(s, qtrue) || s->pos != s->size)
		return qfalse;
	s->pos = 0;
	Z_StateRestore(s, qfalse);
	Z_StateRestore(s, qtrue);
	return !s->failed;
}

#define NG 8

int main(void)
{
	ssStream_t s;
	byte *game[NG], *sys[NG], *small[3], *late, *lateSys, *again;
	int sizes[NG] = { 40, 200, 1000, 64, 3000, 17, 500, 128 };
	int i, avail;

	Com_InitSmallZoneMemory();
	Com_InitZoneMemory();

	/* interleaved game and system blocks, with holes */
	for (i = 0; i < NG; i++) {
		game[i] = Z_Malloc(sizes[i]);
		fill(game[i], sizes[i], i);
		sys[i] = Z_SysMalloc(sizes[NG - 1 - i]);
		fill(sys[i], sizes[NG - 1 - i], 100 + i);
	}
	Z_Free(game[2]);
	Z_Free(sys[5]);
	for (i = 0; i < 3; i++) {
		small[i] = S_Malloc(24);
		fill(small[i], 24, 200 + i);
	}
	Z_CheckHeap();
	avail = Z_AvailableMemory();
	save(&s);

	/* play on: game blocks change, come and go; a system block goes and
	 * another arrives in its place */
	fill(game[1], sizes[1], 50);
	Z_Free(game[0]);
	late = Z_Malloc(700);
	fill(late, 700, 60);
	Z_Free(small[1]);
	fill(small[0], 24, 70);
	Z_Free(sys[3]);
	lateSys = Z_SysMalloc(sizes[NG - 1 - 3] / 2);	/* lands in sys[3]'s place */
	fill(lateSys, sizes[NG - 1 - 3] / 2, 80);

	CHECK(load(&s), "a state with system blocks changed since must load");
	Z_CheckHeap();
	for (i = 0; i < NG; i++) {
		if (i != 2)
			CHECK(filled(game[i], sizes[i], i), "game block %d restored", i);
		if (i != 3 && i != 5)
			CHECK(filled(sys[i], sizes[NG - 1 - i], 100 + i), "system block %d untouched", i);
	}
	for (i = 0; i < 3; i++)
		CHECK(filled(small[i], 24, 200 + i), "small block %d restored", i);
	CHECK(filled(lateSys, sizes[NG - 1 - 3] / 2, 80), "the new system block survives the load");
	/* game[0] and small[1] are allocated again: freeing them must work */
	Z_Free(game[0]);
	Z_Free(small[1]);
	Z_Free(lateSys);
	Z_Free(sys[0]);
	Z_CheckHeap();
	again = Z_Malloc(5000);
	fill(again, 5000, 90);
	Z_CheckHeap();
	Z_Free(again);

	/* a system block where the state has a game block: refused, untouched */
	{
		ssStream_t s2;
		byte *blocker, *before;

		save(&s2);
		/* game[4] and the free space before it: first fit spans both */
		Z_Free(game[4]);
		blocker = Z_SysMalloc(4000);
		fill(blocker, 4000, 120);
		before = malloc(4000);
		memcpy(before, blocker, 4000);
		avail = Z_AvailableMemory();
		CHECK(!load(&s2), "a state overlapping a live system block must be refused");
		CHECK(Z_AvailableMemory() == avail, "a refused load changes nothing");
		CHECK(!memcmp(before, blocker, 4000), "a refused load leaves the system block alone");
		Z_CheckHeap();
		Z_Free(blocker);
		free(before);
		free(s2.data);
	}

	/* the same state twice: the second load sees no change */
	{
		ssStream_t s3;
		byte *a, *b;

		save(&s3);
		a = Z_Malloc(321);
		fill(a, 321, 130);
		CHECK(load(&s3), "reloading a state");
		avail = Z_AvailableMemory();
		CHECK(load(&s3), "reloading the same state again");
		CHECK(Z_AvailableMemory() == avail, "loading twice is the same as once");
		b = Z_Malloc(321);
		CHECK(b == a, "allocation after a load picks up where the save left off");
		Z_Free(b);
		Z_CheckHeap();
		free(s3.data);
	}

	free(s.data);
	if (failures)
		printf("%d failures\n", failures);
	else
		printf("ok   zone savestates\n");
	return failures != 0;
}
