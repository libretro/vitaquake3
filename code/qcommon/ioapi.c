/* ioapi.c -- IO base function header for compress/uncompress .zip
   files using zlib + zip or unzip API

   Version 1.01e, February 12th, 2005

   Copyright (C) 1998-2005 Gilles Vollant
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ioapi.h"
#include "q_vfs.h"   /* route pk3/zip I/O through the libretro VFS (filestream_*) */



/* I've found an old Unix (a SunOS 4.1.3_U1) without all SEEK_* defined.... */

#ifndef SEEK_CUR
#define SEEK_CUR    1
#endif

#ifndef SEEK_END
#define SEEK_END    2
#endif

#ifndef SEEK_SET
#define SEEK_SET    0
#endif

void* ZCALLBACK fopen_file_func UNZ_OF((
   void* opaque,
   const char* filename,
   int mode));

unz_ulong ZCALLBACK fread_file_func UNZ_OF((
   void* opaque,
   void* stream,
   void* buf,
   unz_ulong size));

unz_ulong ZCALLBACK fwrite_file_func UNZ_OF((
   void* opaque,
   void* stream,
   const void* buf,
   unz_ulong size));

long ZCALLBACK ftell_file_func UNZ_OF((
   void* opaque,
   void* stream));

long ZCALLBACK fseek_file_func UNZ_OF((
   void* opaque,
   void* stream,
   unz_ulong offset,
   int origin));

int ZCALLBACK fclose_file_func UNZ_OF((
   void* opaque,
   void* stream));

int ZCALLBACK ferror_file_func UNZ_OF((
   void* opaque,
   void* stream));


void* ZCALLBACK fopen_file_func (opaque, filename, mode)
   void* opaque;
   const char* filename;
   int mode;
{
    Q_FILE* file = NULL;
    const char* mode_fopen = NULL;
    if ((mode & ZLIB_FILEFUNC_MODE_READWRITEFILTER)==ZLIB_FILEFUNC_MODE_READ)
        mode_fopen = "rb";
    else
    if (mode & ZLIB_FILEFUNC_MODE_EXISTING)
        mode_fopen = "r+b";
    else
    if (mode & ZLIB_FILEFUNC_MODE_CREATE)
        mode_fopen = "wb";

    if ((filename!=NULL) && (mode_fopen != NULL))
        file = Q_fopen(filename, mode_fopen);
    return file;
}


unz_ulong ZCALLBACK fread_file_func (opaque, stream, buf, size)
   void* opaque;
   void* stream;
   void* buf;
   unz_ulong size;
{
    unz_ulong ret;
    ret = (unz_ulong)Q_fread(buf, 1, (size_t)size, (Q_FILE *)stream);
    return ret;
}


unz_ulong ZCALLBACK fwrite_file_func (opaque, stream, buf, size)
   void* opaque;
   void* stream;
   const void* buf;
   unz_ulong size;
{
    unz_ulong ret;
    ret = (unz_ulong)Q_fwrite(buf, 1, (size_t)size, (Q_FILE *)stream);
    return ret;
}

long ZCALLBACK ftell_file_func (opaque, stream)
   void* opaque;
   void* stream;
{
    long ret;
    ret = Q_ftell((Q_FILE *)stream);
    return ret;
}

long ZCALLBACK fseek_file_func (opaque, stream, offset, origin)
   void* opaque;
   void* stream;
   unz_ulong offset;
   int origin;
{
    int fseek_origin=0;
    long ret;
    switch (origin)
    {
    case ZLIB_FILEFUNC_SEEK_CUR :
        fseek_origin = SEEK_CUR;
        break;
    case ZLIB_FILEFUNC_SEEK_END :
        fseek_origin = SEEK_END;
        break;
    case ZLIB_FILEFUNC_SEEK_SET :
        fseek_origin = SEEK_SET;
        break;
    default: return -1;
    }
    ret = 0;
    Q_fseek((Q_FILE *)stream, offset, fseek_origin);
    return ret;
}

int ZCALLBACK fclose_file_func (opaque, stream)
   void* opaque;
   void* stream;
{
    int ret;
    ret = Q_fclose((Q_FILE *)stream);
    return ret;
}

int ZCALLBACK ferror_file_func (opaque, stream)
   void* opaque;
   void* stream;
{
    int ret;
    ret = Q_ferror((Q_FILE *)stream);
    return ret;
}

void fill_fopen_filefunc (pzlib_filefunc_def)
  zlib_filefunc_def* pzlib_filefunc_def;
{
    pzlib_filefunc_def->zopen_file = fopen_file_func;
    pzlib_filefunc_def->zread_file = fread_file_func;
    pzlib_filefunc_def->zwrite_file = fwrite_file_func;
    pzlib_filefunc_def->ztell_file = ftell_file_func;
    pzlib_filefunc_def->zseek_file = fseek_file_func;
    pzlib_filefunc_def->zclose_file = fclose_file_func;
    pzlib_filefunc_def->zerror_file = ferror_file_func;
    pzlib_filefunc_def->opaque = NULL;
}
