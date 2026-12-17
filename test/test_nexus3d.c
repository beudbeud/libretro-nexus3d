// Nexus 3D libretro core - headless test harness.
//
// dlopen()s nexus3d_libretro.so, stands in for the frontend, loads a ROM set
// and runs N frames. Writes PPM screenshots at the listed frames and prints
// a hash of the frame every 60 frames (an unchanging hash is a hung or blank
// screen).
//
// Usage: test_nexus3d <core.so> <rom.zip> [frames=600] [shot_dir] [frame_list e.g. "60,300,600"]
//
// N3D_TEST_GL=1: a surfaceless EGL context (Mesa, no display) stands in for the
// frontend's and the core renders on the GPU; N3D_TEST_GLES=1 asks for GLES 3.0
// instead of GL 3.3 core (the Pi's path). The frame is read back for the hash
// every 60 frames and the shots; N3D_TEST_READBACK=shots reads it back for the
// shots only, as a frontend would (the hash lines then show the last shot).
//
// Copyright (C) 2026 Recalbox. GPLv2, see LICENSE.

#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include "../libretro/libretro.h"

static const uint32_t* gPixels;
static unsigned gWidth, gHeight;
static size_t gPitch;
static unsigned long gSamples;

static int gGlWanted, gGlReady, gReadbackDue;
static struct retro_hw_render_callback gGlCb;
static unsigned gGlFbo, gGlColor;
static uint32_t* gGlReadback;
static void* gEglLib;
static void* (*pEglGetProcAddress)(const char*);
static void* GlSym(const char* name)
{
  void* p = pEglGetProcAddress ? pEglGetProcAddress(name) : NULL;
  if (p == NULL && gEglLib != NULL) p = dlsym(gEglLib, name);
  return p;
}
static uintptr_t GlGetCurrentFramebuffer(void) { return (uintptr_t)gGlFbo; }
static retro_proc_address_t GlGetProcAddress(const char* sym) { return (retro_proc_address_t)GlSym(sym); }

