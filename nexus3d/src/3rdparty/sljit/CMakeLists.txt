# Recalbox fork addition: vendored sljit (BSD-2), the portable JIT back-end used
# by the i486 dynarec. sljitLir.c includes the right native backend for the host
# architecture (x86-64, AArch64, ...) automatically.
# STATIC explicite : buildroot passe -DBUILD_SHARED_LIBS=ON a tous les
# paquets cmake -- sans le mot-cle, sljit devenait une .so et le lien final
# du core echouait en references indefinies (sljit_emit_*). Un core libretro
# est UNE .so autonome : ses bibliotheques internes sont toujours statiques.
add_library(sljit STATIC sljit_src/sljitLir.c)
target_include_directories(sljit PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/sljit_src)
# sljitConfig.h enables SLJIT_DEBUG (per-emit assertions) and SLJIT_VERBOSE (code-dump machinery)
# by DEFAULT, and neither is tied to NDEBUG -- so a Release build still pays the assertion + verbose
# overhead inside every block compilation. Turn both off for non-Debug builds (the emitted opcodes are
# validated by the differential opcode tester + DYNAREC_SELFTEST); a Debug build keeps them.
# PUBLIC, pas PRIVATE : ces macros conditionnent des CHAMPS de sljit_compiler
# (vscratches...) -- un consommateur compile sans elles voit une autre
# disposition de la struct, et tout inline de sljitLir.h qui lit un champ
# (sljit_get_generated_code_size) lirait un offset faux (ODR silencieux).
target_compile_definitions(sljit PUBLIC
  $<$<NOT:$<CONFIG:Debug>>:SLJIT_DEBUG=0>
  $<$<NOT:$<CONFIG:Debug>>:SLJIT_VERBOSE=0>)
