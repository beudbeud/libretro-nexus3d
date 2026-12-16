# libretro-nexus3d

A standalone libretro core for the Examu **Nexus 3D** arcade board, built from a
subset of MAME 0.289. It runs **Arcana Heart Full** (`acheartf`).

Target: Recalbox on Raspberry Pi 5 (GLES 3.0). It also builds and runs on x86-64 Linux.

## Status

| Part | State |
|---|---|
| `acheartf` | Playable from boot to the end of a match |
| `acheart` | Not tested |
| Video | Hardware renderer (GL 3.3 / GLES 3.0), software fallback |
| Sound effects and voices | Emulated (QS1000 #1) |
| Music | Emulated with the optional ROMs, or played through a General MIDI SoundFont |
| Save states | Supported |

Speed on a Raspberry Pi 5 with the hardware renderer: 105 to 170 fps, so well above real time.

## ROMs

Use a MAME 0.289 compatible `acheartf.zip`. **The file must be named `acheartf.zip`**:
the core recognises the game by the zip name.

### Music

The board plays its music on a second QS1000 that runs a MIDI player. MAME has no dump
of the board's own music chip ROMs, so the core offers two options:

1. **Emulated (faithful).** Add these two files, taken from other QS1000 sets such as
   `hidnctch`, to `acheartf.zip`:

   | File in the zip | Size | CRC32 |
   |---|---|---|
   | `qs1000_midi.u107` | 32768 | `afd5263d` |
   | `qs1001a` | 524288 | `d13c6407` |

2. **SoundFont (approximation).** If either ROM is missing, the core plays the same MIDI
   stream through [TinySoundFont](https://github.com/schellingb/TinySoundFont).
   Put any General MIDI SoundFont at:

   ```
   <libretro system directory>/nexus3d/gm.sf2
   ```

   Small 1990s-style banks such as TimGM6mb come closest to the original sound.
   The music then plays the right notes, but not with the arcade board's sound.

If neither is available, the game runs without music.

## Core options

| Option | Values | Effect |
|---|---|---|
| `n3d_renderer` | `hardware` (default), `software` | Video renderer. Takes effect after a restart. |

## Build

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j
```

The core is built at `build-release/libretro/nexus3d_libretro.so`. It needs zlib and zstd.

## Test harness

`test/test_nexus3d` runs the core without a frontend. It prints a frame hash, the audio
level and the fps every 60 frames:

```sh
build-release/test/test_nexus3d build-release/libretro/nexus3d_libretro.so acheartf.zip 3600
```

Useful environment variables:

| Variable | Effect |
|---|---|
| `N3D_RENDERER=software` | Use the software renderer, for frame hashes that can be compared between runs |
| `N3D_TEST_GL=1 N3D_TEST_READBACK=shots` | Use the GL renderer, and read frames back only for screenshots |
| `N3D_WAV=<file>` | Write the audio to a WAV file |
| `N3D_SF2=<file>` | Use this SoundFont instead of the one in the system directory |
| `N3D_ARMINTERP=1` | Use the ARM interpreter instead of the JIT |
| `N3D_ARMJIT_EXACT=1` | Run the JIT in exact mode |

## Credits

- [MAME](https://www.mamedev.org/), for the emulation this core is built from.
- [sljit](https://github.com/zherczeg/sljit), the JIT compiler used for the ARM920T.
- [TinySoundFont](https://github.com/schellingb/TinySoundFont), MIT licence.

## Licence

GPL-2.0, see [LICENSE](LICENSE).
