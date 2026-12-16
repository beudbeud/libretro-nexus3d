// license:BSD-3-Clause
// copyright-holders:Recalbox
/***************************************************************************

    arm7sljit.cpp

    nexus3d: the ARM920T's own recompiler. See arm7sljit.h for the
    doctrine.

***************************************************************************/

#include "emu.h"
#include "arm7.h"
#include "arm7core.h"
#include "arm7sljit.h"

#include "sljitLir.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

static_assert(SLJIT_NUMBER_OF_SAVED_REGISTERS >= 6, "a host with a few saved registers");
#if !defined(SLJIT_64BIT_ARCHITECTURE) || !SLJIT_64BIT_ARCHITECTURE
#error "arm7sljit: a 64-bit host (the long multiplies are done 64-bit wide)"
#endif

namespace {

using cpu_t = arm7_cpu_device;

// offsets from the state base (S0 = &m_r[0])
struct Offsets
{
	sljit_sw icount, irq, flush, carry, last_slot, codemap, mainram, cpu;
};
Offsets O;

// The bus's watched windows (arm7bus.h), host offsets from main RAM: a direct
// store into one is reported as the bus reports its own
struct Watch
{
	sljit_sw off;
	sljit_sw bytes;
	void *fn;
	void *ctx;
};
Watch W[arm7_bus::MAX_WATCH];
int NW = 0;

constexpr sljit_s32 ST = SLJIT_MEM1(SLJIT_S0);
constexpr sljit_s32 LOCAL = SLJIT_MEM1(SLJIT_SP);

// S0: the state (m_r), S1: the data map, kept across chained blocks. The guest
// registers a block uses live in the other saved registers while it runs: 4
// on x86-64, 8 on AArch64.
constexpr unsigned kKept = 2;
constexpr unsigned kPool = std::min<unsigned>(SLJIT_NUMBER_OF_SAVED_REGISTERS - kKept, 8);
constexpr unsigned kSaveds = kKept + kPool;
constexpr sljit_s32 kScratches = 5;
constexpr sljit_s32 kLocals = 16;
constexpr unsigned NG = 37;                 // the guest registers: m_r's
constexpr uint64_t kAllRegs = (uint64_t(1) << NG) - 1;
constexpr uint32_t kRam = arm7_sljit::kRamSize;
constexpr uint32_t kPage = 1u << arm7_sljit::kPageShift;

void block_context(sljit_compiler *C)
{
	sljit_set_context(C, 0, SLJIT_ARGS3V(P, P, P_R), kScratches, kSaveds, kLocals);
}

using ThunkFn = void (*)(cpu_t *, uint32_t);
using J = arm7_sljit;

const char *thunk_name(ThunkFn f)
{
	if (f == J::t_alu) return "ALU to PC with S";
	if (f == J::t_psr) return "MSR";
	if (f == J::t_mem) return "LDR/STR (odd form)";
	if (f == J::t_half) return "halfword (odd form)";
	if (f == J::t_swap) return "SWP (R15)";
	if (f == J::t_mul) return "MUL (R15)";
	if (f == J::t_mull) return "MULL (R15)";
	if (f == J::t_block) return "LDM/STM (S, R15 base, empty)";
	if (f == J::t_cd) return "coprocessor transfer";
	if (f == J::t_e) return "coprocessor operation";
	if (f == J::t_swi) return "SWI";
	if (f == J::t_undef) return "undefined";
	if (f == J::t_bx) return "BX";
	return "?";
}

}   // anonymous namespace


/***************************************************************************
    EMITTER
***************************************************************************/

namespace {

//! The PC after an instruction: static, or already in the state's R15.
struct Next
{
	bool dyn = false;
	uint32_t pc = 0;
	static Next at(uint32_t pc) { Next n; n.pc = pc; return n; }
	static Next mem() { Next n; n.dyn = true; return n; }
};

// Load and store kinds of the bus
enum Access : uint8_t { L32, L8, L16, LS16, LS8, S32, S16, S8 };

struct Emitter
{
	sljit_compiler *C = nullptr;
	cpu_t *cpu = nullptr;
	arm7_sljit *jit = nullptr;
	uint32_t mode = 0;           //!< CPSR & 0x3f
	const int *table = nullptr;  //!< sRegisterTable[mode & 15]
	uint32_t pending = 0;        //!< cycles done since icount was last written
	bool helper = false;         //!< the instruction called a helper (a device, the interpreter's handler)
	bool stored = false;         //!< it stored (code may have been written)
	uint64_t *stat_slow = nullptr;

	// chained exits
	bool chain = false;
	arm7_sljit::Slot *slots = nullptr;
	unsigned nslots = 0, max_slots = 0;
	std::vector<sljit_jump *> exit_jumps;
	arm7_sljit::FastEntry *fast = nullptr;

	// ---- register cache (compile time), as sh4sljit's ----
	struct Cache
	{
		int8_t slot[NG];
		int8_t guest[kPool];
		bool dirty[kPool];
		uint32_t used[kPool];
		uint32_t clock = 0;
		Cache() { std::fill(std::begin(slot), std::end(slot), -1); std::fill(std::begin(guest), std::end(guest), -1); std::fill(std::begin(dirty), std::end(dirty), false); std::fill(std::begin(used), std::end(used), 0); }
	};
	Cache cache;
	static sljit_s32 pool(int i) { return SLJIT_S(kKept + i); }
	static sljit_sw goff(unsigned g) { return 4 * sljit_sw(g); }
	sljit_s32 rr(unsigned g) const { return cache.slot[g] >= 0 ? pool(cache.slot[g]) : ST; }
	sljit_sw rw(unsigned g) const { return cache.slot[g] >= 0 ? 0 : goff(g); }
	sljit_s32 wr(unsigned g) { if (cache.slot[g] >= 0) cache.dirty[cache.slot[g]] = true; return rr(g); }

	void prepare(uint64_t mask)
	{
		if (!kPool)
			return;
		cache.clock++;
		for (unsigned g = 0; g < NG; g++)
		{
			if (!(mask & (uint64_t(1) << g)))
				continue;
			if (cache.slot[g] >= 0)
			{
				cache.used[cache.slot[g]] = cache.clock;
				continue;
			}
			int pick = -1;
			for (unsigned i = 0; i < kPool && pick < 0; i++)
				if (cache.guest[i] < 0)
					pick = i;
			if (pick < 0)
			{
				uint32_t best = ~0u;
				for (unsigned i = 0; i < kPool; i++)
					if (!(mask & (uint64_t(1) << cache.guest[i])) && cache.used[i] < best)
					{
						best = cache.used[i];
						pick = i;
					}
				if (pick < 0)
					continue;   // every slot holds a register of this instruction: g stays in the state
				const unsigned old = cache.guest[pick];
				if (cache.dirty[pick])
					mov(ST, goff(old), pool(pick), 0);
				cache.slot[old] = -1;
			}
			mov(pool(pick), 0, ST, goff(g));
			cache.slot[g] = pick;
			cache.guest[pick] = g;
			cache.dirty[pick] = false;
			cache.used[pick] = cache.clock;
		}
	}
	void writeback(const Cache &c)
	{
		for (unsigned i = 0; i < kPool; i++)
			if (c.guest[i] >= 0 && c.dirty[i])
				mov(ST, goff(c.guest[i]), pool(i), 0);
	}
	//! Before a helper that reads or writes the guest registers of mask in the state
	void release(uint64_t mask)
	{
		for (unsigned i = 0; i < kPool; i++)
		{
			const int g = cache.guest[i];
			if (g < 0 || !(mask & (uint64_t(1) << g)))
				continue;
			if (cache.dirty[i])
				mov(ST, goff(g), pool(i), 0);
			cache.slot[g] = -1;
			cache.guest[i] = -1;
			cache.dirty[i] = false;
		}
	}

	// ---- small things ----
	void mov(sljit_s32 d, sljit_sw dw, sljit_s32 s, sljit_sw sw) { sljit_emit_op1(C, SLJIT_MOV32, d, dw, s, sw); }
	void op1(sljit_s32 op, sljit_s32 d, sljit_sw dw, sljit_s32 s, sljit_sw sw) { sljit_emit_op1(C, op, d, dw, s, sw); }
	void op2(sljit_s32 op, sljit_s32 d, sljit_sw dw, sljit_s32 a, sljit_sw aw, sljit_s32 b, sljit_sw bw) { sljit_emit_op2(C, op, d, dw, a, aw, b, bw); }
	void imm(sljit_s32 d, sljit_sw dw, uint32_t v) { sljit_emit_op1(C, SLJIT_MOV32, d, dw, SLJIT_IMM, sljit_sw(int32_t(v))); }
	sljit_label *label() { return sljit_emit_label(C); }
	void here(sljit_jump *j) { if (j) sljit_set_label(j, label()); }
	void goto_label(sljit_label *l) { sljit_set_label(sljit_emit_jump(C, SLJIT_JUMP), l); }
	void call(void *fn, sljit_s32 args) { sljit_emit_icall(C, SLJIT_CALL, args, SLJIT_IMM, SLJIT_FUNC_ADDR(fn)); }
	void cpu_arg(sljit_s32 r) { op2(SLJIT_SUB, r, 0, SLJIT_S0, 0, SLJIT_IMM, O.cpu); }

	void sync()
	{
		if (pending)
			op2(SLJIT_SUB32, ST, O.icount, ST, O.icount, SLJIT_IMM, pending);
		pending = 0;
	}
	void pre_call(uint32_t p) { if (p) op2(SLJIT_SUB32, ST, O.icount, ST, O.icount, SLJIT_IMM, p); }
	void post_call(uint32_t p) { if (p) op2(SLJIT_ADD32, ST, O.icount, ST, O.icount, SLJIT_IMM, p); }
	void set_next(const Next &n) { if (!n.dyn) imm(ST, goff(eR15), n.pc); }

	// ---- guest registers by their number in the instruction ----
	unsigned G(unsigned n) const { return unsigned(table[n]); }
	//! register n's value to reg, R15 reading as r15
	void ld(sljit_s32 reg, unsigned n, uint32_t r15)
	{
		if (n == 15)
			imm(reg, 0, r15);
		else
			mov(reg, 0, rr(G(n)), rw(G(n)));
	}
	void st(unsigned n, sljit_s32 reg, sljit_sw regw = 0) { mov(wr(G(n)), rw(G(n)), reg, regw); }
	sljit_s32 cpsr_r() const { return rr(eCPSR); }
	sljit_sw cpsr_w() const { return rw(eCPSR); }
	//! the C flag (0 or 1) to reg
	void carry_to(sljit_s32 reg)
	{
		op2(SLJIT_LSHR32, reg, 0, cpsr_r(), cpsr_w(), SLJIT_IMM, 29);
		op2(SLJIT_AND32, reg, 0, reg, 0, SLJIT_IMM, 1);
	}
	//! the flags in reg (only those of keep cleared) into the CPSR
	void set_flags(sljit_s32 reg, uint32_t clear)
	{
		op2(SLJIT_AND32, SLJIT_R4, 0, cpsr_r(), cpsr_w(), SLJIT_IMM, sljit_sw(int32_t(~clear)));
		op2(SLJIT_OR32, wr(eCPSR), rw(eCPSR), SLJIT_R4, 0, reg, 0);
	}
	//! N and Z of the 32-bit value in r, ORed into acc (acc != r, uses R4... careful: tmp)
	void nz(sljit_s32 acc, sljit_s32 r, sljit_s32 tmp)
	{
		op2(SLJIT_AND32, tmp, 0, r, 0, SLJIT_IMM, sljit_sw(int32_t(0x80000000)));
		op2(SLJIT_OR32, acc, 0, acc, 0, tmp, 0);
		sljit_emit_op2u(C, SLJIT_SUB32 | SLJIT_SET_Z, r, 0, SLJIT_IMM, 0);
		sljit_emit_op_flags(C, SLJIT_MOV32, tmp, 0, SLJIT_ZERO);
		op2(SLJIT_SHL32, tmp, 0, tmp, 0, SLJIT_IMM, Z_BIT);
		op2(SLJIT_OR32, acc, 0, acc, 0, tmp, 0);
	}
	//! The flags of an addition a + y (+ carry in) = r, a in R0, y in R1, r in R2: all four, into the CPSR
	void flags_arith()
	{
		// V = ((a ^ r) & (y ^ r)) >> 31; C = ((a & y) | ((a | y) & ~r)) >> 31: a full adder's at bit 31, whatever the carry in
		op2(SLJIT_XOR32, SLJIT_R3, 0, SLJIT_R0, 0, SLJIT_R2, 0);
		op2(SLJIT_XOR32, SLJIT_R4, 0, SLJIT_R1, 0, SLJIT_R2, 0);
		op2(SLJIT_AND32, SLJIT_R3, 0, SLJIT_R3, 0, SLJIT_R4, 0);
		op2(SLJIT_LSHR32, SLJIT_R3, 0, SLJIT_R3, 0, SLJIT_IMM, 31);
		op2(SLJIT_SHL32, SLJIT_R3, 0, SLJIT_R3, 0, SLJIT_IMM, V_BIT);
		mov(LOCAL, 0, SLJIT_R3, 0);
		op2(SLJIT_AND32, SLJIT_R3, 0, SLJIT_R0, 0, SLJIT_R1, 0);
		op2(SLJIT_OR32, SLJIT_R4, 0, SLJIT_R0, 0, SLJIT_R1, 0);
		op2(SLJIT_XOR32, SLJIT_R0, 0, SLJIT_R2, 0, SLJIT_IMM, -1);
		op2(SLJIT_AND32, SLJIT_R4, 0, SLJIT_R4, 0, SLJIT_R0, 0);
		op2(SLJIT_OR32, SLJIT_R3, 0, SLJIT_R3, 0, SLJIT_R4, 0);
		op2(SLJIT_LSHR32, SLJIT_R3, 0, SLJIT_R3, 0, SLJIT_IMM, 31);
		op2(SLJIT_SHL32, SLJIT_R3, 0, SLJIT_R3, 0, SLJIT_IMM, C_BIT);
		op2(SLJIT_OR32, SLJIT_R3, 0, SLJIT_R3, 0, LOCAL, 0);
		nz(SLJIT_R3, SLJIT_R2, SLJIT_R0);
		set_flags(SLJIT_R3, N_MASK | Z_MASK | C_MASK | V_MASK);
	}

