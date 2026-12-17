// license:BSD-3-Clause
// copyright-holders:Philip Bennett
/***************************************************************************

    qs1000.h

    QS1000 device emulator.

***************************************************************************/

#ifndef MAME_SOUND_QS1000_H
#define MAME_SOUND_QS1000_H

#pragma once

#include "cpu/mcs51/i8052.h"
#include "dirom.h"

//**************************************************************************
//  TYPE DEFINITIONS
//**************************************************************************

// ======================> qs1000_device

class qs1000_device :   public device_t,
						public device_sound_interface,
						public device_rom_interface<24>
{
public:
	static constexpr feature_type imperfect_features() { return feature::SOUND; }

	// construction/destruction
	qs1000_device(const machine_config &mconfig, const char *tag, device_t *owner, uint32_t clock);

	void set_external_rom(bool external_rom) { m_external_rom = external_rom; }
	auto p1_in() { return m_in_p1_cb.bind(); }
	auto p2_in() { return m_in_p2_cb.bind(); }
	auto p3_in() { return m_in_p3_cb.bind(); }
	auto p1_out() { return m_out_p1_cb.bind(); }
	auto p2_out() { return m_out_p2_cb.bind(); }
	auto p3_out() { return m_out_p3_cb.bind(); }

	// external
	i8052_device &cpu() const { return *m_cpu; }
	void set_irq(int state);

	void wave_w(offs_t offset, uint8_t data);

	uint8_t p0_r();
	void p0_w(uint8_t data);

	uint8_t p1_r();
	void p1_w(uint8_t data);

	uint8_t p2_r();
	void p2_w(uint8_t data);

	uint8_t p3_r();
	void p3_w(uint8_t data);

	void qs1000_data_map(address_map &map) ATTR_COLD;
	void qs1000_prg_map(address_map &map) ATTR_COLD;

protected:
	// device-level overrides
	virtual const tiny_rom_entry *device_rom_region() const override ATTR_COLD;
	virtual void device_add_mconfig(machine_config &config) override ATTR_COLD;
	virtual void device_start() override ATTR_COLD;
	virtual void device_reset() override ATTR_COLD;

	// device_sound_interface overrides
	virtual void sound_stream_update(sound_stream &stream) override;

	// device_rom_interface overrides
	virtual void rom_bank_pre_change() override;

private:
	static constexpr unsigned QS1000_CHANNELS       = 32;
	static constexpr offs_t   QS1000_ADDRESS_MASK   = 0x00ffffff;
	// The stream runs at clock / 32 / QS1000_RATE_DIV (46875 Hz at 24 MHz rather
	// than 750 kHz): the samples are 16 kHz at most, the cost is per output sample.
	static constexpr unsigned QS1000_RATE_DIV       = 16;

	enum
	{
		QS1000_KEYON   = 1,
		QS1000_PLAYING = 2,
		QS1000_ADPCM   = 4,
		QS1000_RELEASE = 16
	};

	void start_voice(int ch);
	u8 rom_r(offs_t addr) { return m_rom_ptr ? m_rom_ptr[addr & m_rom_mask] : read_byte(addr); }

	const u8 *m_rom_ptr = nullptr;  // the region when it is all the ROM space sees (power-of-two size, mirrored)
	offs_t m_rom_mask = 0;

	bool                    m_external_rom;

	// Callbacks
	devcb_read8             m_in_p1_cb;
	devcb_read8             m_in_p2_cb;
	devcb_read8             m_in_p3_cb;

	devcb_write8            m_out_p1_cb;
	devcb_write8            m_out_p2_cb;
	devcb_write8            m_out_p3_cb;

	// Internal state
	sound_stream *                  m_stream;
	required_device<i8052_device>   m_cpu;

	// Wavetable engine
	uint8_t                           m_wave_regs[18];

	struct qs1000_channel
	{
		uint32_t          m_acc;
		uint32_t          m_addr;         // next source sample to fetch (counts nibbles in ADPCM)
		uint32_t          m_loop_start;
		uint32_t          m_loop_end;     // exclusive
		uint16_t          m_freq;
		uint16_t          m_flags;
		uint8_t           m_level;
		uint8_t           m_format;       // PCM reconstruction filter (descriptor byte 8 bits 4-5)

		float             m_s0, m_s1;     // the two samples being interpolated, 16-bit scale

		int32_t           m_adpcm_signal;
		int32_t           m_adpcm_step;
		int32_t           m_adpcm_loop_signal;
		int32_t           m_adpcm_loop_step;

		uint16_t          m_env_addr;     // next level of the envelope curve
		uint32_t          m_env_period;   // source samples per level
		uint32_t          m_env_count;
		uint8_t           m_env_level;
		float             m_release;      // 1 until the key off, then ramps down to 0
		float             m_release_step; // per output sample

		uint8_t           m_regs[16]; // FIXME
	};

	qs1000_channel                  m_channels[QS1000_CHANNELS];

	// fetch and decode the next source sample; false once the voice has ended
	bool advance(qs1000_channel &chan);

	float                           m_expand[256];        // companded PCM byte to linear
};


// device type definition
DECLARE_DEVICE_TYPE(QS1000, qs1000_device)

#endif // MAME_SOUND_QS1000_H
