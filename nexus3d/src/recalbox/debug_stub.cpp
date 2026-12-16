// Stand-in for emu/debug: a libretro core never enables MAME's debugger (the
// debugger_manager and the per-device device_debug only exist when the
// DEBUG_FLAG_ENABLED flag is set, which this core never sets), but the
// framework still links against these entry points.
#include "emu.h"
#include "debugger.h"
#include "debug/debugcpu.h"
#include "debug/debugcon.h"
#include "debug/debugcmd.h"
#include "debug/debugvw.h"
#include "debug/points.h"
#include "fileio.h"

device_debug::device_debug(device_t &device)
	: m_device(device), m_exec(nullptr), m_memory(nullptr), m_state(nullptr), m_disasm(nullptr), m_flags(0)
	, m_stepaddr(0), m_stepsleft(0), m_delay_steps(0), m_stopaddr(0), m_stopirq(0), m_stopexception(0)
	, m_total_cycles(0), m_last_total_cycles(0), m_was_waiting(false), m_pc_history_index(0), m_pc_history_valid(0)
	, m_triggered_breakpoint(nullptr), m_triggered_watchpoint(nullptr)
{
}

device_debug::~device_debug() { }
void device_debug::start_hook(const attotime &endtime) { }
void device_debug::stop_hook() { }
void device_debug::interrupt_hook(int irqline, offs_t pc) { }
void device_debug::exception_hook(int exception) { }
void device_debug::instruction_hook(offs_t curpc) { }
void device_debug::wait_hook() { }
void device_debug::privilege_hook() { }
void device_debug::halt_on_next_instruction_impl(util::format_argument_pack<char> &&args) { }

debugger_cpu::debugger_cpu(running_machine &machine)
	: m_machine(machine), m_livecpu(nullptr), m_breakcpu(nullptr), m_within_instruction_hook(false), m_vblank_occurred(false)
	, m_memory_modified(false), m_execution_state(exec_state::STOPPED), m_stop_when_not_device(nullptr)
	, m_bpindex(0), m_wpindex(0), m_rpindex(0), m_epindex(0), m_wpdata(0), m_wpaddr(0), m_wpsize(0)
	, m_last_periodic_update_time(0), m_comments_loaded(false)
{
}
void debugger_cpu::flush_traces() { }
bool debugger_cpu::comment_save() { return false; }

debugger_console::debugger_console(running_machine &machine) : m_machine(machine) { }
debugger_console::~debugger_console() { }

debugger_commands::debugger_commands(running_machine &machine, debugger_cpu &cpu, debugger_console &console)
	: m_machine(machine), m_console(console)
{
}

debug_view_manager::debug_view_manager(running_machine &machine) : m_machine(machine), m_viewlist(nullptr) { }
debug_view_manager::~debug_view_manager() { }

// destructors of members the classes above own by unique_ptr
device_debug::tracer::~tracer() { }
debug_watchpoint::~debug_watchpoint() { }
void text_buffer_deleter::operator()(text_buffer *buf) const { }

// Debugger console commands registered by CPU cores (the ARM7's "translate").
void debugger_console::register_command(std::string_view, u32, int, int, std::function<void (const std::vector<std::string_view> &)> &&) { }
void debugger_console::vprintf(util::format_argument_pack<char> const &) { }
void debugger_console::vprintf(util::format_argument_pack<char> &&) { }
bool debugger_console::validate_number_parameter(std::string_view, u64 &) { return false; }