	// ---- exits ----
	struct Stub { sljit_jump *j; uint32_t pending; Next next; Cache cache; };
	std::vector<Stub> stubs;
	void stub(sljit_jump *j, const Next &n) { stubs.push_back({ j, pending, n, cache }); }
	void emit_stubs()
	{
		for (const Stub &s : stubs)
		{
			sljit_set_label(s.j, label());
			writeback(s.cache);
			if (s.pending)
				op2(SLJIT_SUB32, ST, O.icount, ST, O.icount, SLJIT_IMM, s.pending);
			set_next(s.next);
			sljit_emit_return_void(C);
		}
	}

	//! After an instruction: an exception to take (m_drc_irq), out of line:
	//! execute_one's arm7_check_irq_state (before the instruction's last 3
	//! cycles), then out.
	struct IrqSite { sljit_jump *j; Next n; uint32_t pending; Cache cache; };
	std::vector<IrqSite> irq_sites;
	void irq_check(const Next &n)
	{
		irq_sites.push_back({ sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, ST, O.irq, SLJIT_IMM, 0), n, pending, cache });
	}
	void emit_irq_sites()
	{
		for (const IrqSite &site : irq_sites)
		{
			sljit_set_label(site.j, label());
			writeback(site.cache);
			if (site.pending > 3)
				op2(SLJIT_SUB32, ST, O.icount, ST, O.icount, SLJIT_IMM, site.pending - 3);
			else if (site.pending < 3)
				op2(SLJIT_ADD32, ST, O.icount, ST, O.icount, SLJIT_IMM, 3 - site.pending);
			set_next(site.n);
			cpu_arg(SLJIT_R0);
			call(reinterpret_cast<void *>(arm7_sljit::h_check_irq), SLJIT_ARGS1V(P));
			op2(SLJIT_SUB32, ST, O.icount, ST, O.icount, SLJIT_IMM, 3);
			sljit_emit_return_void(C);
		}
	}

	//! The tail of a chainable exit (as sh4sljit's chain_to)
	void chain_to(bool dynamic, sljit_jump *out)
	{
		const unsigned k = nslots++;
		arm7_sljit::Slot *const slot = &slots[k];
		slot->mode = mode;
		const sljit_sw sa = sljit_sw(slot);
		sljit_jump *const miss = out ? out : sljit_emit_cmp(C, SLJIT_SIG_LESS_EQUAL | SLJIT_32, ST, O.icount, SLJIT_IMM, 0);
		std::vector<sljit_jump *> back_to;
		sljit_jump *go = nullptr;
		if (dynamic)
		{
			back_to.push_back(sljit_emit_cmp(C, SLJIT_NOT_EQUAL, SLJIT_R0, 0, SLJIT_MEM0(), sa + offsetof(arm7_sljit::Slot, pc)));
			sljit_emit_ijump(C, SLJIT_JUMP, SLJIT_MEM0(), sa + offsetof(arm7_sljit::Slot, fn));
			sljit_set_label(back_to.back(), label());
			back_to.clear();
			op1(SLJIT_MOV_U32, SLJIT_R1, 0, SLJIT_R0, 0);
			op2(SLJIT_AND, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, sljit_sw(arm7_sljit::kFastSize - 1) << 2);
			op2(SLJIT_SHL, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, 3);
			op2(SLJIT_ADD, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, sljit_sw(fast));
			back_to.push_back(sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, SLJIT_MEM1(SLJIT_R1), 0, SLJIT_R0, 0));
			back_to.push_back(sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, SLJIT_MEM1(SLJIT_R1), 4, SLJIT_IMM, sljit_sw(mode)));
			sljit_emit_ijump(C, SLJIT_JUMP, SLJIT_MEM1(SLJIT_R1), 16);
		}
		else
			go = sljit_emit_jump(C, SLJIT_JUMP | SLJIT_REWRITABLE_JUMP);
		exit_jumps.push_back(go);
		// not chained yet: the dispatcher learns from last_slot what to resolve
		sljit_label *const back = label();
		if (go)
			sljit_set_label(go, back);
		for (sljit_jump *j : back_to)
			sljit_set_label(j, back);
		op1(SLJIT_MOV, ST, O.last_slot, SLJIT_IMM, sa);
		sljit_emit_return_void(C);
		// the slice over: out, nothing to resolve (most returns: the dispatcher reads no slot)
		sljit_set_label(miss, label());
		sljit_emit_return_void(C);
	}
	sljit_jump *sync_out()
	{
		if (!pending)
			return nullptr;
		op2(SLJIT_SUB32 | SLJIT_SET_SIG_LESS_EQUAL, ST, O.icount, ST, O.icount, SLJIT_IMM, pending);
		pending = 0;
		return sljit_emit_jump(C, SLJIT_SIG_LESS_EQUAL);
	}
	//! Out with the state n; chainable: the next block may follow at once (same mode)
	void leave(const Next &n, bool chainable)
	{
		writeback(cache);
		set_next(n);
		if (!chain || !chainable || nslots == max_slots)
		{
			sync();
			sljit_emit_return_void(C);
			return;
		}
		if (n.dyn)
			op1(SLJIT_MOV_U32, SLJIT_R0, 0, ST, goff(eR15));   // zero extended, for the slot's 64-bit compare
		chain_to(n.dyn, sync_out());
	}

	// ---- the bus ----
	// Inline: RAM through the data map. Everything else out of line through the helper of
	// that access, R15 and icount published as the interpreter has them then.
	struct Slow { std::vector<sljit_jump *> js; sljit_label *back; uint32_t pending; uint32_t pc; Access a; };
	std::vector<Slow> slows;
	struct CodeHit { sljit_jump *j; sljit_label *back; };
	std::vector<CodeHit> code_hits;
	uint32_t at_pc = 0, at_pending = 0;   // the instruction being emitted and pending before it

	bool nomap = false;   //!< every access out of line (user mode, N3D_ARMJIT_NOMAP)

	//! The host address of the virtual address in R0 (32 bits) to R1, through
	//! the data map; a jump to the slow way when the page is not in it
	sljit_jump *map_lookup(bool write)
	{
		op1(SLJIT_MOV_U32, SLJIT_R3, 0, SLJIT_R0, 0);
		op2(SLJIT_LSHR, SLJIT_R1, 0, SLJIT_R3, 0, SLJIT_IMM, arm7_sljit::kPageShift - 4);
		op2(SLJIT_AND, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, ~sljit_sw(15));
		if (write)
		{
			op2(SLJIT_ADD, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_S1, 0);
			op1(SLJIT_MOV, SLJIT_R1, 0, SLJIT_MEM1(SLJIT_R1), sizeof(uintptr_t));
		}
		else
			op1(SLJIT_MOV, SLJIT_R1, 0, SLJIT_MEM2(SLJIT_S1, SLJIT_R1), 0);
		sljit_jump *const j = sljit_emit_cmp(C, SLJIT_EQUAL, SLJIT_R1, 0, SLJIT_IMM, 0);
		op2(SLJIT_ADD, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_R3, 0);
		return j;
	}

	//! After a store to the host address in R1: a granule of main RAM holding code noted
	void code_check(uint32_t bytes)
	{
		op2(SLJIT_SUB, SLJIT_R1, 0, SLJIT_R1, 0, ST, O.mainram);
		sljit_jump *const other = sljit_emit_cmp(C, SLJIT_GREATER_EQUAL, SLJIT_R1, 0, SLJIT_IMM, kRam);
		op2(SLJIT_LSHR, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, arm7_sljit::kGranuleShift);
		op1(SLJIT_MOV, SLJIT_R3, 0, ST, O.codemap);
		op1(SLJIT_MOV_U8, SLJIT_R3, 0, SLJIT_MEM2(SLJIT_R3, SLJIT_R1), 0);
		code_hits.push_back({ sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, SLJIT_R3, 0, SLJIT_IMM, 0), nullptr });
		code_hits.back().back = label();
		watch_check(other, bytes);
	}

	//! Outside main RAM (R1: the host offset from it, reached through other): a store into a
	//! watched window reported, out of line
	void watch_check(sljit_jump *other, uint32_t bytes)
	{
		if (!NW)
		{
			here(other);
			return;
		}
		sljit_jump *const done = sljit_emit_jump(C, SLJIT_JUMP);
		here(other);
		for (int i = 0; i < NW; i++)
		{
			op2(SLJIT_SUB, SLJIT_R3, 0, SLJIT_R1, 0, SLJIT_IMM, W[i].off);
			watch_hits.push_back({ sljit_emit_cmp(C, SLJIT_LESS, SLJIT_R3, 0, SLJIT_IMM, W[i].bytes), nullptr, i, bytes });
		}
		here(done);
		sljit_label *const back = label();
		for (size_t k = watch_hits.size() - NW; k < watch_hits.size(); k++)
			watch_hits[k].back = back;
	}
	struct WatchHit { sljit_jump *j; sljit_label *back; int w; uint32_t bytes; };
	std::vector<WatchHit> watch_hits;
	void emit_watch_hits()
	{
		for (const WatchHit &h : watch_hits)
		{
			sljit_set_label(h.j, label());
			op1(SLJIT_MOV32, SLJIT_R1, 0, SLJIT_R3, 0);
			op1(SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, sljit_sw(W[h.w].ctx));
			op1(SLJIT_MOV32, SLJIT_R2, 0, SLJIT_IMM, h.bytes);
			call(W[h.w].fn, SLJIT_ARGS3V(P, 32, 32));
			goto_label(h.back);
		}
	}

	//! A load (address in R0) to R2, or a store (address in R0, value in R2).
	void access(Access a)
	{
		std::vector<sljit_jump *> slow;
		if (nomap)
		{
			slow.push_back(sljit_emit_jump(C, SLJIT_JUMP));
			slows.push_back({ slow, label(), at_pending, at_pc, a });
			helper = true;
			stored |= a >= S32;
			return;
		}
		slow.push_back(map_lookup(a >= S32));
		switch (a)
		{
		case L32:
			op2(SLJIT_AND, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, ~sljit_sw(3));
			op1(SLJIT_MOV32, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R1), 0);
			op2(SLJIT_AND32, SLJIT_R1, 0, SLJIT_R0, 0, SLJIT_IMM, 3);
			op2(SLJIT_SHL32, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, 3);
			op2(SLJIT_ROTR32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_R1, 0);
			break;
		case L8: case LS8:
			op1(a == L8 ? SLJIT_MOV32_U8 : SLJIT_MOV32_S8, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R1), 0);
			break;
		case L16:
		{
			// arm7_cpu_read16: an odd address gives the byte above in bits 0-7 and the byte at it in 24-31
			op2(SLJIT_AND, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, ~sljit_sw(1));
			op1(SLJIT_MOV32_U16, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R1), 0);
			sljit_emit_op2u(C, SLJIT_AND32 | SLJIT_SET_Z, SLJIT_R0, 0, SLJIT_IMM, 1);
			sljit_jump *const even = sljit_emit_jump(C, SLJIT_ZERO);
			op2(SLJIT_SHL32, SLJIT_R3, 0, SLJIT_R2, 0, SLJIT_IMM, 24);
			op2(SLJIT_LSHR32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_IMM, 8);
			op2(SLJIT_OR32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_R3, 0);
			here(even);
			break;
		}
		case LS16:
		{
			// HandleHalfWordDT: the halfword at the even address, signed, shifted down a byte when odd
			op2(SLJIT_AND, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, ~sljit_sw(1));
			op1(SLJIT_MOV32_S16, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R1), 0);
			sljit_emit_op2u(C, SLJIT_AND32 | SLJIT_SET_Z, SLJIT_R0, 0, SLJIT_IMM, 1);
			sljit_jump *const even = sljit_emit_jump(C, SLJIT_ZERO);
			op2(SLJIT_ASHR32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_IMM, 8);
			here(even);
			break;
		}
		case S32: case S16: case S8:
		{
			if (a != S8)
				op2(SLJIT_AND, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, a == S32 ? ~sljit_sw(3) : ~sljit_sw(1));
			op1(a == S32 ? SLJIT_MOV32 : a == S16 ? SLJIT_MOV32_U16 : SLJIT_MOV32_U8, SLJIT_MEM1(SLJIT_R1), 0, SLJIT_R2, 0);
			// code written to: noted out of line, the instruction finishes and the block leaves
			code_check(a == S32 ? 4 : a == S16 ? 2 : 1);
			stored = true;
			break;
		}
		}
		slows.push_back({ slow, label(), at_pending, at_pc, a });
		helper = true;
	}
	void emit_code_hits()
	{
		for (const CodeHit &h : code_hits)
		{
			sljit_set_label(h.j, label());
			op1(SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, sljit_sw(jit));
			call(reinterpret_cast<void *>(arm7_sljit::h_code_written), SLJIT_ARGS2V(P, 32));
			goto_label(h.back);
		}
	}
	void emit_slows()
	{
		for (const Slow &s : slows)
		{
			sljit_label *const l = label();
			for (sljit_jump *j : s.js)
				sljit_set_label(j, l);
			imm(ST, goff(eR15), s.pc);
			pre_call(s.pending);
			mov(SLJIT_R1, 0, SLJIT_R0, 0);
			cpu_arg(SLJIT_R0);
			switch (s.a)
			{
			case L32: call(reinterpret_cast<void *>(arm7_sljit::h_read32), SLJIT_ARGS2(32, P, 32)); break;
			case L8: call(reinterpret_cast<void *>(arm7_sljit::h_read8), SLJIT_ARGS2(32, P, 32)); break;
			case LS8: call(reinterpret_cast<void *>(arm7_sljit::h_read8), SLJIT_ARGS2(32, P, 32)); op1(SLJIT_MOV32_S8, SLJIT_R0, 0, SLJIT_R0, 0); break;
			case L16: call(reinterpret_cast<void *>(arm7_sljit::h_read16), SLJIT_ARGS2(32, P, 32)); break;
			case LS16: call(reinterpret_cast<void *>(h_read16s), SLJIT_ARGS2(32, P, 32)); break;
			case S32: call(reinterpret_cast<void *>(arm7_sljit::h_write32), SLJIT_ARGS3V(P, 32, 32)); break;
			case S16: call(reinterpret_cast<void *>(arm7_sljit::h_write16), SLJIT_ARGS3V(P, 32, 32)); break;
			case S8: call(reinterpret_cast<void *>(arm7_sljit::h_write8), SLJIT_ARGS3V(P, 32, 32)); break;
			}
			if (s.a < S32)
				mov(SLJIT_R2, 0, SLJIT_R0, 0);
			post_call(s.pending);
			goto_label(s.back);
		}
	}
	static uint32_t h_read16s(cpu_t *cpu, uint32_t a)
	{
		int32_t v = int16_t(uint16_t(arm7_sljit::h_read16(cpu, a & ~1u)));
		if (a & 1)
			v >>= 8;
		return uint32_t(v);
	}

	//! The interpreter's handler of the instruction, everything published
	void thunk(ThunkFn fn, uint32_t insn)
	{
		release(kAllRegs);
		imm(ST, goff(eR15), at_pc);
		pre_call(pending);
		imm(SLJIT_R1, 0, insn);
		cpu_arg(SLJIT_R0);
		call(reinterpret_cast<void *>(fn), SLJIT_ARGS2V(P, 32));
		post_call(pending);
		pending += 3;
		helper = true;
		stored = true;   // it may have written anything
	}

	// the shifter of a register operand (immediate amount): result to dst,
	// the carry (0 or 1) to creg when want_c; false when the carry is left as it is
	bool shift_imm(sljit_s32 dst, sljit_s32 src, unsigned t, unsigned k, bool want_c, sljit_s32 creg)
	{
		switch (t)
		{
		case 0:   // LSL
			if (k == 0)
			{
				if (dst != src) mov(dst, 0, src, 0);
				return false;
			}
			if (want_c) { op2(SLJIT_LSHR32, creg, 0, src, 0, SLJIT_IMM, 32 - k); op2(SLJIT_AND32, creg, 0, creg, 0, SLJIT_IMM, 1); }
			op2(SLJIT_SHL32, dst, 0, src, 0, SLJIT_IMM, k);
			return true;
		case 1:   // LSR, #0 is #32
			if (k == 0)
			{
				if (want_c) op2(SLJIT_LSHR32, creg, 0, src, 0, SLJIT_IMM, 31);
				imm(dst, 0, 0);
				return true;
			}
			if (want_c) { op2(SLJIT_LSHR32, creg, 0, src, 0, SLJIT_IMM, k - 1); op2(SLJIT_AND32, creg, 0, creg, 0, SLJIT_IMM, 1); }
			op2(SLJIT_LSHR32, dst, 0, src, 0, SLJIT_IMM, k);
			return true;
		case 2:   // ASR, #0 is #32
		{
			const unsigned kk = k ? k : 32;
			if (want_c) { op2(SLJIT_LSHR32, creg, 0, src, 0, SLJIT_IMM, kk - 1); op2(SLJIT_AND32, creg, 0, creg, 0, SLJIT_IMM, 1); }
			op2(SLJIT_ASHR32, dst, 0, src, 0, SLJIT_IMM, kk == 32 ? 31 : kk);
			return true;
		}
		default:  // ROR, #0 is RRX
			if (k == 0)
			{
				// (rm >> 1) | C << 31, the carry rm's bit 0
				op2(SLJIT_SHL32, SLJIT_R4, 0, cpsr_r(), cpsr_w(), SLJIT_IMM, 2);
				op2(SLJIT_AND32, SLJIT_R4, 0, SLJIT_R4, 0, SLJIT_IMM, sljit_sw(int32_t(0x80000000)));
				if (want_c) op2(SLJIT_AND32, creg, 0, src, 0, SLJIT_IMM, 1);
				op2(SLJIT_LSHR32, dst, 0, src, 0, SLJIT_IMM, 1);
				op2(SLJIT_OR32, dst, 0, dst, 0, SLJIT_R4, 0);
				return true;
			}
			if (want_c) { op2(SLJIT_LSHR32, creg, 0, src, 0, SLJIT_IMM, k - 1); op2(SLJIT_AND32, creg, 0, creg, 0, SLJIT_IMM, 1); }
			op2(SLJIT_ROTR32, dst, 0, src, 0, SLJIT_IMM, k);
			return true;
		}
	}

	//! icount -= the multiplier's extra bytes (HandleMul's m - 1), reg the multiplier (clobbered)
	void mul_cycles(sljit_s32 reg, bool abs, bool sig)
	{
		if (abs)
		{
			op2(SLJIT_ASHR32, SLJIT_R3, 0, reg, 0, SLJIT_IMM, 31);
			op2(SLJIT_XOR32, reg, 0, reg, 0, SLJIT_R3, 0);
			op2(SLJIT_SUB32, reg, 0, reg, 0, SLJIT_R3, 0);
		}
		const sljit_s32 set = sig ? SLJIT_SET_SIG_LESS : SLJIT_SET_LESS, ge = sig ? SLJIT_SIG_GREATER_EQUAL : SLJIT_GREATER_EQUAL;
		sljit_emit_op2u(C, SLJIT_SUB32 | set, reg, 0, SLJIT_IMM, 0x100);
		sljit_emit_op_flags(C, SLJIT_MOV32, SLJIT_R3, 0, ge);
		sljit_emit_op2u(C, SLJIT_SUB32 | set, reg, 0, SLJIT_IMM, 0x10000);
		sljit_emit_op_flags(C, SLJIT_MOV32, SLJIT_R4, 0, ge);
		op2(SLJIT_ADD32, SLJIT_R3, 0, SLJIT_R3, 0, SLJIT_R4, 0);
		sljit_emit_op2u(C, SLJIT_SUB32 | set, reg, 0, SLJIT_IMM, 0x1000000);
		sljit_emit_op_flags(C, SLJIT_MOV32, SLJIT_R4, 0, ge);
		op2(SLJIT_ADD32, SLJIT_R3, 0, SLJIT_R3, 0, SLJIT_R4, 0);
		op2(SLJIT_SUB32, ST, O.icount, ST, O.icount, SLJIT_R3, 0);
	}

	//! A jump taken when the condition of insn fails
	sljit_jump *cond_fail(unsigned cond)
	{
		const sljit_s32 c = cpsr_r();
		const sljit_sw cw = cpsr_w();
		auto test = [&] (uint32_t mask, bool set) {
			sljit_emit_op2u(C, SLJIT_AND32 | SLJIT_SET_Z, c, cw, SLJIT_IMM, sljit_sw(int32_t(mask)));
			return sljit_emit_jump(C, set ? SLJIT_ZERO : SLJIT_NOT_ZERO);   // fails when the bit is not as wanted
		};
		switch (cond)
		{
		case COND_EQ: return test(Z_MASK, true);
		case COND_NE: return test(Z_MASK, false);
		case COND_CS: return test(C_MASK, true);
		case COND_CC: return test(C_MASK, false);
		case COND_MI: return test(N_MASK, true);
		case COND_PL: return test(N_MASK, false);
		case COND_VS: return test(V_MASK, true);
		case COND_VC: return test(V_MASK, false);
		case COND_HI:   // C && !Z
		case COND_LS:
			op2(SLJIT_AND32, SLJIT_R0, 0, c, cw, SLJIT_IMM, C_MASK | Z_MASK);
			return sljit_emit_cmp(C, (cond == COND_HI ? SLJIT_NOT_EQUAL : SLJIT_EQUAL) | SLJIT_32, SLJIT_R0, 0, SLJIT_IMM, C_MASK);
		case COND_GE:   // N == V
		case COND_LT:
			op2(SLJIT_SHL32, SLJIT_R0, 0, c, cw, SLJIT_IMM, N_BIT - V_BIT);
			op2(SLJIT_XOR32, SLJIT_R0, 0, SLJIT_R0, 0, c, cw);
			sljit_emit_op2u(C, SLJIT_AND32 | SLJIT_SET_Z, SLJIT_R0, 0, SLJIT_IMM, sljit_sw(int32_t(N_MASK)));
			return sljit_emit_jump(C, cond == COND_GE ? SLJIT_NOT_ZERO : SLJIT_ZERO);
		default:        // GT: !Z && N == V; LE
			op2(SLJIT_SHL32, SLJIT_R0, 0, c, cw, SLJIT_IMM, N_BIT - V_BIT);
			op2(SLJIT_XOR32, SLJIT_R0, 0, SLJIT_R0, 0, c, cw);
			op2(SLJIT_AND32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, sljit_sw(int32_t(N_MASK)));
			op2(SLJIT_AND32, SLJIT_R1, 0, c, cw, SLJIT_IMM, Z_MASK);
			sljit_emit_op2u(C, SLJIT_OR32 | SLJIT_SET_Z, SLJIT_R0, 0, SLJIT_R1, 0);
			return sljit_emit_jump(C, cond == COND_GT ? SLJIT_NOT_ZERO : SLJIT_ZERO);
		}
	}
};

}   // anonymous namespace


