# Nexus 3D core - embedded MAME framework (stock MAME 0.289 sources,
# kept verbatim, extracted by tools/extract.py). Builds the emulation core
# (emu framework + Nexus 3D devices + driver) as a static library. The
# libretro layer (../libretro) provides the OSD and drives running_machine.
cmake_minimum_required(VERSION 3.20)
project(nexus3dcore C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(SRC ${CMAKE_CURRENT_SOURCE_DIR}/src)

find_package(ZLIB REQUIRED)
find_library(ZSTD_LIBRARY NAMES zstd REQUIRED)    # lib/util unzip/chd

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/3rdparty.cmake)

set(MAME_INCLUDES
  ${SRC}/emu
  ${SRC}/devices
  ${SRC}/mame
  ${SRC}/mame/shared
  ${SRC}/lib/util
  ${SRC}/lib
  ${SRC}/osd
  ${SRC}/osd/modules
  ${SRC}/frontend/mame
  ${SRC}/3rdparty
  ${SRC}/generated
  ${SRC}/generated/emu
  ${SRC}/generated/emu/layout
  ${SRC}/generated/mame
)

# MAME defines (verbatim from the generated makefiles)
set(MAME_DEFINES LSB_FIRST CRLF=2 NDEBUG INLINE_LEVEL=5 DEBUGLEVEL=0 LITTLEENDIAN=1 ZLIB_CONST)
# Audio effects on the emulation thread: the effects thread drops whole stream
# updates when it runs late, and delivers them at a time set by the host.
list(APPEND MAME_DEFINES SOUND_DISABLE_THREADING)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  list(APPEND MAME_DEFINES PTR64=1)
endif()
# MAME's built-in profiler (per device / video / sound breakdown); the OSD
# prints it on stderr every N frames when N3D_PROFILE is set.
option(N3D_PROFILER "Compile MAME's profiler in" OFF)
if(N3D_PROFILER)
  list(APPEND MAME_DEFINES MAME_PROFILER)
endif()

file(GLOB_RECURSE EMU_SOURCES CONFIGURE_DEPENDS ${SRC}/emu/*.cpp)
# Debugger: never enabled in a core; src/recalbox/debug_stub.cpp keeps the link happy.
list(FILTER EMU_SOURCES EXCLUDE REGEX "emu/debug/")
list(APPEND EMU_SOURCES ${SRC}/recalbox/debug_stub.cpp)
file(GLOB UTIL_SOURCES CONFIGURE_DEPENDS ${SRC}/lib/util/*.cpp ${SRC}/lib/formats/*.cpp)
file(GLOB_RECURSE DEVICE_SOURCES CONFIGURE_DEPENDS ${SRC}/devices/*.cpp)
file(GLOB DRIVER_SOURCES CONFIGURE_DEPENDS ${SRC}/mame/misc/*.cpp)
list(APPEND DRIVER_SOURCES ${SRC}/generated/mame/drivlist.cpp)

# Portable OSD primitives + POSIX file/dir I/O. The osd_interface subclass and
# the few osdlib helpers (osdlib_unix.cpp is SDL-coupled) live in ../libretro.
file(GLOB OSD_INTERFACE_SOURCES CONFIGURE_DEPENDS ${SRC}/osd/interface/*.cpp)
set(OSD_SOURCES
  ${OSD_INTERFACE_SOURCES}
  ${SRC}/osd/osdcore.cpp
  ${SRC}/osd/osdsync.cpp
  ${SRC}/osd/strconv.cpp
  ${SRC}/osd/modules/file/posixfile.cpp
  ${SRC}/osd/modules/file/posixdir.cpp
  ${SRC}/osd/modules/file/posixptty.cpp
  ${SRC}/osd/modules/file/posixsocket.cpp
)

add_library(nexus3dcore STATIC
  ${EMU_SOURCES} ${UTIL_SOURCES} ${OSD_SOURCES} ${DEVICE_SOURCES} ${DRIVER_SOURCES})

target_include_directories(nexus3dcore PUBLIC ${MAME_INCLUDES} ${MAME_3RDPARTY_INCLUDES})
target_compile_definitions(nexus3dcore PUBLIC ${MAME_DEFINES})
target_compile_options(nexus3dcore PRIVATE
  -fno-strict-aliasing -Wno-unknown-pragmas -Wno-attributes
  -ffunction-sections -fdata-sections
  $<$<CONFIG:Release>:-O3>)
# sljit (BSD-2), the back end of the ARM920T's own recompiler
# (devices/cpu/arm7/arm7sljit.cpp), vendored from the System 23 core.
add_subdirectory(${SRC}/3rdparty/sljit ${CMAKE_CURRENT_BINARY_DIR}/sljit)
target_link_libraries(nexus3dcore PUBLIC ${MAME_3RDPARTY_LIBS} ZLIB::ZLIB ${ZSTD_LIBRARY} sljit)
