# Third-party libraries embedded from MAME (real code, compiled as normal CMake
# static libraries). File lists (*.srcs) are the exact sets MAME compiles,
# extracted from scripts/src/3rdparty.lua. Defines/includes mirror MAME's.
#
# Requires: SRC (path to nexus3d/src), CMAKE_CURRENT_LIST_DIR (this cmake/ dir).

function(_mame_read_srcs outVar manifest)
  file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/${manifest}" _lines)
  set(_out "")
  foreach(_l ${_lines})
    if(_l AND EXISTS "${SRC}/${_l}")
      list(APPEND _out "${SRC}/${_l}")
    endif()
  endforeach()
  set(${outVar} "${_out}" PARENT_SCOPE)
endfunction()

# ---- expat (XML) ------------------------------------------------------------
_mame_read_srcs(EXPAT_SRCS expat.srcs)
add_library(mame_expat STATIC ${EXPAT_SRCS})
target_include_directories(mame_expat PRIVATE ${SRC}/3rdparty/expat/lib)
target_compile_definitions(mame_expat PRIVATE
  XML_STATIC HAVE_EXPAT_CONFIG_H
  HAVE_MEMMOVE HAVE_STDINT_H HAVE_STDIO_H HAVE_STDLIB_H HAVE_STRING_H STDC_HEADERS
  XML_CONTEXT_BYTES=1024 XML_DTD XML_GE=1 XML_NS BYTEORDER=1234
  HAVE_DLFCN_H HAVE_FCNTL_H HAVE_MMAP HAVE_SYS_STAT_H HAVE_UNISTD_H
  HAVE_GETRANDOM)

# ---- LZMA (7z archives) -----------------------------------------------------
_mame_read_srcs(LZMA_SRCS lzma.srcs)
add_library(mame_lzma STATIC ${LZMA_SRCS})
target_include_directories(mame_lzma PRIVATE ${SRC}/3rdparty/lzma/C)
target_compile_definitions(mame_lzma PRIVATE Z7_PPMD_SUPPORT Z7_ST)

# ---- utf8proc ---------------------------------------------------------------
_mame_read_srcs(UTF8PROC_SRCS utf8proc.srcs)
add_library(mame_utf8proc STATIC ${UTF8PROC_SRCS})
target_include_directories(mame_utf8proc PRIVATE ${SRC}/3rdparty/utf8proc)
target_compile_definitions(mame_utf8proc PRIVATE UTF8PROC_STATIC)

# ---- FLAC (CHD codec) -------------------------------------------------------
_mame_read_srcs(FLAC_SRCS flac.srcs)
add_library(mame_flac STATIC ${FLAC_SRCS})
target_include_directories(mame_flac PRIVATE
  ${SRC}/3rdparty/flac/include ${SRC}/3rdparty/flac/src/libFLAC/include)
target_compile_definitions(mame_flac PRIVATE
  NDEBUG HAVE_CONFIG_H ENABLE_64_BIT_WORDS=1 OGG_FOUND=0 FLAC__HAS_OGG=0 HAVE_LROUND=1
  HAVE_INTTYPES_H HAVE_STDBOOL_H HAVE_STDINT_H HAVE_STDIO_H HAVE_STDLIB_H HAVE_STRING_H
  _FILE_OFFSET_BITS=64 _LARGEFILE_SOURCE HAVE_BSWAP16 HAVE_BSWAP32
  CPU_IS_BIG_ENDIAN=0 CPU_IS_LITTLE_ENDIAN=1 WORDS_BIGENDIAN=0 FLAC__NO_DLL PACKAGE_VERSION="1.4.3")

# ---- libjpeg (emu/rendutil.cpp) --------------------------------------------
file(GLOB JPEG_SRCS CONFIGURE_DEPENDS ${SRC}/3rdparty/libjpeg/*.c)
list(FILTER JPEG_SRCS EXCLUDE REGEX "/(jmemansi|jmemdos|jmemmac|jmemname|cjpeg|djpeg|djpegalt|jpegtran|rdjpgcom|wrjpgcom|ckconfig|example|rd[a-z]*|wr[a-z]*|cdjpeg|transupp|ansi2knr)\\.c$")
add_library(mame_jpeg STATIC ${JPEG_SRCS})
target_include_directories(mame_jpeg PUBLIC ${SRC}/3rdparty/libjpeg)

# ---- pugixml (emu/hashfile.cpp) --------------------------------------------
add_library(mame_pugixml STATIC ${SRC}/3rdparty/pugixml/src/pugixml.cpp)
target_include_directories(mame_pugixml PUBLIC ${SRC}/3rdparty/pugixml/src)

# ---- softfloat3 (Musashi 68020 FPU) ----------------------------------------
_mame_read_srcs(SOFTFLOAT3_SRCS softfloat3.srcs)
add_library(mame_softfloat3 STATIC ${SOFTFLOAT3_SRCS})
set_source_files_properties(${SOFTFLOAT3_SRCS} PROPERTIES LANGUAGE CXX)
target_include_directories(mame_softfloat3 PRIVATE
  ${SRC}/osd ${SRC}/3rdparty/softfloat3/build/MAME ${SRC}/3rdparty/softfloat3/source
  ${SRC}/3rdparty/softfloat3/source/include ${SRC}/3rdparty/softfloat3/source/8086 ${SRC}/3rdparty/softfloat3/bochs_ext)
target_compile_definitions(mame_softfloat3 PRIVATE
  SOFTFLOAT_ROUND_ODD INLINE_LEVEL=5 SOFTFLOAT_FAST_DIV32TO16 SOFTFLOAT_FAST_DIV64TO32 SOFTFLOAT_FAST_INT64 LITTLEENDIAN=1 LSB_FIRST)
target_compile_options(mame_softfloat3 PRIVATE -x c++ -Wno-error=implicit-fallthrough)

foreach(_lib mame_expat mame_lzma mame_utf8proc mame_flac mame_softfloat3 mame_pugixml mame_jpeg)
  target_compile_options(${_lib} PRIVATE -w -fno-strict-aliasing $<$<CONFIG:Release>:-O3>)
  set_target_properties(${_lib} PROPERTIES C_STANDARD 11)
endforeach()

set(MAME_3RDPARTY_LIBS
  mame_expat mame_lzma mame_utf8proc mame_flac mame_softfloat3 mame_pugixml mame_jpeg)

# Third-party code consumed header-only by the core units.
set(MAME_3RDPARTY_INCLUDES
  ${SRC}/3rdparty/expat/lib
  ${SRC}/3rdparty/lzma/C
  ${SRC}/3rdparty/utf8proc
  ${SRC}/3rdparty/flac/include
  ${SRC}/3rdparty/nanosvg/src
  ${SRC}/3rdparty/rapidjson/include
  ${SRC}/3rdparty/pugixml/src
  ${SRC}/3rdparty/libjpeg)
