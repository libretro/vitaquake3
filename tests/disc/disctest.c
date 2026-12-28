/* disctest: disc.c by itself, on images that make_discs.py made.
 *
 *    disctest <their directory>            each has the files it is made of
 *    disctest <their directory> <image> n  n damaged ones of it are survived
 *
 * Each file is held against the same in a directory: read whole, in uneven
 * pieces, and from here and there in it. */

#include <retro_posix_source.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <streams/file_stream.h>

#include "disc.h"
#include "disc_games.h"
#ifndef _WIN32
#include <pthread.h>
#endif

#ifdef _MSC_VER
#define THREAD_LOCAL __declspec(thread)
#else
#define THREAD_LOCAL __thread
#endif

static int failed;
static char said[4096];

static void Log(enum retro_log_level level, const char *text, ...)
{
   va_list args;

   (void)level;
   va_start(args, text);
   vsnprintf(said, sizeof(said), text, args);
   va_end(args);
}

static unsigned Rand(void)
{
   static THREAD_LOCAL unsigned seed = 12345;

   seed = seed * 1103515245u + 12345u;
   return seed >> 8;
}

static void *Whole(const char *path, int64_t *size)
{
   void *data = NULL;

   *size = 0;
   return filestream_read_file(path, &data, size) ? data : NULL;
}

/* (a core that has DISC_APART puts the disc's files somewhere itself) */
static bool Mount(const char *path, const struct retro_vfs_interface_info *frontend, retro_log_printf_t log)
{
   if (!Disc_Mount(path, frontend, log))
      return false;
#ifdef DISC_APART
   {
      struct retro_vfs_interface_info info;

      info.required_interface_version = 7;
      info.iface = Disc_Files();
      filestream_vfs_init(&info);
      dirent_vfs_init(&info);
      path_vfs_init(&info);
   }
#endif
   return true;
}

static void Unmount(void)
{
#ifdef DISC_APART
   struct retro_vfs_interface_info info;

   info.required_interface_version = 0;
   info.iface = NULL;
   filestream_vfs_init(&info);
   dirent_vfs_init(&info);
   path_vfs_init(&info);
#endif
   Disc_Unmount();
}