/***************************************************************************
    DECODING: what execute_one would do with an instruction
***************************************************************************/

namespace {

enum Kind : uint8_t
{
	K_ALU, K_MRS, K_SDT, K_HALF, K_SWP, K_MUL, K_MULL, K_BLOCK, K_B,
	K_THUNK,         // the interpreter's handler (thunk), the block going on after it
	K_NONE           // a condition never true (NV)
};

struct Decoded
{
	Kind kind = K_THUNK;
	ThunkFn fn = nullptr;
	bool ends = false;       //!< the block ends after it (the PC or the mode may have changed)
	uint32_t cost = 3;       //!< the cycles on its longest path (the budget)
	uint64_t uses = 0;       //!< the guest registers it reads or writes (indices in m_r)
};

Decoded decode(uint32_t insn, const int *table)
{
	Decoded d;
	const unsigned rn = (insn >> 16) & 15, rd = (insn >> 12) & 15, rs = (insn >> 8) & 15, rm = insn & 15;
	auto use = [&] (unsigned n) { if (n != 15) d.uses |= uint64_t(1) << table[n]; };
	auto thunk = [&] (ThunkFn f, bool ends, uint32_t cost) { d.kind = K_THUNK; d.fn = f; d.ends = ends; d.cost = cost; d.uses = 0; return d; };
	d.uses = uint64_t(1) << eCPSR;

	switch ((insn >> 24) & 15)
	{
	case 0: case 1: case 2: case 3:
	{
		// arm7ops_0123 (ARMv4): BX first, then arm7ops_0123_v4
		if ((insn & 0x0ffffff0) == 0x012fff10)
			return thunk(J::t_bx, true, 3);
		if ((insn & 0x0e000090) == 0x00000090)
		{
			// multiply, swap, halfword transfer
			if (insn & 0x60)
			{
				const bool load = insn & 0x00100000;
				const bool w = (insn & 0x01000000) ? (insn & 0x00200000) : true;   // post-indexed: always written back
				if (!load && (insn & 0x60) != 0x20)
					return thunk(J::t_half, false, 3);   // LDRD/STRD: undefined here
				if (w && rn == 15)
					return thunk(J::t_half, true, 5);
				d.kind = K_HALF;
				use(rn); use(rd);
				if (!(insn & 0x00400000)) use(rm);
				d.ends = load && rd == 15;
				d.cost = load ? (rd == 15 ? 5 : 3) : 2;
				return d;
			}
			if (insn & 0x01000000)
			{
				if (rn == 15 || rm == 15 || rd == 15)
					return thunk(J::t_swap, rd == 15, 4);
				d.kind = K_SWP;
				use(rn); use(rm); use(rd);
				d.cost = 4;
				return d;
			}
			if (insn & 0x00800000)
			{
				// rhi = rn field, rlo = rd field
				if (rn == 15 || rd == 15 || rs == 15 || rm == 15)
					return thunk(J::t_mull, true, 7);
				d.kind = K_MULL;
				use(rn); use(rd); use(rs); use(rm);
				d.cost = 3 + 3 + ((insn & 0x00200000) ? 1 : 0);
				return d;
			}
			// MUL: rd = rn field, accumulate = rd field
			if (rn == 15 || rs == 15 || rm == 15 || ((insn & 0x00200000) && rd == 15))
				return thunk(J::t_mul, rn == 15, 6);
			d.kind = K_MUL;
			use(rn); use(rs); use(rm);
			if (insn & 0x00200000) use(rd);
			d.cost = 2 + 3 + ((insn & 0x00200000) ? 1 : 0);
			return d;
		}
		if ((insn & 0x01900000) == 0x01000000)
		{
			// PSR transfer (S clear, bits 24-23 = 10)
			if (!(insn & 0x02000000) && (insn & 0xf0) != 0)
				return thunk(J::t_undef, true, 3);
			if (insn & 0x00200000)
			{
				// MSR: the mode, T or the interrupt masks may change with the control field of the CPSR
				const bool ends = !(insn & 0x00400000) && (insn & 0x00070000);
				return thunk(J::t_psr, ends, 1);
			}
			if (rd == 15)
				return thunk(J::t_psr, true, 1);
			d.kind = K_MRS;
			use(rd);
			d.uses |= uint64_t(1) << table[17];
			d.cost = 1;
			return d;
		}
		// data processing
		{
			const unsigned op = (insn >> 21) & 15;
			const bool s = insn & 0x00100000, compare = (op & 0xc) == 0x8;
			if (rd == 15 && s && !compare)
				return thunk(J::t_alu, true, 4);
			d.kind = K_ALU;
			if (op != 13 && op != 15) use(rn);
			if (!compare) use(rd);
			if (!(insn & 0x02000000))
			{
				use(rm);
				if (insn & 0x10) use(rs);
			}
			const bool regshift = !(insn & 0x02000000) && (insn & 0x10);
			d.cost = 1 + (regshift ? 1 : 0) + (rd == 15 ? 2 : 0);
			d.ends = rd == 15 && !compare;
			return d;
		}
	}
	case 4: case 5: case 6: case 7:
	{
		// arm7ops_4567
		if ((insn & 0x02000000) && (insn & 0x10))
			return thunk(J::t_mem, false, 3);   // undefined
		const bool load = insn & 0x00100000, wb = !(insn & 0x01000000) || (insn & 0x00200000);
		if (wb && rn == 15)
			return thunk(J::t_mem, true, 5);
		d.kind = K_SDT;
		use(rn); use(rd);
		if (insn & 0x02000000) use(rm);
		d.ends = load && rd == 15;
		d.cost = load ? (rd == 15 && !(insn & 0x00400000) ? 5 : 3) : 2;
		return d;
	}
	case 8: case 9:
	{
		const uint32_t list = insn & 0xffff;
		const bool load = insn & 0x00100000;
		const unsigned n = std::popcount(list);
		if ((insn & 0x00400000) || rn == 15 || !list)
			return thunk(J::t_block, load || !list || rn == 15, n + 4);
		d.kind = K_BLOCK;
		d.uses = 0;   // released: the transfer works on the state
		d.ends = load && (list & 0x8000);
		d.cost = load ? n + 2 + ((list & 0x8000) ? 2 : 0) : n + 1;
		return d;
	}
	case 10: case 11:
		d.kind = K_B;
		if (insn & 0x01000000) use(14);
		d.ends = true;
		d.cost = 3;
		return d;
	case 12: case 13:
		return thunk(J::t_cd, false, 3);
	case 14:
		return thunk(J::t_e, false, 3);
	default:
		return thunk(J::t_swi, true, 3);
	}
}

}   // anonymous namespace


