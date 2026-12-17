// Nexus 3D libretro core - retro_* entry points.
// Copyright (C) 2026 Recalbox. GPLv2, see LICENSE.

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "libretro.h"
#include "N3DMachine.h"
#include "GlRenderer.h"

extern std::atomic<uint32_t> g_n3d_joy[2];
extern std::string g_n3d_gm_sf2;
extern std::atomic<bool> g_n3d_gm_prefer;

static retro_environment_t gEnvironmentCb = nullptr;
static retro_input_state_t gInputStateCb = nullptr;
static retro_video_refresh_t gVideoCb = nullptr;
static retro_audio_sample_batch_t gAudioBatchCb = nullptr;
static retro_input_poll_t gInputPollCb = nullptr;

static std::unique_ptr<N3DMachine> gMachine;
static std::string gSaveDirectory;
static std::string gSystemDirectory;
static std::vector<int16_t> gAudio;
static uint32_t gAvWidth = 640, gAvHeight = 480;
static double gAvFps = 60.0, gAvSampleRate = 48000.0;

// VRENDER on the GPU (GlRenderer) or in software (the driver's rasteriser, the
// reference), chosen when the content loads: option n3d_renderer, or
// N3D_RENDERER=hardware|software, which wins. Software when the frontend gives
// no GL 3.3 core / GLES 3.0 context.
static struct retro_hw_render_callback gHwRender = {};
static GlRenderer gGlRenderer;
static bool gHwActive = false;      //!< SET_HW_RENDER accepted by the frontend
static bool gHwContextUp = false;   //!< context_reset received, renderer ready
static n3d_hw_list gHwList;         //!< the frame being drawn

static void OnHwContextReset()
{
  bool const gles = gHwRender.context_type == RETRO_HW_CONTEXT_OPENGLES3;
  gHwContextUp = gGlRenderer.Init((N3DGlGetProc)gHwRender.get_proc_address, gles);
  if (!gHwContextUp)
    std::fprintf(stderr, "[n3d-gl] GL initialisation failed, frames not presented\n");
  g_n3d_hw.full_upload = true;   // a new context has none of the texture RAM or RGB layer
}

static void OnHwContextDestroy()
{
  gGlRenderer.Shutdown(true);
  gHwContextUp = false;
}

static bool RequestHwContext()
{
  bool hw = true;
  struct retro_variable var = { "n3d_renderer", nullptr };
  if (gEnvironmentCb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value != nullptr)
    hw = std::strcmp(var.value, "software") != 0;
  if (const char* env = std::getenv("N3D_RENDERER"))
    hw = std::strcmp(env, "software") != 0;
  if (!hw)
    return false;
  std::memset(&gHwRender, 0, sizeof(gHwRender));
  gHwRender.bottom_left_origin = false;   // row 0 = top, see GlRenderer.cpp
  gHwRender.cache_context = true;
  gHwRender.context_reset = OnHwContextReset;
  gHwRender.context_destroy = OnHwContextDestroy;
  gHwRender.context_type = RETRO_HW_CONTEXT_OPENGL_CORE;
  gHwRender.version_major = 3;
  gHwRender.version_minor = 3;
  if (gEnvironmentCb(RETRO_ENVIRONMENT_SET_HW_RENDER, &gHwRender))
    return true;
  gHwRender.context_type = RETRO_HW_CONTEXT_OPENGLES3;
  gHwRender.version_major = 3;
  gHwRender.version_minor = 0;
  if (gEnvironmentCb(RETRO_ENVIRONMENT_SET_HW_RENDER, &gHwRender))
    return true;
  std::fprintf(stderr, "[n3d-gl] no GL context available, falling back to software\n");
  return false;
}

static std::string DirName(const std::string& path)
{
  size_t const slash = path.find_last_of('/');
  return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

//! "/roms/acheartf.zip" -> "acheartf"
static std::string SystemNameFromPath(const std::string& path)
{
  size_t const slash = path.find_last_of('/');
  std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
  size_t const dot = name.find_last_of('.');
  return dot == std::string::npos ? name : name.substr(0, dot);
}

RETRO_API void retro_set_environment(retro_environment_t cb)
{
  gEnvironmentCb = cb;
  static const struct retro_variable kVars[] = {
    { "n3d_renderer", "Video renderer (restart); hardware|software" },
    { "n3d_music", "Music; Emulated|SoundFont" },
    { nullptr, nullptr },
  };
  cb(RETRO_ENVIRONMENT_SET_VARIABLES, (void*)kVars);
}
RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb) { gVideoCb = cb; }
RETRO_API void retro_set_audio_sample(retro_audio_sample_t) {}
RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { gAudioBatchCb = cb; }
RETRO_API void retro_set_input_poll(retro_input_poll_t cb) { gInputPollCb = cb; }
RETRO_API void retro_set_input_state(retro_input_state_t cb) { gInputStateCb = cb; }