/* The file on the disc is the one in the directory */
static bool Same(const char *disc, const char *real)
{
   int64_t want, got, n, at;
   uint8_t *a = (uint8_t *)Whole(real, &want), *b, piece[30000];
   RFILE *f = filestream_open(disc, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   bool ok = f && a && filestream_get_size(f) == want && path_get_size(disc) == want;
   int i;

   b = (uint8_t *)malloc((size_t)want + 1);
   if (ok)
      ok = filestream_read(f, b, want) == want && !memcmp(a, b, (size_t)want);
   if (ok)
      filestream_seek(f, 0, RETRO_VFS_SEEK_POSITION_START);
   for (at = 0; ok && at < want; at += got)
   {
      got = filestream_read(f, piece, 1 + Rand() % sizeof(piece));
      ok  = got > 0 && at + got <= want && !memcmp(a + at, piece, (size_t)got);
   }
   for (i = 0; ok && want && i < 200; i++)
   {
      at = Rand() % want;
      n  = 1 + Rand() % sizeof(piece);
      if (n > want - at)
         n = want - at;
      filestream_seek(f, at, RETRO_VFS_SEEK_POSITION_START);
      ok = filestream_read(f, piece, n) == n && !memcmp(a + at, piece, (size_t)n);
   }
   for (i = 0; ok && want && i < 200; i++)
   {
      at = Rand() % want;
      n  = 1 + Rand() % sizeof(piece);
      if (n > want - at)
         n = want - at;
      /* (-1: not of this one, it is packed or in raw sectors) */
      got = filestream_read_at(f, piece, n, at);
      ok  = got < 0 || (got == n && !memcmp(a + at, piece, (size_t)n));
   }
   if (ok)
   {
      const uint8_t *map = filestream_map(f, &n);

      ok = !map || (n == want && !memcmp(map, a, (size_t)n));
   }
   if (f)
      filestream_close(f);
   free(a);
   free(b);
   if (!ok)
      printf("   %s is not %s\n", disc, real);
   return ok;
}

/* ...and so for all that is in it. How many files; -1: not all are */
static int SameDirectory(const char *disc, const char *real)
{
   struct RDIR *d = retro_opendir(real);
   char a[2048], b[2048];
   int count = 0, n;

   while (d && count >= 0 && retro_readdir(d))
   {
      const char *name = retro_dirent_get_name(d);

      if (name[0] == '.')
         continue;
      snprintf(a, sizeof(a), "%s/%s", disc, name);
      snprintf(b, sizeof(b), "%s/%s", real, name);
      if (path_is_directory(b))
         n = path_is_directory(a) ? SameDirectory(a, b) : -1;
      else
         n = Same(a, b) ? 1 : -1;
      count = n < 0 ? -1 : count + n;
   }
   if (d)
      retro_closedir(d);
   return count;
}

/* How many files a directory is said to have */
static int Listed(const char *path)
{
   struct RDIR *d = retro_opendir(path);
   int n = 0;

   while (d && retro_readdir(d))
      if (retro_dirent_get_name(d)[0] != '.' && !retro_dirent_is_dir(d, path))
         n++;
   if (d)
      retro_closedir(d);
   return n;
}

static void Check(const char *what, bool ok)
{
   printf("%s %s\n", ok ? "ok  " : "FAIL", what);
   if (!ok)
   {
      printf("   %s", said);
      failed++;
   }
}

static void Images(const char *dir)
{
   char path[2048], real[2048], disc[2048], *text, *line, *next, *game, *pack;
   int64_t size;

   snprintf(path, sizeof(path), "%s/list.txt", dir);
   text = (char *)Whole(path, &size);
   for (line = text; line && *line; line = next)
   {
      bool ok;

      next = line + strcspn(line, "\r\n");
      while (*next == '\r' || *next == '\n')
         *next++ = 0;
      game = strchr(line, '\t');
      *game++ = 0;
      pack = strchr(game, '\t');
      *pack++ = 0;
      snprintf(path, sizeof(path), "%s/%s", dir, line);
      snprintf(real, sizeof(real), "%s/as/%s", dir, game);
      said[0] = 0;
      ok = Disc_IsImage(path) && Mount(path, NULL, Log);
      if (*pack == '-')
      {
         snprintf(disc, sizeof(disc), "%s: is refused", line);
         Check(disc, !ok && said[0]);
         continue;
      }
      if (ok)
      {
         snprintf(disc, sizeof(disc), DISC_ROOT "/%s", pack);
         ok = !strncmp(Disc_Pack(), disc, strlen(disc)) && Disc_Pack()[strlen(disc)] == '/' && SameDirectory(DISC_ROOT, real) > 0;
         strlcat(real, disc + sizeof(DISC_ROOT) - 1, sizeof(real));
         ok = ok && Listed(disc) == Listed(real);
         Unmount();
      }
      Check(line, ok);
   }
   free(text);
}

/* What lies beside a disc, and what is written */
/* an installer is unpacked once */
static void Kept(const char *dir)
{
   char path[2048], keep[2048], name[2048];
   void *data;
   int64_t size = 0;
   bool ok;

   snprintf(path, sizeof(path), "%s/setup.exe", dir);
   snprintf(keep, sizeof(keep), "%s/keep", dir);
   path_mkdir(keep);
   Disc_SetKeep(keep);
   snprintf(name, sizeof(name), "%s/as/pack", dir);
   ok = Mount(path, NULL, Log) && SameDirectory(DISC_ROOT, name) > 0;
   snprintf(name, sizeof(name), "%s/setup/%s", keep, Disc_Pack() + sizeof(DISC_ROOT));
   Unmount();
   Check("what is in an installer is kept", ok && path_get_size(name) > 0);
   data = Whole(name, &size);
   if (data && size)
      ((char *)data)[size - 1] ^= 1;
   filestream_write_file(name, data, size);
   ok = data && Mount(path, NULL, Log);
   if (ok)
   {
      int64_t now = 0;
      void *again = Whole(Disc_Pack(), &now);

      ok = again && now == size && !memcmp(again, data, (size_t)size);
      free(again);
      Unmount();
   }
   Check("...and read from there", ok);
   filestream_write_file(name, "cut", 3);
   snprintf(name, sizeof(name), "%s/as/pack", dir);
   ok = Mount(path, NULL, Log) && SameDirectory(DISC_ROOT, name) > 0;
   Unmount();
   Check("...or unpacked again, if it is not all there", ok);
   snprintf(keep, sizeof(keep), "%s/setup.exe", dir);
   Disc_SetKeep(keep);
   ok = Mount(path, NULL, Log) && SameDirectory(DISC_ROOT, name) > 0;
   Unmount();
   Check("...or from memory, where it cannot be written", ok);
   Disc_SetKeep(NULL);
   free(data);
}

static void Beside(const char *dir)
{
   char path[2048], home[2048], disc[256], first[256];
   const char *game = disc_games[disc_games[0].with ? 1 : 0].dir;
   void *data;
   int64_t size = 0;
   bool ok;

   snprintf(path, sizeof(path), "%s/two.iso", dir);
   snprintf(home, sizeof(home), "%s/home", dir);
   path_mkdir(home);
   ok = Mount(path, NULL, Log);
   Disc_SetHome(home);
   snprintf(disc, sizeof(disc), DISC_ROOT "/%s/a.txt", game);
   ok = ok && filestream_write_file(disc, "written", 7) && path_get_size(disc) == 7;
   ok = ok && filestream_write_file(DISC_ROOT "/top.dat", "top", 3) && path_get_size(DISC_ROOT "/top.dat") == 3;
   snprintf(disc, sizeof(disc), DISC_ROOT "/%s/save", game);
   ok = ok && path_mkdir(disc) && path_mkdir(disc);
   strlcpy(first, Disc_Pack(), sizeof(first));
   Unmount();
   snprintf(home, sizeof(home), "%s/home/a.txt", dir);
   data = Whole(home, &size);
   Check("what the game writes is written to its directory", ok && size == 7 && !memcmp(data, "written", 7));
   free(data);
   snprintf(home, sizeof(home), "%s/home/save", dir);
   Check("...and so are its directories", path_is_directory(home));
   Check("a disc that was taken out is gone", !path_is_valid(first));

   snprintf(home, sizeof(home), "%s/%s", dir, game);
   path_mkdir(home);
   snprintf(home, sizeof(home), "%s/%s", dir, first + sizeof(DISC_ROOT));
   filestream_write_file(home, "newer", 5);
   ok = Mount(path, NULL, Log);
   data = Whole(first, &size);
   Check("a file beside the disc goes before its own", ok && size == 5 && !memcmp(data, "newer", 5));
   free(data);
   snprintf(disc, sizeof(disc), DISC_ROOT "/%s/players/grunt.txt", game);
   Check("...and the others are the disc's", path_get_size(disc) > 0);
   Unmount();
   filestream_delete(home);

   /* a file that was open before is not the disc's */
   {
      RFILE *f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      char mark[6];

      ok = f && Mount(path, NULL, Log) && filestream_seek(f, 16 * 2048, RETRO_VFS_SEEK_POSITION_START) == 0
         && filestream_read(f, mark, 6) == 6 && !memcmp(mark, "\1CD001", 6);
      if (f)
         filestream_close(f);
      Unmount();
      Check("a file opened before the disc is as it was", ok);
   }
}

#ifndef _WIN32
static const char *thread_real;
static void *Thread(void *at)
{
   char real[2048];
   int i;

   snprintf(real, sizeof(real), "%s", thread_real);
   for (i = 0; i < 3; i++)
      if (SameDirectory(DISC_ROOT, real) <= 0)
         *(int *)at = 1;
   return NULL;
}

/* Several threads read at once, each with files of its own */
static void Threads(const char *dir, const char *image, const char *as)
{
   char path[2048], real[2048], what[2048];
   pthread_t t[3];
   int bad[3] = { 0, 0, 0 }, i;

   snprintf(path, sizeof(path), "%s/%s", dir, image);
   snprintf(real, sizeof(real), "%s/as/%s", dir, as);
   snprintf(what, sizeof(what), "%s: three threads", image);
   thread_real = real;
   if (!Mount(path, NULL, Log))
      bad[0] = 1;
   else
   {
      for (i = 0; i < 3; i++)
         pthread_create(&t[i], NULL, Thread, &bad[i]);
      for (i = 0; i < 3; i++)
         pthread_join(t[i], NULL);
      Unmount();
   }
   Check(what, !bad[0] && !bad[1] && !bad[2]);
}
#endif

/* All that can be read is */
static void Read_All(const char *path)
{
   struct RDIR *d = retro_opendir(path);
   char name[2048];
   uint8_t piece[4096];
   int n = 0;

   while (d && n++ < 200 && retro_readdir(d))
   {
      snprintf(name, sizeof(name), "%s/%s", path, retro_dirent_get_name(d));
      if (!retro_dirent_is_dir(d, path))
      {
         RFILE *f = filestream_open(name, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
         int64_t size = f ? filestream_get_size(f) : 0, at;

         for (at = 0; at < size; at += size / 8 + 1)
         {
            filestream_seek(f, at, RETRO_VFS_SEEK_POSITION_START);
            filestream_read(f, piece, sizeof(piece));
         }
         if (f)
            filestream_close(f);
      }
   }
   if (d)
      retro_closedir(d);
}

static void Damaged(const char *dir, const char *image, int count)
{
   static const unsigned extremes[] = { 0, 0xffffffffu, 0x7fffffffu, 0x80000000u, 0x10000u, 0xffffu };
   char path[2048], hurt[2048];
   int64_t size;
   uint8_t *good, *bad;
   int i, k, mounted = 0;

   snprintf(path, sizeof(path), "%s/%s", dir, image);
   snprintf(hurt, sizeof(hurt), "%s/hurt%s", dir, strrchr(image, '.'));
   /* (the first of some volumes, with the others beside it as they are) */
   if (strstr(image, ".part1."))
   {
      snprintf(hurt, sizeof(hurt), "%s/hurt.part1.rar", dir);
      for (i = 2; i < 100; i++)
      {
         void *other;

         snprintf(path, sizeof(path), "%s/%.*s.part%d.rar", dir, (int)strcspn(image, "."), image, i);
         if (!(other = Whole(path, &size)))
            break;
         snprintf(path, sizeof(path), "%s/hurt.part%d.rar", dir, i);
         filestream_write_file(path, other, size);
         free(other);
      }
      snprintf(path, sizeof(path), "%s/%s", dir, image);
   }
   good = (uint8_t *)Whole(path, &size);
   bad  = (uint8_t *)malloc((size_t)size);
   for (i = 0; i < count; i++)
   {
      int64_t n = size, at;

      memcpy(bad, good, (size_t)size);
      if (i % 8 == 7)
         n = Rand() % size;
      for (k = 1 + Rand() % 6; k > 0; k--)
      {
         /* (what tells of the others lies at the beginning, or at the end) */
         at = Rand() % 3 == 0 ? Rand() % size : Rand() & 1 ? Rand() % (size < 65536 ? size : 65536)
            : size - 1 - Rand() % (size < 8192 ? size : 8192);
         if (Rand() & 1)
            bad[at] = (uint8_t)Rand();
         else if (at + 4 <= size)
         {
            const unsigned v = extremes[Rand() % 6];
            bad[at]     = (uint8_t)v;
            bad[at + 1] = (uint8_t)(v >> 8);
            bad[at + 2] = (uint8_t)(v >> 16);
            bad[at + 3] = (uint8_t)(v >> 24);
         }
      }
      filestream_write_file(hurt, bad, n);
      if (Mount(hurt, NULL, Log))
      {
         char games[64];

         mounted++;
         strlcpy(games, Disc_Pack(), sizeof(games));
         path_basedir(games);
         Read_All(games);
         Unmount();
      }
   }
   filestream_delete(hurt);
   free(good);
   free(bad);
   printf("ok   %s: %d damaged ones, %d of them with a game still\n", image, count, mounted);
}

int main(int argc, char **argv)
{
   if (argc > 3)
      Damaged(argv[1], argv[2], atoi(argv[3]));
   else
   {
      Images(argv[1]);
      Beside(argv[1]);
      Kept(argv[1]);
#ifndef _WIN32
      Threads(argv[1], "music.cue", "cd");
      Threads(argv[1], "cab.bin", "pack");
      Threads(argv[1], "disc.zip", "pack");
      Threads(argv[1], "set_1.iso", "set");
      Threads(argv[1], "dir.7z", "pack");
#endif
   }
   printf(failed ? "disctest: %d FAILED\n" : "disctest: all passed\n", failed);
   return failed != 0;
}
