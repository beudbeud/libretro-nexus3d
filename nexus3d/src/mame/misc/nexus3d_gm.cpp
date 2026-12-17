// license:BSD-3-Clause
#include "emu.h"
#include "nexus3d_gm.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>

#define TSF_IMPLEMENTATION
#include "tinysoundfont/tsf.h"

std::string g_n3d_gm_sf2;
std::atomic<bool> g_n3d_gm_prefer{false};

DEFINE_DEVICE_TYPE(N3D_GMSYNTH, n3d_gmsynth_device, "n3d_gmsynth", "General MIDI SoundFont synthesizer")

n3d_gmsynth_device::n3d_gmsynth_device(const machine_config &mconfig, const char *tag, device_t *owner, uint32_t clock)
	: device_t(mconfig, N3D_GMSYNTH, tag, owner, clock)
	, device_sound_interface(mconfig, *this)
{
}

n3d_gmsynth_device::~n3d_gmsynth_device()
{
	if (m_tsf)
		tsf_close(m_tsf);
}

void n3d_gmsynth_device::device_start()
{
	m_stream = stream_alloc(0, 2, clock());
	m_saved_voices.assign(VOICES * sizeof(tsf_voice), 0);
	m_saved_channels.assign(CHANNELS * sizeof(tsf_channel), 0);

	save_item(NAME(m_ev_sec));
	save_item(NAME(m_ev_atto));
	save_item(NAME(m_ev_msg));
	save_item(NAME(m_head));
	save_item(NAME(m_tail));
	save_item(NAME(m_status));
	save_item(NAME(m_data));
	save_item(NAME(m_count));
	save_item(NAME(m_sysex));
	save_item(NAME(m_saved_font));
	save_item(NAME(m_saved_playindex));
	save_item(NAME(m_saved_voices));
	save_item(NAME(m_saved_channels));
}

bool n3d_gmsynth_device::load(const char *path)
{
	std::error_code ec;
	auto const size = std::filesystem::file_size(path, ec);
	if (ec)
		return false;
	m_tsf = tsf_load_filename(path);
	if (!m_tsf)
	{
		std::fprintf(stderr, "[n3d] %s: not a SoundFont\n", path);
		return false;
	}
	tsf_set_output(m_tsf, TSF_STEREO_INTERLEAVED, clock(), 0.0f);
	tsf_set_max_voices(m_tsf, VOICES);
	init_channels();
	// identifies the font in save states (voices refer to its regions)
	m_font_id = uint32_t(size) ^ uint32_t(tsf_get_presetcount(m_tsf)) << 24 | 1;
	std::fprintf(stderr, "[n3d] General MIDI SoundFont %s\n", path);
	return true;
}

void n3d_gmsynth_device::init_channels()
{
	tsf_reset(m_tsf);
	for (unsigned ch = 0; ch < CHANNELS; ch++)
		tsf_channel_set_presetnumber(m_tsf, ch, 0, ch == 9);
}

void n3d_gmsynth_device::device_reset()
{
	m_head = m_tail = 0;
	m_status = m_count = m_sysex = 0;
	if (m_tsf)
		init_channels();
}

void n3d_gmsynth_device::midi_byte(uint8_t data, attotime const &time)
{
	if (data >= 0xf8)
		return;   // real time (clock, active sensing...)
	if (data & 0x80)
	{
		m_sysex = data == 0xf0;
		m_status = data < 0xf0 ? data : 0;   // system common ends the running status
		m_count = 0;
		return;
	}
	if (m_sysex || !m_status)
		return;
	m_data[m_count++] = data;
	unsigned const type = m_status & 0xf0;
	if (m_count < ((type == 0xc0 || type == 0xd0) ? 1 : 2))
		return;
	m_count = 0;
	if (m_head - m_tail == QUEUE)
		return;
	unsigned const i = m_head++ % QUEUE;
	m_ev_sec[i] = time.seconds();
	m_ev_atto[i] = time.attoseconds();
	m_ev_msg[i] = m_status | m_data[0] << 8 | m_data[1] << 16;
}

void n3d_gmsynth_device::set_muted(bool muted)
{
	if (muted == m_muted)
		return;
	m_stream->update();
	m_muted = muted;
	for (int v = 0; m_tsf && v < m_tsf->voiceNum; v++)
		m_tsf->voices[v].playingPreset = -1;
}

