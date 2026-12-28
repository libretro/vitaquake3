/* This file is distributed under the terms of the GNU General Public License,
 * version 2 or later. */

/* The files in an installer made with Inno Setup (versions 5.2.5 to 5.x),
 * in one .exe, packed with LZMA or LZMA2 or stored. */

#ifndef INNO_H
#define INNO_H

#include <boolean.h>
#include <stdint.h>

typedef struct inno_s inno_t;

/* size bytes at a place, all of them or false */
typedef bool (*inno_read_t)(void *of, void *out, int64_t at, int64_t size);

/* NULL: it is none, or one that this cannot read */
inno_t *Inno_Open(inno_read_t read, void *of, int64_t size);
void Inno_Close(inno_t *inno);

/* The files, as they lie in it. Names are without "{app}\", '/' between */
int Inno_Count(const inno_t *inno);
const char *Inno_Name(const inno_t *inno, int i);
int64_t Inno_Size(const inno_t *inno, int i);

/* All of a file. They are packed as one, so to go through them in their order
 * is to unpack them once. (Programs may be changed for the packing's sake, and
 * are not changed back.) */
bool Inno_Extract(inno_t *inno, int i, uint8_t *out);

#endif
