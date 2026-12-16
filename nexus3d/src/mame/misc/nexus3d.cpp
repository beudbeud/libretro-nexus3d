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

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <map>

// Cabinet inputs, set by the front end once a frame. Per player: bits 0-7 are
// that player's byte (up, down, left, right, buttons 1-4), bits 8-15 its share
// of the system byte at 0x8d000000 (coin 1/2, start 1/2, test, service), laid
// out as the game's input test reads them. Active high here, low on the bus.
std::atomic<uint32_t> g_n3d_joy[2];

//#include "machine/i2cmem.h"


namespace {

class nexus3d_state : public driver_device
{
public:
	nexus3d_state(const machine_config &mconfig, device_type type, const char *tag)
		: driver_device(mconfig, type, tag),
		m_maincpu(*this, "maincpu"),
		m_mainram(*this, "mainram"),
		m_fbram(*this, "fbram"),
		m_texram(*this, "texram"),
		m_vtxram(*this, "vtxram"),
		m_nand(*this, "nand"),
		m_screen(*this, "screen"),
		m_palette(*this, "palette"),
		m_qs1000(*this, "qs1000"),
		m_qs1000_rom(*this, "qs1000:cpu")
	{ }

	void nexus3d(machine_config &config);

	void init_acheart();
	void init_acheartf();

private:
	required_device<cpu_device> m_maincpu;
	required_shared_ptr<uint32_t> m_mainram;
	required_shared_ptr<uint32_t> m_fbram;
	required_shared_ptr<uint32_t> m_texram;
	required_shared_ptr<uint32_t> m_vtxram;

	// VRENDER 3D rasteriser (see vrender_w).
	uint32_t m_vregs[0x100]{};
	uint32_t m_draw_base = 0x02000000;     // 0xc0001c24: frame buffer the engine draws into
	uint32_t m_draw_pitch = 0x500;         // 0xc0001c28: its pitch in bytes
	uint32_t m_display_base = 0x02000000;  // the frame buffer finished last, shown on screen
	void vrender_w(offs_t offset, uint32_t data, uint32_t mem_mask = ~0);
	void draw_target_w(offs_t offset, uint32_t data, uint32_t mem_mask = ~0);
	void draw_primitive();
	void fill_rect();
	void draw_triangle(float const *v0, float const *v1, float const *v2, bool textured, bool keyed, bool blend, uint32_t page, uint16_t key);
	uint16_t m_clut[256]{};                // palette latched by command 0x13
	uint16_t texel(uint32_t page, int u, int v) const;
	uint16_t texword(uint32_t page, uint32_t x, uint32_t y) const;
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

//  uint32_t nexus3d_unk2_r();
//  uint32_t nexus3d_unk3_r();
//  void nexus3d_unk2_w(uint32_t data);
//  void nexus3d_unk3_w(uint32_t data);

	virtual void machine_start() override ATTR_COLD;
	virtual void machine_reset() override ATTR_COLD;
	virtual void video_start() override ATTR_COLD;
	uint32_t screen_update(screen_device &screen, bitmap_ind16 &bitmap, const rectangle &cliprect);
	void screen_vblank(int state);
	void nexus3d_map(address_map &map) ATTR_COLD;

	uint32_t m_intpend = 0, m_intmask = 0, m_intlevel = 0;
	uint32_t int_pending_r();
	void int_ack_w(uint32_t data);
	uint32_t int_level_r();
	uint32_t int_mask_r();
	void int_mask_w(offs_t offset, uint32_t data, uint32_t mem_mask = ~0);
	void IntReq(int level);