/***************************************************************************
    HELPERS
***************************************************************************/

//! The interpreter's handlers, each the whole of one operation (chosen when
//! compiling): what execute_one would call for that instruction, with the
//! adjustments its caller (arm7ops_0123_v4, arm7ops_4567...) makes around it.
void arm7_sljit::t_alu(arm7_cpu_device *c, uint32_t i) { c->HandleALU(i); }
void arm7_sljit::t_psr(arm7_cpu_device *c, uint32_t i) { c->HandlePSRTransfer(i); c->m_icount += 2; c->m_r[eR15] += 4; }
void arm7_sljit::t_mem(arm7_cpu_device *c, uint32_t i) { c->arm7ops_4567(i); }
void arm7_sljit::t_half(arm7_cpu_device *c, uint32_t i) { c->HandleHalfWordDT(i); }
void arm7_sljit::t_swap(arm7_cpu_device *c, uint32_t i) { c->HandleSwap(i); }
void arm7_sljit::t_mul(arm7_cpu_device *c, uint32_t i) { c->HandleMul(i); c->m_r[eR15] += 4; }
void arm7_sljit::t_mull(arm7_cpu_device *c, uint32_t i) { if (i & 0x00400000) c->HandleSMulLong(i); else c->HandleUMulLong(i); c->m_r[eR15] += 4; }
void arm7_sljit::t_block(arm7_cpu_device *c, uint32_t i)
{
	// the lowest address, from the base before the write-back, for the data map
	const uint32_t cnt = std::popcount(i & 0xffff);
	const bool p = i & 0x01000000, u = i & 0x00800000;
	const uint32_t base = c->m_r[c->m_reg_group[(i >> 16) & 15]];
	const uint32_t low = base + uint32_t(u ? (p ? 4 : 0) : (p ? -int32_t(4 * cnt) : 4 - int32_t(4 * cnt)));
	c->arm7ops_89(i);
	if (cnt && !(i & 0x00400000))
	{
		c->m_sljit->map_fill(low & ~3u, !(i & 0x00100000));
		c->m_sljit->map_fill((low & ~3u) + 4 * cnt - 4, !(i & 0x00100000));
	}
}
void arm7_sljit::t_cd(arm7_cpu_device *c, uint32_t i) { c->arm7ops_cd(i); }
void arm7_sljit::t_e(arm7_cpu_device *c, uint32_t i) { c->arm7ops_e(i); }
void arm7_sljit::t_swi(arm7_cpu_device *c, uint32_t i) { c->arm7ops_f(i); }
void arm7_sljit::t_undef(arm7_cpu_device *c, uint32_t i) { c->arm7ops_undef_conditional(i); }
void arm7_sljit::t_bx(arm7_cpu_device *c, uint32_t i)
{
	// arm7ops_0123's BX
	c->m_r[eR15] = c->m_r[c->m_reg_group[i & 0x0f]];
	if (c->m_r[eR15] & 1)
	{
		c->m_r[eR15]--;
		c->set_cpsr(c->m_r[eCPSR] | T_MASK);
	}
}

// The slow way: the interpreter's access, then the page put in the data map when it can be
uint32_t arm7_sljit::h_read8(arm7_cpu_device *cpu, uint32_t a)
{
	const uint32_t v = cpu->arm7_cpu_device::arm7_cpu_read8(a);
	cpu->m_sljit->map_fill(a, false);
	return v;
}
uint32_t arm7_sljit::h_read16(arm7_cpu_device *cpu, uint32_t a)
{
	const uint32_t v = cpu->arm7_cpu_device::arm7_cpu_read16(a);
	cpu->m_sljit->map_fill(a, false);
	return v;
}
uint32_t arm7_sljit::h_read32(arm7_cpu_device *cpu, uint32_t a)
{
	const uint32_t v = cpu->arm7_cpu_device::arm7_cpu_read32(a);
	cpu->m_sljit->map_fill(a, false);
	return v;
}

// (what they write into compiled code, arm7_cpu_write* reports)
void arm7_sljit::h_write8(arm7_cpu_device *cpu, uint32_t a, uint32_t v)
{
	cpu->arm7_cpu_device::arm7_cpu_write8(a, uint8_t(v));
	cpu->m_sljit->map_fill(a, true);
}
void arm7_sljit::h_write16(arm7_cpu_device *cpu, uint32_t a, uint32_t v)
{
	cpu->arm7_cpu_device::arm7_cpu_write16(a, uint16_t(v));
	cpu->m_sljit->map_fill(a, true);
}
void arm7_sljit::h_write32(arm7_cpu_device *cpu, uint32_t a, uint32_t v)
{
	cpu->arm7_cpu_device::arm7_cpu_write32(a, v);
	cpu->m_sljit->map_fill(a, true);
}

void arm7_sljit::h_code_written(arm7_sljit *j, uint32_t granule)
{
	j->code_written(granule);
}

void arm7_sljit::h_check_irq(arm7_cpu_device *cpu)
{
	cpu->arm7_check_irq_state();
}

// decodeShift, a shift by a register (amount k, the bottom byte of Rs);
// type bits 0-1 the shift, bit 2 the C flag
uint32_t arm7_sljit::h_shift(uint32_t rm, uint32_t k, uint32_t type, uint32_t *carry)
{
	const uint32_t c = (type >> 2) & 1;
	k &= 0xff;
	if (k == 0)
	{
		*carry = c;
		return rm;
	}
	switch (type & 3)
	{
	case 0:   // LSL
		if (k >= 32)
		{
			*carry = k == 32 ? rm & 1 : 0;
			return 0;
		}
		*carry = (rm >> (32 - k)) & 1;
		return rm << k;
	case 1:   // LSR
		if (k == 32)
		{
			*carry = rm >> 31;
			return 0;
		}
		if (k > 32)
		{
			*carry = 0;
			return 0;
		}
		*carry = (rm >> (k - 1)) & 1;
		return rm >> k;
	case 2:   // ASR
		if (k > 32)
			k = 32;
		*carry = (rm >> (k - 1)) & 1;
		if (k >= 32)
			return (rm & 0x80000000) ? 0xffffffffu : 0;
		return uint32_t(int32_t(rm) >> k);
	default:  // ROR
		k &= 31;
		if (k)
		{
			*carry = (rm >> (k - 1)) & 1;
			return std::rotr(rm, k);
		}
		*carry = rm >> 31;
		return rm;
	}
}

// One instruction by the interpreter (Thumb, a fetch the MMU refuses): execute_one, all of it
void arm7_sljit::h_one(arm7_cpu_device *cpu)
{
	cpu->execute_one();
}


/***************************************************************************
    THE RECOMPILER
***************************************************************************/

arm7_sljit::arm7_sljit(arm7_cpu_device &cpu)
	: m_cpu(cpu)
	, m_hash(kHashSize, nullptr)
	, m_recent(kRecentSize)
	, m_fast(kFastSize)
{
	// fast by default (blocks run to their end); N3D_ARMJIT_EXACT=1: the interpreter's slices
	m_exact = std::getenv("N3D_ARMJIT_EXACT") != nullptr;
	m_stats = std::getenv("N3D_ARMJIT_STATS") != nullptr;
	m_chain = std::getenv("N3D_ARMJIT_NOCHAIN") == nullptr;
	m_verify_all = std::getenv("N3D_ARMJIT_VERIFY") != nullptr;
	m_nomap = std::getenv("N3D_ARMJIT_NOMAP") != nullptr;
	const uint8_t *const base = reinterpret_cast<const uint8_t *>(&cpu.m_r[0]);
	O.icount = reinterpret_cast<const uint8_t *>(&cpu.m_icount) - base;
	O.irq = reinterpret_cast<const uint8_t *>(&cpu.m_drc_irq) - base;
	O.flush = reinterpret_cast<const uint8_t *>(&cpu.m_jit.flush) - base;
	O.carry = reinterpret_cast<const uint8_t *>(&cpu.m_jit.carry) - base;
	O.last_slot = reinterpret_cast<const uint8_t *>(&cpu.m_jit.last_slot) - base;
	O.codemap = reinterpret_cast<const uint8_t *>(&cpu.m_jit.codemap) - base;
	O.mainram = reinterpret_cast<const uint8_t *>(&cpu.m_jit.mainram) - base;
	O.cpu = base - reinterpret_cast<const uint8_t *>(&cpu);
	static_assert(sizeof(FastEntry) == 32);
	static_assert(sizeof(MapEntry) == 16);
	static_assert(sizeof(cpu.m_icount) == 4 && sizeof(cpu.m_drc_irq) == 4 && sizeof(cpu.m_jit.flush) == 4);
}

arm7_sljit::~arm7_sljit()
{
	if (m_stats)
	{
		std::fprintf(stderr, "[arm7sljit %s] %llu dispatches (%llu one-instruction, %llu by execute_one, %llu verified, %llu exits chained), %llu compiled, %llu flushes (%llu stale code, %llu code granules written with no change, %llu MMU changes), %llu helper calls compiled, %llu pages mapped\n",
				m_cpu.tag(), (unsigned long long)m_stat_blocks, (unsigned long long)m_stat_one, (unsigned long long)m_stat_single,
				(unsigned long long)m_stat_verify, (unsigned long long)m_stat_chained, (unsigned long long)m_stat_compiled, (unsigned long long)m_stat_flush,
				(unsigned long long)m_stat_stale, (unsigned long long)m_stat_spurious, (unsigned long long)m_stat_mmu, (unsigned long long)m_stat_helper,
				(unsigned long long)m_stat_fill);
		for (const auto &e : m_stat_ops)
			std::fprintf(stderr, "[arm7sljit %s] %llu compiled: %s\n", m_cpu.tag(), (unsigned long long)e.second, e.first.c_str());
	}
	flush();
	if (m_tramp_code)
		sljit_free_code(m_tramp_code, nullptr);
	m_cpu.m_jit.codemap = nullptr;
	std::free(m_map);
}

void arm7_sljit::invalidate_all()
{
	m_flush_all = true;
	m_cpu.m_jit.flush = 1;
	map_clear();
}

void arm7_sljit::mmu_changed()
{
	m_stat_mmu++;
	invalidate_all();
}

