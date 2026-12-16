// Nexus 3D libretro core - headless test harness.
//
// dlopen()s nexus3d_libretro.so, stands in for the frontend, loads a ROM set
// and runs N frames. Writes PPM screenshots at the listed frames and prints
// a hash of the frame every 60 frames (an unchanging hash is a hung or blank
// screen).
//
// Usage: test_nexus3d <core.so> <rom.zip> [frames=600] [shot_dir] [frame_list e.g. "60,300,600"]
//
// Copyright (C) 2026 Recalbox. GPLv2, see LICENSE.

#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../libretro/libretro.h"

static const uint32_t* gPixels;
static unsigned gWidth, gHeight;
static size_t gPitch;
static unsigned long gSamples;

static bool Environment(unsigned cmd, void* data)
{
  switch (cmd)
  {
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      return *(const enum retro_pixel_format*)data == RETRO_PIXEL_FORMAT_XRGB8888;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
      *(const char**)data = getenv("N3D_SAVEDIR");   // NULL: next to the ROM
      return *(const char**)data != NULL;
    default:
      return false;
  }
}

static void Video(const void* data, unsigned width, unsigned height, size_t pitch)
{
  gPixels = (const uint32_t*)data;
  gWidth = width;
  gHeight = height;
  gPitch = pitch;
}

static size_t AudioBatch(const int16_t* data, size_t frames) { (void)data; gSamples += frames; return frames; }
static void AudioSample(int16_t l, int16_t r) { (void)l; (void)r; }
static void InputPoll(void) {}
// N3D_PRESS="frame:port:id:len,...": hold RetroPad button id on port for len frames.
static unsigned gFrame;
static int16_t InputState(unsigned port, unsigned device, unsigned index, unsigned id)
{
  const char* p = getenv("N3D_PRESS");
  (void)device; (void)index;
  while (p != NULL && *p != 0)
  {
    unsigned f, pt, i, len;
    if (sscanf(p, "%u:%u:%u:%u", &f, &pt, &i, &len) == 4 && pt == port && i == id && gFrame >= f && gFrame < f + len)
      return 1;
    p = strchr(p, ',');
    if (p != NULL)
      p++;
  }
  return 0;
}

static uint64_t FrameHash(void)
{
  uint64_t h = 1469598103934665603ull;   // FNV-1a
  if (gPixels == NULL)
    return 0;
  for (unsigned y = 0; y < gHeight; y++)
  {
    const uint32_t* row = (const uint32_t*)((const uint8_t*)gPixels + y * gPitch);
    for (unsigned x = 0; x < gWidth; x++)
      h = (h ^ (row[x] & 0xffffff)) * 1099511628211ull;
  }
  return h;
}

static void WriteShot(const char* dir, unsigned frame)
{
  if (gPixels == NULL)
    return;
  char path[1024];
  snprintf(path, sizeof(path), "%s/frame_%05u.ppm", dir, frame);
  FILE* f = fopen(path, "wb");
  if (f == NULL)
  {
    perror(path);
    return;
  }
  fprintf(f, "P6\n%u %u\n255\n", gWidth, gHeight);
  for (unsigned y = 0; y < gHeight; y++)
  {
    const uint32_t* row = (const uint32_t*)((const uint8_t*)gPixels + y * gPitch);
    for (unsigned x = 0; x < gWidth; x++)
    {
      uint8_t rgb[3] = { (uint8_t)(row[x] >> 16), (uint8_t)(row[x] >> 8), (uint8_t)row[x] };
      fwrite(rgb, 1, 3, f);
    }
  }
  fclose(f);
  fprintf(stderr, "[TEST] wrote %s\n", path);
}

static bool InList(const char* list, unsigned frame)
{
  if (list == NULL)
    return false;
  for (const char* p = list; *p != 0;)
  {
    if ((unsigned)strtoul(p, NULL, 10) == frame)
      return true;
    p = strchr(p, ',');
    if (p == NULL)
      break;
    p++;
  }
  return false;
}

#define SYM(name) __typeof__(&name) p_##name = (__typeof__(&name))dlsym(lib, #name); if (p_##name == NULL) { fprintf(stderr, "[TEST] missing %s\n", #name); return 1; }

int main(int argc, char** argv)
{
  if (argc < 3)
  {
    fprintf(stderr, "usage: %s <core.so> <rom.zip> [frames] [shot_dir] [frame_list]\n", argv[0]);
    return 2;
  }
  unsigned const frames = argc > 3 ? (unsigned)atoi(argv[3]) : 600;
  const char* shotDir = argc > 4 ? argv[4] : NULL;
  const char* shotList = argc > 5 ? argv[5] : NULL;

  void* lib = dlopen(argv[1], RTLD_NOW);
  if (lib == NULL)
  {
    fprintf(stderr, "[TEST] dlopen: %s\n", dlerror());
    return 1;
  }
  SYM(retro_set_environment)
  SYM(retro_set_video_refresh)
  SYM(retro_set_audio_sample)
  SYM(retro_set_audio_sample_batch)
  SYM(retro_set_input_poll)
  SYM(retro_set_input_state)
  SYM(retro_init)
  SYM(retro_load_game)
  SYM(retro_run)
  SYM(retro_unload_game)
  SYM(retro_deinit)
  SYM(retro_serialize_size)
  SYM(retro_serialize)
  SYM(retro_unserialize)

  p_retro_set_environment(Environment);
  p_retro_set_video_refresh(Video);
  p_retro_set_audio_sample(AudioSample);
  p_retro_set_audio_sample_batch(AudioBatch);
  p_retro_set_input_poll(InputPoll);
  p_retro_set_input_state(InputState);
  p_retro_init();

  struct retro_game_info game = { argv[2], NULL, 0, NULL };
  if (!p_retro_load_game(&game))
  {
    fprintf(stderr, "[TEST] retro_load_game FAILED\n");
    return 1;
  }
  fprintf(stderr, "[TEST] retro_load_game OK\n");

  // N3D_SAVE_AT=<frame>, N3D_LOAD_AT=<frame>: a state saved after one frame, loaded after the other
  unsigned const saveAt = getenv("N3D_SAVE_AT") ? (unsigned)atoi(getenv("N3D_SAVE_AT")) : 0;
  unsigned const loadAt = getenv("N3D_LOAD_AT") ? (unsigned)atoi(getenv("N3D_LOAD_AT")) : 0;
  void* state = NULL;
  size_t stateSize = 0;
  for (unsigned frame = 1; frame <= frames; frame++)
  {
    gFrame = frame;
    p_retro_run();
    if (frame == saveAt)
    {
      stateSize = p_retro_serialize_size();
      state = malloc(stateSize);
      fprintf(stderr, "[TEST] save at %u: %s (%zu bytes)\n", frame, p_retro_serialize(state, stateSize) ? "OK" : "FAILED", stateSize);
    }
    if (frame == loadAt && state != NULL)
      fprintf(stderr, "[TEST] load at %u: %s\n", frame, p_retro_unserialize(state, stateSize) ? "OK" : "FAILED");
    if (frame % 60 == 0)
      fprintf(stderr, "[TEST] frame %u %ux%u hash %016llx audio %lu\n", frame, gWidth, gHeight, (unsigned long long)FrameHash(), gSamples);
    if (shotDir != NULL && (InList(shotList, frame) || (shotList == NULL && frame == frames)))
      WriteShot(shotDir, frame);
  }

  p_retro_unload_game();
  p_retro_deinit();
  return 0;
}
