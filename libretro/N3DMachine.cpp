// Nexus 3D libretro core - machine orchestration.
// Copyright (C) 2026 Recalbox. GPLv2, see LICENSE.

#include "N3DMachine.h"

#include "drivenum.h"
#include "mconfig.h"
#include "video.h"

#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace
{
  //! Relay MAME diagnostics to stderr (missing ROMs, init failures).
  class StderrOutput : public osd_output
  {
  public:
    void output_callback(osd_output_channel channel, util::format_argument_pack<char> const& args) override
    {
      if (channel == OSD_OUTPUT_CHANNEL_ERROR || channel == OSD_OUTPUT_CHANNEL_WARNING)
        std::fprintf(stderr, "[nexus3d-mame] %s", util::string_format(args).c_str());
      chain_output(channel, args);
    }
  };
  StderrOutput sStderrOutput;
  bool sStderrOutputPushed = false;
}

N3DMachine::N3DMachine()
  : N3DManagerState()
  , machine_manager(mOptions, mOsd)
{
}

N3DMachine::~N3DMachine()
{
  Stop();
}

ui_manager* N3DMachine::create_ui(running_machine& machine)
{
  // Speed regulation belongs to the libretro frontend; MAME would otherwise
  // spin on osd_ticks() to lock onto the emulated refresh rate.
  machine.video().set_throttled(false);
  mUi = std::make_unique<ui_manager>(machine);
  return mUi.get();
}

bool N3DMachine::Start(const std::string& systemName, const std::string& romDir, const std::string& saveDir)
{
  if (!sStderrOutputPushed)
  {
    osd_output::push(&sStderrOutput);
    sStderrOutputPushed = true;
  }
  int index = driver_list::find(systemName.c_str());
  if (index < 0)
    return false;
  const game_driver& driver = driver_list::driver((std::size_t)index);

  mOptions.set_system_name(systemName);
  mOptions.set_value(OPTION_MEDIAPATH, romDir, OPTION_PRIORITY_MAXIMUM);
  if (!saveDir.empty())
  {
    mOptions.set_value(OPTION_NVRAM_DIRECTORY, saveDir, OPTION_PRIORITY_MAXIMUM);
    mOptions.set_value(OPTION_CFG_DIRECTORY, saveDir, OPTION_PRIORITY_MAXIMUM);
  }
  mOptions.set_value(OPTION_SLEEP, 0, OPTION_PRIORITY_MAXIMUM);
  // N3D_LOG: MAME only logs unmapped accesses when someone listens (emumem.cpp).
  if (std::getenv("N3D_LOG") != nullptr)
    mOptions.set_value(OPTION_OSLOG, true, OPTION_PRIORITY_MAXIMUM);

  // The framework dereferences the http manager unconditionally (it stays
  // inactive: the "http" option defaults to off).
  start_http_server();
  mConfig = std::make_unique<machine_config>(driver, mOptions);
  mStarted = true;
  mRunThread = std::thread(&N3DMachine::ThreadBody, this);
  return true;
}

void N3DMachine::ThreadBody()
{
  try
  {
    running_machine machine(*mConfig, *this);
    set_machine(&machine);
    machine.run(false);
  }
  catch (emu_fatalerror const& e)
  {
    std::fprintf(stderr, "[nexus3d] fatal machine error: %s\n", e.what());
    mFailed = true;
  }
  catch (std::exception const& e)
  {
    std::fprintf(stderr, "[nexus3d] machine exception: %s\n", e.what());
    mFailed = true;
  }
  catch (...)
  {
    std::fprintf(stderr, "[nexus3d] unknown machine exception\n");
    mFailed = true;
  }
  set_machine(nullptr);
  mOsd.RequestExit();
}

void N3DMachine::Stop()
{
  if (!mStarted.exchange(false))
    return;
  if (machine() != nullptr)
    machine()->schedule_exit();
  mOsd.RequestExit();
  if (mRunThread.joinable())
    mRunThread.join();
  mConfig.reset();
}

void N3DMachine::ApplyPending()
{
  if (mResetPending.exchange(false) && machine() != nullptr)
    machine()->schedule_hard_reset();
}

bool N3DMachine::SaveState(std::vector<uint8_t>& out)
{
  if (!mOsd.AcquireParked())
    return false;
  running_machine* m = machine();
  if (m == nullptr || m->phase() != machine_phase::RUNNING)
    return false;
  std::ostringstream stream(std::ios::binary);
  if (m->save().write_stream(stream) != STATERR_NONE)
    return false;
  std::string const text = stream.str();
  out.assign(text.begin(), text.end());
  return !out.empty();
}

bool N3DMachine::LoadState(const uint8_t* data, size_t size)
{
  if (data == nullptr || size == 0 || !mOsd.AcquireParked())
    return false;
  running_machine* m = machine();
  if (m == nullptr || m->phase() != machine_phase::RUNNING)
    return false;
  std::istringstream stream(std::string(reinterpret_cast<const char*>(data), size), std::ios::binary);
  if (m->save().read_stream(stream) != STATERR_NONE)
    return false;
  mOsd.DropPendingAudio();
  return true;
}