uint32_t arm7_sljit::mode() const
{
	return m_cpu.m_r[eCPSR] & 0x3f;
}

void arm7_sljit::setup()
{
	m_cpu.m_jit.mainram = static_cast<uint8_t *>(m_cpu.m_program->get_write_ptr(0));
	if (!m_cpu.m_jit.mainram || m_cpu.m_program->get_write_ptr(kRamSize - 4) != m_cpu.m_jit.mainram + kRamSize - 4 || m_cpu.m_program->get_read_ptr(0) != m_cpu.m_jit.mainram)
		fatalerror("[arm7sljit] %s: no main RAM in place at 0\n", m_cpu.tag());
	if (m_cpu.m_archRev != 4 || (m_cpu.m_archFlags & (cpu_t::ARCHFLAG_MODE26 | cpu_t::ARCHFLAG_E)) || m_cpu.m_endian != ENDIANNESS_LITTLE)
		fatalerror("[arm7sljit] %s: an ARMv4 (little endian, no 26-bit modes) only\n", m_cpu.tag());
	NW = m_cpu.m_bus.watches();
	for (int i = 0; i < NW; i++)
	{
		const arm7_bus::watch &w = m_cpu.m_bus.watched(i);
		W[i] = Watch{ sljit_sw(w.base - m_cpu.m_jit.mainram), sljit_sw(w.bytes), reinterpret_cast<void *>(w.fn), w.ctx };
	}
	m_codemap.assign(kRamSize >> kGranuleShift, 0);
	m_cpu.m_jit.codemap = m_codemap.data();
	m_map = static_cast<MapEntry *>(std::calloc(size_t(1) << (32 - kPageShift), sizeof(MapEntry)));
	if (!m_map)
		fatalerror("[arm7sljit] out of memory for the data map\n");
	invalidate_all();

	// the one way from C into a block: the frame of block_context, S0 and S1 loaded
	sljit_compiler *const C = sljit_create_compiler(nullptr);
	sljit_emit_enter(C, 0, SLJIT_ARGS3V(P, P, P_R), kScratches, kSaveds, kLocals);
	sljit_emit_ijump(C, SLJIT_JUMP, SLJIT_R2, 0);
	m_tramp_code = sljit_generate_code(C, 0, nullptr);
	sljit_free_compiler(C);
	if (!m_tramp_code)
		fatalerror("[arm7sljit] sljit could not generate the trampoline\n");
	m_tramp = reinterpret_cast<TrampFn>(m_tramp_code);

	if (const char *const t = std::getenv("N3D_ARMJIT_SELFTEST"))
		selftest(std::atoi(t));
}

void arm7_sljit::code_written(uint32_t granule)
{
	if (std::find(m_dirty.begin(), m_dirty.end(), granule) == m_dirty.end())
		m_dirty.push_back(granule);
	m_cpu.m_jit.flush = 1;
}

// The data map: a 4 KB virtual page put in after a slow access, when the
// interpreter's translation of it (TLB entry, every 1 KB subpage allowed in
// this privileged mode) leads to RAM
void arm7_sljit::map_fill(uint32_t vaddr, bool write)
{
	cpu_t &c = m_cpu;
	if (m_nomap || (c.m_r[eCPSR] & MODE_FLAG) == eARM7_MODE_USER || c.m_pendingAbtD)
		return;
	const uint32_t page = vaddr & ~(kPage - 1);
	uint32_t ppage = page;
	if (c.m_control & COPRO_CTRL_MMU_EN)
	{
		uint32_t v = page < 0x2000000 ? page + c.m_pid_offset : page;
		const int flags = ARM7_TLB_ABORT_D | (write ? ARM7_TLB_WRITE : ARM7_TLB_READ);
		cpu_t::tlb_entry *const e = c.tlb_probe(v, flags);
		if (!e || e->type == COPRO_TLB_TYPE_TINY)
			return;
		for (uint32_t sub = 0; sub < kPage; sub += 0x400)
			if (c.tlb_check_permissions(e, v + sub, flags) != 0)
				return;
		ppage = c.tlb_translate(e, v);
	}
	if (c.m_jit.sandbox && ppage >= kRamSize)   // the self-test sees nothing outside main RAM
		return;
	uint8_t *const host = static_cast<uint8_t *>(write ? c.m_program->get_write_ptr(ppage) : const_cast<void *>(c.m_program->get_read_ptr(ppage)));
	if (!host)
		return;
	uint8_t *const last = static_cast<uint8_t *>(write ? c.m_program->get_write_ptr(ppage + kPage - 4) : const_cast<void *>(c.m_program->get_read_ptr(ppage + kPage - 4)));
	if (last != host + kPage - 4)
		return;
	MapEntry &m = m_map[page >> kPageShift];
	if (!m.r && !m.w)
		m_map_used.push_back(page >> kPageShift);
	(write ? m.w : m.r) = uintptr_t(host) - page;
	m_stat_fill++;
}

void arm7_sljit::map_clear()
{
	if (!m_map)
		return;
	for (uint32_t i : m_map_used)
		m_map[i] = MapEntry();
	m_map_used.clear();
}

// A flush asked for: everything (reset, state load, the MMU), or the granules
// written, their blocks compared with memory
void arm7_sljit::maintain()
{
	if (!m_flush_all)
	{
		bool changed = false;
		for (uint32_t g : m_dirty)
		{
			const auto it = m_granule_blocks.find(g);
			if (it == m_granule_blocks.end())
				continue;
			for (Block *b : it->second)
				for (size_t i = 0; i < b->ops.size() && !changed; i++)
					changed = read_phys(b->paddr[i]) != b->ops[i];
		}
		if (!changed)
		{
			m_dirty.clear();
			m_cpu.m_jit.flush = 0;
			m_stat_spurious++;
			return;
		}
	}
	flush();
}

arm7_sljit::Block *arm7_sljit::lookup(uint32_t pc, uint32_t mode, uint32_t flags)
{
	for (Block *b = m_hash[hash(pc)]; b; b = b->next)
		if (b->pc == pc && b->mode == mode && b->flags == flags)
			return b;
	return nullptr;
}

void arm7_sljit::flush()
{
	for (Block *&head : m_hash)
		while (head)
		{
			Block *const b = head;
			head = b->next;
			if (b->code)
				sljit_free_code(b->code, nullptr);
			delete[] b->slots;
			delete b;
		}
	std::fill(m_codemap.begin(), m_codemap.end(), 0);
	std::fill(m_recent.begin(), m_recent.end(), Recent());
	m_granule_blocks.clear();
	m_dirty.clear();
	m_flush_all = false;
	std::fill(m_fast.begin(), m_fast.end(), FastEntry());
	m_cpu.m_jit.flush = 0;
	m_stat_flush++;
}

// The physical address of the instruction at vpc, as the prefetch translates it
bool arm7_sljit::translate_fetch(uint32_t vpc, uint32_t &paddr)
{
	paddr = vpc & ~3u;
	if (!(m_cpu.m_control & COPRO_CTRL_MMU_EN))
		return true;
	offs_t a = paddr;
	if (!m_cpu.translate_vaddr_to_paddr(a, ARM7_TLB_ABORT_P | ARM7_TLB_READ))
		return false;
	paddr = a;
	return true;
}

uint32_t arm7_sljit::read_phys(uint32_t paddr)
{
	if (paddr < kRamSize)
		return *reinterpret_cast<const uint32_t *>(m_cpu.m_jit.mainram + paddr);
	return m_cpu.m_program->read_dword(paddr);
}


/***************************************************************************
    DISPATCHER
***************************************************************************/

void arm7_sljit::run()
{
	if (!m_tramp)
		setup();
	do
		dispatch();
	while (m_cpu.m_icount > 0);
}

void arm7_sljit::dispatch()
{
	if (m_cpu.m_jit.flush)
		maintain();
	const uint32_t md = mode();
	const uint32_t pc = m_cpu.m_r[eR15];
	uint32_t flags = 0;
	if (m_cpu.m_drc_irq && !(md & T_MASK))
	{
		flags = kOne;   // an exception to take after the next instruction
		m_stat_one++;
	}
	Recent &r = m_recent[(pc >> 2) & (kRecentSize - 1)];
	const uint32_t key = md | flags << 8;
	if (r.pc != pc || (r.key & 0xffff) != key)
	{
		Block *b = lookup(pc, md, flags);
		if (!b)
			b = compile(pc, md, flags);
		r = { pc, key | (b->verify ? 0x10000u : 0) | (b->one ? 0x20000u : 0), b->fn };
	}
	if (r.key > 0xffff)
	{
		if (r.key & 0x20000)
			m_stat_single++;
		Block *b = lookup(pc, md, flags);
		if (b->verify)
		{
			// code outside main RAM: what the bus shows there may have changed
			bool same = true;
			for (size_t i = 0; i < b->ops.size() && same; i++)
				same = read_phys(b->paddr[i]) == b->ops[i];
			m_stat_verify++;
			if (!same)
			{
				// compiled again from what the bus shows now, and run (a read that changes each
				// time would otherwise never let the block run)
				m_stat_stale++;
				flush();
				b = compile(pc, md, flags);
				r = { pc, key | 0x10000u, b->fn };
			}
		}
	}
	m_stat_blocks++;
	if (m_cpu.m_trace.step)   // N3D_ARMSTEP (with N3D_ARMJIT_NOCHAIN: every block)
		std::fprintf(m_cpu.m_trace.step, "s %08x %d %08x %08x %08x %08x %08x\n", pc, m_cpu.m_icount, m_cpu.m_r[eCPSR], m_cpu.m_r[0], m_cpu.m_r[1], m_cpu.m_r[2], m_cpu.m_r[3]);
	m_cpu.m_jit.last_slot = nullptr;
	m_tramp(&m_cpu.m_r[0], m_map, r.fn);
	// left through a chainable exit: point it at the block it leads to
	Slot *const slot = static_cast<Slot *>(m_cpu.m_jit.last_slot);
	const uint32_t npc = m_cpu.m_r[eR15];
	if (slot && slot->pc != npc && !m_cpu.m_jit.flush && !m_cpu.m_drc_irq && mode() == slot->mode)
	{
		Block *next = lookup(npc, slot->mode, 0);
		if (!next)
			next = compile(npc, slot->mode, 0);
		if (!next->verify && !next->one)
		{
			if (slot->jump)
				sljit_set_jump_addr(slot->jump, sljit_uw(next->fn), slot->exec_off);
			else
			{
				slot->fn = next->fn;
				FastEntry &f = m_fast[(npc >> 2) & (kFastSize - 1)];
				f.pc = npc;
				f.mode = slot->mode;
				f.budget = int32_t(next->budget);
				f.fn = next->fn;
			}
			slot->budget = int32_t(next->budget);
			slot->pc = npc;
			m_stat_chained++;
		}
	}
}


/***************************************************************************
    COMPILER
***************************************************************************/

