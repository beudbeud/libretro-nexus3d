// Nexus 3D libretro core - minimal OSD implementation.
// Copyright (C) 2026 Recalbox. GPLv2, see LICENSE.

#include "N3DOsd.h"

#include "render.h"
#include "rendersw.hxx"
#include "screen.h"
#include "sound.h"
#include "cpu/arm7/arm7.h"
#include "misc/n3dhw.h"

#include <cstdlib>
#include <cstring>

void N3DOsd::init(running_machine& machine)
{
  mMachine = &machine;
  // Art-less target showing just the emulated screen. Not hidden: a hidden
  // target is not "live" and its screen texture never gets updated.
  mTarget = machine.render().target_alloc(nullptr, RENDER_CREATE_NO_ART);

  // N3D_LOG=1: every logerror, unmapped accesses included, on stderr.
  if (std::getenv("N3D_LOG") != nullptr)
    machine.add_logerror_callback([](const char* text) { std::fputs(text, stderr); });
  // N3D_TRACE=<file>: "frame pc" once per frame ('-' for stderr).
  if (const char* path = std::getenv("N3D_TRACE"))
    mTrace = std::strcmp(path, "-") == 0 ? stderr : std::fopen(path, "w");
}

void N3DOsd::update(bool skipRedraw)
{
  if (mTarget == nullptr)
    return;
  if (!mViewConfigured)
  {
    mTarget->set_view(mTarget->configured_view("auto", 0, 1));
    // The aspect ratio belongs to the frontend (retro_game_geometry).
    mTarget->set_keepaspect(false);
    mViewConfigured = true;
  }

  screen_device* screen = screen_device_enumerator(mMachine->root_device()).first();
  uint32_t width = 640, height = 480;
  if (screen != nullptr)
  {
    const rectangle& visarea = screen->visible_area();
    width = (uint32_t)visarea.width();
    height = (uint32_t)visarea.height();
    attotime period = screen->frame_period();
    if (!period.is_zero())
      mRefreshHz = period.as_hz();
  }
  if (width != mWidth || height != mHeight)
  {
    mWidth = width;
    mHeight = height;
    mFrameBuffer.assign((size_t)mWidth * mHeight, 0);
  }
  mTarget->set_bounds((int32_t)mWidth, (int32_t)mHeight);

  // Hardware rendering: the frontend draws the frame from the driver's list.
  if (!skipRedraw && !g_n3d_hw.enabled)
  {
    render_primitive_list& primlist = mTarget->get_primitives();
    primlist.acquire_lock();
    software_renderer<uint32_t, 0, 0, 0, 16, 8, 0>::draw_primitives(primlist, mFrameBuffer.data(), mWidth, mHeight, mWidth);
    primlist.release_lock();
    mFrameReady = true;
  }

  if (mTrace != nullptr)
  {
    if (cpu_device* cpu = mMachine->root_device().subdevice<cpu_device>("maincpu"))
      std::fprintf(mTrace, "%llu %08x\n", (unsigned long long)mFrameCount, (unsigned)cpu->pc());
    std::fflush(mTrace);
  }
  // N3D_DUMP=<frame>:<file>: main RAM written once, at that frame (and <file>.fb, the frame buffer RAM).
  if (const char* dump = std::getenv("N3D_DUMP"))
  {
    const char* colon = std::strchr(dump, ':');
    if (colon != nullptr && std::strtoull(dump, nullptr, 10) == mFrameCount)
      for (const char* tag : { "mainram", "fbram", "vtxram", "texram", "ram46" })
        if (memory_share* ram = mMachine->root_device().memshare(tag))
          if (FILE* f = std::fopen((std::string(colon + 1) + (std::strcmp(tag, "mainram") == 0 ? "" : std::string(".") + tag)).c_str(), "wb"))
          {
            std::fwrite(ram->ptr(), 1, ram->bytes(), f);
            std::fclose(f);
          }
  }
  mFrameCount++;

  // The frame's audio, up to this vblank: a fixed amount of emulated time per
  // frame, whatever the 50 Hz stream timer did in between.
  mMachine->sound().frame_update();

  // Producer side of the frame gate.
  std::unique_lock<std::mutex> lock(mGateMutex);
  mFrameProduced = true;
  mGateCv.notify_all();
  mGateCv.wait(lock, [this] { return mGoRequested || mExiting; });
  mGoRequested = false;
}

