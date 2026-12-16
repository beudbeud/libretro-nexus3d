// license:BSD-3-Clause
// copyright-holders:Recalbox
/***************************************************************************

    arm7sljit.h

    nexus3d: a recompiler of its own for the ARM920T (ARMv4T, CP15 MMU on),
    with sljit. Started from Hikaru's sound ARM7 recompiler (same MAME arm7
    base), the doctrine of System 23's mips3sljit/sh2sljit applied.

    - The reference is the INTERPRETER (arm7_cpu_device::execute_one and its
      opcode handlers), kept and selectable at run time (N3D_ARMINTERP=1).
      N3D_ARMTRACE=<prefix> hashes the state at the end of every timeslice,
      to compare the two.
    - Exact mode (N3D_ARMJIT_EXACT=1): the budget is tested after every
      instruction, a slice ends on the interpreter's instruction, every
      access a device sees happens at the same cycle; the interpreter's
      quirks are kept (handler cycle counts, an instruction not executed
      costs 1, MUL by the multiplier's bytes, LDM/STM per register, R15 as
      the operands read it, the shifter carry, an exception looked at after
      every instruction). Fast mode (the default): a block started runs to
      its end, as MAME's UML recompilers do; the slices end a few cycles late.
    - Everything ARM is compiled: data processing, PSR reads, LDR/STR in all
      their forms, halfword and signed transfers, SWP, MUL/MLA and the long
      multiplies, LDM/STM, B/BL. What may change the mode or the
      translation (MSR, SWI, the coprocessors, BX, a data processing write to
      PC with S, LDM/STM with S, the undefined encodings) is one call to that
      operation's own handler in the interpreter, chosen when compiling, the
      state published first. Thumb, and code whose fetch the MMU refuses
      (the prefetch abort), run one instruction at a time through
      execute_one (no decoder of ours).
    - THE MMU. Blocks are keyed by the virtual R15 and the CPSR bits their
      code depends on (mode, T); the code is fetched through the
      translation when compiling. Data accesses go through a software map of
      4 KB virtual pages (a read and a write host offset each), filled after
      a slow access by the interpreter's own translation (its TLB, its
      permissions, every 1 KB subpage allowed), RAM only (the bus's
      get_read_ptr/get_write_ptr, arm7bus.h; a store into one of its
      watched windows is reported to it out of line, as the bus itself
      does). Everything else (MMIO, an abort, a page
      not filled yet, user mode) goes out of line to arm7_cpu_read/write*
      with R15 and icount as the interpreter has them. A CP15 write that
      changes a translation (control, TTB, domains, TLB operations, FCSE PID)
      drops the map and every block.
    - Known difference with the interpreter: its 3-word prefetch queue is not
      emulated (code rewriting the next two instructions sees the new ones),
      and the map keeps a translation the interpreter's 2-way TLB may evict
      and walk again (only visible if the page tables change without a TLB
      operation).
    - Code written to: a store into a 256-byte granule of main RAM holding
      compiled code (a byte per granule, physical address) is noted; the
      instruction finishes, the block leaves, and the dispatcher compares the
      blocks compiled from those granules with memory: all dropped when one
      changed. The interpreter's handlers report through arm7_cpu_write*.
      Code outside main RAM is checked against memory before each run.
    - Interrupts: what the interpreter would take after an instruction
      (m_drc_irq, kept by update_irq_state) is looked at after each one that
      called a helper, out of line; a block entered with it set is one
      instruction long.
    - Blocks are fragments of one host function (the trampoline's frame): a
      chained exit is a plain jump, patched in place for a static target,
      through the exit's slot or a table for a dynamic one. The guest
      registers a block uses live in saved host registers while it runs.

***************************************************************************/

#ifndef MAME_CPU_ARM7_ARM7SLJIT_H
#define MAME_CPU_ARM7_ARM7SLJIT_H

#pragma once

#include <cstddef>
#include <cstdint>
#include <climits>
#include <string>
#include <unordered_map>
#include <vector>

class arm7_cpu_device;

class arm7_sljit
{
public:
	explicit arm7_sljit(arm7_cpu_device &cpu);
	~arm7_sljit();

	//! The interpreter loop of execute_run, in blocks.
	void run();

	//! Drop every block and the data map (reset, state load).
	void invalidate_all();

	//! CP15 changed a translation: the map and the blocks dropped.
	void mmu_changed();

	//! A store into a granule holding compiled code.
	void code_written(uint32_t granule);

	static constexpr uint32_t kGranuleShift = 8;     //!< code map granule, 256 bytes
	static constexpr uint32_t kRamSize = 0x2000000;  //!< main RAM (physical 0), where the code is
	static constexpr uint32_t kPageShift = 12;       //!< the data map's pages

	//! A block exit chained to the next block
	struct Slot
	{
		void *fn = nullptr;          //!< dynamic: the next block's code
		int32_t budget = INT32_MAX;  //!< unused
		uint64_t pc = ~uint64_t(0);  //!< its address (64 bits wide: none matches an empty slot)
		uint32_t mode = 0;           //!< the mode bits it runs in
		uintptr_t jump = 0;          //!< static: the exit's rewritable jump
		intptr_t exec_off = 0;       //!< ... and its block's executable offset
	};
	//! The blocks a dynamic exit missing its slot's target looks for (32 bytes)
	struct FastEntry
	{
		uint32_t pc = ~0u;
		uint32_t mode = ~0u;
		int32_t budget = INT32_MAX;
		uint32_t pad = 0;
		void *fn = nullptr;
		uint64_t pad2 = 0;
	};
	static constexpr uint32_t kFastSize = 1u << 12;