arm7_sljit::Block *arm7_sljit::compile(uint32_t pc, uint32_t mode, uint32_t flags)
{
	Block *const b = new Block;
	b->pc = pc;
	b->mode = mode;
	b->flags = flags;
	b->next = m_hash[hash(pc)];
	m_hash[hash(pc)] = b;
	m_stat_compiled++;

	sljit_compiler *const C = sljit_create_compiler(nullptr);
	block_context(C);

	auto note_code = [&] (uint32_t paddr) {
		if (paddr < kRamSize)
		{
			const uint32_t g = paddr >> kGranuleShift;
			m_codemap[g] = 1;
			std::vector<Block *> &list = m_granule_blocks[g];
			if (list.empty() || list.back() != b)
				list.push_back(b);
		}
	};

	uint32_t pa0;
	if ((mode & T_MASK) || !translate_fetch(pc, pa0))
	{
		// Thumb, or a fetch the MMU refuses (the prefetch abort): one instruction by
		// execute_one, which fetches it itself (nothing to verify)
		b->one = true;
		b->budget = 1;
		sljit_emit_op2(C, SLJIT_SUB, SLJIT_R0, 0, SLJIT_S0, 0, SLJIT_IMM, O.cpu);
		sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS1V(P), SLJIT_IMM, SLJIT_FUNC_ADDR(h_one));
		sljit_emit_return_void(C);
		b->code = sljit_generate_code(C, 0, nullptr);
		sljit_free_compiler(C);
		if (!b->code)
			fatalerror("[arm7sljit] sljit could not generate the one-instruction block at %08x\n", pc);
		b->fn = b->code;
		return b;
	}

	const int *const table = sRegisterTable[mode & MODE_FLAG];

	// gather the instructions: up to one that ends the block
	std::vector<uint32_t> ops, paddr;
	std::vector<Decoded> dec;
	const uint32_t max = (flags & kOne) ? 1 : kMaxInsns;
	for (uint32_t i = 0; i < max; i++)
	{
		// in one 1 KB virtual page (one translation, a tiny page the smallest); code outside main
		// RAM: one instruction a block, checked before each run (what a store there changes is not seen)
		const uint32_t a = pc + 4 * i;
		if (i && !(a & 0x3ff))
			break;
		const uint32_t pa = i ? paddr[0] + 4 * i : pa0;
		const uint32_t insn = read_phys(pa);
		ops.push_back(insn);
		paddr.push_back(pa);
		const unsigned cond = insn >> 28;
		Decoded d = cond == COND_NV ? Decoded{ K_NONE, nullptr, false, 1, 0 } : decode(insn, table);
		// MCR to CP15: the translation may change, the block ends after it
		if (((insn >> 24) & 15) == 14 && (insn & 0x00100010) == 0x10 && ((insn >> 8) & 15) == 15)
			d.ends = true;
		dec.push_back(d);
		if (d.ends || pa >= kRamSize)
			break;
	}
	b->verify = m_verify_all || paddr[0] >= kRamSize;
	b->ops = ops;
	b->paddr = paddr;
	const uint32_t n = ops.size();
	b->budget = 1;   // a block may start whenever there is a cycle left: exact mode tests after each instruction

	Emitter E;
	E.C = C;
	E.cpu = &m_cpu;
	E.jit = this;
	E.mode = mode;
	E.table = table;
	// exact: the budget tested after each instruction, the slice left where the interpreter's loop would stop
	const bool careful = m_exact;
	E.chain = m_chain;
	E.nomap = m_nomap || (mode & MODE_FLAG) == eARM7_MODE_USER;
	E.max_slots = 4;
	b->slots = new Slot[E.max_slots];
	E.slots = b->slots;
	E.fast = m_fast.data();

	bool ended = false;
	for (uint32_t i = 0; i < n && !ended; i++)
	{
		const uint32_t insn = ops[i];
		const Decoded &d = dec[i];
		const uint32_t a = pc + 4 * i;
		const unsigned cond = insn >> 28;
		const unsigned rn = (insn >> 16) & 15, rd = (insn >> 12) & 15, rs = (insn >> 8) & 15, rm = insn & 15;
		const bool last = i + 1 == n;
		E.helper = false;
		E.stored = false;
		E.at_pc = a;

		// what a helper reads in the state is there before the condition is looked at
		if (d.kind == K_THUNK)
			E.release(kAllRegs);
		else if (d.kind == K_BLOCK)
			E.release(kAllRegs & ~(uint64_t(1) << eCPSR));
		E.prepare(d.uses);
		sljit_jump *skip = nullptr;
		if (cond != COND_AL && cond != COND_NV)
			skip = E.cond_fail(cond);
		const uint32_t pend0 = E.pending;
		const Emitter::Cache saved = E.cache;
		E.at_pending = pend0;
		uint32_t cost = 0;      // what the executed path adds to pending
		bool exit_here = false; // the executed path left the block (its exits emitted)
		// out of the block after the instruction: what the interpreter would take after it first
		auto exit_with = [&] (const Next &nx, bool chainable) {
			if (E.helper || (flags & kOne))
				E.irq_check(nx);
			E.leave(nx, chainable);
		};

		switch (d.kind)
		{
		case K_NONE:   // a condition never true (NV, before ARMv5): not executed, one cycle
			cost = 1;
			break;

		case K_ALU:
		{
			const unsigned op = (insn >> 21) & 15;
			const bool s = insn & 0x00100000, compare = (op & 0xc) == 0x8;
			const bool logical = op == 0 || op == 1 || op == 8 || op == 9 || op >= 12;
			const bool want_c = s && logical;
			bool keep_c = true;
			int cconst = -1;
			bool regshift = false;
			// operand 2 to R1, the shifter's carry to R3
			if (insn & 0x02000000)
			{
				const unsigned rot = ((insn >> 8) & 15) * 2;
				const uint32_t v = std::rotr<uint32_t>(insn & 0xff, rot);
				E.imm(SLJIT_R1, 0, v);
				if (rot)
				{
					keep_c = false;
					cconst = v >> 31;
				}
			}
			else if (insn & 0x10)
			{
				regshift = true;
				E.ld(SLJIT_R0, rm, a + 12);
				E.ld(SLJIT_R1, rs, a);
				E.carry_to(SLJIT_R2);
				E.op2(SLJIT_SHL32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_IMM, 2);
				E.op2(SLJIT_OR32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_IMM, (insn >> 5) & 3);
				E.op2(SLJIT_ADD, SLJIT_R3, 0, SLJIT_S0, 0, SLJIT_IMM, O.carry);
				E.call(reinterpret_cast<void *>(h_shift), SLJIT_ARGS4(32, 32, 32, 32, P));
				E.mov(SLJIT_R1, 0, SLJIT_R0, 0);
				if (want_c)
					E.mov(SLJIT_R3, 0, ST, O.carry);
				keep_c = false;
			}
			else
			{
				E.ld(SLJIT_R1, rm, a + 8);
				keep_c = !E.shift_imm(SLJIT_R1, SLJIT_R1, (insn >> 5) & 3, (insn >> 7) & 31, want_c, SLJIT_R3);
			}
			if (op != 13 && op != 15)
				E.ld(SLJIT_R0, rn, a + 8);
			// the result to R2; for the arithmetic, the adder's a in R0 and y in R1
			switch (op)
			{
			case 0: case 8: E.op2(SLJIT_AND32, SLJIT_R2, 0, SLJIT_R0, 0, SLJIT_R1, 0); break;
			case 1: case 9: E.op2(SLJIT_XOR32, SLJIT_R2, 0, SLJIT_R0, 0, SLJIT_R1, 0); break;
			case 12: E.op2(SLJIT_OR32, SLJIT_R2, 0, SLJIT_R0, 0, SLJIT_R1, 0); break;
			case 13: E.mov(SLJIT_R2, 0, SLJIT_R1, 0); break;
			case 14: E.op2(SLJIT_XOR32, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, -1); E.op2(SLJIT_AND32, SLJIT_R2, 0, SLJIT_R0, 0, SLJIT_R1, 0); break;
			case 15: E.op2(SLJIT_XOR32, SLJIT_R2, 0, SLJIT_R1, 0, SLJIT_IMM, -1); break;
			case 2: case 10:   // SUB, CMP: a + ~b + 1
				E.op2(SLJIT_SUB32, SLJIT_R2, 0, SLJIT_R0, 0, SLJIT_R1, 0);
				if (s) E.op2(SLJIT_XOR32, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, -1);
				break;
			case 3:            // RSB: b + ~a + 1
				E.op2(SLJIT_SUB32, SLJIT_R2, 0, SLJIT_R1, 0, SLJIT_R0, 0);
				if (s)
				{
					E.op2(SLJIT_XOR32, SLJIT_R3, 0, SLJIT_R0, 0, SLJIT_IMM, -1);
					E.mov(SLJIT_R0, 0, SLJIT_R1, 0);
					E.mov(SLJIT_R1, 0, SLJIT_R3, 0);
				}
				break;
			case 4: case 11: E.op2(SLJIT_ADD32, SLJIT_R2, 0, SLJIT_R0, 0, SLJIT_R1, 0); break;
			case 5:            // ADC
				E.carry_to(SLJIT_R3);
				E.op2(SLJIT_ADD32, SLJIT_R2, 0, SLJIT_R0, 0, SLJIT_R1, 0);
				E.op2(SLJIT_ADD32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_R3, 0);
				break;
			case 6:            // SBC: a + ~b + C
				E.carry_to(SLJIT_R3);
				E.op2(SLJIT_XOR32, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, -1);
				E.op2(SLJIT_ADD32, SLJIT_R2, 0, SLJIT_R0, 0, SLJIT_R1, 0);
				E.op2(SLJIT_ADD32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_R3, 0);
				break;
			default:           // RSC: b + ~a + C
				E.carry_to(SLJIT_R3);
				E.op2(SLJIT_XOR32, SLJIT_R4, 0, SLJIT_R0, 0, SLJIT_IMM, -1);
				E.op2(SLJIT_ADD32, SLJIT_R2, 0, SLJIT_R1, 0, SLJIT_R4, 0);
				E.op2(SLJIT_ADD32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_R3, 0);
				E.mov(SLJIT_R0, 0, SLJIT_R1, 0);
				E.mov(SLJIT_R1, 0, SLJIT_R4, 0);
				break;
			}
			if (s)
			{
				if (logical)
				{
					uint32_t clear = N_MASK | Z_MASK;
					if (!keep_c)
					{
						clear |= C_MASK;
						if (cconst >= 0)
							E.imm(SLJIT_R3, 0, cconst ? C_MASK : 0);
						else
							E.op2(SLJIT_SHL32, SLJIT_R3, 0, SLJIT_R3, 0, SLJIT_IMM, C_BIT);
					}
					else
						E.imm(SLJIT_R3, 0, 0);
					E.nz(SLJIT_R3, SLJIT_R2, SLJIT_R0);
					E.set_flags(SLJIT_R3, clear);
				}
				else
					E.flags_arith();
			}
			cost = 1 + (regshift ? 1 : 0);
			if (rd == 15)
				cost += 2;
			if (!compare)
			{
				if (rd == 15)
				{
					E.mov(ST, Emitter::goff(eR15), SLJIT_R2, 0);
					E.pending += cost;
					exit_with(Next::mem(), true);
					exit_here = true;
				}
				else
					E.st(rd, SLJIT_R2);
			}
			if (regshift)
				E.helper = false;   // h_shift touches nothing
			break;
		}

		case K_MRS:
			E.st(rd, E.rr((insn & 0x00400000) ? table[17] : eCPSR), E.rw((insn & 0x00400000) ? table[17] : eCPSR));
			cost = 1;
			break;

		case K_SDT:
		{
			const bool p = insn & 0x01000000, u = insn & 0x00800000, byte = insn & 0x00400000, w = insn & 0x00200000, load = insn & 0x00100000;
			const sljit_s32 addsub = u ? SLJIT_ADD32 : SLJIT_SUB32;
			// the offset to R1 (R3 its carry, unused)
			sljit_s32 off = SLJIT_IMM;
			sljit_sw offw = insn & 0xfff;
			if (insn & 0x02000000)
			{
				E.ld(SLJIT_R1, rm, a + 8);
				E.shift_imm(SLJIT_R1, SLJIT_R1, (insn >> 5) & 3, (insn >> 7) & 31, false, SLJIT_R3);
				off = SLJIT_R1;
				offw = 0;
			}
			if (!load)
				E.ld(SLJIT_R2, rd, a + 12);
			if (p)
			{
				E.ld(SLJIT_R0, rn, a + 8);   // R15 only without write-back: + 8
				E.op2(addsub, SLJIT_R0, 0, SLJIT_R0, 0, off, offw);
				if (w)
					E.st(rn, SLJIT_R0);
			}
			else
			{
				E.ld(SLJIT_R0, rn, a + 8);
				E.op2(addsub, SLJIT_R3, 0, SLJIT_R0, 0, off, offw);
				E.st(rn, SLJIT_R3);          // written back now: what is loaded or stored was read already
			}
			if (load)
			{
				E.access(byte ? L8 : L32);
				if (rd == 15)
				{
					// a word: R15 = it (LDR PC, 5 cycles); a byte: SetRegister, and the + 4 after it
					if (byte)
						E.op2(SLJIT_ADD32, ST, Emitter::goff(eR15), SLJIT_R2, 0, SLJIT_IMM, 4);
					else
						E.mov(ST, Emitter::goff(eR15), SLJIT_R2, 0);
					cost = byte ? 3 : 5;
					E.pending += cost;
					exit_with(Next::mem(), true);
					exit_here = true;
				}
				else
				{
					E.st(rd, SLJIT_R2);
					cost = 3;
				}
			}
			else
			{
				E.access(byte ? S8 : S32);
				cost = 2;
			}
			break;
		}

		case K_HALF:
		{
			const bool p = insn & 0x01000000, u = insn & 0x00800000, w = insn & 0x00200000, load = insn & 0x00100000;
			const sljit_s32 addsub = u ? SLJIT_ADD32 : SLJIT_SUB32;
			sljit_s32 off = SLJIT_IMM;
			sljit_sw offw = ((insn >> 4) & 0xf0) | (insn & 0x0f);
			if (!(insn & 0x00400000))
			{
				E.ld(SLJIT_R1, rm, a);       // GetRegister: R15 as it is
				off = SLJIT_R1;
				offw = 0;
			}
			if (!load)
				E.ld(SLJIT_R2, rd, a + 12);
			if (p)
			{
				E.ld(SLJIT_R0, rn, a);
				E.op2(addsub, SLJIT_R0, 0, SLJIT_R0, 0, off, offw);
				if (w)
					E.st(rn, SLJIT_R0);
				else if (rn == 15)
					E.op2(SLJIT_ADD32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, 8);
			}
			else
			{
				E.ld(SLJIT_R0, rn, a + 8);
				E.op2(addsub, SLJIT_R3, 0, SLJIT_R0, 0, off, offw);
				E.st(rn, SLJIT_R3);
			}
			if (load)
			{
				const unsigned sh = (insn >> 5) & 3;
				E.access(sh == 1 ? L16 : sh == 2 ? LS8 : LS16);
				if (rd == 15)
				{
					E.mov(ST, Emitter::goff(eR15), SLJIT_R2, 0);
					cost = 5;
					E.pending += cost;
					exit_with(Next::mem(), true);
					exit_here = true;
				}
				else
				{
					E.st(rd, SLJIT_R2);
					cost = 3;
				}
			}
			else
			{
				E.access(S16);
				cost = 2;
			}
			break;
		}

		case K_SWP:
		{
			const bool byte = insn & 0x00400000;
			E.ld(SLJIT_R0, rn, 0);
			E.access(byte ? L8 : L32);
			E.mov(LOCAL, 8, SLJIT_R2, 0);
			E.ld(SLJIT_R0, rn, 0);
			E.ld(SLJIT_R2, rm, 0);
			E.access(byte ? S8 : S32);
			E.st(rd, LOCAL, 8);
			cost = 4;
			break;
		}

		case K_MUL:
		{
			const bool acc = insn & 0x00200000;
			E.ld(SLJIT_R0, rm, 0);
			E.ld(SLJIT_R1, rs, 0);
			E.op2(SLJIT_MUL32, SLJIT_R2, 0, SLJIT_R0, 0, SLJIT_R1, 0);
			if (acc)
			{
				E.ld(SLJIT_R0, rd, 0);
				E.op2(SLJIT_ADD32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_R0, 0);
			}
			E.st(rn, SLJIT_R2);
			if (insn & 0x00100000)
			{
				E.imm(SLJIT_R3, 0, 0);
				E.nz(SLJIT_R3, SLJIT_R2, SLJIT_R0);
				E.set_flags(SLJIT_R3, N_MASK | Z_MASK);
			}
			E.mul_cycles(SLJIT_R1, true, false);
			cost = 2 + (acc ? 1 : 0);
			break;
		}

		case K_MULL:
		{
			const bool sig = insn & 0x00400000, acc = insn & 0x00200000;
			const sljit_s32 ext = sig ? SLJIT_MOV_S32 : SLJIT_MOV_U32;
			E.ld(SLJIT_R0, rm, 0);
			E.op1(ext, SLJIT_R0, 0, SLJIT_R0, 0);
			E.ld(SLJIT_R1, rs, 0);
			E.mov(LOCAL, 8, SLJIT_R1, 0);   // Rs as read, for the cycles (RdLo or RdHi may be Rs)
			E.op1(ext, SLJIT_R1, 0, SLJIT_R1, 0);
			E.op2(SLJIT_MUL, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_R1, 0);
			if (acc)
			{
				E.ld(SLJIT_R1, rd, 0);
				E.op1(SLJIT_MOV_U32, SLJIT_R1, 0, SLJIT_R1, 0);
				E.ld(SLJIT_R2, rn, 0);
				E.op1(SLJIT_MOV_U32, SLJIT_R2, 0, SLJIT_R2, 0);
				E.op2(SLJIT_SHL, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_IMM, 32);
				E.op2(SLJIT_OR, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_R2, 0);
				E.op2(SLJIT_ADD, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_R1, 0);
			}
			E.op2(SLJIT_LSHR, SLJIT_R2, 0, SLJIT_R0, 0, SLJIT_IMM, 32);
			E.st(rn, SLJIT_R2);   // the high word first: RdLo wins when they are the same
			E.st(rd, SLJIT_R0);
			if (insn & 0x00100000)
			{
				E.op2(SLJIT_AND32, SLJIT_R3, 0, SLJIT_R2, 0, SLJIT_IMM, sljit_sw(int32_t(0x80000000)));
				sljit_emit_op2u(C, SLJIT_SUB | SLJIT_SET_Z, SLJIT_R0, 0, SLJIT_IMM, 0);
				sljit_emit_op_flags(C, SLJIT_MOV32, SLJIT_R1, 0, SLJIT_ZERO);
				E.op2(SLJIT_SHL32, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, Z_BIT);
				E.op2(SLJIT_OR32, SLJIT_R3, 0, SLJIT_R3, 0, SLJIT_R1, 0);
				E.set_flags(SLJIT_R3, N_MASK | Z_MASK);
			}
			E.mov(SLJIT_R1, 0, LOCAL, 8);
			E.mul_cycles(SLJIT_R1, sig, sig);
			cost = 3 + (acc ? 1 : 0);
			break;
		}

		case K_BLOCK:
		{
			const uint32_t list = insn & 0xffff;
			const bool p = insn & 0x01000000, u = insn & 0x00800000, w = insn & 0x00200000, load = insn & 0x00100000;
			const unsigned cnt = std::popcount(list);
			// R4: the base, R0: the lowest address
			E.mov(SLJIT_R4, 0, ST, Emitter::goff(table[rn]));
			const int32_t first = u ? (p ? 4 : 0) : (p ? -int32_t(4 * cnt) : 4 - int32_t(4 * cnt));
			E.op2(SLJIT_ADD32, SLJIT_R0, 0, SLJIT_R4, 0, SLJIT_IMM, first);
			E.op2(SLJIT_AND32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, -4);
			// inline when the words are in one page of the data map (R3: the host address of the first)
			std::vector<sljit_jump *> slow;
			if (E.nomap)
				slow.push_back(sljit_emit_jump(C, SLJIT_JUMP));
			else
			{
				E.op2(SLJIT_AND32, SLJIT_R1, 0, SLJIT_R0, 0, SLJIT_IMM, kPage - 1);
				slow.push_back(sljit_emit_cmp(C, SLJIT_GREATER | SLJIT_32, SLJIT_R1, 0, SLJIT_IMM, kPage - 4 * cnt));
				slow.push_back(E.map_lookup(!load));
				E.op1(SLJIT_MOV, SLJIT_R3, 0, SLJIT_R1, 0);
			}
			unsigned k = 0;
			for (unsigned r = 0; r < 16; r++)
			{
				if (!(list & (1u << r)))
					continue;
				const sljit_sw slot = Emitter::goff(r == 15 ? eR15 : table[r]);
				if (load)
				{
					E.mov(SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R3), 4 * k);
					E.mov(ST, slot, SLJIT_R2, 0);
				}
				else if (r == 15)
					E.imm(SLJIT_MEM1(SLJIT_R3), 4 * k, a + 12);
				else
				{
					E.mov(SLJIT_R2, 0, ST, slot);
					E.mov(SLJIT_MEM1(SLJIT_R3), 4 * k, SLJIT_R2, 0);
				}
				k++;
			}
			if (w && !(load && (list & (1u << rn))))
				E.op2(u ? SLJIT_ADD32 : SLJIT_SUB32, ST, Emitter::goff(table[rn]), SLJIT_R4, 0, SLJIT_IMM, 4 * cnt);
			if (!load)
			{
				// code written to: the granules of the first and the last word (R1 the first's offset in main RAM)
				E.op2(SLJIT_SUB, SLJIT_R1, 0, SLJIT_R3, 0, ST, O.mainram);
				sljit_jump *const other = sljit_emit_cmp(C, SLJIT_GREATER_EQUAL, SLJIT_R1, 0, SLJIT_IMM, kRam);
				E.op1(SLJIT_MOV, SLJIT_R2, 0, ST, O.codemap);
				E.op2(SLJIT_LSHR, SLJIT_R3, 0, SLJIT_R1, 0, SLJIT_IMM, kGranuleShift);
				E.op1(SLJIT_MOV_U8, SLJIT_R0, 0, SLJIT_MEM2(SLJIT_R2, SLJIT_R3), 0);
				E.op2(SLJIT_ADD, SLJIT_R3, 0, SLJIT_R1, 0, SLJIT_IMM, 4 * cnt - 4);
				E.op2(SLJIT_LSHR, SLJIT_R3, 0, SLJIT_R3, 0, SLJIT_IMM, kGranuleShift);
				E.op1(SLJIT_MOV_U8, SLJIT_R3, 0, SLJIT_MEM2(SLJIT_R2, SLJIT_R3), 0);
				E.op2(SLJIT_OR32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_R3, 0);
				sljit_jump *const clean = sljit_emit_cmp(C, SLJIT_EQUAL | SLJIT_32, SLJIT_R0, 0, SLJIT_IMM, 0);
				E.op1(SLJIT_MOV, LOCAL, 8, SLJIT_R1, 0);
				for (int end = 0; end < 2; end++)
				{
					E.op1(SLJIT_MOV, SLJIT_R1, 0, LOCAL, 8);
					if (end)
						E.op2(SLJIT_ADD, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, 4 * cnt - 4);
					E.op2(SLJIT_LSHR, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, kGranuleShift);
					E.op1(SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, sljit_sw(this));
					E.call(reinterpret_cast<void *>(h_code_written), SLJIT_ARGS2V(P, 32));
				}
				E.here(clean);
				E.watch_check(other, 4 * cnt);
				E.stored = true;
			}
			sljit_jump *const done = sljit_emit_jump(C, SLJIT_JUMP);
			// the slow way: the interpreter's handler, all of it (its stores into compiled code arm7_cpu_write* reports)
			for (sljit_jump *j : slow)
				E.here(j);
			E.imm(ST, Emitter::goff(eR15), a);
			E.pre_call(pend0);
			E.imm(SLJIT_R1, 0, insn);
			E.cpu_arg(SLJIT_R0);
			E.call(reinterpret_cast<void *>(J::t_block), SLJIT_ARGS2V(P, 32));
			E.post_call(pend0);
			cost = load ? cnt + 2 + ((list & 0x8000) ? 2 : 0) : cnt + 1;
			if (int(cost) != 3)
				E.op2(SLJIT_ADD32, ST, O.icount, ST, O.icount, SLJIT_IMM, int32_t(cost) - 3);
			E.here(done);
			E.helper = true;
			if (load && (list & 0x8000))
			{
				E.pending += cost;
				exit_with(Next::mem(), true);
				exit_here = true;
			}
			break;
		}

		case K_B:
		{
			const uint32_t target = a + 8 + uint32_t(int32_t(insn << 8) >> 6);
			if (insn & 0x01000000)
				E.imm(E.wr(table[14]), E.rw(table[14]), a + 4);
			cost = 3;
			E.pending += cost;
			exit_with(Next::at(target), true);
			exit_here = true;
			break;
		}

		case K_THUNK:
			E.thunk(d.fn, insn);
			m_stat_helper++;
			if (m_stats)
				m_stat_ops[thunk_name(d.fn)]++;
			cost = 3;
			E.pending -= 3;   // added back below with the others
			if (d.ends)
			{
				E.pending += cost;
				exit_with(Next::mem(), false);
				exit_here = true;
			}
			break;
		}

		// the instruction not executed: one cycle, and on
		if (exit_here)
		{
			if (skip)
			{
				E.here(skip);
				E.cache = saved;
				E.pending = pend0 + 1;
				E.helper = false;
				exit_with(Next::at(a + 4), true);
			}
			ended = true;
			break;
		}
		if (skip)
		{
			sljit_jump *const over = sljit_emit_jump(C, SLJIT_JUMP);
			E.here(skip);
			if (cost != 1)
				E.op2(SLJIT_ADD32, ST, O.icount, ST, O.icount, SLJIT_IMM, int32_t(cost) - 1);
			E.here(over);
		}
		E.pending += cost;
		const Next next = Next::at(a + 4);
		if (E.helper || (flags & kOne))
			E.irq_check(next);
		if (E.stored)
			E.stub(sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, ST, O.flush, SLJIT_IMM, 0), next);
		if (last)
			break;
		if (careful)
			E.stub(sljit_emit_cmp(C, SLJIT_SIG_LESS_EQUAL | SLJIT_32, ST, O.icount, SLJIT_IMM, E.pending), next);
	}
	if (!ended)
		E.leave(Next::at(pc + 4 * n), true);

	E.emit_stubs();
	E.emit_code_hits();
	E.emit_watch_hits();
	E.emit_slows();
	E.emit_irq_sites();
	b->code = sljit_generate_code(C, 0, nullptr);
	if (!b->code)
		fatalerror("[arm7sljit] sljit could not generate the block at %08x (error %d)\n", pc, sljit_get_compiler_error(C));
	b->nslots = E.nslots;
	for (unsigned k = 0; k < E.nslots; k++)
		if (E.exit_jumps[k])
		{
			b->slots[k].jump = sljit_get_jump_addr(E.exit_jumps[k]);
			b->slots[k].exec_off = sljit_get_executable_offset(C);
		}
	sljit_free_compiler(C);
	b->fn = b->code;

	for (uint32_t i = 0; i < n; i++)
		note_code(paddr[i]);
	return b;
}


