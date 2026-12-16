# libretro layer: the OSD, machine orchestration and retro_* entry points.
add_library(nexus3d_libretro SHARED
  ${CMAKE_CURRENT_SOURCE_DIR}/LibretroCore.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/N3DMachine.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/N3DOsd.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/N3DGlue.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/GlRenderer.cpp
)
target_include_directories(nexus3d_libretro PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus3d_libretro PRIVATE -fno-strict-aliasing -ffunction-sections -fdata-sections $<$<CONFIG:Release>:-O3>)
target_link_libraries(nexus3d_libretro PRIVATE nexus3dcore Threads::Threads ${CMAKE_DL_LIBS})
# Fail the link (not dlopen) on any unresolved symbol; the retro_* entry points are the only exports.
target_link_options(nexus3d_libretro PRIVATE -Wl,--no-undefined -Wl,--gc-sections)
set_target_properties(nexus3d_libretro PROPERTIES PREFIX "" OUTPUT_NAME "nexus3d_libretro")
