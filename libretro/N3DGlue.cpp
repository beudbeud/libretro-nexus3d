// Nexus 3D libretro core - platform glue: the symbols the MAME emu
// framework gets from its frontend and full OSD (both replaced here).
// Copyright (C) 2026 Recalbox. GPLv2, see LICENSE.

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>

#include "emu.h"
#include "main.h"
#include "modules/lib/osdlib.h"

// ---- emulator_info ---------------------------------------------------------
const char* emulator_info::get_appname()            { return "NEXUS3D"; }
const char* emulator_info::get_appname_lower()      { return "nexus3d"; }
const char* emulator_info::get_configname()         { return "nexus3d"; }
const char* emulator_info::get_copyright()          { return "Copyright the MAME team and contributors"; }
const char* emulator_info::get_copyright_info()     { return "Nexus 3D libretro core, built on the MAME framework."; }
const char* emulator_info::get_bare_build_version() { return "0.289"; }
const char* emulator_info::get_build_version()      { return "0.289 (recalbox libretro)"; }
void emulator_info::display_ui_chooser(running_machine&) {}
int emulator_info::start_frontend(emu_options&, osd_interface&, std::vector<std::string>&) { return 0; }
int emulator_info::start_frontend(emu_options&, osd_interface&, int, char*[]) { return 0; }
bool emulator_info::draw_user_interface(running_machine&) { return true; }
void emulator_info::periodic_check() {}
bool emulator_info::frame_hook() { return false; }
void emulator_info::sound_hook(const std::map<std::string, std::vector<std::pair<const float*, int>>>&) {}
void emulator_info::layout_script_cb(layout_file&, const char*) {}
bool emulator_info::standalone() { return false; }

// ---- osdlib helpers (osdlib_unix.cpp is SDL-coupled) ---------------------------
const char* osd_getenv(const char* name) { return std::getenv(name); }
void osd_process_kill() { std::_Exit(EXIT_FAILURE); }
std::string osd_get_clipboard_text() noexcept { return std::string(); }
std::error_condition osd_set_clipboard_text(std::string_view) noexcept { return std::errc::io_error; }
void osd_break_into_debugger(const char* message) { std::fprintf(stderr, "MAME exception: %s\n", message); }

// Verbatim from osdlib_unix.cpp.
std::pair<std::error_condition, unsigned> osd_get_cache_line_size() noexcept
{
  FILE* const f = std::fopen("/sys/devices/system/cpu/cpu0/cache/index0/coherency_line_size", "r");
  if (!f)
    return std::make_pair(std::error_condition(errno, std::generic_category()), 0U);
  unsigned result = 0;
  auto const cnt = std::fscanf(f, "%u", &result);
  std::fclose(f);
  if (1 == cnt)
    return std::make_pair(std::error_condition(), result);
  return std::make_pair(std::errc::io_error, 0U);
}

namespace osd {

void* virtual_memory_allocation::do_alloc(std::initializer_list<std::size_t> blocks, unsigned, std::size_t& size, std::size_t& page_size) noexcept
{
  long const p(sysconf(_SC_PAGE_SIZE));
  if (0 >= p)
    return nullptr;
  std::size_t s(0);
  for (std::size_t b : blocks)
    s += (b + p - 1) / p;
  s *= p;
  if (!s)
    return nullptr;
  void* const result(mmap(nullptr, s, PROT_NONE, MAP_ANON | MAP_SHARED, 0, 0));
  if (result == (void*)-1)
    return nullptr;
  size = s;
  page_size = (std::size_t)p;
  return result;
}

void virtual_memory_allocation::do_free(void* start, std::size_t size) noexcept
{
  munmap(reinterpret_cast<char*>(start), size);
}

bool virtual_memory_allocation::do_set_access(void* start, std::size_t size, unsigned access) noexcept
{
  int prot((NONE == access) ? PROT_NONE : 0);
  if (access & READ) prot |= PROT_READ;
  if (access & WRITE) prot |= PROT_WRITE;
  if (access & EXECUTE) prot |= PROT_EXEC;
  return mprotect(reinterpret_cast<char*>(start), size, prot) == 0;
}

bool invalidate_instruction_cache(void const* start, std::size_t size) noexcept
{
  char const* const begin(reinterpret_cast<char const*>(start));
  __builtin___clear_cache(const_cast<char*>(begin), const_cast<char*>(begin + size));
  return true;
}

} // namespace osd
