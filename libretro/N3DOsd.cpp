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
  // N3D_MMIO: the tap goes in at the first frame (memory is not set up yet).
  if (const char* path = std::getenv("N3D_MMIO"))
  {
    mMmioPath = path;
    machine.add_notifier(MACHINE_NOTIFY_EXIT, machine_notify_delegate(&N3DOsd::DumpMmio, this));
  }
}

// N3D_MMIO=<file>: every access of the main CPU at 0x60000000 and up (colour tables, I/O), counted
// per (pc, address, direction) with the last value, written when the machine exits.
void N3DOsd::InstallMmioTap()
{
  mMmioInstalled = true;
  const char* path = std::getenv("N3D_MMIO");
  cpu_device* cpu = mMachine->root_device().subdevice<cpu_device>("maincpu");
  if (const char* seq = std::getenv("N3D_SEQ"))
  {
    std::string spec = seq;
    size_t const c1 = spec.find(':'), c2 = spec.find(':', c1 + 1);
    if (c1 != std::string::npos && c2 != std::string::npos)
    {
      mSeqFirst = std::strtoull(spec.c_str() + c1 + 1, nullptr, 10);
      mSeqLast = std::strtoull(spec.c_str() + c2 + 1, nullptr, 10);
      mSeq = std::fopen(spec.substr(0, c1).c_str(), "w");
    }
  }
  if ((path == nullptr && mSeq == nullptr) || cpu == nullptr)
    return;
  address_space& space = cpu->space(AS_PROGRAM);
  auto record = [this, cpu](char dir, offs_t offset, u32 data, u32 mask)
  {
    // Byte and halfword accesses: report the lane actually used.
    offs_t address = offset;
    if (mask == 0xffff0000) { address += 2; data >>= 16; }
    else if (mask != 0xffffffff && mask != 0x0000ffff)
      for (int lane = 0; lane < 4; lane++)
        if (mask == (0xffu << (lane * 8))) { address += lane; data = (data >> (lane * 8)) & 0xff; }
    if (mSeq != nullptr && mFrameCount >= mSeqFirst && mFrameCount <= mSeqLast && ((address >> 24) != 0x9c || std::getenv("N3D_SEQNAND")))
      std::fprintf(mSeq, "%llu %08x %c %08x %08x\n", (unsigned long long)mFrameCount, (unsigned)cpu->pc(), dir, (unsigned)address,
                   (unsigned)(data & (mask >> (8 * (address - offset)))));
    if (mMmioPath.empty())
      return;
    auto& entry = mMmio[{ (uint32_t)cpu->pc(), (uint32_t)address, dir }];
    std::get<0>(entry)++;
    std::get<1>(entry) = data & (mask >> (8 * (address - offset)));
    // The game runs in supervisor mode: its return address is the banked R14.
    std::get<2>(entry) = (uint32_t)cpu->state_int(arm7_cpu_device::ARM7_SR14);
  };
  mMmioTap = space.install_readwrite_tap(0x60000000, 0xffffffff, "n3d_mmio",
      [record](offs_t offset, u32& data, u32 mask) { record('R', offset, data, mask); },
      [record](offs_t offset, u32& data, u32 mask) { record('W', offset, data, mask); },
      &mMmioTap);
}

void N3DOsd::DumpMmio()
{
  FILE* f = std::fopen(mMmioPath.c_str(), "w");
  if (f == nullptr)
    return;
  for (auto const& [key, value] : mMmio)
    std::fprintf(f, "%08x %08x %c %10llu %08x lr=%08x\n", std::get<0>(key), std::get<1>(key), std::get<2>(key),
                 (unsigned long long)std::get<0>(value), std::get<1>(value), std::get<2>(value));
  std::fclose(f);
}

void N3DOsd::update(bool skipRedraw)
{
  if (mTarget == nullptr)
    return;
  if (!mMmioInstalled)
    InstallMmioTap();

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
  // load right after a state load (seconds of audio): keep the last 4 frames.
  size_t const cap = (size_t)mSampleRate / 15 * 2;
  if (mAudioQueue.size() > cap)
    mAudioQueue.erase(mAudioQueue.begin(), mAudioQueue.end() - (std::ptrdiff_t)cap);
  outSamples.swap(mAudioQueue);
  mAudioQueue.clear();
}

void N3DOsd::DropPendingAudio()
{
  std::lock_guard<std::mutex> guard(mAudioMutex);
  mAudioQueue.clear();
}
