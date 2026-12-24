/* wolf_core.h - the engine is in the core twice: as Quake III's, which the
 * frontend talks to, and as Return to Castle Wolfenstein's, whose libretro.c
 * is the same file compiled with WOLF, its functions named wolf_retro_*
 * (code/wolf/names.h). Content of the latter turns wolf_on, and each call is
 * passed on until it is unloaded. */
#ifndef WOLF_CORE_H
#define WOLF_CORE_H

#if defined(HAVE_WOLF) && !defined(WOLF)

void wolf_retro_init(void);
void wolf_retro_deinit(void);
void wolf_retro_set_environment(retro_environment_t cb);
void wolf_retro_set_video_refresh(retro_video_refresh_t cb);
void wolf_retro_set_audio_sample(retro_audio_sample_t cb);
void wolf_retro_set_audio_sample_batch(retro_audio_sample_batch_t cb);
void wolf_retro_set_input_poll(retro_input_poll_t cb);
void wolf_retro_set_input_state(retro_input_state_t cb);
void wolf_retro_set_controller_port_device(unsigned port, unsigned device);
void wolf_retro_get_system_av_info(struct retro_system_av_info *info);
bool wolf_retro_load_game(const struct retro_game_info *info);
void wolf_retro_unload_game(void);
void wolf_retro_reset(void);
void wolf_retro_run(void);
size_t wolf_retro_serialize_size(void);
bool wolf_retro_serialize(void *data, size_t size);
bool wolf_retro_unserialize(const void *data, size_t size);

static bool wolf_on;

#define WOLF_PASS(call) \
   do { \
      if (wolf_on) \
      { \
         wolf_retro_##call; \
         return; \
      } \
   } while (0)
#define WOLF_PASS_RETURN(call) \
   do { \
      if (wolf_on) \
         return wolf_retro_##call; \
   } while (0)

/* what the frontend sets goes to both, whenever it does so */
#define WOLF_SET(call)	wolf_retro_##call

/* Whether path is of the game's folder, "main" (the demo's is "demomain"), or
 * next to paks that only this game has. */
static bool wolf_content(const char *path)
{
   static const char *const paks[] = { "sp_pak1.pk3", "mp_pak0.pk3" };
   char dir[1024], folder[256], pak[1100];
   const char *base;
   size_t i;

   fill_pathname_basedir(dir, path, sizeof(dir));
   for (i = 0; i < sizeof(paks) / sizeof(paks[0]); i++)
   {
      fill_pathname_join_special(pak, dir, paks[i], sizeof(pak));
      if (filestream_exists(pak))
         return true;
   }
   i = strlen(dir);
   while (i > 0 && (dir[i - 1] == '/' || dir[i - 1] == '\\'))
      dir[--i] = '\0';
   base = path_basename_nocompression(dir);
   strlcpy(folder, base ? base : "", sizeof(folder));
   return !strcasecmp(folder, "main") || !strcasecmp(folder, "demomain");
}

#else
#define WOLF_PASS(call)
#define WOLF_PASS_RETURN(call)
#define WOLF_SET(call)
#endif

#endif