void n3d_gmsynth_device::apply(uint32_t msg)
{
	int const ch = msg & 0x0f, d1 = msg >> 8 & 0x7f, d2 = msg >> 16 & 0x7f;
	switch (msg & 0xf0)
	{
	case 0x80: tsf_channel_note_off(m_tsf, ch, d1); break;
	case 0x90: if (!m_muted) tsf_channel_note_on(m_tsf, ch, d1, d2 / 127.0f); break;
	case 0xb0: tsf_channel_midi_control(m_tsf, ch, d1, d2); break;
	case 0xc0: tsf_channel_set_presetnumber(m_tsf, ch, d1, ch == 9); break;
	case 0xe0: tsf_channel_set_pitchwheel(m_tsf, ch, d1 | d2 << 7); break;
	}
}

void n3d_gmsynth_device::sound_stream_update(sound_stream &stream)
{
	int const samples = stream.samples();
	if (!m_tsf)
	{
		stream.fill(0, 0);
		stream.fill(1, 0);
		return;
	}
	uint64_t const start = stream.start_index();
	uint32_t const rate = stream.sample_rate();
	if (m_mix.size() < size_t(samples) * 2)
		m_mix.resize(samples * 2);

	int pos = 0;
	while (pos < samples)
	{
		// messages due at or before this sample, then render up to the next one
		int until = samples;
		while (m_tail != m_head)
		{
			unsigned const i = m_tail % QUEUE;
			uint64_t const at = uint64_t(m_ev_sec[i]) * rate + uint64_t(double(m_ev_atto[i]) * rate / double(ATTOSECONDS_PER_SECOND));
			if (at > start + pos)
			{
				until = int(std::min<uint64_t>(samples, at - start));
				break;
			}
			apply(m_ev_msg[i]);
			m_tail++;
		}
		if (!m_muted)
			tsf_render_float(m_tsf, &m_mix[pos * 2], until - pos, 0);
		pos = until;
	}
	if (m_muted)
	{
		stream.fill(0, 0);
		stream.fill(1, 0);
		return;
	}
	for (int s = 0; s < samples; s++)
	{
		stream.put(0, s, m_mix[s * 2]);
		stream.put(1, s, m_mix[s * 2 + 1]);
	}
}

void n3d_gmsynth_device::device_pre_save()
{
	m_saved_font = 0;
	if (!m_tsf || !m_tsf->channels || m_tsf->channels->channelNum < int(CHANNELS))
		return;
	m_saved_font = m_font_id;
	m_saved_playindex = m_tsf->voicePlayIndex;
	auto *const voices = reinterpret_cast<tsf_voice *>(m_saved_voices.data());
	std::memcpy(voices, m_tsf->voices, VOICES * sizeof(tsf_voice));
	for (unsigned v = 0; v < VOICES; v++)
		if (voices[v].playingPreset != -1)   // region pointer -> index in its preset
			voices[v].region = reinterpret_cast<tsf_region *>(voices[v].region - m_tsf->presets[voices[v].playingPreset].regions);
	std::memcpy(m_saved_channels.data(), m_tsf->channels->channels, CHANNELS * sizeof(tsf_channel));
}

void n3d_gmsynth_device::device_post_load()
{
	if (!m_tsf)
		return;
	init_channels();
	if (m_saved_font != m_font_id)
		return;   // saved without this SoundFont: notes cut, channels reset
	auto *const voices = reinterpret_cast<tsf_voice *>(m_saved_voices.data());
	for (unsigned v = 0; v < VOICES; v++)
	{
		tsf_voice &voice = m_tsf->voices[v];
		voice = voices[v];
		if (voice.playingPreset < 0 || voice.playingPreset >= m_tsf->presetNum)
		{
			voice.playingPreset = -1;
			continue;
		}
		uintptr_t const region = reinterpret_cast<uintptr_t>(voices[v].region);
		tsf_preset const &preset = m_tsf->presets[voice.playingPreset];
		if (region < uintptr_t(preset.regionNum))
			voice.region = preset.regions + region;
		else
			voice.playingPreset = -1;
	}
	std::memcpy(m_tsf->channels->channels, m_saved_channels.data(), CHANNELS * sizeof(tsf_channel));
	m_tsf->voicePlayIndex = m_saved_playindex;
}
