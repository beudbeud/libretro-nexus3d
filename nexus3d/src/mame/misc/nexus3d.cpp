// license:BSD-3-Clause
// copyright-holders:Scott Stone
/************************************************************************

    NEXUS 3D Version 1.0 Board from Interpark

    Games on this platform:

    Arcana Heart FULL, Examu Inc, 2006

    MagicEyes VRENDER 3D Soc (200 MHz ARM920T CPU / GFX / Sound)
    Also Has 2x QDSP QS1000 for sound

    TODO:
    - hang at very beginning, cfr. driver inits
    - identify where the palette is for the texture RAM (8bpp)

*/

#include "emu.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include "cpu/arm7/arm7.h"
#include "machine/nvram.h"
#include "machine/nandflash.h"
#include "sound/qs1000.h"
#include "speaker.h"
#include "emupal.h"
#include "screen.h"
#include "debugger.h"
#include "n3dhw.h"
#include "nexus3d_gm.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>

// Cabinet inputs, set by the front end once a frame. Per player: bits 0-7 are
// that player's byte (up, down, left, right, buttons 1-4), bits 8-15 its share
// of the system byte at 0x8d000000 (coin 1/2, start 1/2, test, service), laid
// out as the game's input test reads them. Active high here, low on the bus.
std::atomic<uint32_t> g_n3d_joy[2];

n3d_hw_state g_n3d_hw;

//#include "machine/i2cmem.h"


namespace {

class nexus3d_state : public driver_device
{
public:
	nexus3d_state(const machine_config &mconfig, device_type type, const char *tag)
		: driver_device(mconfig, type, tag),
		m_maincpu(*this, "maincpu"),
		m_mainram(*this, "mainram", 0x02000000, ENDIANNESS_LITTLE),
		m_fbram(*this, "fbram", 0x01000000, ENDIANNESS_LITTLE),
		m_texram(*this, "texram", 0x08000000, ENDIANNESS_LITTLE),
		m_vtxram(*this, "vtxram", 0x01000000, ENDIANNESS_LITTLE),
		m_ram46(*this, "ram46", 0x01000000, ENDIANNESS_LITTLE),
		m_nand(*this, "nand"),
		m_screen(*this, "screen"),
		m_palette(*this, "palette"),
		m_qs1000(*this, "qs1000"),
		m_qs1000_rom(*this, "qs1000:cpu"),
		m_qs1000b(*this, "qs1000b"),
		m_gm(*this, "gm")
	{ }

	void nexus3d(machine_config &config);

	void init_acheart();
	void init_acheartf();

private:
	required_device<arm7_cpu_device> m_maincpu;
	memory_share_creator<uint32_t> m_mainram;
	memory_share_creator<uint32_t> m_fbram;
	memory_share_creator<uint32_t> m_texram;
	memory_share_creator<uint32_t> m_vtxram;
	memory_share_creator<uint32_t> m_ram46;

	// The ARM's bus (arm7bus.h): the RAM in place, the rest decoded here
	// (the old nexus3d_map, kept under #if 0).
	uint32_t bus_r(offs_t a, uint32_t mem_mask);
	void bus_w(offs_t a, uint32_t data, uint32_t mem_mask);

	// VRENDER 3D rasteriser (see vrender_w).
	uint32_t m_vregs[0x100]{};
	// Its two 640x480 RGB565 buffers, pages 0x38 and 0x39 (0x07000000 and
	// 0x07200000 on the board, tiled; the CPU never touches them).
	uint16_t m_target[2][640 * 480]{};
	uint32_t m_draw_target = 0;            // the one drawn into (page in 0xb0)
	uint32_t m_show_target = 0;            // the one on show (page in 0x98)

	// The display: an RGB layer the CPU writes, over the 3D engine's buffer.
	uint32_t m_display_base = 0x02000000;  // 0xc0001c24: start address of the RGB layer
	uint32_t m_color_key = 0;              // 0xc0001c50: bit 16 on, the RGB layer's transparent colour
	void vrender_w(offs_t offset, uint32_t data, uint32_t mem_mask = ~0);
	void draw_primitive();
	void fill_rect();
	// The state of one primitive, decoded once from the registers.
	struct prim_state
	{
		bool textured, keyed, blend;
		uint16_t key;
		uint32_t page;
		uint32_t ox, oy, w, h, fmt;   // texture inside the page, in words (see texel)
		uint32_t fs, fd;              // blend factors (0x30)
	};
	prim_state decode_prim_state() const;
	void draw_triangle(float const *v0, float const *v1, float const *v2, prim_state const &st);
	template <bool Textured, bool Blend> void raster_triangle(float const *v0, float const *v1, float const *v2, prim_state const &st);
	uint16_t m_clut[256]{};                // palette latched by command 0x13

	// Hardware mode (see n3dhw.h): what the CPU wrote to the texture RAM (2 KB
	// tiles) and to the RGB layer's two buffers (rows) since the last snapshot.
	std::vector<uint64_t> m_hw_texdirty;
	uint64_t m_hw_fbdirty[(0x12c000 / 0x500 + 63) / 64]{};
	bool m_hw_texany = false, m_hw_fbany = false;
	void hw_flush();
	void hw_postload();
	void hw_display();

	// N3D_VAUDIT=1: what the emulation leaves out of the video, listed on
	// stderr at exit: count, first frame and the first values seen.
	struct vaudit_entry { uint64_t count = 0, first = 0; std::vector<uint32_t> values; bool more = false; };
	std::map<std::pair<std::string_view, uint32_t>, vaudit_entry> m_vaudit;
	bool m_vaudit_on = false;
	void vaudit(std::string_view what, uint32_t where, uint32_t value);
	void vaudit_dump();
	void hw_triangle(float const *v0, float const *v1, float const *v2, prim_state const &st, bool first);
	[[gnu::always_inline]] inline uint16_t texel(prim_state const &st, int u, int v) const;
	[[gnu::always_inline]] inline uint16_t texword(uint32_t page, uint32_t x, uint32_t y) const;
	required_device<samsung_k9f2g08u0m_device> m_nand;
	required_device<screen_device> m_screen;
	required_device<palette_device> m_palette;

	// Sound: the ARM writes command bytes to a latch at 0x8d800000; the
	// QS1000's 8051 (program u46) takes them on INT0 and reads them at data
	// address 0x100 with P1.7 low, then pulses P1.6. With P1.5 low its MOVX
	// reads go to u46 instead, 64 KB bank in P1.0-P1.4.
	required_device<qs1000_device> m_qs1000;
	required_region_ptr<uint8_t> m_qs1000_rom;
	uint8_t m_snd_latch = 0;
	uint8_t m_qs_p1 = 0xff;
	void snd_latch_w(uint8_t data);
	uint8_t qs1000_ext_r(offs_t offset);
	void qs1000_p1_w(uint8_t data);

	// Music: u46 sends General MIDI out of its UART (31250 baud) to a second
	// QS1000, here running the QSound MIDI player u107 (Eolith boards) on the
	// qs1001a GM bank. Its TxD pin drives the second chip's RxD: the level
	// changes are queued with the sender's time, the receiver replays them at
	// its own time. The sender is scheduled first in each timeslice, so the
	// receiver never reads ahead of it.
	required_device<qs1000_device> m_qs1000b;
	static constexpr unsigned MIDI_QUEUE = 1024;
	uint32_t m_midi_sec[MIDI_QUEUE]{};
	int64_t m_midi_atto[MIDI_QUEUE]{};
	uint8_t m_midi_level[MIDI_QUEUE]{};
	uint32_t m_midi_head = 0, m_midi_tail = 0;
	uint8_t m_midi_txd = 1, m_midi_rxd = 1;
	void qs1000_p3_w(uint8_t data);
	uint8_t qs1000b_p3_r();

	// Without those ROMs, the same MIDI bytes (taken from u46's SBUF) can
	// play through a General MIDI SoundFont instead.
	required_device<n3d_gmsynth_device> m_gm;
	bool m_music_choice = false;           // both can play: g_n3d_gm_prefer decides

//  uint32_t nexus3d_unk2_r();
//  uint32_t nexus3d_unk3_r();
//  void nexus3d_unk2_w(uint32_t data);
//  void nexus3d_unk3_w(uint32_t data);

	virtual void machine_start() override ATTR_COLD;
	virtual void machine_reset() override ATTR_COLD;
	virtual void video_start() override ATTR_COLD;
	uint32_t screen_update(screen_device &screen, bitmap_ind16 &bitmap, const rectangle &cliprect);
	void screen_vblank(int state);

	uint32_t m_intpend = 0, m_intmask = 0, m_intlevel = 0;
	uint32_t int_pending_r();
	void int_ack_w(uint32_t data);
	uint32_t int_level_r();
	uint32_t int_mask_r();
	void int_mask_w(offs_t offset, uint32_t data, uint32_t mem_mask = ~0);
	void IntReq(int level);

	uint32_t vrender3d_status_r();
	uint16_t gpio2_in_r();
	uint16_t gpio15_in_r();
	bool m_dip_ack = false;
	uint32_t m_dip_reads = 0;

	// N3D_PCPROF=<file>: guest PC histogram, sampled every 2 us of emulated time.
	std::map<uint32_t, uint64_t> m_pcprof;
	static inline attotime const TICK_PERIOD = attotime::from_hz(1000);
	TIMER_CALLBACK_MEMBER(tick) { IntReq(10); }
	TIMER_CALLBACK_MEMBER(pcprof_sample) { m_pcprof[m_maincpu->pc()]++; }
	void pcprof_dump()
	{
		if (FILE *f = std::fopen(std::getenv("N3D_PCPROF"), "w"))
		{
			for (auto const &[pc, n] : m_pcprof)
				std::fprintf(f, "%08x %llu\n", pc, (unsigned long long)n);
			std::fclose(f);
		}
	}

	uint16_t i2c_r(offs_t offset);
	void i2c_w(offs_t offset, uint16_t data);
	uint8_t rtc_r(uint8_t reg);
	uint16_t m_i2c[4] = { };     // IICCON, IICSTAT, IICADD, IICDS
	uint8_t m_i2c_dev = 0;       // slave of the current transfer
	uint32_t m_i2c_count = 0;    // bytes sent since the start
	uint32_t m_i2c_addr = 0;     // EEPROM word address
	bool m_i2c_skip = false;     // first resume of a read ends the address phase
	uint8_t m_eeprom[0x800];     // 24C16 settings and bookkeeping

