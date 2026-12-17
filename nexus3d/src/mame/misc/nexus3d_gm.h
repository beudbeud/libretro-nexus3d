// license:BSD-3-Clause
// General MIDI SoundFont synthesizer for the Nexus 3D music stream, used when
// the music QS1000's ROMs (qs1000_midi.u107, qs1001a) are missing or when the
// player prefers it. The sound
// CPU's MIDI bytes come in with their emulated time and are applied at the
// matching output sample (TinySoundFont, 3rdparty/tinysoundfont).
#ifndef MAME_MISC_NEXUS3D_GM_H
#define MAME_MISC_NEXUS3D_GM_H

#pragma once

#include <atomic>
#include <string>
#include <vector>

// SoundFont to load: set by the libretro layer (<system>/nexus3d/gm.sf2, or
// N3D_SF2). Empty or missing file: no synthesizer.
extern std::string g_n3d_gm_sf2;

// Core option: the SoundFont rather than the QS1000, when both are there. Read
// once a frame, so that it can be changed during the game.
extern std::atomic<bool> g_n3d_gm_prefer;

struct tsf;

class n3d_gmsynth_device : public device_t, public device_sound_interface
{
public:
	n3d_gmsynth_device(const machine_config &mconfig, const char *tag, device_t *owner, uint32_t clock = 48000);
	~n3d_gmsynth_device();

	// Loads the SoundFont; false (and silent) if it cannot.
	bool load(const char *path);
	bool active() const { return m_tsf != nullptr; }
	void midi_byte(uint8_t data, attotime const &time);
	// Muted: follows the programs and controllers, plays no note.
	void set_muted(bool muted);

protected:
	virtual void device_start() override ATTR_COLD;
	virtual void device_reset() override ATTR_COLD;
	virtual void device_pre_save() override ATTR_COLD;
	virtual void device_post_load() override ATTR_COLD;
	virtual void sound_stream_update(sound_stream &stream) override;

private:
	static constexpr unsigned VOICES = 64, CHANNELS = 16, QUEUE = 1024;

	void init_channels();
	void apply(uint32_t msg);

	sound_stream *m_stream = nullptr;
	tsf *m_tsf = nullptr;
	bool m_muted = false;
	uint32_t m_font_id = 0;
	std::vector<float> m_mix;

	// complete messages (status | data1 << 8 | data2 << 16) and their time
	uint32_t m_ev_sec[QUEUE]{};
	int64_t m_ev_atto[QUEUE]{};
	uint32_t m_ev_msg[QUEUE]{};
	uint32_t m_head = 0, m_tail = 0;

	// parser: running status, data bytes so far, inside a SysEx
	uint8_t m_status = 0, m_data[2]{}, m_count = 0, m_sysex = 0;

	// synthesizer state for save states (voices and channels as raw bytes)
	uint32_t m_saved_font = 0, m_saved_playindex = 0;
	std::vector<uint8_t> m_saved_voices, m_saved_channels;
};

DECLARE_DEVICE_TYPE(N3D_GMSYNTH, n3d_gmsynth_device)

#endif // MAME_MISC_NEXUS3D_GM_H