/***************************************************************************
    SELF-TEST (N3D_ARMJIT_SELFTEST=<n>, as System 23's sh2sljit's)
    Random programs in main RAM, random state, the MMU off, run as a few
    slices of random length by the interpreter, then by the exact mode from
    the same start: the states after each slice and main RAM must match.
    Run once at the first timeslice, main RAM and the state put back after.
    (What reaches the bus outside main RAM goes to the real machine and is
    not put back: the random addresses are kept in RAM most of the time.)
***************************************************************************/

void arm7_sljit::selftest(int count)
{
	cpu_t &c = m_cpu;
	uint8_t *const ram = c.m_jit.mainram;
	struct State
	{
		uint32_t r[37];
		int icount;
		bool p[8];
		uint32_t control;
		uint32_t pf_count, pf_index, pf_buf[3], pf_addr[3];
		bool pf_valid[3];
	};
	auto save = [&] () {
		State s;
		std::copy(std::begin(c.m_r), std::end(c.m_r), s.r);
		s.icount = c.m_icount;
		const bool p[8] = { c.m_pendingIrq, c.m_pendingFiq, c.m_pendingAbtD, c.m_pendingAddrExc, c.m_pendingAbtP, c.m_pendingUnd, c.m_pendingSwi, c.m_pending_interrupt };
		std::copy(std::begin(p), std::end(p), s.p);
		s.control = c.m_control;
		s.pf_count = c.m_insn_prefetch_count;
		s.pf_index = c.m_insn_prefetch_index;
		for (int i = 0; i < 3; i++)
		{
			s.pf_buf[i] = c.m_insn_prefetch_buffer[i];
			s.pf_addr[i] = c.m_insn_prefetch_address[i];
			s.pf_valid[i] = c.m_insn_prefetch_valid[i];
		}
		return s;
	};
	auto load = [&] (const State &s) {
		std::copy(std::begin(s.r), std::end(s.r), c.m_r);
		c.m_icount = s.icount;
		c.m_pendingIrq = s.p[0]; c.m_pendingFiq = s.p[1]; c.m_pendingAbtD = s.p[2]; c.m_pendingAddrExc = s.p[3];
		c.m_pendingAbtP = s.p[4]; c.m_pendingUnd = s.p[5]; c.m_pendingSwi = s.p[6];
		c.m_control = s.control;
		c.m_insn_prefetch_count = s.pf_count;
		c.m_insn_prefetch_index = s.pf_index;
		for (int i = 0; i < 3; i++)
		{
			c.m_insn_prefetch_buffer[i] = s.pf_buf[i];
			c.m_insn_prefetch_address[i] = s.pf_addr[i];
			c.m_insn_prefetch_valid[i] = s.pf_valid[i];
		}
		c.update_reg_ptr();
		c.update_irq_state();
	};
	const State st0 = save();
	// all of main RAM, put back after
	const uint32_t win = kRamSize;
	const std::vector<uint8_t> ram0(ram, ram + win);
	const bool exact0 = m_exact;
	m_exact = true;
	// the interpreter's prefetch queue one deep: an instruction rewritten just ahead (which the
	// recompiler, as a cache-coherent core would, sees at once) is not run stale
	const uint32_t depth0 = c.m_insn_prefetch_depth;
	c.m_insn_prefetch_depth = 1;

	uint64_t seed = std::getenv("N3D_ARMJIT_SELFTEST_SEED") ? std::strtoull(std::getenv("N3D_ARMJIT_SELFTEST_SEED"), nullptr, 0) : 0x9e3779b97f4a7c15ull;
	auto rnd = [&] () { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return uint32_t(seed >> 16); };
	auto digest = [] (uint64_t &h, uint64_t v) { for (int i = 0; i < 8; i++) { h ^= (v >> (8 * i)) & 0xff; h *= 1099511628211ull; } };
	auto state_hash = [&] () {
		uint64_t h = 1469598103934665603ull;
		for (uint32_t r : c.m_r) digest(h, r);
		for (bool b : { c.m_pendingIrq, c.m_pendingFiq, c.m_pendingAbtD, c.m_pendingAddrExc, c.m_pendingAbtP, c.m_pendingUnd, c.m_pendingSwi, c.m_pending_interrupt })
			digest(h, b);
		digest(h, uint32_t(c.m_icount));
		return h;
	};
	auto dump = [&] (const char *what) {
		std::fprintf(stderr, "  %s pc %08x cpsr %08x icount %d irq %u pend %d%d%d%d%d%d%d%d hash %016llx\n   ", what, c.m_r[eR15], c.m_r[eCPSR], c.m_icount, c.m_drc_irq,
				c.m_pendingIrq, c.m_pendingFiq, c.m_pendingAbtD, c.m_pendingAbtP, c.m_pendingUnd, c.m_pendingSwi, c.m_pending_interrupt, c.m_pendingAddrExc, (unsigned long long)state_hash());
		for (int i = 0; i < 37; i++)
			std::fprintf(stderr, " %08x", c.m_r[i]);
		std::fprintf(stderr, "\n");
	};
	c.m_jit.sandbox = true;   // the devices left alone: both runs see the same (nothing) outside main RAM
	bool steps = false;   // N3D_ARMJIT_SELFTEST_STEPS with _ONLY: every step of the reference run
	auto interp = [&] () {
		do
		{
			if (steps)
				std::fprintf(stderr, "    %08x %08x cpsr %08x r0-12 %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", c.m_r[eR15], read_phys(c.m_r[eR15] & ~3u), c.m_r[eCPSR],
						c.m_r[0], c.m_r[1], c.m_r[2], c.m_r[3], c.m_r[4], c.m_r[5], c.m_r[6], c.m_r[7], c.m_r[8], c.m_r[9], c.m_r[10], c.m_r[11], c.m_r[12]);
			c.execute_one();
		} while (c.m_icount > 0);
	};

	static const uint32_t modes[7] = { 0x10, 0x11, 0x12, 0x13, 0x17, 0x1b, 0x1f };
	const uint32_t code = 0x10000, code_size = 0x1000, data = 0x20000;
	auto in_ram = [&] () { return data + (rnd() % 0x10000); };
	auto gen = [&] (uint32_t a) -> uint32_t {
		const uint32_t cond = (rnd() & 3) ? 0xe : rnd() % 16;
		const uint32_t r = rnd() ^ (rnd() << 16);
		uint32_t i;
		switch (rnd() % 20)
		{
		case 0: case 1: case 2: case 3: case 4: case 5:
			i = r & 0x03ffffff;   // data processing (and what shares its space)
			if ((rnd() & 3) && ((i >> 12) & 15) == 15)
				i &= ~0x0000f000u;   // not too many jumps
			break;
		case 6: case 7: case 8:
			i = 0x04000000 | (r & 0x03ffffff);
			break;
		case 9:   // halfword and signed transfers
			i = (r & 0x01ff0f0f) | 0x90 | ((1 + rnd() % 3) << 5);
			break;
		case 10:  // MUL, MLA, the long ones
			i = 0x90 | (r & 0x00ff0f0f) | ((rnd() & 1) << 23);
			i &= ~0x01000000u;
			break;
		case 11:  // SWP
			i = 0x01000090 | (r & 0x004ff00f);
			break;
		case 12: case 13:  // LDM/STM, S rarely
			i = 0x08000000 | (r & 0x01ffffff);
			if (rnd() & 3)
				i &= ~0x00400000u;
			if (rnd() & 1)
				i &= ~0x8000u;
			break;
		case 14: case 15: case 16:  // B/BL within the code
		{
			const int32_t to = int32_t(rnd() % code_size & ~3u) - int32_t(a - code) - 8;
			i = 0x0a000000 | ((rnd() & 1) << 24) | ((uint32_t(to) >> 2) & 0x00ffffff);
			break;
		}
		case 17:  // MRS / MSR
			if (rnd() & 1)
				i = 0x010f0000 | ((rnd() & 1) << 22) | (r & 0xf000);
			else
				i = 0x0120f000 | ((rnd() & 1) << 22) | ((rnd() & 15) << 16) | ((rnd() & 1) ? 0x02000000 | (r & 0xfff) : (r & 15));
			break;
		case 18:  // SWI
			i = 0x0f000000 | (r & 0xffffff);
			break;
		default:  // BX
			i = 0x012fff10 | (r & 15);
			break;
		}
		if (((i >> 24) & 15) >= 12 && ((i >> 24) & 15) <= 14)
			i = 0x01a00000;   // no coprocessor (CP15 could turn the MMU on)
		return (cond << 28) | i;
	};

	int fails = 0;
	uint64_t cycles = 0;
	static const int only = std::getenv("N3D_ARMJIT_SELFTEST_ONLY") ? std::atoi(std::getenv("N3D_ARMJIT_SELFTEST_ONLY")) : -1;
	std::vector<uint8_t> ram_init(win), ram_interp(win);
	for (int t = 0; t < count; t++)
	{
		std::copy(ram0.begin(), ram0.end(), ram);
		for (uint32_t a = code; a < code + code_size; a += 4)
			*reinterpret_cast<uint32_t *>(ram + a) = gen(a);
		// the vectors branch back into the code
		for (uint32_t v = 0; v < 0x20; v += 4)
			*reinterpret_cast<uint32_t *>(ram + v) = 0xea000000 | (((code + (rnd() % code_size & ~3u) - v - 8) >> 2) & 0x00ffffff);
		for (uint32_t a = data; a < data + 0x10000; a += 4)
			*reinterpret_cast<uint32_t *>(ram + a) = (rnd() & 7) ? in_ram() : rnd();
		State s = st0;
		for (int i = 0; i < 37; i++)
			s.r[i] = (rnd() & 7) ? in_ram() : rnd();
		s.r[eR15] = code + (rnd() % code_size & ~3u);
		s.r[eCPSR] = (rnd() & 0xf8000000) | (rnd() & 0xc0) | modes[rnd() % 7];
		for (int i = 0; i < 8; i++)
			s.p[i] = false;
		s.p[0] = (rnd() & 3) == 0;
		s.p[1] = (rnd() & 3) == 0;
		s.control = st0.control & ~uint32_t(COPRO_CTRL_MMU_EN | COPRO_CTRL_INTVEC_ADJUST);
		s.pf_count = s.pf_index = 0;
		std::copy(ram, ram + win, ram_init.begin());
		int ic[6];
		for (int &i : ic)
			i = 1 + int(rnd() % ((rnd() & 1) ? 8 : (rnd() & 1) ? 200 : 3000));
		if (only >= 0 && t != only)
			continue;
		if (std::getenv("N3D_ARMJIT_SELFTEST_VERBOSE"))
			std::fprintf(stderr, "[arm7sljit] self-test %d\n", t);

		uint64_t ha[6];
		State sa[6];
		load(s);
		steps = only >= 0 && std::getenv("N3D_ARMJIT_SELFTEST_STEPS");
		for (int k = 0; k < 6; k++)
		{
			c.m_icount = ic[k];
			interp();
			cycles += ic[k];
			ha[k] = state_hash();
			sa[k] = save();
		}
		steps = false;
		std::copy(ram, ram + win, ram_interp.begin());

		std::copy(ram_init.begin(), ram_init.end(), ram);
		load(s);
		flush();
		map_clear();
		int bad = -1;
		for (int k = 0; k < 6 && bad < 0; k++)
		{
			c.m_icount = ic[k];
			if (std::getenv("N3D_ARMJIT_SELFTEST_VERBOSE"))
				std::fprintf(stderr, "  jit slice %d (%d) from %08x cpsr %08x\n", k, ic[k], c.m_r[eR15], c.m_r[eCPSR]);
			run();
			if (state_hash() != ha[k])
			{
				bad = k;
				if (fails < 8)
				{
					std::fprintf(stderr, "[arm7sljit] self-test %d: slice %d (icount %d) differs\n", t, k, ic[k]);
					const State keep = save();
					load(sa[k]); dump("interp");
					load(keep); dump("jit   ");
					load(k ? sa[k - 1] : s); dump("before");
					load(keep);
				}
			}
		}
		// the first cycle count of that slice where the two part, and the interpreter's last steps
		auto replay = [&] (bool jit, int upto, int last) {
			std::copy(ram_init.begin(), ram_init.end(), ram);
			load(s);
			flush();
			map_clear();
			for (int k = 0; k <= upto; k++)
			{
				c.m_icount = k == upto ? last : ic[k];
				if (jit)
					run();
				else
					interp();
			}
			uint64_t h = state_hash();
			for (uint32_t i = 0; i < 0x40000; i += 8)
				digest(h, *reinterpret_cast<const uint64_t *>(ram + i));
			return h;
		};
		if (bad >= 0 && fails < 4)
		{
			// the first budget where they part (bisected: the two seldom meet again)
			int lo = 0, hi = ic[bad];
			while (hi - lo > 1)
			{
				const int mid = (lo + hi) / 2;
				if (replay(false, bad, mid) == replay(true, bad, mid))
					lo = mid;
				else
					hi = mid;
			}
			const int cc = hi;
			std::fprintf(stderr, "  first differs with icount %d of slice %d; the interpreter's last steps:\n", cc, bad);
			std::copy(ram_init.begin(), ram_init.end(), ram);
			load(s);
			for (int k = 0; k < bad; k++) { c.m_icount = ic[k]; interp(); }
			int used = 0;
			std::vector<std::string> steps;
			while (used < cc)
			{
				const uint32_t pc0 = c.m_r[eR15], cpsr0 = c.m_r[eCPSR];
				char buf[160];
				std::snprintf(buf, sizeof(buf), "    %08x %08x cpsr %08x", pc0, read_phys(pc0 & ~3u), cpsr0);
				steps.push_back(buf);
				c.m_icount = 1;
				c.execute_one();
				used += 1 - c.m_icount;
			}
			for (size_t i = steps.size() > 12 ? steps.size() - 12 : 0; i < steps.size(); i++)
				std::fprintf(stderr, "%s\n", steps[i].c_str());
			replay(false, bad, cc);
			dump("interp at the end");
			const std::vector<uint8_t> ma_ram(ram, ram + win);
			replay(true, bad, cc);
			dump("jit at the end   ");
			int shown = 0;
			for (uint32_t i = 0; i < win && shown < 6; i++)
				if (ram[i] != ma_ram[i])
				{
					std::fprintf(stderr, "    RAM %06x: interp %02x jit %02x\n", i, ma_ram[i], ram[i]);
					shown++;
				}
		}
		if (bad < 0 && std::memcmp(ram, ram_interp.data(), win) != 0)
		{
			bad = 6;
			if (fails < 8)
			{
				std::fprintf(stderr, "[arm7sljit] self-test %d: memory differs\n", t);
				int shown = 0;
				for (uint32_t i = 0; i < win && shown < 6; i++)
					if (ram[i] != ram_interp[i])
					{
						std::fprintf(stderr, "    RAM %07x: interp %02x jit %02x (start %02x)\n", i, ram_interp[i], ram[i], ram_init[i]);
						shown++;
					}
				dump("end");
			}
		}
		if (bad >= 0)
			fails++;
	}
	std::fprintf(stderr, "[arm7sljit] self-test: %d programs, %d differ, %llu cycles each way\n", count, fails, (unsigned long long)cycles);

	std::copy(ram0.begin(), ram0.end(), ram);
	m_exact = exact0;
	c.m_insn_prefetch_depth = depth0;
	c.m_jit.sandbox = false;
	load(st0);
	flush();
	map_clear();
}
