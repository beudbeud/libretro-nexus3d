// Nexus 3D libretro core - minimal OSD.
//
// MAME's stock osd_interface: video through a render_target rasterised into
// an XRGB8888 buffer, audio through the per-stream sink API. A frame gate
// synchronises MAME's run() thread with retro_run, one frame at a time.
// Diagnostics for the reverse-engineering work: N3D_LOG relays logerror
// (unmapped accesses included) to stderr, N3D_TRACE prints the main CPU's PC
// once per frame.
//
// Copyright (C) 2026 Recalbox. GPLv2, see LICENSE.
#pragma once

#include <condition_variable>
#include <map>
#include <tuple>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "emu.h"
#include "osdepend.h"
#include "ui/menuitem.h"

class render_target;

class N3DOsd : public osd_interface
{
public:
  // ---- osd_interface --------------------------------------------------------
  void init(running_machine& machine) override;
  void update(bool skipRedraw) override;
  void input_update(bool) override {}
  void check_osd_inputs() override {}
  void set_verbose(bool) override {}
  void init_debugger() override {}
  void wait_for_debugger(device_t&, bool) override {}
  bool no_sound() override { return false; }
  bool sound_external_per_channel_volume() override { return false; }
  bool sound_split_streams_per_source() override { return false; }
  uint32_t sound_get_generation() override { return 1; }
  osd::audio_info sound_get_information() override;
  uint32_t sound_stream_sink_open(uint32_t node, std::string name, uint32_t rate) override;
  uint32_t sound_stream_source_open(uint32_t, std::string, uint32_t) override { return 0; }
  void sound_stream_close(uint32_t) override {}
  void sound_stream_sink_update(uint32_t id, const int16_t* buffer, int samplesThisFrame) override;
  void sound_stream_source_update(uint32_t, int16_t*, int) override {}
  void sound_stream_set_volumes(uint32_t, const std::vector<float>&) override {}
  void sound_begin_update() override {}
  void sound_end_update() override {}
  void customize_input_type_list(std::vector<input_type_entry>&) override {}
  void add_audio_to_recording(const int16_t*, int) override {}
  std::vector<ui::menu_item> get_slider_list() override { return {}; }
  osd_font::ptr font_alloc() override { return nullptr; }
  bool get_font_families(std::string const&, std::vector<std::pair<std::string, std::string>>&) override { return false; }
  bool execute_command(const char*) override { return false; }
  std::unique_ptr<osd::midi_input_port> create_midi_input(std::string_view) override { return nullptr; }
  std::unique_ptr<osd::midi_output_port> create_midi_output(std::string_view) override { return nullptr; }
  std::vector<osd::midi_port_info> list_midi_ports() override { return {}; }
  std::unique_ptr<osd::network_device> open_network_device(int, osd::network_handler&) override { return nullptr; }
  std::vector<osd::network_device_info> list_network_devices() override { return {}; }

  // ---- frame gate (frontend side) --------------------------------------------
  //! Block until the emulation thread has published a frame. False when exiting.
  bool WaitFrame();
  //! Like WaitFrame but leaves the frame flagged, for out-of-band work (save states).
  bool AcquireParked();
  //! Let the emulation thread run the next frame.
  void ReleaseFrame();
  //! WaitFrame + ReleaseFrame.
  bool PumpFrame();
  //! Unblock everything; the machine is going away.
  void RequestExit();

  // ---- outputs -----------------------------------------------------------------
  bool GetFrame(uint32_t& width, uint32_t& height, const uint32_t*& pixels, uint32_t& pitch) const;
  void DrainAudio(std::vector<int16_t>& out);
  void DropPendingAudio();
  double RefreshHz() const { return mRefreshHz; }
  uint32_t SampleRate() const { return mSampleRate; }

private:
  running_machine* mMachine = nullptr;
  render_target* mTarget = nullptr;
  bool mViewConfigured = false;
  uint32_t mWidth = 0;
  uint32_t mHeight = 0;
  double mRefreshHz = 60.0;
  std::vector<uint32_t> mFrameBuffer;
  bool mFrameReady = false;
  FILE* mTrace = nullptr;
  //! N3D_MMIO: (pc, address, 'R'/'W') -> (count, last value, last return address), written at exit.
  std::map<std::tuple<uint32_t, uint32_t, char>, std::tuple<uint64_t, uint32_t, uint32_t>> mMmio;   // count, last value, last lr
  memory_passthrough_handler mMmioTap;
  bool mMmioInstalled = false;
  std::string mMmioPath;
  //! N3D_SEQ=<file>:<first>:<last>: every access but the NAND's, in order, during those frames.
  FILE* mSeq = nullptr;
  uint64_t mSeqFirst = 0, mSeqLast = 0;
  void InstallMmioTap();
  void DumpMmio();
  uint64_t mFrameCount = 0;

  std::mutex mGateMutex;
  std::condition_variable mGateCv;
  bool mFrameProduced = false;
  bool mGoRequested = false;
  bool mExiting = false;

  uint32_t mSampleRate = 48000;
  std::mutex mAudioMutex;
  std::vector<int16_t> mAudioQueue;
};
