# Nexus 3D libretro core - top-level build.
# Embeds a verbatim subset of MAME (nexus3d/) and wraps it in a libretro layer
# (libretro/). A standalone headless harness lives in test/.
cmake_minimum_required(VERSION 3.20)
project(libretro_nexus3d C CXX)

# One self-contained .so: internal libraries stay static whatever buildroot passes.
set(BUILD_SHARED_LIBS OFF)
# Same floats on x86-64 and AArch64 (no fma contraction).
add_compile_options(-ffp-contract=off)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Release builds use -O3 + LTO; -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF for a
# quick validation build.
if(NOT DEFINED CMAKE_INTERPROCEDURAL_OPTIMIZATION)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT gIpoSupported OUTPUT gIpoError)
  if(gIpoSupported)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
  endif()
endif()

# Only the retro_* entry points are exported.
add_compile_options(-fvisibility=hidden -fvisibility-inlines-hidden -fno-semantic-interposition)

find_package(Threads REQUIRED)

add_subdirectory(nexus3d)
add_subdirectory(libretro)
add_subdirectory(test)
