# Headless harness: dlopen()s nexus3d_libretro.so and runs N frames.
add_executable(test_nexus3d test_nexus3d.c)
set_target_properties(test_nexus3d PROPERTIES C_STANDARD 11)
target_compile_options(test_nexus3d PRIVATE -Wall -Wextra -g)
target_link_libraries(test_nexus3d ${CMAKE_DL_LIBS} m)
