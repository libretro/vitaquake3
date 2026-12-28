/* wolf_core.h - whether content is Return to Castle Wolfenstein's (com_wolf) */
#ifndef WOLF_CORE_H
#define WOLF_CORE_H

/* Whether the pak at path has files that only this game's do: its directory is
 * read, at the end of the zip, and nothing else. */
static bool wolf_pak(const char *path)
{
   static const char *const wolf_files[] = {
      "scripts/clipboard.shader", "text/EnglishUSA/", "models/players/infantryss/",
      "models/players/bj2/"
   };
   uint8_t *zip_tail = NULL, *zip_dir = NULL;
   int64_t zip_size, tail_size, at;
   bool found        = false;
   RFILE *zip        = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);

   if (!zip)
      return false;
   zip_size  = filestream_get_size(zip);
   tail_size = zip_size < 22 + 0xffff ? zip_size : 22 + 0xffff;
   if (tail_size < 22 || !(zip_tail = (uint8_t*)malloc((size_t)tail_size)))
      goto end;
   if (     filestream_seek(zip, zip_size - tail_size, RETRO_VFS_SEEK_POSITION_START) < 0
         || filestream_read(zip, zip_tail, tail_size) != tail_size)
      goto end;
   for (at = tail_size - 22; at >= 0; at--)
   {
      const uint8_t *e = zip_tail + at;
      uint32_t dir_size, dir_start, pos;

      if (memcmp(e, "PK\5\6", 4))
         continue;
      dir_size  = e[12] | e[13] << 8 | e[14] << 16 | (uint32_t)e[15] << 24;
      dir_start = e[16] | e[17] << 8 | e[18] << 16 | (uint32_t)e[19] << 24;
      if (     (int64_t)dir_start + dir_size > zip_size || !dir_size
            || !(zip_dir = (uint8_t*)malloc(dir_size))
            || filestream_seek(zip, dir_start, RETRO_VFS_SEEK_POSITION_START) < 0
            || filestream_read(zip, zip_dir, dir_size) != (int64_t)dir_size)
         break;
      for (pos = 0; !found && dir_size - pos >= 46; )
      {
         const uint8_t *f  = zip_dir + pos;
         uint32_t name_len = f[28] | f[29] << 8;
         uint32_t len      = 46 + name_len + (f[30] | f[31] << 8) + (f[32] | f[33] << 8);
         size_t i;

         if (memcmp(f, "PK\1\2", 4) || len > dir_size - pos)
            break;
         for (i = 0; i < sizeof(wolf_files) / sizeof(wolf_files[0]); i++)
         {
            size_t n = strlen(wolf_files[i]);
            if (name_len >= n && !strncasecmp((const char*)f + 46, wolf_files[i], n))
               found = true;
         }
         pos += len;
      }
      break;
   }
end:
   free(zip_dir);
   free(zip_tail);
   filestream_close(zip);
   return found;
}

/* Whether path is this game's: in its folder, "main" (the demo's is
 * "demomain"), or next to paks that only it has; in a folder of another name,
 * by what is in the pak. */
static bool wolf_content(const char *path)
{
   static const char *const paks[]    = { "sp_pak1.pk3", "mp_pak0.pk3" };
   /* what the others need theirs to be called */
   static const char *const folders[] = {
      "baseq3", "missionpack", "baseoa", "baseq3r", "q3ut4", "baseEF", "wop", "smokinguns"
   };
   char dir[1024], folder[256], pak[1100];
   const char *base;
   size_t i;

   fill_pathname_basedir(dir, path, sizeof(dir));
   i = strlen(dir);
   while (i > 0 && (dir[i - 1] == '/' || dir[i - 1] == '\\'))
      dir[--i] = '\0';
   base = path_basename_nocompression(dir);
   strlcpy(folder, base ? base : "", sizeof(folder));
   for (i = 0; i < sizeof(folders) / sizeof(folders[0]); i++)
      if (!strcasecmp(folder, folders[i]))
         return false;
   if (!strcasecmp(folder, "main") || !strcasecmp(folder, "demomain"))
      return true;
   for (i = 0; i < sizeof(paks) / sizeof(paks[0]); i++)
   {
      fill_pathname_join_special(pak, dir, paks[i], sizeof(pak));
      if (filestream_exists(pak))
         return true;
   }
   return wolf_pak(path);
}

#endif
