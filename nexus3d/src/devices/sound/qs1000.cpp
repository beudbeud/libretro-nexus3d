// license:BSD-3-Clause
// copyright-holders:Philip Bennett
/***************************************************************************

    qs1000.cpp

    QS1000 device emulator.

****************************************************************************

    The QS1000 is a 32-voice wavetable synthesizer, believed to be based on
    the OPTi 82C941. It contains an 8051 core, 256b of RAM and an (undumped)
    internal program ROM. The internal ROM can be bypassed in favour of an
    external ROM. Commands are issued to the chip via the 8051 serial port.

    The QS1000 can access 24Mb of sample ROM. To reduce demand on the CPU,
    instrument parameters such as playback rate, envelope and filter values
    are encoded in ROM and directly accessed by the wavetable engine.
    There are table entries for every note of every instrument.

    Registers
    =========

    [200] = Key on/off
            0 = Key on
            1 = ?
            2 = key off
    [201] = Address byte 0 (LSB)
    [202] = Address byte 1
    [203] = Address byte 2
    [204] = Pitch bend: bit 7 set, rate x (1 + (n & 7f) / 128); clear, rate x (1 - n / 256)
            (u107's tables for every bend range are exact semitones this way)
    [205] = Pitch high byte? (Usually 0)
    [206] = Left volume
    [207] = Right volume
    [208] = Volume
    [209] = LFO delay? (u107: 40 at key on, 0 when the modulation wheel moves)
    [20a] = ?
    [20b] = ?
    [20c] = ?
    [20d] = Velocity (scales the voice level, 7f = full)
    [20e] = Channel select
    [20f] = LFO (vibrato) depth? u107 maps the modulation wheel to 00, 01 or 18 and
            gives 1a to the organs, reeds and flutes it lists at 1300 when it is at 0
    [210] = LFO rate? (always 15)
    [211] = 0 - Select global registers?
            3 - Select channel registers?

    Velocity register values for MIDI range 0-127:

    01 01 01 01 01 01 01 02 02 03 03 04 04 05 05 06
    06 07 07 08 08 09 09 0A 0A 0B 0B 0C 0C 0D 0D 0E
    0E 0F 10 11 11 12 13 14 14 15 16 17 17 18 19 1A
    1A 1B 1C 1D 1D 1E 1F 20 20 21 22 23 23 24 25 26
    26 27 28 29 29 2A 2B 2C 2C 2D 2E 2F 2F 30 31 32
    35 38 3B 3E 41 44 47 4A 4D 50 4F 51 52 53 54 56
    57 58 59 5B 5C 5D 5E 60 61 62 63 65 66 67 6A 6B
    6C 6E 6F 70 71 73 74 75 76 78 79 7A 7B 7D 7E 7F

    (TODO: Other register values)

    This is the sequence of register writes used to play the Iron Fortress credit sound:

    [211] 0     Select global registers?
    [200] 1     ?
    [203] d6    Address byte 2
    [202] a9    Address byte 1
    [201] 1     Address byte 0
    [204] 80    Pitch
    [205] 0     ?
    [206] 80    Left volume
    [207] 80    Right volume
    [208] b3    Volume
    [209] 0     ?
    [20a] ff    ?
    [20b] 0     ?
    [20c] 0     ?
    [20d] 78    Velocity
    [211] 3     Select channel registers
    [20e] 0     Select channel
    [200] 0     Key on


    Sound Headers
    =============

    The address registers point to a 6 byte entry in the sound ROM:

    [019be0]
    097b 397f 1510
    ^    ^    ^
    |    |    |
    |    |    +----- Sound descriptor pointer
    |    +---------- High byte: filter cut-off? (not emulated); low byte: level (ff = full, linear)
    +--------------- Playback frequency (fixed point value representing 24MHz clock periods)

    This in turn points to a 16 byte descriptor:

    [1510]:
    0 4502D 4508E 45F91 D0 7F 0F 2A 1F90 00 FF
    ^ ^     ^     ^     ^  ^  ^  ^  ^    ^  ^
    | |     |     |     |  |  |  |  |    +--+--- Constant in every known bank
    | |     |     |     |  |  |  |  +----------- Envelope curve address
    | |     |     |     |  |  |  +-------------- Envelope initial level
    | |     |     |     |  |  +----------------- Release time
    | |     |     |     |  +-------------------- Envelope period, less one
    | |     |     |     +----------------------- Format
    | |     |     +----------------------------- Loop end address (inclusive)
    | |     +----------------------------------- Loop start address
    | +----------------------------------------- Start address
    +------------------------------------------- Address most-significant nibble (shared with loop addresses)

    Format:
      bits 0-1: ADPCM, nibbles added to the loop length (0, 0, 2 or 1)
      bit 3:    0: companded 8-bit PCM, 1: 4-bit IMA ADPCM
      bits 4-5: PCM, reconstruction filter (see s_pcm_filter)
      bits 6-7: envelope clock prescaler: 64, 16, 32 or 8 source samples

    The envelope is a string of linear levels read from the sample ROM, one
    every (byte 9 + 1) x prescaler source samples; a level of 0 ends the
    voice. Loops are always active: one-shot samples have an empty loop and a
    curve which reaches 0 just after their end.

    The sample formats, loop lengths, envelope and bend come out of the ROM
    data: the IMA decoder state at a loop's end equals the one at its start,
    the curves of all 2047 Nexus 3D effects end on the sample's last block.
    The reconstruction filter and the release time were fitted to recordings of
    a QS1000 sound card, checked on songs left out of the fit.


    TODO:
    * Filter, LFO: the registers are known, not their units
    * Figure out [20a]-[20c]
    * Dump the internal ROM

***************************************************************************/
#include "emu.h"
#include "qs1000.h"


