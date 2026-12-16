# Cross toolchain for Recalbox (buildroot, aarch64: Raspberry Pi 5).
# Usage: cmake -S . -B build-pi5 -DCMAKE_TOOLCHAIN_FILE=cmake/recalbox-aarch64.cmake \
#              -DRECALBOX_HOST=<buildroot output>/per-package/<pkg>/host
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
if(NOT RECALBOX_HOST)
  set(RECALBOX_HOST "$ENV{RECALBOX_HOST}")
endif()
# try_compile re-reads this file in a sub-project: carry the variable over.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES RECALBOX_HOST)
set(CMAKE_C_COMPILER   ${RECALBOX_HOST}/bin/aarch64-buildroot-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER ${RECALBOX_HOST}/bin/aarch64-buildroot-linux-gnu-g++)
set(CMAKE_SYSROOT      ${RECALBOX_HOST}/aarch64-buildroot-linux-gnu/sysroot)
set(CMAKE_FIND_ROOT_PATH ${CMAKE_SYSROOT})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
