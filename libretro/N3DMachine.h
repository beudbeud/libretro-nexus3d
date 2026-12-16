// Nexus 3D libretro core - machine orchestration. Owns the emu_options, the
// OSD and a running_machine driven on a dedicated thread, synchronised with
// the frontend one frame at a time. Host glue only.
//
// Copyright (C) 2026 Recalbox. GPLv2, see LICENSE.
#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "emu.h"
#include "emuopts.h"
#include "main.h"
#include "ui/uimain.h"

#include "N3DOsd.h"

class machine_config;

//! Base-from-member: options and OSD built before machine_manager's references.
struct N3DManagerState
{
  emu_options mOptions;
  N3DOsd mOsd;
};

class N3DMachine : private N3DManagerState, public machine_manager
{
public:
  N3DMachine();
  ~N3DMachine();

  //! Resolve the driver, build the machine and launch the emulation thread.
  bool Start(const std::string& systemName, const std::string& romDir, const std::string& saveDir);
  void Stop();
  N3DOsd& Osd() { return mOsd; }
  bool SaveState(std::vector<uint8_t>& out);
  bool LoadState(const uint8_t* data, size_t size);
  void RequestReset() { mResetPending.store(true); }
  //! Apply a pending reset (machine parked in the gate).
  void ApplyPending();
  bool Failed() const { return mFailed.load(); }

  // machine_manager: the stock framework asserts a ui_manager exists.
  ui_manager* create_ui(running_machine& machine) override;

private:
  void ThreadBody();

  std::unique_ptr<machine_config> mConfig;
  std::unique_ptr<ui_manager> mUi;
  std::thread mRunThread;
  std::atomic<bool> mFailed { false };
  std::atomic<bool> mStarted { false };
  std::atomic<bool> mResetPending { false };
};