//#define VERBOSE 1
//#define LOG_OUTPUT_FUNC osd_printf_info
#include "logmacro.h"


// IMA ADPCM
static const int16_t s_ima_step[89] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
	130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
	1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
	7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};
static const int8_t s_ima_index[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

// PCM samples are stored pre-emphasised: out = gain * in + pole * out.
// Fitted values; format 3 is not used by any known bank.
static const struct { float pole, gain; } s_pcm_filter[4] = {
	{ 0.9375f, 0.447f }, { 0.875f, 0.282f }, { 0.75f, 0.251f }, { 0.0f, 1.0f }
};

// key off: the voice fades out linearly over this time x (descriptor byte 10 + 1)
static constexpr float RELEASE_UNIT = 0.017f;


// device type definition
DEFINE_DEVICE_TYPE(QS1000, qs1000_device, "qs1000", "QS1000")

//**************************************************************************
//  GLOBAL VARIABLES
//**************************************************************************

void qs1000_device::qs1000_prg_map(address_map &map)
{
	map(0x0000, 0x7fff).rom();
}


void qs1000_device::qs1000_data_map(address_map &map)
{
	map(0x0000, 0x00ff).ram();
	map(0x0200, 0x0211).w(FUNC(qs1000_device::wave_w));
}


// ROM definition for the QS1000 internal program ROM
ROM_START( qs1000 )
	ROM_REGION( 0x10000, "cpu", 0 )
	ROM_LOAD( "qs1000.bin", 0x0000, 0x10000, NO_DUMP )
ROM_END


//**************************************************************************
//  LIVE DEVICE
//**************************************************************************

//-------------------------------------------------
//  qs1000_device - constructor
//-------------------------------------------------
qs1000_device::qs1000_device(const machine_config &mconfig, const char *tag, device_t *owner, uint32_t clock) :
	device_t(mconfig, QS1000, tag, owner, clock),
	device_sound_interface(mconfig, *this),
	device_rom_interface(mconfig, *this),
	m_external_rom(false),
	m_in_p1_cb(*this, 0),
	m_in_p2_cb(*this, 0),
	m_in_p3_cb(*this, 0),
	m_out_p1_cb(*this),
	m_out_p2_cb(*this),
	m_out_p3_cb(*this),
	m_stream(nullptr),
	m_cpu(*this, "cpu")
{
}


//-------------------------------------------------
//  rom_region - return a pointer to the device's
//  internal ROM region
//-------------------------------------------------
const tiny_rom_entry *qs1000_device::device_rom_region() const
{
	return m_external_rom ? nullptr : ROM_NAME( qs1000 );
}


//-------------------------------------------------
//  device_add_mconfig - add machine configuration
//-------------------------------------------------

void qs1000_device::device_add_mconfig(machine_config &config)
{
	I8052(config, m_cpu, DERIVED_CLOCK(1, 1));
	m_cpu->set_addrmap(AS_PROGRAM, &qs1000_device::qs1000_prg_map);
	m_cpu->set_addrmap(AS_DATA, &qs1000_device::qs1000_data_map);
	m_cpu->port_in_cb<1>().set(FUNC(qs1000_device::p1_r));
	m_cpu->port_out_cb<1>().set(FUNC(qs1000_device::p1_w));
	m_cpu->port_in_cb<2>().set(FUNC(qs1000_device::p2_r));
	m_cpu->port_out_cb<2>().set(FUNC(qs1000_device::p2_w));
	m_cpu->port_in_cb<3>().set(FUNC(qs1000_device::p3_r));
	m_cpu->port_out_cb<3>().set(FUNC(qs1000_device::p3_w));
}


//-------------------------------------------------
//  rom_bank_pre_change - refresh the stream if the
//  ROM banking changes
//-------------------------------------------------

void qs1000_device::rom_bank_pre_change()
{
	m_stream->update();
}


//-------------------------------------------------
//  device_start - device-specific startup
//-------------------------------------------------
void qs1000_device::device_start()
{
	// The QS1000 operates at 24MHz. Creating a stream at that rate
	// would be overkill so we opt for a fraction of that rate which
	// gives reasonable results
	m_stream = stream_alloc(0, 2, clock() / 32 / QS1000_RATE_DIV);
	for (int i = 0; i < 256; i++)
	{
		int const n = i - 128;
		float const mag = (std::exp2(std::abs(n) * 3.0f / 128) - 1) / 7 * 32768;
		m_expand[i] = (n < 0) ? -mag : mag;
	}

	memory_region *const rom = memregion(DEVICE_SELF);
	if (rom && rom->bytes() <= 0x1000000 && !(rom->bytes() & (rom->bytes() - 1)))
	{
		m_rom_ptr = rom->base();
		m_rom_mask = rom->bytes() - 1;
	}

	// a key on before any parameter write must not read uninitialised registers
	std::fill(std::begin(m_wave_regs), std::end(m_wave_regs), 0);
	for (auto &chan : m_channels)
	{
		chan = qs1000_channel();
	}

	save_item(NAME(m_wave_regs));

	for (int i = 0; i < QS1000_CHANNELS; i++)
	{
		save_item(NAME(m_channels[i].m_acc), i);
		save_item(NAME(m_channels[i].m_addr), i);
		save_item(NAME(m_channels[i].m_loop_start), i);
		save_item(NAME(m_channels[i].m_loop_end), i);
		save_item(NAME(m_channels[i].m_freq), i);
		save_item(NAME(m_channels[i].m_flags), i);
		save_item(NAME(m_channels[i].m_level), i);
		save_item(NAME(m_channels[i].m_format), i);
		save_item(NAME(m_channels[i].m_s0), i);
		save_item(NAME(m_channels[i].m_s1), i);
		save_item(NAME(m_channels[i].m_adpcm_signal), i);
		save_item(NAME(m_channels[i].m_adpcm_step), i);
		save_item(NAME(m_channels[i].m_adpcm_loop_signal), i);
		save_item(NAME(m_channels[i].m_adpcm_loop_step), i);
		save_item(NAME(m_channels[i].m_env_addr), i);
		save_item(NAME(m_channels[i].m_env_period), i);
		save_item(NAME(m_channels[i].m_env_count), i);
		save_item(NAME(m_channels[i].m_env_level), i);
		save_item(NAME(m_channels[i].m_release), i);
		save_item(NAME(m_channels[i].m_release_step), i);
		save_item(NAME(m_channels[i].m_regs), i);
	}
}


//-------------------------------------------------
//  set_irq - interrupt the internal CPU
//-------------------------------------------------
void qs1000_device::set_irq(int state)
{
	// Signal to the CPU that data is available
	m_cpu->set_input_line(MCS51_INT1_LINE, state ? ASSERT_LINE : CLEAR_LINE);
}


//-------------------------------------------------
//  device_reset - device-specific reset
//-------------------------------------------------
void qs1000_device::device_reset()
{
	for (auto & elem : m_channels)
	{
		elem.m_flags = 0;
	}
}


//-------------------------------------------------
//  p0_r
//-------------------------------------------------
uint8_t  qs1000_device::p0_r()
{
	return 0xff;
}


//-------------------------------------------------
//  p1_r
//-------------------------------------------------
uint8_t  qs1000_device::p1_r()
{
	return m_in_p1_cb(0);
}


//-------------------------------------------------
//  p2_r
//-------------------------------------------------
uint8_t  qs1000_device::p2_r()
{
	return m_in_p2_cb(0);
}


//-------------------------------------------------
//  p3_r
//-------------------------------------------------
uint8_t qs1000_device::p3_r()
{
	return m_in_p3_cb(0);
}


//-------------------------------------------------
//  p0_w
//-------------------------------------------------
void qs1000_device::p0_w(uint8_t data)
{
}


//-------------------------------------------------
//  p1_w
//-------------------------------------------------

void qs1000_device::p1_w(uint8_t data)
{
	m_out_p1_cb((offs_t)0, data);
}


//-------------------------------------------------
//  p2_w
//-------------------------------------------------

void qs1000_device::p2_w(uint8_t data)
{
	m_out_p2_cb((offs_t)0, data);
}


//-------------------------------------------------
//  p3_w
//-------------------------------------------------

void qs1000_device::p3_w(uint8_t data)
{
	m_out_p3_cb((offs_t)0, data);
}


//-------------------------------------------------
//  wave_w - process writes to wavetable engine
//-------------------------------------------------

void qs1000_device::wave_w(offs_t offset, uint8_t data)
{
	m_stream->update();

	LOG("QS1000 W[%x] %x\n", 0x200 + offset, data);

	switch (offset)
	{
		case 0x00:
		{
			int ch = m_wave_regs[0xe];

			if (data == 0)
			{
				// TODO
				for (int i = 0; i < 16; ++i)
					m_channels[ch].m_regs[i] = m_wave_regs[i];

				// Key on
				start_voice(ch);
			}
			if (data == 1)
			{
				// ?
			}
			else if (data == 2)
			{
				// Key off
				m_channels[ch].m_flags = (m_channels[ch].m_flags & ~QS1000_KEYON) | QS1000_RELEASE;
			}
			m_wave_regs[0] = data;
			break;
		}

		case 0x0e:
		{
			// Nexus 3D (u46) starts a sound with [211]0 [200]1, the global
			// parameters, then [20e]ch: no [200]0 follows, so the channel select
			// after an armed [200]1 starts the voice. (Its [211]3 [20e]ch [200]0
			// comes before the parameters and only restarts the channel briefly.)
			m_wave_regs[offset] = data;
			if (m_wave_regs[0x11] == 0 && m_wave_regs[0] == 1 && data < QS1000_CHANNELS)
			{
				for (int i = 0; i < 16; ++i)
					m_channels[data].m_regs[i] = m_wave_regs[i];
				start_voice(data);
				m_wave_regs[0] = 0xff;
			}
			break;
		}

		case 0x01:
		case 0x02:
		case 0x03:
		case 0x04:
		case 0x05:
		case 0x06:
		case 0x07:
		case 0x08:
		case 0x09:
		case 0x0a:
		case 0x0b:
		case 0x0c:
		case 0x0d:
		{
			if (m_wave_regs[0x11] == 3)
			{
				// Channel-specific write?
				m_channels[m_wave_regs[0xe]].m_regs[offset] = data;
			}
			else
			{
				// Global write?
				m_wave_regs[offset] = data;
			}
			break;
		}

		default:
			m_wave_regs[offset] = data;
	}
}


//-------------------------------------------------
//  sound_stream_update -
//-------------------------------------------------
void qs1000_device::sound_stream_update(sound_stream &stream)
{
	// Iterate over voices and accumulate sample data
	for (auto & chan : m_channels)
	{
		if (!(chan.m_flags & QS1000_PLAYING))
			continue;

		float const vol = float(chan.m_regs[8] * chan.m_regs[0xd]) * chan.m_level / (127.0f * 255 * 255 * 32768 * (1 << 18));
		float const lvol = chan.m_regs[6] * vol;
		float const rvol = chan.m_regs[7] * vol;

		uint32_t const bend = (chan.m_regs[4] & 0x80) ? 256 + (chan.m_regs[4] & 0x7f) * 2 : 256 - chan.m_regs[4];
		uint32_t const step = (chan.m_freq * QS1000_RATE_DIV * bend) >> 8;

		for (int samp = 0; samp < stream.samples(); samp++)
		{
			// linear interpolation between sample points (the 8-bit GM samples
			// run at 2-30 kHz: without it the images sound harsh)
			float const result = (chan.m_s0 + (chan.m_s1 - chan.m_s0) * chan.m_acc * (1.0f / (1 << 18))) * chan.m_env_level * chan.m_release;
			stream.add(0, samp, result * lvol);
			stream.add(1, samp, result * rvol);

			if (chan.m_flags & QS1000_RELEASE)
			{
				chan.m_release -= chan.m_release_step;
				if (chan.m_release <= 0)
					chan.m_flags &= ~QS1000_PLAYING;
			}

			chan.m_acc += step;
			while (chan.m_acc >= (1 << 18) && (chan.m_flags & QS1000_PLAYING))
			{
				chan.m_acc -= 1 << 18;
				if (!advance(chan))
					chan.m_flags &= ~QS1000_PLAYING;
			}
			if (!(chan.m_flags & QS1000_PLAYING))
				break;
		}
	}
}


bool qs1000_device::advance(qs1000_channel &chan)
{
	if (--chan.m_env_count == 0)
	{
		chan.m_env_level = rom_r(chan.m_env_addr++);
		if (chan.m_env_level == 0)
			return false;
		chan.m_env_count = chan.m_env_period;
	}

	if (chan.m_addr >= chan.m_loop_end)
	{
		// one-shot samples carry a loop of 0 to 2 samples at their end
		if (chan.m_loop_end <= chan.m_loop_start + 2)
			return false;
		chan.m_addr = chan.m_loop_start;
		chan.m_adpcm_signal = chan.m_adpcm_loop_signal;
		chan.m_adpcm_step = chan.m_adpcm_loop_step;
	}

	chan.m_s0 = chan.m_s1;
	if (chan.m_flags & QS1000_ADPCM)
	{
		if (chan.m_addr == chan.m_loop_start)
		{
			chan.m_adpcm_loop_signal = chan.m_adpcm_signal;
			chan.m_adpcm_loop_step = chan.m_adpcm_step;
		}
		uint8_t const data = rom_r(chan.m_addr >> 1);
		uint8_t const nibble = (BIT(chan.m_addr, 0) ? data : data >> 4) & 0xf;
		int const step = s_ima_step[chan.m_adpcm_step];
		int const diff = (step >> 3) + (BIT(nibble, 0) ? step >> 2 : 0) + (BIT(nibble, 1) ? step >> 1 : 0) + (BIT(nibble, 2) ? step : 0);
		chan.m_adpcm_signal = std::clamp(chan.m_adpcm_signal + (BIT(nibble, 3) ? -diff : diff), -32768, 32767);
		chan.m_adpcm_step = std::clamp(chan.m_adpcm_step + s_ima_index[nibble & 7], 0, 88);
		chan.m_s1 = chan.m_adpcm_signal;
	}
	else
	{
		auto const &filter = s_pcm_filter[chan.m_format];
		chan.m_s1 = m_expand[rom_r(chan.m_addr)] * filter.gain + chan.m_s1 * filter.pole;
	}
	chan.m_addr++;
	return true;
}


void qs1000_device::start_voice(int ch)
{
	uint32_t table_addr = (m_channels[ch].m_regs[0x01] << 16) | (m_channels[ch].m_regs[0x02] << 8) | m_channels[ch].m_regs[0x03];

	// Fetch the sound information
	uint16_t freq = (rom_r(table_addr + 0) << 8) | rom_r(table_addr + 1);
	uint16_t word1 = (rom_r(table_addr + 2) << 8) | rom_r(table_addr + 3);
	uint16_t base = (rom_r(table_addr + 4) << 8) | rom_r(table_addr + 5);

	LOG("[%.6x] Freq:%.4x  ????:%.4x  Addr:%.4x\n", table_addr, freq, word1, base);

	// See Raccoon World and Wyvern Wings nullptr sound
	if (freq == 0)
		return;

	// Fetch the sample pointers and flags
	uint8_t byte0 = rom_r(base);

	uint32_t start_addr;

	start_addr  = byte0 << 16;
	start_addr |= rom_r(base + 1) << 8;
	start_addr |= rom_r(base + 2) << 0;
	start_addr &= QS1000_ADDRESS_MASK;

	uint32_t loop_start;

	loop_start = (byte0 & 0xf0) << 16;
	loop_start |= rom_r(base + 3) << 12;
	loop_start |= rom_r(base + 4) << 4;
	loop_start |= rom_r(base + 5) >> 4;
	loop_start &= QS1000_ADDRESS_MASK;

	uint32_t loop_end;

	loop_end = (byte0 & 0xf0) << 16;
	loop_end |= (rom_r(base + 5) & 0xf) << 16;
	loop_end |= rom_r(base + 6) << 8;
	loop_end |= rom_r(base + 7);
	loop_end &= QS1000_ADDRESS_MASK;

	uint8_t byte8 = rom_r(base + 8);

	if (VERBOSE & LOG_GENERAL)
	{
		uint8_t byte9 = rom_r(base + 9);
		uint8_t byte10 = rom_r(base + 10);
		uint8_t byte11 = rom_r(base + 11);
		uint8_t byte12 = rom_r(base + 12);
		uint8_t byte13 = rom_r(base + 13);
		uint8_t byte14 = rom_r(base + 14);
		uint8_t byte15 = rom_r(base + 15);

		LOG("[%.6x] Sample Start:%.6x  Loop Start:%.6x  Loop End:%.6x  Params: %.2x %.2x %.2x %.2x %.2x %.2x %.2x %.2x\n", base, start_addr, loop_start, loop_end, byte8, byte9, byte10, byte11, byte12, byte13, byte14, byte15);
	}

	qs1000_channel &chan = m_channels[ch];
	chan.m_acc = 0;
	chan.m_addr = start_addr;
	chan.m_loop_start = loop_start;
	chan.m_loop_end = loop_end + 1;
	chan.m_freq = freq;
	chan.m_level = word1 & 0xff;
	chan.m_flags = QS1000_PLAYING | QS1000_KEYON;
	chan.m_format = BIT(byte8, 4, 2);
	chan.m_s0 = chan.m_s1 = 0;

	if (byte8 & 0x08)
	{
		// ADPCM addresses count nibbles: the header's are byte addresses.
		static const uint8_t end_nibble[4] = { 0, 0, 2, 1 };
		chan.m_flags |= QS1000_ADPCM;
		chan.m_addr = start_addr << 1;
		chan.m_loop_start = loop_start << 1;
		chan.m_loop_end = (loop_end << 1) + end_nibble[byte8 & 3];
		chan.m_adpcm_signal = chan.m_adpcm_loop_signal = 0;
		chan.m_adpcm_step = chan.m_adpcm_loop_step = 0;
	}

	static const uint8_t prescaler[4] = { 64, 16, 32, 8 };
	chan.m_env_period = (rom_r(base + 9) + 1) * prescaler[byte8 >> 6];
	chan.m_env_count = chan.m_env_period;
	chan.m_env_level = rom_r(base + 11);
	chan.m_env_addr = (rom_r(base + 12) << 8) | rom_r(base + 13);
	chan.m_release = 1.0f;
	chan.m_release_step = 1.0f / (RELEASE_UNIT * (rom_r(base + 10) + 1) * m_stream->sample_rate());

	advance(chan);
}