static int GlHostInit(unsigned width, unsigned height)
{
  typedef void* EGLDisplay_; typedef void* EGLConfig_; typedef void* EGLContext_;
  gEglLib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_GLOBAL);
  if (gEglLib == NULL) { fprintf(stderr, "[TEST/GL] no libEGL\n"); return 0; }
  pEglGetProcAddress = (void* (*)(const char*))dlsym(gEglLib, "eglGetProcAddress");
  EGLDisplay_ (*GetPlatformDisplayEXT)(unsigned, void*, const int*) = (EGLDisplay_(*)(unsigned, void*, const int*))GlSym("eglGetPlatformDisplayEXT");
  unsigned (*Initialize)(EGLDisplay_, int*, int*) = (unsigned(*)(EGLDisplay_, int*, int*))GlSym("eglInitialize");
  unsigned (*ChooseConfig)(EGLDisplay_, const int*, EGLConfig_*, int, int*) = (unsigned(*)(EGLDisplay_, const int*, EGLConfig_*, int, int*))GlSym("eglChooseConfig");
  unsigned (*BindAPI)(unsigned) = (unsigned(*)(unsigned))GlSym("eglBindAPI");
  EGLContext_ (*CreateContext)(EGLDisplay_, EGLConfig_, EGLContext_, const int*) = (EGLContext_(*)(EGLDisplay_, EGLConfig_, EGLContext_, const int*))GlSym("eglCreateContext");
  unsigned (*MakeCurrent)(EGLDisplay_, void*, void*, EGLContext_) = (unsigned(*)(EGLDisplay_, void*, void*, EGLContext_))GlSym("eglMakeCurrent");
  if (!GetPlatformDisplayEXT || !Initialize || !ChooseConfig || !BindAPI || !CreateContext || !MakeCurrent) { fprintf(stderr, "[TEST/GL] missing EGL entrypoints\n"); return 0; }
  EGLDisplay_ dpy = GetPlatformDisplayEXT(0x31DD /*EGL_PLATFORM_SURFACELESS_MESA*/, NULL, NULL);
  if (dpy == NULL || !Initialize(dpy, NULL, NULL)) { fprintf(stderr, "[TEST/GL] no surfaceless display\n"); return 0; }
  int const gles = getenv("N3D_TEST_GLES") != NULL;
  if (!BindAPI(gles ? 0x30A0 /*ES*/ : 0x30A2 /*GL*/)) { fprintf(stderr, "[TEST/GL] BindAPI failed\n"); return 0; }
  EGLConfig_ cfg = NULL; int n = 0;
  static const int cfgGl[] = { 0x3040, 0x0008, 0x3033, 0, 0x3038 };
  static const int cfgGles[] = { 0x3040, 0x0040, 0x3033, 0, 0x3038 };
  if (!ChooseConfig(dpy, gles ? cfgGles : cfgGl, &cfg, 1, &n) || n < 1) cfg = NULL;
  static const int ctxGl[] = { 0x3098, 3, 0x30FB, 3, 0x30FD, 1, 0x3038 };
  static const int ctxGles[] = { 0x3098, 3, 0x30FB, 0, 0x3038 };
  EGLContext_ ctx = CreateContext(dpy, cfg, NULL, gles ? ctxGles : ctxGl);
  if (ctx == NULL && cfg != NULL) ctx = CreateContext(dpy, NULL, NULL, gles ? ctxGles : ctxGl);
  if (ctx == NULL || !MakeCurrent(dpy, NULL, NULL, ctx)) { fprintf(stderr, "[TEST/GL] no %s context\n", gles ? "GLES 3.0" : "GL 3.3 core"); return 0; }
  void (*GenFramebuffers)(int, unsigned*) = (void(*)(int, unsigned*))GlSym("glGenFramebuffers");
  void (*BindFramebuffer)(unsigned, unsigned) = (void(*)(unsigned, unsigned))GlSym("glBindFramebuffer");
  void (*GenRenderbuffers)(int, unsigned*) = (void(*)(int, unsigned*))GlSym("glGenRenderbuffers");
  void (*BindRenderbuffer)(unsigned, unsigned) = (void(*)(unsigned, unsigned))GlSym("glBindRenderbuffer");
  void (*RenderbufferStorage)(unsigned, unsigned, int, int) = (void(*)(unsigned, unsigned, int, int))GlSym("glRenderbufferStorage");
  void (*FramebufferRenderbuffer)(unsigned, unsigned, unsigned, unsigned) = (void(*)(unsigned, unsigned, unsigned, unsigned))GlSym("glFramebufferRenderbuffer");
  unsigned (*CheckFramebufferStatus)(unsigned) = (unsigned(*)(unsigned))GlSym("glCheckFramebufferStatus");
  const unsigned char* (*GetString)(unsigned) = (const unsigned char* (*)(unsigned))GlSym("glGetString");
  if (!GenFramebuffers || !BindFramebuffer || !GenRenderbuffers || !BindRenderbuffer || !RenderbufferStorage || !FramebufferRenderbuffer || !CheckFramebufferStatus) return 0;
  GenFramebuffers(1, &gGlFbo);
  BindFramebuffer(0x8D40, gGlFbo);
  GenRenderbuffers(1, &gGlColor);
  BindRenderbuffer(0x8D41, gGlColor);
  RenderbufferStorage(0x8D41, 0x8058 /*RGBA8*/, (int)width, (int)height);
  FramebufferRenderbuffer(0x8D40, 0x8CE0, 0x8D41, gGlColor);
  if (CheckFramebufferStatus(0x8D40) != 0x8CD5) { fprintf(stderr, "[TEST/GL] FBO incomplete\n"); return 0; }
  gGlReadback = malloc((size_t)width * height * 4);
  gGlReady = 1;
  fprintf(stderr, "[TEST/GL] %s surfaceless context ready: %s\n", gles ? "GLES 3.0" : "GL 3.3 core", GetString ? (const char*)GetString(0x1F01) : "?");
  return 1;
}

