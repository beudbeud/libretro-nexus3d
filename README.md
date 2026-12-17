# libretro-nexus3d

A standalone libretro core for the Examu **Nexus 3D** arcade board, built from a
subset of MAME 0.289. It runs **Arcana Heart** (`acheart`) and **Arcana Heart Full**
(`acheartf`), the only two known games on this board.

It runs on Linux x86-64 and aarch64 (GL 3.3 or GLES 3.0).

## Status

| Part | State |
|---|---|
| `acheartf` | Playable from boot to the end of a match |
| `acheart` | Playable, less tested than `acheartf` |
| Video | Hardware renderer (GL 3.3 / GLES 3.0), software fallback |
| Sound effects and voices | Emulated (QS1000 #1) |
| Music | Emulated with the optional ROMs, or played through a General MIDI SoundFont |
| Save states | Supported |

Known issues:

- The per-note filter and the vibrato of the QS1000 are not emulated, so the music does not
  sound exactly like the arcade board.

Speed on a Raspberry Pi 5 with the hardware renderer: about 245 fps on average, 100 at the
lowest (the game runs at 60).

## ROMs

Use the MAME 0.289 sets. **The files must be named `acheart.zip` and `acheartf.zip`**:
the core recognises the game by the zip name.

### Music

The board plays its music on a second QS1000, whose internal program has not been dumped.
The core offers two options:

1. **Emulated (closest to the board).** Other QS1000 games carry a compatible MIDI player
   and the same instrument ROM. Take them from a set such as `hidnctch` (`hc_u107.bin` and
   `qs1001a.u96`), rename them as below and add them to the game's zip:

   | File in the zip | Size | CRC32 |
   |---|---|---|
   | `qs1000_midi.u107` | 32768 | `afd5263d` |
   | `qs1001a` | 524288 | `d13c6407` |

2. **SoundFont (approximation).** If either ROM is missing, or if the `n3d_music` option
   is set to `SoundFont`, the core plays the same MIDI stream through [TinySoundFont](https://github.com/schellingb/TinySoundFont).
   Put any General MIDI SoundFont at:

   ```
   <libretro system directory>/nexus3d/gm.sf2
   ```

   The music then plays the right notes, but not with the arcade board's sound. TimGM6mb
   and GeneralUser GS have been tested; the music level is set for TimGM6mb.

If neither is available, the game runs without music.

## Controls

| RetroPad | Cabinet |
|---|---|
| D-pad | Joystick |
| B, A, Y, X | Buttons 1, 2, 3, 4 |
| Start | Start |
| Select | Coin |
| R3 (player 1) | Test |
| L3 (player 1) | Service |

### Service menu

Press Test (R3) to open it. Move with the joystick, press button 1 to edit a value (it
turns yellow), change it with the joystick and press button 1 again. The menu sets free
play, difficulty, round time and the music and effects volumes. After "SAVE & EXIT" the
game asks for a power cycle: close the game and start it again. The settings are kept.
The clock follows the host's; setting it in the menu has no effect.

## Core options

| Option | Values | Effect |
|---|---|---|
| `n3d_renderer` | `hardware` (default), `software` | Video renderer. Takes effect after a restart. |
| `n3d_music` | `Emulated` (default), `SoundFont` | Music source, if both are installed. Can be changed during the game. |

## Build

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j
```

The core is built at `build-release/libretro/nexus3d_libretro.so`. It needs a C++20
compiler, CMake 3.20 or later, zlib and zstd.

## Test harness

`test/test_nexus3d` runs the core without a frontend. It prints a frame hash, the audio
level and the fps every 60 frames. Set `N3D_SAVEDIR` to a new empty directory for each run
so that runs can be compared:

```sh
N3D_SAVEDIR=$(mktemp -d) build-release/test/test_nexus3d build-release/libretro/nexus3d_libretro.so acheartf.zip 3600
```

Useful environment variables:

| Variable | Effect |
|---|---|
| `N3D_RENDERER=software` | Use the software renderer, for frame hashes that can be compared between runs |
| `N3D_TEST_GL=1 N3D_TEST_READBACK=shots` | Use the GL renderer, and read frames back only for screenshots |
| `N3D_PRESS=<script>` | Scripted inputs (format in `test/test_nexus3d.c`) |
| `N3D_FRAMELOG=<file>` | Write the hash of every frame, to check the animation cadence |
| `N3D_SAVE_AT=<frame>`, `N3D_LOAD_AT=<frame>` | Save, then load, a state at these frames |
| `N3D_STATE=<file>` | Write that state to a file, or load it from there in another run |
| `N3D_WAV=<file>` | Write the audio to a WAV file |
| `N3D_SF2=<file>` | Use this SoundFont instead of the one in the system directory |
| `N3D_RTC=<YYYYMMDDhhmmss>` | Start date of the clock (fixed by default in the harness) |
| `N3D_ARMINTERP=1` | Use the ARM interpreter instead of the JIT |
| `N3D_ARMJIT_EXACT=1` | Run the JIT in exact mode |

## Credits

- [MAME](https://www.mamedev.org/), for the emulation this core is built from.
- [sljit](https://github.com/zherczeg/sljit), the JIT compiler used for the ARM920T.
- [TinySoundFont](https://github.com/schellingb/TinySoundFont), MIT licence.

## Licence

GPL-2.0, see [LICENSE](LICENSE).