// The music heard when both its ROMs and a SoundFont are there.
static void ReadMusicOption()
{
  struct retro_variable var = { "n3d_music", nullptr };
  if (gEnvironmentCb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value != nullptr)
    g_n3d_gm_prefer = std::strcmp(var.value, "SoundFont") == 0;
}

// RetroPad -> cabinet, in the bit order of g_n3d_joy (see nexus3d.cpp).
static void ReadInputs()
{
  static const unsigned kPlayer[8] = {
    RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT,
    RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_X };
  if (gInputStateCb == nullptr)
    return;
  for (unsigned port = 0; port < 2; port++)
  {
    auto pressed = [port](unsigned id) { return gInputStateCb(port, RETRO_DEVICE_JOYPAD, 0, id) != 0; };
    uint32_t bits = 0;
    for (unsigned i = 0; i < 8; i++)
      bits |= uint32_t(pressed(kPlayer[i])) << i;
    bits |= uint32_t(pressed(RETRO_DEVICE_ID_JOYPAD_SELECT)) << (8 + port);   // coin
    bits |= uint32_t(pressed(RETRO_DEVICE_ID_JOYPAD_START)) << (10 + port);   // start
    if (port == 0)
    {
      bits |= uint32_t(pressed(RETRO_DEVICE_ID_JOYPAD_R3)) << 13;   // test
      bits |= uint32_t(pressed(RETRO_DEVICE_ID_JOYPAD_L3)) << 15;   // service
    }
    g_n3d_joy[port] = bits;
  }
}

RETRO_API void retro_init(void)
{
  const char* dir = nullptr;
  if (gEnvironmentCb != nullptr && gEnvironmentCb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) && dir != nullptr)
    gSaveDirectory = dir;
  dir = nullptr;
  if (gEnvironmentCb != nullptr && gEnvironmentCb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir != nullptr)
    gSystemDirectory = dir;
}

// Save states: the size is that of a state, which never changes for a game.
// Measured once: a state is over 200 MB.
static size_t gStateSize = 0;

RETRO_API void retro_deinit(void) { gMachine.reset(); gStateSize = 0; }
RETRO_API unsigned retro_api_version(void) { return RETRO_API_VERSION; }

RETRO_API void retro_get_system_info(struct retro_system_info* info)
{
  std::memset(info, 0, sizeof(*info));
  info->library_name = "Nexus 3D";
  info->library_version = "0.1";
  info->valid_extensions = "zip|7z";
  info->need_fullpath = true;
  info->block_extract = true;
}

RETRO_API void retro_get_system_av_info(struct retro_system_av_info* info)
{
  std::memset(info, 0, sizeof(*info));
  info->geometry.base_width = gAvWidth;
  info->geometry.base_height = gAvHeight;
  info->geometry.max_width = gAvWidth;
  info->geometry.max_height = gAvHeight;
  info->geometry.aspect_ratio = 4.0f / 3.0f;
  info->timing.fps = gAvFps;
  info->timing.sample_rate = gAvSampleRate;
}

RETRO_API void retro_set_controller_port_device(unsigned, unsigned) {}