	uint32_t timer_status_r();
	void timer_status_w(offs_t offset, uint32_t data, uint32_t mem_mask = ~0);
	uint32_t timer_count_r();
	void timer_count_w(offs_t offset, uint32_t data, uint32_t mem_mask = ~0);
	uint32_t m_timer_status = 0;
	uint32_t m_timer_count = 0;
	emu_timer  *m_timer = nullptr;
	TIMER_CALLBACK_MEMBER(timercb);
	bool m_timer_irq = false;
	bool m_timer_result = false;

	uint32_t crtc_vblank_r();
	uint32_t m_vblank_poll_pc = 0;
	bool m_vs_pending = false;   // 0xc0001846 bit 1: set at the vblank start, written 1 to clear
};

void nexus3d_state::video_start()
{
	// ...
}

uint32_t nexus3d_state::screen_update(screen_device &screen, bitmap_ind16 &bitmap, const rectangle &cliprect)
{
	if (g_n3d_hw.enabled)
	{
		hw_flush();
		hw_display();
		return 0;
	}
	uint16_t const *const fbram = reinterpret_cast<uint16_t *>(m_fbram.target());
	int const width = 640;

	// TODO: framebuffer upload should draw on request and probably be with a defined base somewhere
	uint16_t const *const visible = fbram + ((m_display_base - 0x02000000) & 0xffffff) / 2;

	uint32_t const dx = cliprect.left();
	for (int y = cliprect.top(); y <= cliprect.bottom(); y++)
		std::copy_n(&visible[(y * width) + dx], width, &bitmap.pix(y, dx));
	if (BIT(m_color_key, 16))
		for (int y = cliprect.top(); y <= cliprect.bottom(); y++)
		{
			uint16_t *const line = &bitmap.pix(y, dx);
			uint16_t const *const under = &m_target[m_show_target][y * width + dx];
			std::transform(line, line + width, under, line, [key = uint16_t(m_color_key)] (uint16_t rgb, uint16_t target) { return rgb == key ? target : rgb; });
		}

	return 0;
}

uint32_t nexus3d_state::vrender3d_status_r()
{
	return (0xbf<<16) | m_screen->vpos();
}

void nexus3d_state::IntReq(int level)
{
	if (level != -1)
	{
		m_intlevel = level;
		m_intpend |= 1 << level;
	}
	uint32_t inten = m_intmask ^ 0xffffffff;

	if (m_intpend & inten)
		m_maincpu->set_input_line(arm7_cpu_device::ARM7_IRQ_LINE, ASSERT_LINE);
	else
		m_maincpu->set_input_line(arm7_cpu_device::ARM7_IRQ_LINE, CLEAR_LINE);
}


uint32_t nexus3d_state::int_mask_r()
{
	return m_intmask;
}

void nexus3d_state::int_mask_w(offs_t offset, uint32_t data, uint32_t mem_mask)
{
	COMBINE_DATA(&m_intmask);
}

uint32_t nexus3d_state::int_pending_r()
{
	return m_intpend;
}

void nexus3d_state::int_ack_w(uint32_t data)
{
	m_intpend &= ~data;
	IntReq(-1);
}

// The pending, enabled source the handler should serve: the lowest one (a
// guess at the priority). Answering the last one raised starved the vblank
// once the tick (IRQ 10) came in: the game served 10 forever.
uint32_t nexus3d_state::int_level_r()
{
	uint32_t const active = m_intpend & ~m_intmask;
	return active ? std::countr_zero(active) : m_intlevel;
}

// GPIO port 2 input. Pin 12 acknowledges each strobe (port 2 pin 13) of the
// board's dip switch controller: the game waits for it high, then low
// (0x8d608 polls it). Toggling on every read satisfies both waits.
uint16_t nexus3d_state::gpio2_in_r()
{
	m_dip_ack = !m_dip_ack;
	return m_dip_ack ? 0x1000 : 0;
}

// GPIO port 15 input. Pins 6-13 carry the controller's byte, active low,
// read one pin at a time (0x8d850). Arcana Heart Full asks for a count, N
// bytes to compare with a table, then reads until 0xff: the first byte (8
// reads) answers N = 0, the next ones 0xff.
// TODO: the controller's real answer (the dip switches themselves?)
uint16_t nexus3d_state::gpio15_in_r()
{
	return (m_dip_reads++ < 8) ? 0x3fc0 : 0;
}

// I2C master in the Samsung IIC layout (the game's driver is at 0x92e00).
// On the bus: a 24C16 at 0xa0-0xae (settings, coin and play counters) and a
// DS1307-like clock at 0xd0 (read at 0x933a8, set at 0x931cc). The clock
// follows the host's, so the writes are dropped.
uint8_t nexus3d_state::rtc_r(uint8_t reg)
{
	// N3D_RTC=YYYYMMDDhhmmss: a fixed start time, for runs that can be compared
	static time_t const fixed = []() -> time_t {
		std::tm t{};
		char const *const e = std::getenv("N3D_RTC");
		if (!e || std::sscanf(e, "%4d%2d%2d%2d%2d%2d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6)
			return 0;
		t.tm_year -= 1900;
		t.tm_mon--;
		t.tm_isdst = -1;
		return std::mktime(&t);
	}();
	system_time now;
	if (fixed)
		now.set(fixed + machine().time().seconds());
	else
		machine().current_datetime(now);
	system_time::full_time const &t = now.local_time;
	auto const bcd = [](int v) -> uint8_t { return (v / 10) << 4 | v % 10; };
	switch (reg)
	{
	case 0: return bcd(t.second);
	case 1: return bcd(t.minute);
	case 2: return bcd(t.hour);
	case 3: return t.weekday + 1;
	case 4: return bcd(t.mday);
	case 5: return bcd(t.month + 1);
	case 6: return bcd(t.year % 100);
	default: return 0;
	}
}

uint16_t nexus3d_state::i2c_r(offs_t offset)
{
	return m_i2c[offset & 3];
}

void nexus3d_state::i2c_w(offs_t offset, uint16_t data)
{
	switch (offset & 3)
	{
	case 0:
		// Clearing the pending bit moves the next byte.
		if ((m_i2c[0] & 0x10) && !(data & 0x10) && (m_i2c[1] & 0x20))
		{
			bool const eeprom = (m_i2c_dev & 0xf0) == 0xa0;
			uint32_t const block = (m_i2c_dev >> 1) & 7;
			if (m_i2c[1] & 0x40)
			{
				if (m_i2c_count++ == 0)
					m_i2c_addr = (block << 8) | (m_i2c[3] & 0xff);
				else if (eeprom)
				{
					m_eeprom[m_i2c_addr] = m_i2c[3];
					m_i2c_addr = (m_i2c_addr & ~0xf) | ((m_i2c_addr + 1) & 0xf);   // 16-byte page
				}
			}
			else if (m_i2c_skip)
				m_i2c_skip = false;
			else
			{
				m_i2c[3] = eeprom ? m_eeprom[m_i2c_addr] : (m_i2c_dev & 0xfe) == 0xd0 ? rtc_r(m_i2c_addr) : 0;
				m_i2c_addr = (m_i2c_addr + 1) & 0x7ff;
			}
			data |= 0x10;
		}
		m_i2c[0] = data;
		break;
	case 1:
		if (data & 0x20)   // start: IICDS holds the slave address
		{
			m_i2c_dev = m_i2c[3];
			m_i2c_count = 0;
			m_i2c_skip = !(data & 0x40);
			if (m_i2c_skip)
				m_i2c_addr = (((m_i2c_dev >> 1) & 7) << 8) | (m_i2c_addr & 0xff);
			m_i2c[0] |= 0x10;
		}
		m_i2c[1] = data & ~1;   // always acknowledged
		break;
	default:
		m_i2c[offset & 3] = data;
		break;
	}
}

uint32_t nexus3d_state::timer_status_r()
{
	uint32_t res = (m_timer_status & ~0x30) | ((m_timer_irq == true) << 5) | ((m_timer_result == true) << 4);
	return res;
}

void nexus3d_state::timer_status_w(offs_t offset, uint32_t data, uint32_t mem_mask)
{
	COMBINE_DATA(&m_timer_status);
	//printf("%08x %08x\n",m_timer_status, m_timer_count);

	if (m_timer_status & 0x20)
		m_timer_irq = false;

	if (m_timer_status & 8)
	{
		m_timer_result = false;
		// TODO: unknown formula, should be counter / (bits 0-1 and maybe 2)
		attotime period = attotime::from_hz(14318180 * 3);
		m_timer->adjust(period);
	}
}

uint32_t nexus3d_state::timer_count_r()
{
	return m_timer_count;
}

void nexus3d_state::timer_count_w(offs_t offset, uint32_t data, uint32_t mem_mask)
{
	COMBINE_DATA(&m_timer_count);
}

TIMER_CALLBACK_MEMBER(nexus3d_state::timercb)
{
	m_timer_result = true;
	m_timer_status &= ~8;
	#if 0
	if (m_timer_irq == false && m_timer_status & 0x10)
	{
		m_timer_irq = true;
		// lv 10 (the only enabled irq at POST) should be UART
		IntReq(?);
	}
	#endif
}


uint32_t nexus3d_state::crtc_vblank_r()
{
	uint16_t res = (m_vs_pending<<1) | (m_screen->hblank()<<0);

	// Waiting for the vblank is a loop on this read (0x935dc, ~50k reads a
	// frame): on the second read in a row from one PC, sleep until the vblank.
	// One-off reads (read-modify-write at 0x935a4) are left alone.
	if (!machine().side_effects_disabled())
	{
		uint32_t const pc = m_maincpu->pc();
		// At most one tick at a time: a sleeping CPU takes no interrupt.
		if (!m_vs_pending && pc == m_vblank_poll_pc)
			m_maincpu->spin_until_time(std::min(m_screen->time_until_vblank_start(), TICK_PERIOD));
		m_vblank_poll_pc = pc;
	}

	return (res<<16);
}

// What emumem made of the map below: an 8-bit handler on its byte lanes (in
// lane order), a 16-bit one on its halves (offset in halfwords), umask32
// 0xffff0000 the upper half only; reads of nothing (and nopr) answer 0.
uint32_t nexus3d_state::bus_r(offs_t a, uint32_t mem_mask)
{
	uint32_t r = 0;
	switch (a)
	{
	case 0x8c000000: return ~(g_n3d_joy[0].load() & 0xff);
	case 0x8c800000: return ~(g_n3d_joy[1].load() & 0xff);
	case 0x8d000000: return ~((g_n3d_joy[0].load() | g_n3d_joy[1].load()) >> 8 & 0xff);
	case 0x9c000000:
		for (int lane = 0; lane < 4; lane++)
			if (mem_mask & (0xffu << 8 * lane))
				r |= uint32_t(m_nand->data_r()) << 8 * lane;
		return r;
	case 0xc0000808: return int_mask_r();
	case 0xc0000810: return int_pending_r();
	case 0xc0000814: return int_level_r();
	case 0xc0000d00:
	case 0xc0000d04:
		if (mem_mask & 0x0000ffff) r |= i2c_r((a - 0xc0000d00) >> 1);
		if (mem_mask & 0xffff0000) r |= uint32_t(i2c_r(((a - 0xc0000d00) >> 1) + 1)) << 16;
		return r;
	case 0xc0000f4c: return (mem_mask & 0xffff0000) ? uint32_t(gpio2_in_r()) << 16 : 0;
	case 0xc00010ec: return (mem_mask & 0xffff0000) ? uint32_t(gpio15_in_r()) << 16 : 0;
	case 0xc0001844: return crtc_vblank_r();
	case 0xe0000014: return vrender3d_status_r();
	}
	if (a - 0xc0000200 > 0xbc && machine().allow_logging() && !machine().side_effects_disabled())
		m_maincpu->logerror("%s: unmapped program memory read from %08X & %08X\n", machine().describe_context(), a, mem_mask);
	if (m_vaudit_on)
		vaudit("read, unmapped (answers 0)", a, m_maincpu->pc());
	return 0;
}

void nexus3d_state::bus_w(offs_t a, uint32_t data, uint32_t mem_mask)
{
	if (a - 0xe0000000 < 0x400)
	{
		vrender_w((a - 0xe0000000) >> 2, data, mem_mask);
		return;
	}
	switch (a)
	{
	case 0x8d800000:
		if (mem_mask & 0xff)
			snd_latch_w(data);
		return;
	case 0x9c000010:
	case 0x9c000018:
		for (int lane = 0; lane < 4; lane++)
			if (mem_mask & (0xffu << 8 * lane))
			{
				if (a == 0x9c000010)
					m_nand->command_w(data >> 8 * lane);
				else
					m_nand->address_w(data >> 8 * lane);
			}
		return;
	case 0xc0000808: int_mask_w(0, data, mem_mask); return;
	case 0xc0000810: int_ack_w(data); return;
	case 0xc0000d00:
	case 0xc0000d04:
		if (mem_mask & 0x0000ffff) i2c_w((a - 0xc0000d00) >> 1, data);
		if (mem_mask & 0xffff0000) i2c_w(((a - 0xc0000d00) >> 1) + 1, data >> 16);
		return;
	case 0xc0001c24:
		m_display_base = data;
		return;
	case 0xc0001c28:   // pitch in bytes, always 0x500
		return;
	case 0xc0001c50:
		COMBINE_DATA(&m_color_key);
		return;
	case 0xc0001844:
		if (data & mem_mask & 0x00020000)
			m_vs_pending = false;
		return;
	case 0xc0000800:   // the interrupt acknowledge, also written to 0x810
		return;
	case 0xc0000910:   // "ROP" data and register, nothing done with them
	case 0xc000091c:
		if (m_vaudit_on)
			vaudit("write, ignored (ROP)", a, data);
		return;
	}
	if (m_vaudit_on)
		vaudit("write, unmapped", a, data);
	if (machine().allow_logging() && !machine().side_effects_disabled())
		m_maincpu->logerror("%s: unmapped program memory write to %08X = %08X & %08X\n", machine().describe_context(), a, data, mem_mask);
}

#if 0   // the ARM's address map under emumem, now bus_r/bus_w and the RAM of machine_start
void nexus3d_state::nexus3d_map(address_map &map)
{
	map(0x00000000, 0x01ffffff).ram().share("mainram");
	map(0x02000000, 0x02ffffff).ram().share("fbram"); // the RGB layer's two 640x480 RGB565 buffers, then 8bpp textures (the game uses all 16 MB)

	// More RAM, all used: the game decodes data at 0x03000000-0x0331ffff, keeps
	// vertex rings at 0x0372c000 (sprites and the stage) and 0x03740000 up
	// (the fighters), and writes 0x03a6-0x03dd, 0x0409-0x0440 and 0x046c.
	map(0x03000000, 0x03ffffff).ram().share("vtxram");
	map(0x04000000, 0x04ffffff).ram().share("ram46");

	// Texture RAM: pages of 1024x1024 RGB565 texels, tiled (see texel()).
	map(0x60000000, 0x67ffffff).ram().share("texram");

	// actually USB hubs (prints "USB STRAGE" if 0)
	map(0x8c000000, 0x8c000003).lr32(NAME([] { return ~(g_n3d_joy[0].load() & 0xff); }));
	map(0x8c800000, 0x8c800003).lr32(NAME([] { return ~(g_n3d_joy[1].load() & 0xff); }));
	map(0x8d000000, 0x8d000003).lr32(NAME([] { return ~((g_n3d_joy[0].load() | g_n3d_joy[1].load()) >> 8 & 0xff); }));

	map(0x8d800000, 0x8d800000).w(FUNC(nexus3d_state::snd_latch_w));

	// flash
	map(0x9C000000, 0x9C000003).r(m_nand, FUNC(nand_device::data_r));
	map(0x9C000010, 0x9C000013).w(m_nand, FUNC(nand_device::command_w));
	map(0x9C000018, 0x9C00001b).w(m_nand, FUNC(nand_device::address_w));

	// read on irq 9 service, unknown purpose
	map(0xc0000200, 0xc00002bf).nopr();

	// on irq, acknowledge happens to both 800 and 810 ports
	map(0xc0000800, 0xc0000803).nopw();
	map(0xc0000808, 0xc000080b).rw(FUNC(nexus3d_state::int_mask_r), FUNC(nexus3d_state::int_mask_w));
	map(0xc0000810, 0xc0000813).rw(FUNC(nexus3d_state::int_pending_r), FUNC(nexus3d_state::int_ack_w));
	map(0xc0000814, 0xc0000817).r(FUNC(nexus3d_state::int_level_r));

	// lots of accesses in this range
	// 0xc00018xx seems CRTC related
	// 0xc000091x loads a "gfx charset"?
	map(0xc0000910, 0xc0000913).w(FUNC(nexus3d_state::rop_data_w));
	map(0xc000091c, 0xc000091f).w(FUNC(nexus3d_state::rop_register_w)).umask32(0xffff0000);

	map(0xc0000d00, 0xc0000d07).rw(FUNC(nexus3d_state::i2c_r), FUNC(nexus3d_state::i2c_w));

	map(0xc0001844, 0xc0001847).r(FUNC(nexus3d_state::crtc_vblank_r));
	map(0xc0001c24, 0xc0001c2b).w(FUNC(nexus3d_state::draw_target_w));

//  map(0xc0000f40, 0xc0000f4f).ram();
//  map(0xC0000F44, 0xC0000F47) (nexus3d_unk2_r, nexus3d_unk2_w ) // often, status for something.
	// GPIO: ports of 0x20 bytes from 0xc0000f00, input level at +0xe.
	map(0xc0000f4c, 0xc0000f4f).r(FUNC(nexus3d_state::gpio2_in_r)).umask32(0xffff0000);
	map(0xc00010ec, 0xc00010ef).r(FUNC(nexus3d_state::gpio15_in_r)).umask32(0xffff0000);

	map(0xe0000000, 0xe00003ff).w(FUNC(nexus3d_state::vrender_w));
	map(0xe0000014, 0xe0000017).r(FUNC(nexus3d_state::vrender3d_status_r));

//  map(0xe0000000, 0xe00000ff) General / Control registers
//  map(0xe0000300, 0xe00003ff) GTE constant vector registers

}
#endif

static INPUT_PORTS_START( nexus3d )
INPUT_PORTS_END

// ---- VRENDER 3D ------------------------------------------------------------
//
// What the game was seen doing (Arcana Heart Full, attract mode). The game's
// command writer is at 0x8e4f4/0x8e5d4, its table of command headers at
// 0xe366c (12 bytes each: header, field, count).
// - 0xe0000020 + 8 * k take command words whose top nibble is k + 4; header
//   0xf (0x8e170) writes a run of registers (count - 1 in bits 16-23).
// - 0x20, low bits = an action: 0x00 after every primitive, 0x1b after a new
//   page in 0x38, 0x13 loads the CLUT (after 0x48), 0x0b after a rectangle
//   (0x8ed50), 0x04 at init. Only 0x13 is acted on here.
// - 0x28 flags, from the game's flag table at 0xe371c and the sprite code at
//   0x3b5e0: bit 1 texture, bit 3 colour key (0x40, magenta 0xf81f), bit 4
//   always set, bit 7 blending (set when the vertex alpha is < 1 or for
//   additive sprites).
// - 0x30 blend factors (0x8e7f8): source in bits 0-4, destination in bits
//   5-9, each from {1, 0x11, 2, 0x12, 4, 0x14, 8, 0x18}, which reads as D3D's
//   ZERO, ONE, SRCCOLOR, INVSRCCOLOR, SRCALPHA, INVSRCALPHA, DESTALPHA,
//   INVDESTALPHA (bit 4 = inverse). Seen: 0x284 (alpha blend, always set)
//   and 0x224 (SRCALPHA, ONE: additive). Names are a guess from that order.
// - 0x38 the texture page (2 MB each from 0x60000000), also the page the CLUT
//   is read from when 0x13 is issued.
// - 0x48 CLUT origin (0x8ee40 / 0x8eec0): x/2 in bits 0-7, y/2 in bits 8-15,
//   bit 9 of x and y in bits 25 and 26, bit 17 set for a 256-entry (8bpp)
//   CLUT. 256 RGB565 entries as an 8x32 block of words.
// - 0x50/0x54 texture descriptor (built at 0x8e690 from the texture record
//   used at 0x92a10): 0x54 = x/2 | y/2 << 8 | (width/2 - 1) << 16 |
//   (height/2 - 1) << 24 of the texture inside the page, in words; 0x50 bits
//   25/26 = bit 9 of x/y, bits 18-20 the format: 2 8bpp (sprites), 4 RGB565
//   (stage backgrounds), 0 4bpp (the dialogue font, high nibble of each
//   byte first), bit 16 = the texture is a map of 8x8 tiles (the test mode's
//   text: its font is at tile 0x1020 of the same page). Vertex u/v count
//   texels from that origin.
// - 0x60 c0000042 for textured, c0000050 for untextured primitives (colour
//   source/combiner?). 0xb0 = the draw target, page 0x38 or 0x39 in bits
//   16-25, 0x98 the one on show, swapped in the vblank; 0xb8 = clip 01df027f
//   (479, 639).
// - Display: the "MES_MLC" layer controller at 0xc0001c00 (the game's driver
//   is at 0x945a8, its set-up at 0x12b0). The game enables an RGB layer,
//   which shows main RAM from 0xc0001c24 (two buffers, 0x02000000 and
//   0x02096000, swapped at 0x18a4), over the 3D engine's layer, which has a
//   position and a size (0xc0001c0c/10) but no address: it shows the page in
//   0x98. 0xc0001c50 = 0x1f81f is the RGB layer's transparent colour (bit 16
//   on). Only the CPU writes that layer: the boot messages, then clears to
//   0xf81f between scenes (0x1854) that let the 3D layer through. The key never
//   applies to the 3D layer, where additive effects do saturate to 0xf81f.
//   Upstream MAME, which came to the same layers, has the pages at 0x07000000.
// - 0x70..0x84 draw one primitive (0x8ef48, built at 0x8f17c): 0x78 points
//   (low 4 bits = vertex count - 1, 3 seen) at 16-float vertices x, y, z, w, ?,
//   ?, ?, ?, a, r, g, b, u, v, ?, ? in RAM at 0x03000000-0x03ffffff (rings
//   at 0x0372c000 for sprites, 0x800 bytes a stage quad, and from 0x03740000
//   for the fighters), one primitive per 0x100 bytes. x/y are screen pixels
//   so far (z = w = 1). Colours and u/v are interpolated (Gouraud gradients
//   make the menu backgrounds).
// - Quads are 4 vertices: sprites give TL, TR, BL, BR (a strip, 0x70 =
//   e2470003), stage background quads BL, TL, TR, BR (a fan, 0x70 =
//   e2270003); they are not parallelograms once the stage floor is in
//   perspective. Bits 16-23 of 0x70 are taken as strip/fan, a guess.
// - Texture pages are 1024x1024 16-bit words, in 32x32 tiles (the game's own
//   writer is at 0x8fa84); 8bpp textures hold two texels a word (u even in the
//   low byte).
// - IRQ 10 is a periodic timer tick (0xa2d6c, coin debouncer at 0x850 every
//   second tick); IRQ 1 is the vblank. The handler serves the source read at
//   0xc0000814 and acks it, so that must name a pending source.
// - The boot messages are shown from 0x00000008 (4 pixels into the first
//   buffer of the RGB layer). Nothing is drawn into a texture page. Hardware
//   mode (n3dhw.h) relies on that.
// TODO: real 3D (the matrix at 0xe0000300), z, the other state words.

uint16_t nexus3d_state::texword(uint32_t page, uint32_t x, uint32_t y) const
{
	x &= 0x3ff;
	y &= 0x3ff;
	uint32_t const addr = ((page & 0x3f) << 21)
		| ((y << 11) & 0x1f0000) | ((x << 6) & 0xf800)
		| ((y << 6) & 0x780) | ((x << 2) & 0x78)
		| ((y & 1) << 2) | ((x & 1) << 1);
	return reinterpret_cast<uint16_t const *>(m_texram.target())[addr >> 1];
}

// A primitive's state: flags (0x28), page (0x38), key (0x40), blend factors
// (0x30) and the texture descriptor of 0x50/54 (origin and size in the page,
// in words, and the format; see the VRENDER notes).
nexus3d_state::prim_state nexus3d_state::decode_prim_state() const
{
	prim_state st;
	uint32_t const flags = m_vregs[0x28 / 4];
	st.textured = flags & 0x02;
	st.keyed = flags & 0x08;
	st.blend = flags & 0x80;
	st.page = m_vregs[0x38 / 4] & 0x3ff;
	st.key = m_vregs[0x40 / 4] & 0xffff;
	uint32_t const t0 = m_vregs[0x50 / 4], t1 = m_vregs[0x54 / 4];
	st.ox = ((t1 & 0xff) << 1) | (BIT(t0, 25) << 9);
	st.oy = (((t1 >> 8) & 0xff) << 1) | (BIT(t0, 26) << 9);
	st.w = (((t1 >> 16) & 0xff) + 1) << 1;
	st.h = ((t1 >> 24) + 1) << 1;
	st.fmt = ((t0 >> 18) & 7) | (BIT(t0, 16) << 3);
	st.fs = m_vregs[0x30 / 4] & 0x1f;
	st.fd = (m_vregs[0x30 / 4] >> 5) & 0x1f;
	return st;
}

// x % m, the division only when x is out of range.
static inline uint32_t wrap(uint32_t x, uint32_t m) { return x < m ? x : x % m; }

// One texel of the current texture, u/v in texels from its origin.
uint16_t nexus3d_state::texel(prim_state const &st, int u, int v) const
{
	uint32_t const y = st.oy + wrap(uint32_t(v), st.h);
	switch (st.fmt)
	{
	case 0:   // 4bpp, four texels a word, high nibble of each byte first
	{
		uint32_t const uu = wrap(uint32_t(u), st.w * 4);
		return m_clut[(texword(st.page, st.ox + (uu >> 2), y) >> (((uu & 3) ^ 1) * 4)) & 0xf];
	}
	case 2:   // 8bpp, two texels a word, low byte first
	{
		uint32_t const uu = wrap(uint32_t(u), st.w * 2);
		uint16_t const pair = texword(st.page, st.ox + (uu >> 1), y);
		return m_clut[(uu & 1) ? (pair >> 8) : (pair & 0xff)];
	}
	case 12:  // RGB565 through a map of 8x8 tiles, one word each: tile x in bits 0-5, y in 6-12
	{
		uint32_t const uu = wrap(uint32_t(u), st.w * 8), vv = wrap(uint32_t(v), st.h * 8);
		uint16_t const tile = texword(st.page, st.ox + (uu >> 3), st.oy + (vv >> 3));
		return texword(st.page, ((tile & 0x3f) << 3) | (uu & 7), (((tile >> 6) & 0x7f) << 3) | (vv & 7));
	}
	default:  // direct RGB565 (format 4, stage backgrounds)
		return texword(st.page, st.ox + wrap(uint32_t(u), st.w), y);
	}
}

void nexus3d_state::vaudit(std::string_view what, uint32_t where, uint32_t value)
{
	vaudit_entry &e = m_vaudit[{ what, where }];
	if (e.count++ == 0)
		e.first = m_screen->frame_number();
	if (std::find(e.values.begin(), e.values.end(), value) == e.values.end())
	{
		if (e.values.size() < 8)
			e.values.push_back(value);
		else
			e.more = true;
	}
}

void nexus3d_state::vaudit_dump()
{
	std::fprintf(stderr, "[n3d-vaudit] %zu entries: what, where, count, first frame, values\n", m_vaudit.size());
	for (auto const &[key, e] : m_vaudit)
	{
		std::fprintf(stderr, "[n3d-vaudit] %-44.*s %08x n=%-9llu first=%-6llu", int(key.first.size()), key.first.data(), key.second,
				(unsigned long long)e.count, (unsigned long long)e.first);
		for (uint32_t v : e.values)
			std::fprintf(stderr, " %08x", v);
		std::fprintf(stderr, "%s\n", e.more ? " ..." : "");
	}
}

void nexus3d_state::vrender_w(offs_t offset, uint32_t data, uint32_t mem_mask)
{
	COMBINE_DATA(&m_vregs[offset]);
	if (m_vaudit_on)
	{
		// the registers the emulation reads, see the VRENDER notes
		static constexpr uint32_t used[] = { 0x20, 0x28, 0x30, 0x38, 0x40, 0x48, 0x50, 0x54, 0x70, 0x78, 0x84, 0x98, 0xa0, 0xa4, 0xa8, 0xb0 };
		if (std::find(std::begin(used), std::end(used), offset * 4) == std::end(used))
			vaudit("vrender register, not used", offset * 4, m_vregs[offset]);
		else if (offset == 0x20 / 4 && (data & 0x1f) != 0x0b && (data & 0x1f) != 0x13)
			vaudit("vrender 0x20 command, no action", data & 0x1f, data);
	}
	if (offset == 0xb0 / 4 || offset == 0x98 / 4)
	{
		// The target drawn into, the one on show: page 0x38 or 0x39.
		uint32_t const page = (m_vregs[offset] >> 16) & 0x3ff;
		if (page == 0x38 || page == 0x39)
			(offset == 0xb0 / 4 ? m_draw_target : m_show_target) = page - 0x38;
		else
		{
			logerror("draw target page %03x\n", page);
			if (m_vaudit_on)
				vaudit("draw or show target not page 38/39 (ignored)", page, data);
		}
	}
	else if (offset == 0x84 / 4)
		draw_primitive();
	else if (offset == 0x20 / 4 && (data & 0x1f) == 0x0b)
		fill_rect();
	else if (offset == 0x20 / 4 && (data & 0x1f) == 0x13)
	{
		// Load the CLUT: 256 RGB565 entries, an 8x32 block of the page bound
		// at 0x38 at the coordinates of 0x48 (x/2, y/2, bit 9 of each in 25/26).
		uint32_t const clut = m_vregs[0x48 / 4];
		uint32_t const page = m_vregs[0x38 / 4] & 0x3ff;
		if (m_vaudit_on)
			vaudit("CLUT 0x48 (bit 17 set: 256 entries)", clut & ~0x0600ffffU, clut);
		uint32_t const cx = ((clut & 0xff) << 1) | (BIT(clut, 25) << 9);
		uint32_t const cy = (((clut >> 8) & 0xff) << 1) | (BIT(clut, 26) << 9);
		for (int i = 0; i < 256; i++)
			m_clut[i] = texword(page, cx + (i & 7), cy + (i >> 3));
		g_n3d_hw.clut_row = -1;
	}
}

// Command 0x0b (built at 0x8ed50): fill a rectangle of a surface. 0xa0 =
// page << 16 | RGB565 colour (bits 27+ unknown, 0 seen), 0xa4 = y0 << 16 | x0,
// 0xa8 = y1 << 16 | x1, inclusive. The game clears its draw target with it,
// the page then being the one in 0xb0 (0x38/0x39).
void nexus3d_state::fill_rect()
{
	uint32_t const w0 = m_vregs[0xa0 / 4], w1 = m_vregs[0xa4 / 4], w2 = m_vregs[0xa8 / 4];
	uint32_t const page = (w0 >> 16) & 0x3ff;
	uint16_t const colour = w0 & 0xffff;
	int const x0 = w1 & 0x3ff, y0 = (w1 >> 16) & 0x3ff, x1 = w2 & 0x3ff, y1 = (w2 >> 16) & 0x3ff;
	if (page == ((m_vregs[0xb0 / 4] >> 16) & 0x3ff) && g_n3d_hw.enabled)
	{
		hw_flush();
		n3d_hw_op op{};
		op.type = n3d_hw_op::FILL;
		op.target = m_draw_target;
		op.data = colour;
		op.x0 = x0; op.y0 = y0; op.x1 = std::min(x1, 639); op.y1 = std::min(y1, 479);
		if (op.x0 <= op.x1 && op.y0 <= op.y1)
			g_n3d_hw.list.ops.push_back(op);
	}
	else if (page == ((m_vregs[0xb0 / 4] >> 16) & 0x3ff))
	{
		for (int y = y0; y <= std::min(y1, 479); y++)
			for (int x = x0; x <= std::min(x1, 639); x++)
				m_target[m_draw_target][y * 640 + x] = colour;
	}
	else
	{
		logerror("fill_rect: page %03x (%d,%d)-(%d,%d) %08x, not the draw target\n", page, x0, y0, x1, y1, w0);
		if (m_vaudit_on)
			vaudit("fill outside the draw target (dropped)", page, w0);
	}
	if (m_vaudit_on && (w0 >> 26) != 0)
		vaudit("fill 0xa0 bits 26+", w0 >> 26, w0);
}

void nexus3d_state::draw_primitive()
{
	// 0x78 = vertex address | (count - 1). 0x70 bit 25 comes from the game's
	// primitive type table at 0xe3644 (the only type seen).
	uint32_t const vptr = m_vregs[0x78 / 4] & ~0xf;
	int const count = (m_vregs[0x78 / 4] & 0xf) + 1;
	uint8_t const *vram = nullptr;
	if (vptr >= 0x03000000 && vptr + count * 64 <= 0x04000000)
		vram = reinterpret_cast<uint8_t const *>(m_vtxram.target()) + (vptr - 0x03000000);
	else if (vptr >= 0x04000000 && vptr + count * 64 <= 0x05000000)   // the test mode's text
		vram = reinterpret_cast<uint8_t const *>(m_ram46.target()) + (vptr - 0x04000000);
	if (count < 3 || !vram)
	{
		if (m_vaudit_on)
			vaudit("primitive dropped (count, vertex address)", count, vptr);
		return;
	}
	float const *const fv = reinterpret_cast<float const *>(vram);

	// N3D_PRIMLOG=<first frame>:<last frame>:<file>: every primitive, its state and vertices.
	static FILE *primlog = nullptr;
	static uint64_t plfirst, pllast;
	if (static bool init = false; !init)
	{
		init = true;
		if (char const *e = std::getenv("N3D_PRIMLOG"))
		{
			char path[512];
			unsigned long long a, b;
			if (std::sscanf(e, "%llu:%llu:%511s", &a, &b, path) == 3)
			{
				plfirst = a;
				pllast = b;
				primlog = std::fopen(path, "w");
			}
		}
	}
	if (primlog)
	{
		uint64_t const frame = m_screen->frame_number();
		if (frame >= plfirst && frame <= pllast)
		{
			std::fprintf(primlog, "%llu tgt=%u 28=%08x 30=%08x 38=%08x 40=%08x 48=%08x 50=%08x 54=%08x 60=%08x 70=%08x 78=%08x\n",
					(unsigned long long)frame, m_draw_target, m_vregs[0x28 / 4], m_vregs[0x30 / 4], m_vregs[0x38 / 4], m_vregs[0x40 / 4],
					m_vregs[0x48 / 4], m_vregs[0x50 / 4], m_vregs[0x54 / 4], m_vregs[0x60 / 4], m_vregs[0x70 / 4], m_vregs[0x78 / 4]);
			for (int n = 0; n < count; n++)
			{
				float const *const v = fv + 16 * n;
				std::fprintf(primlog, " ");
				for (int i = 0; i < 16; i++)
					std::fprintf(primlog, " %g", v[i]);
				std::fprintf(primlog, "\n");
			}
		}
	}

	prim_state const st = decode_prim_state();
	if (m_vaudit_on)
	{
		// an inventory of the state words, and what the decoding leaves out
		uint32_t const flags = m_vregs[0x28 / 4];
		vaudit("prim 0x28 flags", flags, m_vregs[0x70 / 4]);
		if (flags & ~0x9aU)
			vaudit("prim 0x28 bits not decoded", flags & ~0x9aU, flags);
		vaudit("prim 0x70 type", m_vregs[0x70 / 4], count);
		if (st.blend)
			vaudit("prim 0x30 blend factors (fs | fd << 5)", st.fs | st.fd << 5, flags);
		if (st.textured)
		{
			vaudit("prim texture format (0x50 bits 18-20, 8 = tiled)", st.fmt, m_vregs[0x50 / 4]);
			if (m_vregs[0x50 / 4] & ~0x061d0000U)
				vaudit("prim 0x50 bits not decoded", m_vregs[0x50 / 4] & ~0x061d0000U, m_vregs[0x50 / 4]);
			if (st.fmt != 2 && st.fmt != 4 && st.fmt != 0 && st.fmt != 12)
				vaudit("prim texture format unknown", st.fmt, m_vregs[0x50 / 4]);
		}
		if (st.keyed && !st.textured)
			vaudit("prim colour key on an untextured primitive", flags, st.key);
		for (int n = 0; n < count; n++)
		{
			float const *const v = fv + 16 * n;
			if (v[2] != 1.0f || v[3] != 1.0f)
				vaudit("prim vertex z or w != 1 (ignored)", n, std::bit_cast<uint32_t>(v[2] != 1.0f ? v[2] : v[3]));
			for (int i : { 4, 5, 6, 7, 14, 15 })
				if (v[i] != 0.0f)
					vaudit("prim vertex word not decoded, nonzero", i, std::bit_cast<uint32_t>(v[i]));
			for (int i = 8; i < 12; i++)
				if (v[i] < 0.0f || v[i] > 1.0f)
					vaudit("prim vertex colour out of 0..1 (clamped)", i, std::bit_cast<uint32_t>(v[i]));
			if (st.textured && (v[12] < 0.0f || v[13] < 0.0f || v[12] > float(st.w * (st.fmt == 0 ? 4 : st.fmt == 2 ? 2 : st.fmt == 12 ? 8 : 1)) || v[13] > float(st.h * (st.fmt == 12 ? 8 : 1))))
				vaudit("prim u/v outside the texture (wrapped)", st.fmt, std::bit_cast<uint32_t>(v[12] < 0.0f || v[12] > float(st.w) ? v[12] : v[13]));
		}
	}

	// 0x70 bits 16-23: 0x47 for sprites (corners TL, TR, BL, BR: a strip),
	// 0x27 for the stage quads (BL, TL, TR, BR: a fan). Read here as bit 22
	// strip, otherwise fan; the field's real meaning is not known.
	bool const strip = BIT(m_vregs[0x70 / 4], 22);
	if (g_n3d_hw.enabled)
		hw_flush();
	for (int n = 0; n + 2 < count; n++)
	{
		float const *const a = strip ? fv + 16 * n : fv;
		if (g_n3d_hw.enabled)
			hw_triangle(a, fv + 16 * (n + 1), fv + 16 * (n + 2), st, n == 0);
		else
			draw_triangle(a, fv + 16 * (n + 1), fv + 16 * (n + 2), st);
	}
}

// Hardware mode: snapshot what the CPU wrote since the last draw, so that the
// GPU sees the texture words each draw saw.
void nexus3d_state::hw_flush()
{
	n3d_hw_list &l = g_n3d_hw.list;
	auto runs = [](uint64_t *bits, size_t words, auto &&emit) {
		for (size_t w = 0; w < words; w++)
			while (bits[w])
			{
				size_t const first = w * 64 + std::countr_zero(bits[w]);
				size_t last = first;
				while (last + 1 < words * 64 && BIT(bits[(last + 1) / 64], (last + 1) % 64))
					last++;
				for (size_t i = first; i <= last; i++)
					bits[i / 64] &= ~(uint64_t(1) << (i % 64));
				emit(uint32_t(first), uint32_t(last + 1 - first));
			}
	};
	if (m_hw_texany)
	{
		m_hw_texany = false;
		uint8_t const *const tex = reinterpret_cast<uint8_t const *>(m_texram.target());
		runs(m_hw_texdirty.data(), m_hw_texdirty.size(), [&](uint32_t first, uint32_t count) {
			l.ops.push_back({ n3d_hw_op::TEX, 0, first, count, uint32_t(l.data.size()) });
			l.data.insert(l.data.end(), tex + first * 0x800, tex + (first + count) * 0x800);
		});
	}
	if (m_hw_fbany)
	{
		m_hw_fbany = false;
		uint8_t const *const fb = reinterpret_cast<uint8_t const *>(m_fbram.target());
		runs(m_hw_fbdirty, std::size(m_hw_fbdirty), [&](uint32_t first, uint32_t count) {
			count = std::min<uint32_t>(count, 0x12c000 / 0x500 - first);
			l.ops.push_back({ n3d_hw_op::RGB, 0, first, count, uint32_t(l.data.size()) });
			l.data.insert(l.data.end(), fb + first * 0x500, fb + (first + count) * 0x500);
		});
	}
}

void nexus3d_state::hw_display()
{
	g_n3d_hw.display_base = m_display_base;
	g_n3d_hw.color_key = m_color_key;
	g_n3d_hw.show_target = m_show_target;
}

// Hardware mode, after a state load: what was recorded belongs to the
// abandoned timeline. The state's 3D targets (the GPU's, read back when it was
// saved) go to the GPU now, so that a screen the game drew once and no longer
// redraws shows up; the texture RAM and the RGB layer go with full_upload.
void nexus3d_state::hw_postload()
{
	g_n3d_hw.full_upload = true;
	g_n3d_hw.list.clear();
	g_n3d_hw.clut_row = -1;
	n3d_hw_list &l = g_n3d_hw.list;
	for (uint32_t i = 0; i < 2; i++)
	{
		l.ops.push_back({ n3d_hw_op::TARGET, i, 0, 480, uint32_t(l.data.size()) });
		uint8_t const *const src = reinterpret_cast<uint8_t const *>(m_target[i]);
		l.data.insert(l.data.end(), src, src + sizeof(m_target[i]));
	}
	hw_display();
}

// Hardware mode: draw_triangle's set-up, recorded for the GPU.
void nexus3d_state::hw_triangle(float const *v0, float const *v1, float const *v2, prim_state const &st, bool first)
{
	float const ax = v1[0] - v0[0], ay = v1[1] - v0[1];
	float const bx = v2[0] - v0[0], by = v2[1] - v0[1];
	float const det = ax * by - ay * bx;
	if (det == 0.0f || !std::isfinite(det))
		return;
	n3d_hw_list &l = g_n3d_hw.list;
	if (st.textured && g_n3d_hw.clut_row < 0)
	{
		g_n3d_hw.clut_row = int(l.cluts.size() / 256);
		l.cluts.insert(l.cluts.end(), std::begin(m_clut), std::end(m_clut));
	}

	n3d_hw_vertex v;
	v.g0[0] = v0[0]; v.g0[1] = v0[1]; v.g0[2] = by / det; v.g0[3] = -bx / det;
	v.g1[0] = -ay / det; v.g1[1] = ax / det; v.g1[2] = v0[12]; v.g1[3] = v0[13];
	v.g2[0] = v1[12] - v0[12]; v.g2[1] = v1[13] - v0[13]; v.g2[2] = v2[12] - v0[12]; v.g2[3] = v2[13] - v0[13];
	for (int i = 0; i < 4; i++)
	{
		v.c0[i] = v0[8 + i];
		v.c1[i] = v1[8 + i] - v0[8 + i];
		v.c2[i] = v2[8 + i] - v0[8 + i];
	}
	v.st[0] = (st.textured ? 1 : 0) | (st.keyed ? 2 : 0) | (st.fmt << 4) | ((st.page & 0x3f) << 8) | (uint32_t(st.key) << 16);
	v.st[1] = st.ox | (st.oy << 16);
	v.st[2] = st.w | (st.h << 16);
	v.st[3] = st.textured ? uint32_t(g_n3d_hw.clut_row) : 0;

	// A run of triangles sharing target and blending is one draw, but when the
	// destination factor depends on the source (the GPU then reads what is
	// under the primitive, see GlRenderer) a primitive may not overlap one
	// drawn in the same draw: one draw a primitive.
	uint32_t const blend = st.blend ? 0x400 | st.fs | (st.fd << 5) : 0;
	bool const readsdst = st.blend && ((st.fd & 0xf) == 2 || (st.fd & 0xf) == 4);
	n3d_hw_op *op = l.ops.empty() ? nullptr : &l.ops.back();
	if (!op || op->type != n3d_hw_op::TRIS || op->target != m_draw_target || op->data != blend || (readsdst && first))
	{
		l.ops.push_back({ n3d_hw_op::TRIS, m_draw_target, uint32_t(l.verts.size()), 0, blend, 639, 479, 0, 0 });
		op = &l.ops.back();
	}
	for (float const *p : { v0, v1, v2 })
	{
		v.x = p[0];
		v.y = p[1];
		l.verts.push_back(v);
		// the bounding box, in whole pixels on screen
		op->x0 = std::min<int>(op->x0, std::clamp(int(std::floor(p[0])), 0, 639));
		op->y0 = std::min<int>(op->y0, std::clamp(int(std::floor(p[1])), 0, 479));
		op->x1 = std::max<int>(op->x1, std::clamp(int(std::ceil(p[0])), 0, 639));
		op->y1 = std::max<int>(op->y1, std::clamp(int(std::ceil(p[1])), 0, 479));
	}
	op->count += 3;
}

void nexus3d_state::draw_triangle(float const *v0, float const *v1, float const *v2, prim_state const &st)
{
	if (st.textured)
		st.blend ? raster_triangle<true, true>(v0, v1, v2, st) : raster_triangle<true, false>(v0, v1, v2, st);
	else
		st.blend ? raster_triangle<false, true>(v0, v1, v2, st) : raster_triangle<false, false>(v0, v1, v2, st);
}

// The pixel centres inside the triangle, by edge functions: an edge two
// triangles share is evaluated the same way for both (its ends in a fixed
// order), and a centre right on it goes to one side only, the way the GPU
// rasteriser does it. The attributes are affine in s and t
// (P = v0 + s (v1 - v0) + t (v2 - v0)), computed as GlRenderer does.
template <bool Textured, bool Blend>
void nexus3d_state::raster_triangle(float const *v0, float const *v1, float const *v2, prim_state const &st)
{
	float const ax = v1[0] - v0[0], ay = v1[1] - v0[1];
	float const bx = v2[0] - v0[0], by = v2[1] - v0[1];
	float const det = ax * by - ay * bx;
	if (det == 0.0f)
		return;
	float const minx = std::min({ v0[0], v1[0], v2[0] });
	float const maxx = std::max({ v0[0], v1[0], v2[0] });
	float const miny = std::min({ v0[1], v1[1], v2[1] });
	float const maxy = std::max({ v0[1], v1[1], v2[1] });
	int const x0 = std::max(0, int(std::floor(minx))), x1 = std::min(639, int(std::ceil(maxx)) - 1);
	int const y0 = std::max(0, int(std::floor(miny))), y1 = std::min(479, int(std::ceil(maxy)) - 1);

	uint16_t *const fb = m_target[m_draw_target];

	struct edge { float ax, ay, dx, dy, sign; bool on; };
	edge e[3];
	for (int i = 0; i < 3; i++)
	{
		float const *p = i == 0 ? v0 : i == 1 ? v1 : v2;
		float const *q = i == 0 ? v1 : i == 1 ? v2 : v0;
		float const *c = i == 0 ? v2 : i == 1 ? v0 : v1;
		if (p[0] > q[0] || (p[0] == q[0] && p[1] > q[1]))
			std::swap(p, q);
		edge &ed = e[i];
		ed.ax = p[0]; ed.ay = p[1]; ed.dx = q[0] - p[0]; ed.dy = q[1] - p[1];
		float const ec = ed.dx * (c[1] - ed.ay) - ed.dy * (c[0] - ed.ax);
		if (ec == 0.0f)
			return;
		ed.sign = ec > 0.0f ? 1.0f : -1.0f;
		// a centre on the edge belongs to the triangle on its right (screen x), or below it when level
		float const nx = -ed.dy * ed.sign, ny = ed.dx * ed.sign;
		ed.on = nx > 0.0f || (nx == 0.0f && ny > 0.0f);
	}

	// s and t, and every attribute (a r g b u v at 8..13), are affine in x and y.
	// Alpha is only read by blending, u and v by texturing.
	constexpr int first = Blend ? 0 : 1, last = Textured ? 6 : 4;
	float const dsdx = by / det, dsdy = -bx / det, dtdx = -ay / det, dtdy = ax / det;
	float at0[6], atds[6], atdt[6];
	for (int i = 0; i < 6; i++)
	{
		at0[i] = v0[8 + i];
		atds[i] = v1[8 + i] - v0[8 + i];
		atdt[i] = v2[8 + i] - v0[8 + i];
	}

	// Gouraud colours that do not change over the triangle (most sprites):
	// at0 + s * 0 + t * 0 is at0, converted once.
	bool const flat = atds[1] == 0.0f && atds[2] == 0.0f && atds[3] == 0.0f && atdt[1] == 0.0f && atdt[2] == 0.0f && atdt[3] == 0.0f;
	int const fr = int(std::clamp(at0[1], 0.0f, 1.0f) * 256), fg = int(std::clamp(at0[2], 0.0f, 1.0f) * 256), fbl = int(std::clamp(at0[3], 0.0f, 1.0f) * 256);

	// Blend factors (0x30): bit 0 zero, bit 1 source colour, bit 2 source
	// alpha, bit 3 destination alpha (none in RGB565: 1), bit 4 inverts.
	// Scaled to 256 per channel.
	auto factor = [](uint32_t code, int ia, int c, int cmax) {
		int f;
		switch (code & 0xf)
		{
		case 2: f = c * 256 / cmax; break;
		case 4: f = ia; break;
		case 8: f = 256; break;
		default: f = 0; break;
		}
		return (code & 0x10) ? 256 - f : f;
	};

	for (int y = y0; y <= y1; y++)
	{
		// Narrow the row to the triangle's span (s, t, 1 - s - t are linear
		// in x), keeping a pixel of margin; the exact test is per pixel.
		float const py = y + 0.5f - v0[1];
		float const s0 = (0.5f - v0[0]) * dsdx + py * dsdy, t0 = (0.5f - v0[0]) * dtdx + py * dtdy;
		float lo = float(x0), hi = float(x1);
		auto bound = [&](float a, float b) {   // a + b x >= 0
			if (b > 0.0f) lo = std::max(lo, -a / b - 1.0f);
			else if (b < 0.0f) hi = std::min(hi, -a / b + 1.0f);
			else if (a < 0.0f) hi = -1.0f;
		};
		bound(s0, dsdx);
		bound(t0, dtdx);
		bound(1.0f - s0 - t0, -dsdx - dtdx);
		if (lo > hi)
			continue;
		int const xa = int(lo), xb = int(hi);
		float const pyc = y + 0.5f;
		float const er[3] = { e[0].dx * (pyc - e[0].ay), e[1].dx * (pyc - e[1].ay), e[2].dx * (pyc - e[2].ay) };
		for (int x = xa; x <= xb; x++)
		{
			float const pxc = x + 0.5f;
			bool inside = true;
			for (int i = 0; i < 3 && inside; i++)
			{
				float const ev = (er[i] - e[i].dy * (pxc - e[i].ax)) * e[i].sign;
				inside = ev > 0.0f || (ev == 0.0f && e[i].on);
			}
			if (!inside)
				continue;
			float const s = s0 + x * dsdx, t = t0 + x * dtdx;
			float att[6];
			int mr = fr, mg = fg, mb = fbl;
			if (flat)
			{
				for (int i = first; i < last; i++)
					if (i == 0 || i >= 4)
						att[i] = at0[i] + s * atds[i] + t * atdt[i];
			}
			else
			{
				for (int i = first; i < last; i++)
					att[i] = at0[i] + s * atds[i] + t * atdt[i];
				mr = int(std::clamp(att[1], 0.0f, 1.0f) * 256);
				mg = int(std::clamp(att[2], 0.0f, 1.0f) * 256);
				mb = int(std::clamp(att[3], 0.0f, 1.0f) * 256);
			}
			int r, g, b;
			if constexpr (Textured)
			{
				// A sprite placed on half pixels at scale 1 (the loading screens) has
				// its pixel centres on texel edges: u and v land on whole numbers
				// give or take a rounding, the bias keeps them one texel a pixel.
				uint16_t const c = texel(st, int(att[4] + 1.0f / 256), int(att[5] + 1.0f / 256));
				if (st.keyed && c == st.key)
					continue;
				r = ((c >> 11) & 0x1f) * mr >> 8; g = ((c >> 5) & 0x3f) * mg >> 8; b = (c & 0x1f) * mb >> 8;
			}
			else
			{
				r = mr * 31 >> 8; g = mg * 63 >> 8; b = mb * 31 >> 8;
			}
			uint32_t const idx = y * 640 + x;
			if constexpr (Blend)
			{
				int const ia = int(std::clamp(att[0], 0.0f, 1.0f) * 256);
				uint16_t const d = fb[idx];
				int const dr = (d >> 11) & 0x1f, dg = (d >> 5) & 0x3f, db = d & 0x1f;
				r = std::min(31, (r * factor(st.fs, ia, r, 31) + dr * factor(st.fd, ia, r, 31)) >> 8);
				g = std::min(63, (g * factor(st.fs, ia, g, 63) + dg * factor(st.fd, ia, g, 63)) >> 8);
				b = std::min(31, (b * factor(st.fs, ia, b, 31) + db * factor(st.fd, ia, b, 31)) >> 8);
			}
			fb[idx] = (r << 11) | (g << 5) | b;
		}
	}
}

void nexus3d_state::machine_start()
{
	m_timer = timer_alloc(FUNC(nexus3d_state::timercb), this);
	subdevice<nvram_device>("eeprom")->set_base(m_eeprom, sizeof(m_eeprom));
	// IRQ 10: the system tick (handler 0xa2d6c; the coin debouncer at 0x850
	// runs every second tick and wants 16 samples in a row). The rate is a
	// guess: the timer at 0xc0000a00 is not understood.
	timer_alloc(FUNC(nexus3d_state::tick), this)->adjust(TICK_PERIOD, 0, TICK_PERIOD);
	if (std::getenv("N3D_PCPROF"))
	{
		timer_alloc(FUNC(nexus3d_state::pcprof_sample), this)->adjust(attotime::from_usec(2), 0, attotime::from_usec(2));
		machine().add_notifier(MACHINE_NOTIFY_EXIT, machine_notify_delegate(&nexus3d_state::pcprof_dump, this));
	}
	arm7_bus &bus = m_maincpu->bus();
	bus.set_handlers(this,
			[] (void *ctx, offs_t a, u32 mem_mask) { return static_cast<nexus3d_state *>(ctx)->bus_r(a, mem_mask); },
			[] (void *ctx, offs_t a, u32 data, u32 mem_mask) { static_cast<nexus3d_state *>(ctx)->bus_w(a, data, mem_mask); });
	bus.add_memory(0x00000000, 0x01ffffff, m_mainram.target(), true);
	bus.add_memory(0x02000000, 0x02ffffff, m_fbram.target(), true);   // the RGB layer's two 640x480 RGB565 buffers, then 8bpp textures (the game uses all 16 MB)
	// More RAM, all used: the game decodes data at 0x03000000-0x0331ffff, keeps
	// vertex rings at 0x0372c000 (sprites and the stage) and 0x03740000 up
	// (the fighters), and writes 0x03a6-0x03dd, 0x0409-0x0440 and 0x046c.
	bus.add_memory(0x03000000, 0x03ffffff, m_vtxram.target(), true);
	bus.add_memory(0x04000000, 0x04ffffff, m_ram46.target(), true);
	// Texture RAM: pages of 1024x1024 RGB565 texels, tiled (see texel()).
	bus.add_memory(0x60000000, 0x67ffffff, m_texram.target(), true);

	if (std::getenv("N3D_VAUDIT"))
	{
		m_vaudit_on = true;
		machine().add_notifier(MACHINE_NOTIFY_EXIT, machine_notify_delegate(&nexus3d_state::vaudit_dump, this));
	}
	g_n3d_hw.texram = reinterpret_cast<uint16_t const *>(m_texram.target());
	g_n3d_hw.rgbram = reinterpret_cast<uint16_t const *>(m_fbram.target());
	g_n3d_hw.targets = m_target[0];
	if (g_n3d_hw.enabled)
	{
		// What the CPU writes (the bus and the recompiler report it) marks
		// what the next draw has to send to the GPU: 2 KB texture tiles, and
		// rows of the RGB layer's two buffers.
		m_hw_texdirty.assign(m_texram.bytes() / 0x800 / 64, 0);
		bus.add_watch(m_texram.target(), m_texram.bytes(), [] (void *ctx, u32 offset, u32 bytes) {
					nexus3d_state &st = *static_cast<nexus3d_state *>(ctx);
					for (uint32_t tile = offset >> 11; tile <= (offset + bytes - 1) >> 11; tile++)
						st.m_hw_texdirty[tile / 64] |= uint64_t(1) << (tile % 64);
					st.m_hw_texany = true;
				}, this);
		bus.add_watch(m_fbram.target(), 0x12c000, [] (void *ctx, u32 offset, u32 bytes) {
					nexus3d_state &st = *static_cast<nexus3d_state *>(ctx);
					for (uint32_t row = offset / 0x500; row <= (offset + bytes - 1) / 0x500; row++)
						st.m_hw_fbdirty[row / 64] |= uint64_t(1) << (row % 64);
					st.m_hw_fbany = true;
				}, this);
		machine().save().register_postload(save_prepost_delegate(FUNC(nexus3d_state::hw_postload), this));
	}
	save_item(NAME(m_display_base));
	save_item(NAME(m_target));
	save_item(NAME(m_draw_target));
	save_item(NAME(m_show_target));
	save_item(NAME(m_color_key));
	save_item(NAME(m_i2c));
	save_item(NAME(m_i2c_dev));
	save_item(NAME(m_i2c_count));
	save_item(NAME(m_i2c_addr));
	save_item(NAME(m_i2c_skip));
	save_item(NAME(m_vs_pending));
	save_item(NAME(m_vregs));
	save_item(NAME(m_clut));
	save_item(NAME(m_intpend));
	save_item(NAME(m_intmask));
	save_item(NAME(m_intlevel));
	save_item(NAME(m_dip_ack));
	save_item(NAME(m_dip_reads));
	save_item(NAME(m_timer_status));
	save_item(NAME(m_timer_count));
	save_item(NAME(m_timer_irq));
	save_item(NAME(m_timer_result));
	save_item(NAME(m_vblank_poll_pc));

	// The 8051 runs the whole first 64 KB of u46 (the device maps 32 KB) and
	// reads its external data space through qs1000_ext_r (0x200-0x211 stay
	// the wavetable registers, write only).
	auto &qcpu = m_qs1000->cpu();
	qcpu.space(AS_PROGRAM).install_rom(0x0000, 0xffff, &m_qs1000_rom[0]);
	qcpu.space(AS_DATA).install_read_handler(0x0100, 0xffff, emu::rw_delegate(*this, FUNC(nexus3d_state::qs1000_ext_r)));
	save_item(NAME(m_snd_latch));
	save_item(NAME(m_qs_p1));

	// Without u107 and qs1001a the second chip stays off: no music, or the
	// SoundFont synthesizer if one is given. With both, the two follow the MIDI
	// stream and screen_vblank mutes the one the player does not want.
	if (!g_n3d_gm_sf2.empty() && m_gm->load(g_n3d_gm_sf2.c_str()))
		m_qs1000->cpu().set_tx_byte_hook([this] (uint8_t data) { m_gm->midi_byte(data, m_qs1000->cpu().local_time()); });
	uint8_t *const midi = memregion("qs1000b:cpu")->base();
	if (midi[0] == 0xff || memregion("qs1000b")->base()[0] == 0xff)
		m_qs1000b->cpu().set_disable();
	else
	{
		m_music_choice = m_gm->active();
		m_qs1000b->cpu().set_rxd_probe([this] (attotime &next)
		{
			// what qs1000b_p3_r would read, without consuming the queue
			attotime const now = m_qs1000b->cpu().local_time();
			int level = m_midi_rxd;
			next = attotime::never;
			for (uint32_t n = m_midi_tail; n != m_midi_head; n++)
			{
				unsigned const i = n % MIDI_QUEUE;
				attotime const t(m_midi_sec[i], m_midi_atto[i]);
				if (t > now)
				{
					next = t;
					break;
				}
				level = m_midi_level[i];
			}
			return level;
		});

		// u107 takes programs 0-2 (acoustic pianos) from the Eolith game ROM,
		// not qs1001a. Point them at the one table set of qs1001a nothing else
		// uses (0x3920, second layer 0x3b30), presumably the GM piano.
		for (int prog = 0; prog < 3; prog++)
		{
			midi[0x1680 + prog] = 0x00;
			midi[0x1700 + prog * 2] = 0x39;
			midi[0x1701 + prog * 2] = 0x20;
		}
		for (int prog = 0; prog < 2; prog++)
		{
			midi[0x1800 + prog] = 0x00;
			midi[0x1880 + prog * 2] = 0x3b;
			midi[0x1881 + prog * 2] = 0x30;
		}
	}
	save_item(NAME(m_midi_sec));
	save_item(NAME(m_midi_atto));
	save_item(NAME(m_midi_level));
	save_item(NAME(m_midi_head));
	save_item(NAME(m_midi_tail));
	save_item(NAME(m_midi_txd));
	save_item(NAME(m_midi_rxd));
}

void nexus3d_state::qs1000_p3_w(uint8_t data)
{
	uint8_t const txd = BIT(data, 1);
	if (txd == m_midi_txd || m_qs1000b->cpu().disabled())
		return;
	m_midi_txd = txd;
	if (m_midi_head - m_midi_tail == MIDI_QUEUE)
		m_midi_tail++; // receiver far behind: drop the oldest edge
	attotime const t = m_qs1000->cpu().local_time();
	unsigned const i = m_midi_head++ % MIDI_QUEUE;
	m_midi_sec[i] = t.seconds();
	m_midi_atto[i] = t.attoseconds();
	m_midi_level[i] = txd;
}

uint8_t nexus3d_state::qs1000b_p3_r()
{
	if (m_midi_tail == m_midi_head)
		return 0xfe | m_midi_rxd;
	attotime const now = m_qs1000b->cpu().local_time();
	while (m_midi_tail != m_midi_head)
	{
		unsigned const i = m_midi_tail % MIDI_QUEUE;
		if (attotime(m_midi_sec[i], m_midi_atto[i]) > now)
			break;
		m_midi_rxd = m_midi_level[i];
		m_midi_tail++;
	}
	return 0xfe | m_midi_rxd;
}

void nexus3d_state::snd_latch_w(uint8_t data)
{
	m_snd_latch = data;
	if (std::getenv("N3D_SNDLOG")) std::fprintf(stderr, "SND W %02x %s pc51=%04x\n", data, machine().time().as_string(4), m_qs1000->cpu().pc());
	m_qs1000->cpu().set_input_line(MCS51_INT0_LINE, ASSERT_LINE);
}

uint8_t nexus3d_state::qs1000_ext_r(offs_t offset)
{
	if (!BIT(m_qs_p1, 7))
	{
		if (std::getenv("N3D_SNDLOG")) std::fprintf(stderr, "SND R %02x\n", m_snd_latch);
		return m_snd_latch;
	}
	if (!BIT(m_qs_p1, 5))
		return m_qs1000_rom[((m_qs_p1 & 0x1f) << 16 | (offset + 0x100)) & (m_qs1000_rom.length() - 1)];
	return 0xff;
}

void nexus3d_state::qs1000_p1_w(uint8_t data)
{
	// P1.6 low: the command byte was taken.
	if (BIT(m_qs_p1, 6) && !BIT(data, 6))
		m_qs1000->cpu().set_input_line(MCS51_INT0_LINE, CLEAR_LINE);
	m_qs_p1 = data;
}

void nexus3d_state::machine_reset()
{
	// the first part of the flash ROM automatically gets copied to RAM
	memcpy(m_mainram.target(), memregion("nand")->base(), 4 * 1024);
	g_n3d_hw.full_upload = true;
}

void nexus3d_state::screen_vblank(int state)
{
	// rising edge
	if (state)
	{
		m_vs_pending = true;
		// EXTINT1?
		//IntReq(9);
		IntReq(1);
		if (m_music_choice)
		{
			bool const sf2 = g_n3d_gm_prefer;
			m_gm->set_muted(!sf2);
			if (float const gain = sf2 ? 0.0f : 1.0f; m_qs1000b->user_output_gain() != gain)
				m_qs1000b->set_user_output_gain(gain);
		}
	}
}

void nexus3d_state::nexus3d(machine_config &config)
{
	/* basic machine hardware */
	ARM920T(config, m_maincpu, 200000000);
	NVRAM(config, "eeprom", nvram_device::DEFAULT_ALL_1);

	SCREEN(config, m_screen);
	m_screen->set_raw((XTAL(14'318'181)*2), 454*2, 0, 640, 262*2, 0, 480); // not accurate, needs CRTC understanding
	m_screen->set_screen_update(FUNC(nexus3d_state::screen_update));
	m_screen->screen_vblank().set(FUNC(nexus3d_state::screen_vblank));
	m_screen->set_palette("palette");

	PALETTE(config, "palette", palette_device::RGB_565);

	SAMSUNG_K9F2G08U0M(config, m_nand);
	m_nand->nvram_enable_backup(false);   // never programmed: a 276 MB copy of the ROM otherwise

	SPEAKER(config, "speaker", 2).front();
	// x5.2: the chips' full scale leaves the mix peaking near -14 dBFS (worst
	// case seen with music and effects together: about 3300 before the gain)
	QS1000(config, m_qs1000, 24_MHz_XTAL);
	m_qs1000->set_external_rom(true);
	m_qs1000->p1_out().set(FUNC(nexus3d_state::qs1000_p1_w));
	m_qs1000->p3_out().set(FUNC(nexus3d_state::qs1000_p3_w));
	m_qs1000->add_route(0, "speaker", 5.2, 0);
	m_qs1000->add_route(1, "speaker", 5.2, 1);

	// The real board's second QS1000 runs its undumped internal GM firmware.
	// u107 with P1.0 high (as on Eolith boards) takes its instrument tables
	// from the bank at address 0: qs1001a has them there.
	QS1000(config, m_qs1000b, 24_MHz_XTAL);
	m_qs1000b->set_external_rom(true);
	m_qs1000b->p1_in().set_constant(0x01);
	m_qs1000b->p3_in().set(FUNC(nexus3d_state::qs1000b_p3_r));
	// x19.3: u107 plays these songs at velocity registers 04-11 of 7f
	m_qs1000b->add_route(0, "speaker", 19.3, 0);
	m_qs1000b->add_route(1, "speaker", 19.3, 1);

	// 0.38: the music level of the emulated path over attract and a fight
	// (TimGM6mb; other SoundFonts differ by a few dB)
	N3D_GMSYNTH(config, m_gm);
	m_gm->add_route(0, "speaker", 0.38, 0);
	m_gm->add_route(1, "speaker", 0.38, 1);
}



ROM_START( acheart )
	ROM_REGION( 0x10800898, "nand", 0 ) /* ARM 32 bit code */
	ROM_LOAD( "arcanaheart.u1",     0x000000, 0x10800898, CRC(109bf439) SHA1(33fd39355923ef384d5eaeec8ae3f296509bde93) )

	// QS1000 8051 program (first 64 KB) and sequence data (64 KB banks)
	ROM_REGION( 0x200000, "qs1000:cpu", 0 )
	ROM_LOAD( "u46.bin",     0x000000, 0x200000, CRC(1e8a7e73) SHA1(3270bc359b266e57debf8fd4283a46e08d679ae2) )

	// QS1000 samples: header table at 0 of u38, sample data up to 0x7d4aee
	ROM_REGION( 0x1000000, "qs1000", ROMREGION_ERASEFF )
	ROM_LOAD( "u38.bin",     0x000000, 0x200000, CRC(29ecfba3) SHA1(ab02c7a579a3c05a19b79e42342fd5ed84c7b046) )
	ROM_LOAD( "u39.bin",     0x200000, 0x200000, CRC(eef0b1ee) SHA1(5508e6b2f0ae1555662793313a05e94a87599890) )
	ROM_LOAD( "u44.bin",     0x400000, 0x200000, CRC(b9723bdf) SHA1(769090ada7375ecb3d0bc10e89fe74a8e89129f2) )
	ROM_LOAD( "u45.bin",     0x600000, 0x200000, CRC(1c6a3169) SHA1(34a2ca00a403dc1e3909ed1c55320cf2bbd9d49e) )

	// Music QS1000: not in the dump. Optional: the QSound MIDI player of the
	// Eolith boards (u107) and the GM sample bank (also found by CRC).
	ROM_REGION( 0x8000, "qs1000b:cpu", ROMREGION_ERASEFF )
	ROM_LOAD_OPTIONAL( "qs1000_midi.u107", 0x0000, 0x8000, CRC(afd5263d) SHA1(71ace1b749d8a6b84d08b97185e7e512d04e4b8d) )
	ROM_REGION( 0x080000, "qs1000b", ROMREGION_ERASEFF )
	ROM_LOAD_OPTIONAL( "qs1001a",  0x000000, 0x80000, CRC(d13c6407) SHA1(57b14f97c7d4f9b5d9745d3571a0b7115fbe3176) )
ROM_END


ROM_START( acheartf )
	ROM_REGION( 0x10800898, "nand", 0 ) /* ARM 32 bit code */
	ROM_LOAD( "arcanaheartfull.u1",     0x000000, 0x10800898, CRC(54b57a9d) SHA1(dee5a43b3aea854d2b98869dca74c57b66fb06eb))

	// QS1000 8051 program (first 64 KB) and sequence data (64 KB banks)
	ROM_REGION( 0x200000, "qs1000:cpu", 0 )
	ROM_LOAD( "u46.bin",     0x000000, 0x200000, CRC(1e8a7e73) SHA1(3270bc359b266e57debf8fd4283a46e08d679ae2) )

	// QS1000 samples: header table at 0 of u38, sample data up to 0x7d4aee
	ROM_REGION( 0x1000000, "qs1000", ROMREGION_ERASEFF )
	ROM_LOAD( "u38.bin",     0x000000, 0x200000, CRC(29ecfba3) SHA1(ab02c7a579a3c05a19b79e42342fd5ed84c7b046) )
	ROM_LOAD( "u39.bin",     0x200000, 0x200000, CRC(eef0b1ee) SHA1(5508e6b2f0ae1555662793313a05e94a87599890) )
	ROM_LOAD( "u44.bin",     0x400000, 0x200000, CRC(b9723bdf) SHA1(769090ada7375ecb3d0bc10e89fe74a8e89129f2) )
	ROM_LOAD( "u45.bin",     0x600000, 0x200000, CRC(1c6a3169) SHA1(34a2ca00a403dc1e3909ed1c55320cf2bbd9d49e) )

	// Music QS1000: not in the dump. Optional: the QSound MIDI player of the
	// Eolith boards (u107) and the GM sample bank (also found by CRC).
	ROM_REGION( 0x8000, "qs1000b:cpu", ROMREGION_ERASEFF )
	ROM_LOAD_OPTIONAL( "qs1000_midi.u107", 0x0000, 0x8000, CRC(afd5263d) SHA1(71ace1b749d8a6b84d08b97185e7e512d04e4b8d) )
	ROM_REGION( 0x080000, "qs1000b", ROMREGION_ERASEFF )
	ROM_LOAD_OPTIONAL( "qs1001a",  0x000000, 0x80000, CRC(d13c6407) SHA1(57b14f97c7d4f9b5d9745d3571a0b7115fbe3176) )
ROM_END

void nexus3d_state::init_acheart()
{
	// 0x1230 BL <vector>
	// 0x1234 CMPS, #$0 <- if R0 = 1 then stops at 0x1244
}

void nexus3d_state::init_acheartf()
{
	// 0x1290 BL <vector>
	// 0x1294 CMPS, #$0 <- if R0 = 1 then stops at 0x1244

	// patch additional unknown check after $c0000a00
	// 0x107c serial?
}

} // anonymous namespace


GAME( 2005, acheart,  0, nexus3d, nexus3d, nexus3d_state, init_acheart,  ROT0, "Examu", "Arcana Heart",      MACHINE_IMPERFECT_SOUND | MACHINE_NOT_WORKING )
GAME( 2006, acheartf, 0, nexus3d, nexus3d, nexus3d_state, init_acheartf, ROT0, "Examu", "Arcana Heart Full", MACHINE_IMPERFECT_SOUND | MACHINE_NOT_WORKING ) // has a "for use in Japan" texture uploaded at startup right after framebuffer space