	uint32_t vrender3d_status_r();
	void rop_data_w(uint32_t data);
	void rop_register_w(uint16_t data);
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
};

void nexus3d_state::video_start()
{
	// ...
}

uint32_t nexus3d_state::screen_update(screen_device &screen, bitmap_ind16 &bitmap, const rectangle &cliprect)
{
	uint16_t const *const fbram = reinterpret_cast<uint16_t *>(m_fbram.target());
	int const width = 640;

	// TODO: framebuffer upload should draw on request and probably be with a defined base somewhere
	uint16_t const *const visible = fbram + ((m_display_base - 0x02000000) & 0xffffff) / 2;

	uint32_t const dx = cliprect.left();
	for (int y = cliprect.top(); y <= cliprect.bottom(); y++)
		std::copy_n(&visible[(y * width) + dx], width, &bitmap.pix(y, dx));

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

void nexus3d_state::rop_register_w(uint16_t data)
{
	//printf("%04x REG\n",data);
}

void nexus3d_state::rop_data_w(uint32_t data)
{
	//printf("%04x DATA\n",data);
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
// clock at 0xd0, whose writes are dropped and reads answer 0.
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
				m_i2c[3] = eeprom ? m_eeprom[m_i2c_addr] : 0;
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
	uint16_t res = (m_screen->vblank()<<1) | (m_screen->hblank()<<0);

	// Waiting for the vblank is a loop on this read (0x935dc, ~50k reads a
	// frame): on the second read in a row from one PC, sleep until the vblank.
	// One-off reads (read-modify-write at 0x935a4) are left alone.
	if (!machine().side_effects_disabled())
	{
		uint32_t const pc = m_maincpu->pc();
		// At most one tick at a time: a sleeping CPU takes no interrupt.
		if (!m_screen->vblank() && pc == m_vblank_poll_pc)
			m_maincpu->spin_until_time(std::min(m_screen->time_until_vblank_start(), TICK_PERIOD));
		m_vblank_poll_pc = pc;
	}

	return (res<<16);
}

void nexus3d_state::nexus3d_map(address_map &map)
{
	map(0x00000000, 0x01ffffff).ram().share("mainram");
	map(0x02000000, 0x02ffffff).ram().share("fbram"); // video RAM: two 640x480 RGB565 frame buffers, then 8bpp textures (the game uses all 16 MB)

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
//   (stage backgrounds), 0 4bpp per the game's code (not seen). Vertex u/v
//   count texels from that origin.
// - 0x60 c0000042 for textured, c0000050 for untextured primitives (colour
//   source/combiner?). 0x98/0xb0 swap 0x0038e4e4/0x0039e4e4 with the draw
//   target, 0xb8 = clip 01df027f (479, 639).
// - 0x70..0x84 draw one primitive (0x8ef48, built at 0x8f17c): 0x78 points
//   (low byte = vertex count - 1, 3 seen) at 16-float vertices x, y, z, w, ?,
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

// One texel of the current texture: 0xe0000050/54 place it in the page (origin
// and size in words, see the VRENDER notes), u/v are texels from that origin.
uint16_t nexus3d_state::texel(uint32_t page, int u, int v) const
{
	uint32_t const t0 = m_vregs[0x50 / 4], t1 = m_vregs[0x54 / 4];
	uint32_t const ox = ((t1 & 0xff) << 1) | (BIT(t0, 25) << 9);
	uint32_t const oy = (((t1 >> 8) & 0xff) << 1) | (BIT(t0, 26) << 9);
	uint32_t const w = (((t1 >> 16) & 0xff) + 1) << 1;   // words
	uint32_t const h = ((t1 >> 24) + 1) << 1;
	uint32_t const y = oy + uint32_t(v) % h;
	switch ((t0 >> 18) & 7)
	{
	case 0:   // 4bpp, four texels a word, low nibble first
	{
		uint32_t const uu = uint32_t(u) % (w * 4);
		return m_clut[(texword(page, ox + (uu >> 2), y) >> ((uu & 3) * 4)) & 0xf];
	}
	case 2:   // 8bpp, two texels a word, low byte first
	{
		uint32_t const uu = uint32_t(u) % (w * 2);
		uint16_t const pair = texword(page, ox + (uu >> 1), y);
		return m_clut[(uu & 1) ? (pair >> 8) : (pair & 0xff)];
	}
	default:  // direct RGB565 (format 4, stage backgrounds)
		return texword(page, ox + uint32_t(u) % w, y);
	}
}

void nexus3d_state::draw_target_w(offs_t offset, uint32_t data, uint32_t mem_mask)
{
	if (offset == 0)
	{
		// A new target: the previous one holds a finished frame.
		if (data != m_draw_base)
			m_display_base = m_draw_base;
		m_draw_base = data;
	}
	else
		m_draw_pitch = data;
}

void nexus3d_state::vrender_w(offs_t offset, uint32_t data, uint32_t mem_mask)
{
	COMBINE_DATA(&m_vregs[offset]);
	if (offset == 0x84 / 4)
		draw_primitive();
	else if (offset == 0x20 / 4 && (data & 0x1f) == 0x0b)
		fill_rect();
	else if (offset == 0x20 / 4 && (data & 0x1f) == 0x13)
	{
		// Load the CLUT: 256 RGB565 entries, an 8x32 block of the page bound
		// at 0x38 at the coordinates of 0x48 (x/2, y/2, bit 9 of each in 25/26).
		uint32_t const clut = m_vregs[0x48 / 4];
		uint32_t const page = m_vregs[0x38 / 4] & 0x3ff;
		uint32_t const cx = ((clut & 0xff) << 1) | (BIT(clut, 25) << 9);
		uint32_t const cy = (((clut >> 8) & 0xff) << 1) | (BIT(clut, 26) << 9);
		for (int i = 0; i < 256; i++)
			m_clut[i] = texword(page, cx + (i & 7), cy + (i >> 3));
	}
}

// Command 0x0b (built at 0x8ed50): fill a rectangle of a surface. 0xa0 =
// page << 16 | RGB565 colour (bits 27+ unknown, 0 seen), 0xa4 = y0 << 16 | x0,
// 0xa8 = y1 << 16 | x1, inclusive. The game clears its draw target with it,
// the page then being the one in 0xb0 (0x38/0x39, the frame buffers).
void nexus3d_state::fill_rect()
{
	uint32_t const w0 = m_vregs[0xa0 / 4], w1 = m_vregs[0xa4 / 4], w2 = m_vregs[0xa8 / 4];
	uint32_t const page = (w0 >> 16) & 0x3ff;
	uint16_t const colour = w0 & 0xffff;
	int const x0 = w1 & 0x3ff, y0 = (w1 >> 16) & 0x3ff, x1 = w2 & 0x3ff, y1 = (w2 >> 16) & 0x3ff;
	if (page == ((m_vregs[0xb0 / 4] >> 16) & 0x3ff))
	{
		uint16_t *const fb = reinterpret_cast<uint16_t *>(m_fbram.target());
		uint32_t const fbwords = m_fbram.bytes() / 2;
		uint32_t const fboff = (m_draw_base - 0x02000000) & 0xffffff;
		for (int y = y0; y <= std::min(y1, 479); y++)
			for (int x = x0; x <= std::min(x1, 639); x++)
				if (uint32_t const idx = (fboff + y * m_draw_pitch) / 2 + x; idx < fbwords)
					fb[idx] = colour;
	}
	else
		logerror("fill_rect: page %03x (%d,%d)-(%d,%d) %08x, not the draw target\n", page, x0, y0, x1, y1, w0);
}

void nexus3d_state::draw_primitive()
{
	// 0x78 = vertex address | (count - 1). 0x70 bit 25 comes from the game's
	// primitive type table at 0xe3644 (the only type seen).
	uint32_t const vptr = m_vregs[0x78 / 4] & ~0xff;
	int const count = (m_vregs[0x78 / 4] & 0xff) + 1;
	if (count < 3 || vptr < 0x03000000 || vptr + count * 64 > 0x04000000)
		return;
	float const *const fv = reinterpret_cast<float const *>(m_vtxram.target()) + (vptr - 0x03000000) / 4;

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
			std::fprintf(primlog, "%llu tgt=%08x 28=%08x 30=%08x 38=%08x 40=%08x 48=%08x 50=%08x 54=%08x 60=%08x 70=%08x 78=%08x\n",
					(unsigned long long)frame, m_draw_base, m_vregs[0x28 / 4], m_vregs[0x30 / 4], m_vregs[0x38 / 4], m_vregs[0x40 / 4],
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

	uint32_t const flags = m_vregs[0x28 / 4];
	bool const textured = flags & 0x02;
	bool const keyed = flags & 0x08;
	bool const blend = flags & 0x80;
	uint32_t const page = m_vregs[0x38 / 4] & 0x3ff;
	uint16_t const key = m_vregs[0x40 / 4] & 0xffff;

	// 0x70 bits 16-23: 0x47 for sprites (corners TL, TR, BL, BR: a strip),
	// 0x27 for the stage quads (BL, TL, TR, BR: a fan). Read here as bit 22
	// strip, otherwise fan; the field's real meaning is not known.
	bool const strip = BIT(m_vregs[0x70 / 4], 22);
	for (int n = 0; n + 2 < count; n++)
	{
		float const *const a = strip ? fv + 16 * n : fv;
		draw_triangle(a, fv + 16 * (n + 1), fv + 16 * (n + 2), textured, keyed, blend, page, key);
	}
}

// Pixel centres with s >= 0, t >= 0, s + t < 1 (P = v0 + s (v1 - v0) + t (v2 - v0)):
// the edge two triangles of a quad share belongs to the second one.
void nexus3d_state::draw_triangle(float const *v0, float const *v1, float const *v2, bool textured, bool keyed, bool blend, uint32_t page, uint16_t key)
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

	uint32_t const fboff = (m_draw_base - 0x02000000) & 0xffffff;
	uint16_t *const fb = reinterpret_cast<uint16_t *>(m_fbram.target());
	uint32_t const fbwords = m_fbram.bytes() / 2;

	// s and t, and every attribute (a r g b u v at 8..13), are affine in x and y.
	float const dsdx = by / det, dsdy = -bx / det, dtdx = -ay / det, dtdy = ax / det;
	float at0[6], atds[6], atdt[6];
	for (int i = 0; i < 6; i++)
	{
		at0[i] = v0[8 + i];
		atds[i] = v1[8 + i] - v0[8 + i];
		atdt[i] = v2[8 + i] - v0[8 + i];
	}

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
		float s = s0 + xa * dsdx, t = t0 + xa * dtdx;
		for (int x = xa; x <= xb; x++, s += dsdx, t += dtdx)
		{
			if (s < 0.0f || t < 0.0f || s + t >= 1.0f)
				continue;
			float att[6];
			for (int i = 0; i < 6; i++)
				att[i] = at0[i] + s * atds[i] + t * atdt[i];
			int const ia = int(std::clamp(att[0], 0.0f, 1.0f) * 256);
			int const mr = int(std::clamp(att[1], 0.0f, 1.0f) * 256);
			int const mg = int(std::clamp(att[2], 0.0f, 1.0f) * 256);
			int const mb = int(std::clamp(att[3], 0.0f, 1.0f) * 256);
			int r, g, b;
			if (textured)
			{
				uint16_t const c = texel(page, int(att[4]), int(att[5]));
				if (keyed && c == key)
					continue;
				r = ((c >> 11) & 0x1f) * mr >> 8; g = ((c >> 5) & 0x3f) * mg >> 8; b = (c & 0x1f) * mb >> 8;
			}
			else
			{
				r = mr * 31 >> 8; g = mg * 63 >> 8; b = mb * 31 >> 8;
			}
			uint32_t const idx = (fboff + y * m_draw_pitch) / 2 + x;
			if (idx >= fbwords)
				continue;
			if (blend)
			{
				uint16_t const d = fb[idx];
				int const dr = (d >> 11) & 0x1f, dg = (d >> 5) & 0x3f, db = d & 0x1f;
				// Blend factors (0x30): bit 0 zero, bit 1 source colour, bit 2
				// source alpha, bit 3 destination alpha (none in RGB565: 1),
				// bit 4 inverts. Scaled to 256 per channel.
				auto factor = [&](uint32_t code, int c, int cmax) {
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
				uint32_t const fs = m_vregs[0x30 / 4] & 0x1f, fd = (m_vregs[0x30 / 4] >> 5) & 0x1f;
				r = std::min(31, (r * factor(fs, r, 31) + dr * factor(fd, r, 31)) >> 8);
				g = std::min(63, (g * factor(fs, g, 63) + dg * factor(fd, g, 63)) >> 8);
				b = std::min(31, (b * factor(fs, b, 31) + db * factor(fd, b, 31)) >> 8);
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
	save_item(NAME(m_i2c));
	save_item(NAME(m_i2c_dev));
	save_item(NAME(m_i2c_count));
	save_item(NAME(m_i2c_addr));
	save_item(NAME(m_i2c_skip));

	// The 8051 runs the whole first 64 KB of u46 (the device maps 32 KB) and
	// reads its external data space through qs1000_ext_r (0x200-0x211 stay
	// the wavetable registers, write only).
	auto &qcpu = m_qs1000->cpu();
	qcpu.space(AS_PROGRAM).install_rom(0x0000, 0xffff, &m_qs1000_rom[0]);
	qcpu.space(AS_DATA).install_read_handler(0x0100, 0xffff, emu::rw_delegate(*this, FUNC(nexus3d_state::qs1000_ext_r)));
	save_item(NAME(m_snd_latch));
	save_item(NAME(m_qs_p1));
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
	memcpy(m_mainram, memregion("nand")->base(), 4 * 1024);
}

void nexus3d_state::screen_vblank(int state)
{
	// rising edge
	if (state)
	{
		// EXTINT1?
		//IntReq(9);
		IntReq(1);
	}
}

void nexus3d_state::nexus3d(machine_config &config)
{
	/* basic machine hardware */
	ARM920T(config, m_maincpu, 200000000);
	NVRAM(config, "eeprom", nvram_device::DEFAULT_ALL_1);
	m_maincpu->set_addrmap(AS_PROGRAM, &nexus3d_state::nexus3d_map);

	SCREEN(config, m_screen);
	m_screen->set_raw((XTAL(14'318'181)*2), 454*2, 0, 640, 262*2, 0, 480); // not accurate, needs CRTC understanding
	m_screen->set_screen_update(FUNC(nexus3d_state::screen_update));
	m_screen->screen_vblank().set(FUNC(nexus3d_state::screen_vblank));
	m_screen->set_palette("palette");

	PALETTE(config, "palette", palette_device::RGB_565);

	SAMSUNG_K9F2G08U0M(config, m_nand);

	// Only the QS1000 that runs u46 is emulated. It also sends MIDI out of its
	// serial port (31250 baud), presumably to the second QS1000, which would
	// run the undumped internal firmware on the qs1001a GM samples.
	SPEAKER(config, "speaker", 2).front();
	QS1000(config, m_qs1000, 24_MHz_XTAL);
	m_qs1000->set_external_rom(true);
	m_qs1000->p1_out().set(FUNC(nexus3d_state::qs1000_p1_w));
	m_qs1000->add_route(0, "speaker", 1.0, 0);
	m_qs1000->add_route(1, "speaker", 1.0, 1);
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

	// GM wavetable of the second, unemulated QS1000. Missing from this set
	// ("should be the same"): optional, loaded when present, unused for now.
	ROM_REGION( 0x080000, "wavetable", ROMREGION_ERASEFF )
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

	// GM wavetable of the second, unemulated QS1000. Missing from this set
	// ("should be the same"): optional, loaded when present, unused for now.
	ROM_REGION( 0x080000, "wavetable", ROMREGION_ERASEFF )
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
