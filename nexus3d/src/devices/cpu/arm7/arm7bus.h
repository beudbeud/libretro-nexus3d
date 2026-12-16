// license:BSD-3-Clause
// copyright-holders:Recalbox
/***************************************************************************

    arm7bus.h

    nexus3d: the bus the ARM920T reaches its memory through, in place of
    emumem (System 23's direct_bus, little endian, 32 data bits).

    - The RAM ranges: host memory, read and written in place through a
      table of 64 KB pages. They are also what get_read_ptr/get_write_ptr
      answer for (the recompiler's data map).
    - One cold read and one cold write, installed by the driver, which
      decode everything else (the old address map, by hand).
    - Watched windows: host blocks whose writes are reported (offset in the
      block, size), the hardware renderer's dirty tracking. The recompiler
      reports its own direct stores into them (arm7sljit.cpp).

    The accesses are the ones of address_space on a 32-bit little-endian
    bus, address shift 0: the low address bits below the access size are
    ignored, a narrow access reaches the decoder as a native one with its
    lane in mem_mask.

***************************************************************************/

#ifndef MAME_CPU_ARM7_ARM7BUS_H
#define MAME_CPU_ARM7_ARM7BUS_H

#pragma once

#include <memory>

class arm7_bus
{
public:
	using read_fn = u32 (*)(void *ctx, offs_t address, u32 mem_mask);
	using write_fn = void (*)(void *ctx, offs_t address, u32 data, u32 mem_mask);
	using watch_fn = void (*)(void *ctx, u32 offset, u32 bytes);

	static constexpr int PAGE_SHIFT = 16;
	static constexpr offs_t PAGE_MASK = (offs_t(1) << PAGE_SHIFT) - 1;

	struct watch
	{
		u8 *base = nullptr;
		size_t bytes = 0;
		watch_fn fn = nullptr;
		void *ctx = nullptr;
	};
	static constexpr int MAX_WATCH = 2;

	// configuration (the driver, before the first access)
	void set_handlers(void *ctx, read_fn r, write_fn w) { m_ctx = ctx; m_read = r; m_write = w; }
	//! RAM over [start, end], both on 64 KB pages
	void add_memory(offs_t start, offs_t end, void *base, bool writable)
	{
		for (offs_t p = start >> PAGE_SHIFT; p <= end >> PAGE_SHIFT; p++)
		{
			u8 *const host = static_cast<u8 *>(base) + ((p << PAGE_SHIFT) - start);
			m_rpage[p] = host;
			m_wpage[p] = writable ? host : nullptr;
		}
	}
	void add_watch(void *base, size_t bytes, watch_fn fn, void *ctx)
	{
		m_watch[m_nwatch++] = watch{ static_cast<u8 *>(base), bytes, fn, ctx };
	}
	int watches() const { return m_nwatch; }
	const watch &watched(int i) const { return m_watch[i]; }

	void *get_read_ptr(offs_t address) const
	{
		u8 *const p = m_rpage[address >> PAGE_SHIFT];
		return p ? p + (address & PAGE_MASK) : nullptr;
	}
	void *get_write_ptr(offs_t address) const
	{
		u8 *const p = m_wpage[address >> PAGE_SHIFT];
		return p ? p + (address & PAGE_MASK) : nullptr;
	}

	u8 read_byte(offs_t a)
	{
		if (u8 *const p = m_rpage[a >> PAGE_SHIFT])
			return p[a & PAGE_MASK];
		const int s = 8 * (a & 3);
		return m_read(m_ctx, a & ~3, 0xffu << s) >> s;
	}
	u16 read_word(offs_t a)
	{
		if (u8 *const p = m_rpage[a >> PAGE_SHIFT])
			return *reinterpret_cast<const u16 *>(p + (a & PAGE_MASK & ~1));
		const int s = 8 * (a & 2);
		return m_read(m_ctx, a & ~3, 0xffffu << s) >> s;
	}
	u32 read_dword(offs_t a)
	{
		if (u8 *const p = m_rpage[a >> PAGE_SHIFT])
			return *reinterpret_cast<const u32 *>(p + (a & PAGE_MASK & ~3));
		return m_read(m_ctx, a & ~3, 0xffffffff);
	}

	void write_byte(offs_t a, u8 data)
	{
		if (u8 *const p = m_wpage[a >> PAGE_SHIFT])
		{
			u8 *const h = p + (a & PAGE_MASK);
			*h = data;
			report(h, 1);
			return;
		}
		const int s = 8 * (a & 3);
		m_write(m_ctx, a & ~3, u32(data) << s, 0xffu << s);
	}
	void write_word(offs_t a, u16 data)
	{
		if (u8 *const p = m_wpage[a >> PAGE_SHIFT])
		{
			u8 *const h = p + (a & PAGE_MASK & ~1);
			*reinterpret_cast<u16 *>(h) = data;
			report(h, 2);
			return;
		}
		const int s = 8 * (a & 2);
		m_write(m_ctx, a & ~3, u32(data) << s, 0xffffu << s);
	}
	void write_dword(offs_t a, u32 data)
	{
		if (u8 *const p = m_wpage[a >> PAGE_SHIFT])
		{
			u8 *const h = p + (a & PAGE_MASK & ~3);
			*reinterpret_cast<u32 *>(h) = data;
			report(h, 4);
			return;
		}
		m_write(m_ctx, a & ~3, data, 0xffffffff);
	}

private:
	void report(u8 *h, u32 bytes)
	{
		for (int i = 0; i < m_nwatch; i++)
			if (size_t(h - m_watch[i].base) < m_watch[i].bytes)
				m_watch[i].fn(m_watch[i].ctx, u32(h - m_watch[i].base), bytes);
	}

	void *m_ctx = nullptr;
	read_fn m_read = nullptr;
	write_fn m_write = nullptr;
	std::unique_ptr<u8 *[]> m_rpage = std::make_unique<u8 *[]>(size_t(1) << (32 - PAGE_SHIFT));
	std::unique_ptr<u8 *[]> m_wpage = std::make_unique<u8 *[]>(size_t(1) << (32 - PAGE_SHIFT));
	watch m_watch[MAX_WATCH];
	int m_nwatch = 0;
};

#endif // MAME_CPU_ARM7_ARM7BUS_H
