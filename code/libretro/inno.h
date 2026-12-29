/* This file is distributed under the terms of the GNU General Public License,
 * version 2 or later. */

/* The files in an installer made with Inno Setup (versions 5.2.5 to 6.4),
 * packed with LZMA or LZMA2 or stored, in the .exe or in the slices beside it
 * ("setup-1.bin"). GOG's too, whose files are in parts. */

#ifndef INNO_H
#define INNO_H

#include <boolean.h>
#include <stdint.h>

typedef struct inno_s inno_t;

#define INNO_SLICES	64

typedef struct
{
	/* size bytes at a place, all of them or false. slice: -1 is the .exe,
	 * 0 the first of the others */
	bool (*read)(void *of, int slice, void *out, int64_t at, int64_t size);
	/* opens one of the others: how long it is, -1: it is not there */
	int64_t (*slice)(void *of, int slice);
	void *of;
} inno_in_t;

/* What is unpacked is given to this, in pieces. false: no more of it */
typedef bool (*inno_out_t)(void *of, const uint8_t *data, size_t size);

/* NULL: it is none, or one that this cannot read */
inno_t *Inno_Open(const inno_in_t *in, int64_t size);
void Inno_Close(inno_t *inno);

/* The files, as they lie in it. Names are without "{app}\", '/' between */
int Inno_Count(const inno_t *inno);
const char *Inno_Name(const inno_t *inno, int i);
int64_t Inno_Size(const inno_t *inno, int i);

/* All of a file. They are packed as one, so to go through them in their order
 * is to unpack them once. (Programs may be changed for the packing's sake, and
 * are not changed back.) */
bool Inno_Extract(inno_t *inno, int i, inno_out_t out, void *of);

#endif