RETRO_API bool retro_load_game(const struct retro_game_info* game)
{
  if (game == nullptr || game->path == nullptr)
    return false;
  enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
  if (gEnvironmentCb != nullptr && !gEnvironmentCb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
    return false;

  gHwActive = gEnvironmentCb != nullptr && RequestHwContext();
  gHwContextUp = false;
  g_n3d_hw.enabled = gHwActive;
  g_n3d_hw.full_upload = true;
  g_n3d_hw.take(gHwList);   // nothing left from an earlier game
  gHwList.clear();

  // General MIDI SoundFont for the music, instead of its QS1000 ROMs.
  g_n3d_gm_sf2.clear();
  if (const char* sf2 = std::getenv("N3D_SF2"))
    g_n3d_gm_sf2 = sf2;
  else if (!gSystemDirectory.empty())
    g_n3d_gm_sf2 = gSystemDirectory + "/nexus3d/gm.sf2";
  g_n3d_gm_prefer = false;
  ReadMusicOption();

  std::string const path = game->path;
  std::string const romDir = DirName(path);
  gMachine = std::make_unique<N3DMachine>();
  if (!gMachine->Start(SystemNameFromPath(path), romDir, gSaveDirectory.empty() ? romDir : gSaveDirectory)
      || !gMachine->Osd().PumpFrame())
  {
    gMachine.reset();
    return false;
  }
  uint32_t width = 0, height = 0, pitch = 0;
  const uint32_t* pixels = nullptr;
  if (gMachine->Osd().GetFrame(width, height, pixels, pitch))
  {
    gAvWidth = width;
    gAvHeight = height;
  }
  gAvFps = gMachine->Osd().RefreshHz();
  gAvSampleRate = (double)gMachine->Osd().SampleRate();
  return true;
}

RETRO_API bool retro_load_game_special(unsigned, const struct retro_game_info*, size_t) { return false; }

RETRO_API void retro_unload_game(void)
{
  if (gMachine)
  {
    gMachine->Stop();
    gMachine.reset();
  }
  g_n3d_hw.enabled = false;
  gHwList.clear();
}

RETRO_API void retro_run(void)
{
  if (!gMachine)
    return;
  if (gInputPollCb != nullptr)
    gInputPollCb();
  N3DOsd& osd = gMachine->Osd();
  if (!osd.WaitFrame())
    return;
  // Inputs latched while the machine is parked at the frame gate: read any
  // earlier and the emulation thread sees them at a point that depends on host speed.
  ReadInputs();
  if (bool changed = false; gEnvironmentCb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &changed) && changed)
    ReadMusicOption();
  uint32_t width = 0, height = 0, pitch = 0;
  const uint32_t* pixels = nullptr;
  uint32_t displayBase = 0, colorKey = 0, showTarget = 0;
  if (gHwActive)
  {
    // Taken while parked: the list holds everything drawn up to this frame.
    g_n3d_hw.take(gHwList);
    displayBase = g_n3d_hw.display_base;
    colorKey = g_n3d_hw.color_key;
    showTarget = g_n3d_hw.show_target;
    if (gHwContextUp && g_n3d_hw.full_upload.exchange(false))
      gGlRenderer.UploadAll(g_n3d_hw.texram, g_n3d_hw.rgbram);
  }
  else if (gVideoCb != nullptr)
  {
    if (osd.GetFrame(width, height, pixels, pitch))
      gVideoCb(pixels, width, height, pitch);
    else
      gVideoCb(nullptr, gAvWidth, gAvHeight, 0);
  }
  osd.DrainAudio(gAudio);
  if (gAudioBatchCb != nullptr && !gAudio.empty())
    gAudioBatchCb(gAudio.data(), gAudio.size() / 2);
  gMachine->ApplyPending();
  osd.ReleaseFrame();

  // The GPU draws this frame while the machine runs the next one.
  if (gHwActive && gVideoCb != nullptr)
  {
    if (gHwContextUp && gGlRenderer.Ready())
    {
      gGlRenderer.Render(gHwList, displayBase, colorKey, showTarget, gHwRender.get_current_framebuffer());
      gVideoCb(RETRO_HW_FRAME_BUFFER_VALID, gAvWidth, gAvHeight, 0);
    }
    else
      gVideoCb(nullptr, gAvWidth, gAvHeight, 0);
  }
}

RETRO_API void retro_reset(void)
{
  if (gMachine)
    gMachine->RequestReset();
}

RETRO_API size_t retro_serialize_size(void)
{
  std::vector<uint8_t> state;
  if (gStateSize == 0 && gMachine && gMachine->SaveState(state))
    gStateSize = state.size() + 4096;
  return gMachine ? gStateSize : 0;
}

RETRO_API bool retro_serialize(void* data, size_t size)
{
  if (!gMachine)
    return false;
  // The picture lives on the GPU: what the machine drew since the last frame
  // goes there, then the 3D engine's two buffers come back to the machine, so
  // that the state holds them, for either renderer.
  if (gHwActive && gHwContextUp && gGlRenderer.Ready() && gMachine->Osd().AcquireParked())
  {
    g_n3d_hw.take(gHwList);
    if (g_n3d_hw.full_upload.exchange(false))
      gGlRenderer.UploadAll(g_n3d_hw.texram, g_n3d_hw.rgbram);
    gGlRenderer.Draw(gHwList);
    gHwList.clear();
    gGlRenderer.ReadBack(g_n3d_hw.targets);
  }
  std::vector<uint8_t> state;
  if (!gMachine->SaveState(state) || state.size() > size)
    return false;
  std::memcpy(data, state.data(), state.size());
  std::memset(static_cast<uint8_t*>(data) + state.size(), 0, size - state.size());
  return true;
}

RETRO_API bool retro_unserialize(const void* data, size_t size)
{
  return gMachine && gMachine->LoadState(static_cast<const uint8_t*>(data), size);
}

RETRO_API void* retro_get_memory_data(unsigned) { return nullptr; }
RETRO_API size_t retro_get_memory_size(unsigned) { return 0; }
RETRO_API void retro_cheat_reset(void) {}
RETRO_API void retro_cheat_set(unsigned, bool, const char*) {}
RETRO_API unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