static unsigned gFrame;

static bool Environment(unsigned cmd, void* data)
{
  switch (cmd)
  {
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      return *(const enum retro_pixel_format*)data == RETRO_PIXEL_FORMAT_XRGB8888;
    case RETRO_ENVIRONMENT_GET_VARIABLE:
    {
      struct retro_variable* var = data;
      // N3D_TEST_MUSIC=<frame>:<value>[,...]: the music option from each of these frames on
      if (strcmp(var->key, "n3d_music") == 0)
      {
        static char value[32];
        value[0] = 0;
        for (const char* p = getenv("N3D_TEST_MUSIC"); p != NULL && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : NULL)
        {
          unsigned from;
          char v[32];
          if (sscanf(p, "%u:%31[^,]", &from, v) == 2 && gFrame >= from)
            strcpy(value, v);
        }
        var->value = value;
        return value[0] != 0;
      }
      if (strcmp(var->key, "n3d_renderer") != 0) return false;
      var->value = gGlWanted ? "hardware" : "software";
      return true;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
      *(bool*)data = getenv("N3D_TEST_MUSIC") != NULL;
      return true;
    case RETRO_ENVIRONMENT_SET_HW_RENDER:
    {
      struct retro_hw_render_callback* cb = data;
      if (!gGlWanted || cb->context_type != (getenv("N3D_TEST_GLES") ? RETRO_HW_CONTEXT_OPENGLES3 : RETRO_HW_CONTEXT_OPENGL_CORE)) return false;
      cb->get_current_framebuffer = GlGetCurrentFramebuffer;
      cb->get_proc_address = GlGetProcAddress;
      gGlCb = *cb;
      return true;
    }
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
      *(const char**)data = getenv("N3D_SAVEDIR");   // NULL: next to the ROM
      return *(const char**)data != NULL;
    default:
      return false;
  }
}

static void Video(const void* data, unsigned width, unsigned height, size_t pitch)
{
  if (data == NULL)
    return;   // the last frame again
  if (data == RETRO_HW_FRAME_BUFFER_VALID)
  {
    // the hardware frame, read back top-down as XRGB8888
    if (!gGlReady || !gReadbackDue) return;
    static void (*BindFramebuffer)(unsigned, unsigned);
    static void (*ReadPixels)(int, int, int, int, unsigned, unsigned, void*);
    if (ReadPixels == NULL)
    {
      BindFramebuffer = (void(*)(unsigned, unsigned))GlSym("glBindFramebuffer");
      ReadPixels = (void(*)(int, int, int, int, unsigned, unsigned, void*))GlSym("glReadPixels");
      if (BindFramebuffer == NULL || ReadPixels == NULL) return;
    }
    BindFramebuffer(0x8D40, gGlFbo);
    ReadPixels(0, 0, (int)width, (int)height, 0x1908 /*RGBA*/, 0x1401, gGlReadback);
    for (size_t i = 0; i < (size_t)width * height; i++)
    {
      uint32_t const v = gGlReadback[i];
      gGlReadback[i] = 0xff000000u | ((v & 0xff) << 16) | (v & 0xff00) | ((v >> 16) & 0xff);
    }
    gPixels = gGlReadback;
    gWidth = width;
    gHeight = height;
    gPitch = (size_t)width * 4;
    return;
  }
  // A copy, as a frontend makes: the core draws its next frame into the same
  // buffer as soon as retro_run returns.
  static uint32_t* copy;
  static size_t copySize;
  if (copySize < height * pitch)
  {
    free(copy);
    copySize = height * pitch;
    copy = malloc(copySize);
  }
  memcpy(copy, data, height * pitch);
  gPixels = copy;
  gWidth = width;
  gHeight = height;
  gPitch = pitch;
}

// N3D_WAV=<file>: the audio as a 16-bit stereo WAV. The RMS of the last 60 frames is printed with the hash.
static FILE* gWav;
static double gSquares;
static unsigned long gWindow;
static size_t AudioBatch(const int16_t* data, size_t frames)
{
  gSamples += frames;
  gWindow += frames;
  for (size_t i = 0; i < frames * 2; i++)
    gSquares += (double)data[i] * data[i];
  if (gWav != NULL)
    fwrite(data, 4, frames, gWav);
  return frames;
}

static void WavHeader(FILE* f, unsigned rate, uint32_t bytes)
{
  uint32_t const h[11] = { 0x46464952, 36 + bytes, 0x45564157, 0x20746d66, 16, 0x00020001, rate, rate * 4, 0x00100004, 0x61746164, bytes };
  fseek(f, 0, SEEK_SET);
  fwrite(h, 4, 11, f);
}
static void AudioSample(int16_t l, int16_t r) { (void)l; (void)r; }
static void InputPoll(void) {}
// N3D_PRESS="frame:port:id:len,...": hold RetroPad button id on port for len frames.
static int16_t InputState(unsigned port, unsigned device, unsigned index, unsigned id)
{
  // parsed once: long scripts would otherwise cost a scan per button per frame
  static unsigned (*presses)[4];
  static size_t count;
  static int parsed;
  (void)device; (void)index;
  if (!parsed)
  {
    parsed = 1;
    const char* p = getenv("N3D_PRESS");
    for (size_t pass = 0; pass < 2; pass++)
    {
      size_t n = 0;
      for (const char* q = p; q != NULL && *q != 0;)
      {
        unsigned f, pt, i, len;
        if (sscanf(q, "%u:%u:%u:%u", &f, &pt, &i, &len) == 4)
        {
          if (pass == 1)
          {
            presses[n][0] = f; presses[n][1] = pt; presses[n][2] = i; presses[n][3] = len;
          }
          n++;
        }
        q = strchr(q, ',');
        if (q != NULL)
          q++;
      }
      if (pass == 0)
        presses = malloc((n + 1) * sizeof(*presses));
      count = n;
    }
  }
  for (size_t n = 0; n < count; n++)
    if (presses[n][1] == port && presses[n][2] == id && gFrame >= presses[n][0] && gFrame < presses[n][0] + presses[n][3])
      return 1;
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
  SYM(retro_get_system_av_info)
  SYM(retro_serialize)
  SYM(retro_unserialize)

  setenv("N3D_RTC", "20260101120000", 0);   // the game reads the clock: same date for every run
  gGlWanted = getenv("N3D_TEST_GL") != NULL;
  int const readbackShotsOnly = getenv("N3D_TEST_READBACK") != NULL && strcmp(getenv("N3D_TEST_READBACK"), "shots") == 0;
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
  if (gGlWanted)
  {
    if (gGlCb.context_reset == NULL)
      fprintf(stderr, "[TEST/GL] the core did not ask for a GL context\n");
    else if (GlHostInit(640, 480))
      gGlCb.context_reset();
  }
  struct retro_system_av_info av;
  p_retro_get_system_av_info(&av);
  if (getenv("N3D_WAV") != NULL && (gWav = fopen(getenv("N3D_WAV"), "wb")) != NULL)
    WavHeader(gWav, (unsigned)av.timing.sample_rate, 0);

  // N3D_SAVE_AT=<frame>, N3D_LOAD_AT=<frame>: a state saved after one frame, loaded after the other
  // N3D_STATE=<file>: the state saved goes there too; without a save, the one loaded comes from there
  unsigned const saveAt = getenv("N3D_SAVE_AT") ? (unsigned)atoi(getenv("N3D_SAVE_AT")) : 0;
  unsigned const loadAt = getenv("N3D_LOAD_AT") ? (unsigned)atoi(getenv("N3D_LOAD_AT")) : 0;
  FILE* const frameLog = getenv("N3D_FRAMELOG") ? fopen(getenv("N3D_FRAMELOG"), "w") : NULL;
  void* state = NULL;
  size_t stateSize = 0;
  struct timespec t0;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  for (unsigned frame = 1; frame <= frames; frame++)
  {
    gFrame = frame;
    bool const shotDue = shotDir != NULL && (InList(shotList, frame) || (shotList == NULL && frame == frames));
    gReadbackDue = shotDue || (!readbackShotsOnly && (frame % 60 == 0 || frameLog != NULL));
    struct timespec r0, r1;
    clock_gettime(CLOCK_MONOTONIC, &r0);
    p_retro_run();
    clock_gettime(CLOCK_MONOTONIC, &r1);
    // N3D_FRAMELOG=<file>: "frame ms hash" every frame (the hash of the last frame read back)
    if (frameLog != NULL)
      fprintf(frameLog, "%u %.3f %016llx\n", frame, (double)(r1.tv_sec - r0.tv_sec) * 1e3 + (double)(r1.tv_nsec - r0.tv_nsec) * 1e-6,
              (unsigned long long)FrameHash());
    struct timespec s0, s1;
    clock_gettime(CLOCK_MONOTONIC, &s0);
    if (frame == saveAt)
    {
      stateSize = p_retro_serialize_size();
      state = malloc(stateSize);
      bool const ok = p_retro_serialize(state, stateSize);
      clock_gettime(CLOCK_MONOTONIC, &s1);
      fprintf(stderr, "[TEST] save at %u: %s (%zu bytes, %.0f ms)\n", frame, ok ? "OK" : "FAILED", stateSize, (double)(s1.tv_sec - s0.tv_sec) * 1e3 + (double)(s1.tv_nsec - s0.tv_nsec) * 1e-6);
      FILE* const f = getenv("N3D_STATE") ? fopen(getenv("N3D_STATE"), "wb") : NULL;
      if (f != NULL)
      {
        fwrite(state, 1, stateSize, f);
        fclose(f);
      }
    }
    FILE* const stateFile = frame == loadAt && state == NULL && getenv("N3D_STATE") ? fopen(getenv("N3D_STATE"), "rb") : NULL;
    if (stateFile != NULL)
    {
      stateSize = p_retro_serialize_size();
      state = calloc(1, stateSize);
      if (fread(state, 1, stateSize, stateFile) != stateSize)
        fprintf(stderr, "[TEST] short state file\n");
      fclose(stateFile);
    }
    if (frame == loadAt && state != NULL)
    {
      clock_gettime(CLOCK_MONOTONIC, &s0);
      bool const ok = p_retro_unserialize(state, stateSize);
      clock_gettime(CLOCK_MONOTONIC, &s1);
      fprintf(stderr, "[TEST] load at %u: %s (%.0f ms)\n", frame, ok ? "OK" : "FAILED", (double)(s1.tv_sec - s0.tv_sec) * 1e3 + (double)(s1.tv_nsec - s0.tv_nsec) * 1e-6);
    }
    if (frame % 60 == 0)
    {
      struct timespec t1;
      clock_gettime(CLOCK_MONOTONIC, &t1);
      double const secs = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) * 1e-9;
      t0 = t1;
      fprintf(stderr, "[TEST] frame %u %ux%u hash %016llx audio %lu rms %.0f fps %.1f\n", frame, gWidth, gHeight, (unsigned long long)FrameHash(), gSamples,
              gWindow ? sqrt(gSquares / (2.0 * gWindow)) : 0.0, 60.0 / secs);
      gSquares = 0;
      gWindow = 0;
    }
    if (shotDue)
      WriteShot(shotDir, frame);
  }

  if (gWav != NULL)
  {
    WavHeader(gWav, (unsigned)av.timing.sample_rate, (uint32_t)(gSamples * 4));
    fclose(gWav);
  }
  p_retro_unload_game();
  p_retro_deinit();
  return 0;
}