	//! A 4 KB virtual page of the data map: host address - virtual address, 0 for the slow way
	struct MapEntry
	{
		uintptr_t r = 0, w = 0;
	};

	// ---- helpers the emitted code calls ----
	static uint32_t h_read8(arm7_cpu_device *cpu, uint32_t a);
	static uint32_t h_read16(arm7_cpu_device *cpu, uint32_t a);
	static uint32_t h_read32(arm7_cpu_device *cpu, uint32_t a);
	static void h_write8(arm7_cpu_device *cpu, uint32_t a, uint32_t v);
	static void h_write16(arm7_cpu_device *cpu, uint32_t a, uint32_t v);
	static void h_write32(arm7_cpu_device *cpu, uint32_t a, uint32_t v);
	static void h_code_written(arm7_sljit *j, uint32_t granule);
	static void h_check_irq(arm7_cpu_device *cpu);
	static uint32_t h_shift(uint32_t rm, uint32_t k, uint32_t type, uint32_t *carry);
	static void h_one(arm7_cpu_device *cpu);

	// the interpreter's handler of one operation (arm7sljit.cpp)
	static void t_alu(arm7_cpu_device *c, uint32_t i);
	static void t_psr(arm7_cpu_device *c, uint32_t i);
	static void t_mem(arm7_cpu_device *c, uint32_t i);
	static void t_half(arm7_cpu_device *c, uint32_t i);
	static void t_swap(arm7_cpu_device *c, uint32_t i);
	static void t_mul(arm7_cpu_device *c, uint32_t i);
	static void t_mull(arm7_cpu_device *c, uint32_t i);
	static void t_block(arm7_cpu_device *c, uint32_t i);
	static void t_cd(arm7_cpu_device *c, uint32_t i);
	static void t_e(arm7_cpu_device *c, uint32_t i);
	static void t_swi(arm7_cpu_device *c, uint32_t i);
	static void t_undef(arm7_cpu_device *c, uint32_t i);
	static void t_bx(arm7_cpu_device *c, uint32_t i);

	//! N3D_ARMJIT_SELFTEST=<n>: n random programs, interpreter vs exact mode
	void selftest(int count);

private:
	using TrampFn = void (*)(void *state, MapEntry *map, void *block);

	static constexpr uint32_t kOne = 2;       //!< one instruction, then the interrupt check
	static constexpr uint32_t kUser = 4;      //!< user mode: no data map (privileged permissions in it)

	struct Block
	{
		uint32_t pc = 0;
		uint32_t mode = 0;             //!< CPSR & 0x3f it was compiled for (mode, T)
		uint32_t flags = 0;
		uint32_t budget = 1;
		bool verify = false;           //!< code outside main RAM: compared with memory before each run
		bool one = false;              //!< one instruction through execute_one (Thumb, a refused fetch)
		std::vector<uint32_t> ops;     //!< what it was compiled from
		std::vector<uint32_t> paddr;   //!< ... and where (physical)
		void *fn = nullptr;
		void *code = nullptr;
		Slot *slots = nullptr;
		uint32_t nslots = 0;
		Block *next = nullptr;
	};

	static constexpr uint32_t kHashSize = 1u << 14;
	static constexpr uint32_t kMaxInsns = 32;
	static uint32_t hash(uint32_t pc) { return (pc >> 2) & (kHashSize - 1); }

	uint32_t mode() const;
	Block *lookup(uint32_t pc, uint32_t mode, uint32_t flags);
	Block *compile(uint32_t pc, uint32_t mode, uint32_t flags);
	void dispatch();
	void flush();
	void maintain();
	bool translate_fetch(uint32_t vpc, uint32_t &paddr);
	uint32_t read_phys(uint32_t paddr);
	void setup();
	void map_fill(uint32_t vaddr, bool write);
	void map_clear();

	arm7_cpu_device &m_cpu;
	std::vector<Block *> m_hash;
	struct Recent
	{
		uint32_t pc = ~0u, key = ~0u;  //!< key: mode | flags << 8, bit 16: checked against memory
		void *fn = nullptr;
	};
	static constexpr uint32_t kRecentSize = 1u << 12;
	std::vector<Recent> m_recent;
	std::vector<FastEntry> m_fast;
	std::vector<uint8_t> m_codemap;
	std::vector<uint32_t> m_dirty;
	bool m_flush_all = true;
	std::unordered_map<uint32_t, std::vector<Block *>> m_granule_blocks;
	MapEntry *m_map = nullptr;         //!< 1M entries, the 4 GB virtual space
	std::vector<uint32_t> m_map_used;  //!< the entries filled (map_clear)
	TrampFn m_tramp = nullptr;
	void *m_tramp_code = nullptr;
	bool m_exact = false;
	bool m_chain = true;               //!< N3D_ARMJIT_NOCHAIN=1: every block returns to the dispatcher
	bool m_verify_all = false;         //!< N3D_ARMJIT_VERIFY=1: every block checked against memory before it runs
	bool m_nomap = false;              //!< N3D_ARMJIT_NOMAP=1: every data access out of line
	bool m_stats = false;
	uint64_t m_stat_blocks = 0, m_stat_compiled = 0, m_stat_flush = 0, m_stat_verify = 0,
			m_stat_chained = 0, m_stat_stale = 0, m_stat_spurious = 0, m_stat_one = 0, m_stat_single = 0, m_stat_helper = 0,
			m_stat_mmu = 0, m_stat_fill = 0, m_stat_slow = 0;
	std::unordered_map<std::string, uint64_t> m_stat_ops;   //!< (stats) the operations compiled as helpers
};

#endif // MAME_CPU_ARM7_ARM7SLJIT_H
