// license:BSD-3-Clause
// copyright-holders:Recalbox
/***************************************************************************

    n3d_trace.h

    nexus3d: a CPU's state hashed at the end of every timeslice, the running
    hash written every N slices (N3D_ARMTRACE_N, 256 by default) to
    <prefix>.<tag>, as System 23 and Hikaru do (
    their trace_slice): slice, hash, pc, emulated time, icount, total cycles.
    Two runs, or two builds, compared checkpoint by checkpoint.

***************************************************************************/

#ifndef MAME_CPU_N3D_TRACE_H
#define MAME_CPU_N3D_TRACE_H

#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

class n3d_slice_trace
{
public:
	// true when the slice is to be hashed (the variable set); opens the file the first time
	bool active(const char *env, const char *tag)
	{
		if (m_enabled < 0)
		{
			m_enabled = 0;
			if (const char *const prefix = std::getenv(env))
			{
				std::string name = std::string(prefix) + "." + tag;
				for (size_t i = std::strlen(prefix); i < name.size(); i++)
					if (name[i] == ':')
						name[i] = '_';
				m_out = std::fopen(name.c_str(), "w");
				m_enabled = m_out ? 1 : 0;
			}
		}
		return m_enabled > 0;
	}
	void mix(uint64_t v)
	{
		for (int i = 0; i < 8; i++)
		{
			m_hash ^= (v >> (8 * i)) & 0xff;
			m_hash *= 1099511628211ull;
		}
	}
	void end(uint32_t pc, double time, int icount, uint64_t total_cycles)
	{
		mix(total_cycles);
		static const uint64_t every = std::getenv("N3D_ARMTRACE_N") ? std::strtoull(std::getenv("N3D_ARMTRACE_N"), nullptr, 0) : 256;
		if ((++m_slices % every) == 0)
		{
			std::fprintf(m_out, "%llu %016llx %08x %.6f %d %llu\n", (unsigned long long)m_slices, (unsigned long long)m_hash,
					pc, time, icount, (unsigned long long)total_cycles);
			std::fflush(m_out);
		}
	}

private:
	int m_enabled = -1;
	FILE *m_out = nullptr;
	uint64_t m_hash = 1469598103934665603ull, m_slices = 0;
};

#endif // MAME_CPU_N3D_TRACE_H