bool N3DOsd::WaitFrame()
{
  std::unique_lock<std::mutex> lock(mGateMutex);
  mGateCv.wait(lock, [this] { return mFrameProduced || mExiting; });
  if (mExiting)
    return false;
  mFrameProduced = false;
  return true;
}

bool N3DOsd::AcquireParked()
{
  std::unique_lock<std::mutex> lock(mGateMutex);
  mGateCv.wait(lock, [this] { return mFrameProduced || mExiting; });
  return !mExiting;
}

void N3DOsd::ReleaseFrame()
{
  std::lock_guard<std::mutex> guard(mGateMutex);
  mGoRequested = true;
  mGateCv.notify_all();
}

bool N3DOsd::PumpFrame()
{
  if (!WaitFrame())
    return false;
  ReleaseFrame();
  return true;
}

void N3DOsd::RequestExit()
{
  std::lock_guard<std::mutex> guard(mGateMutex);
  mExiting = true;
  mGoRequested = true;
  mGateCv.notify_all();
}

bool N3DOsd::GetFrame(uint32_t& outWidth, uint32_t& outHeight, const uint32_t*& outPixels, uint32_t& outPitch) const
{
  if (!mFrameReady || mFrameBuffer.empty())
    return false;
  outWidth = mWidth;
  outHeight = mHeight;
  outPixels = mFrameBuffer.data();
  outPitch = mWidth * uint32_t(sizeof(uint32_t));
  return true;
}

osd::audio_info N3DOsd::sound_get_information()
{
  osd::audio_info result;
  result.m_generation = 1;
  result.m_default_sink = 1;
  result.m_default_source = 0;

  osd::audio_info::node_info node;
  node.m_name = "speaker";
  node.m_display_name = "Speaker";
  node.m_id = 1;
  node.m_rate.m_default_rate = mSampleRate;
  node.m_rate.m_min_rate = mSampleRate;
  node.m_rate.m_max_rate = mSampleRate;
  node.m_port_names.emplace_back("FL");
  node.m_port_names.emplace_back("FR");
  node.m_port_positions.emplace_back(osd::channel_position::FL());
  node.m_port_positions.emplace_back(osd::channel_position::FR());
  node.m_sinks = 2;
  node.m_sources = 0;
  result.m_nodes.push_back(std::move(node));
  return result;
}

uint32_t N3DOsd::sound_stream_sink_open(uint32_t, std::string, uint32_t rate)
{
  mSampleRate = rate;
  return 1;
}

void N3DOsd::sound_stream_sink_update(uint32_t, const int16_t* buffer, int samplesThisFrame)
{
  if (buffer == nullptr || samplesThisFrame <= 0)
    return;
  std::lock_guard<std::mutex> guard(mAudioMutex);
  mAudioQueue.insert(mAudioQueue.end(), buffer, buffer + (size_t)samplesThisFrame * 2);
}

void N3DOsd::DrainAudio(std::vector<int16_t>& outSamples)
{
  std::lock_guard<std::mutex> guard(mAudioMutex);
  // MAME's sound manager hands over the whole span between the save and the
  // load with the first frame run after a state load (seconds of audio): keep
  // the last frame of it.
  if (mAfterLoad && !mAudioQueue.empty())
  {
    size_t const cap = (size_t)mSampleRate / 60 * 2;
    if (mAudioQueue.size() > cap)
      mAudioQueue.erase(mAudioQueue.begin(), mAudioQueue.end() - (std::ptrdiff_t)cap);
    mAfterLoad = false;
  }
  outSamples.swap(mAudioQueue);
  mAudioQueue.clear();
}

void N3DOsd::DropPendingAudio()
{
  std::lock_guard<std::mutex> guard(mAudioMutex);
  mAudioQueue.clear();
  mAfterLoad = true;
}
