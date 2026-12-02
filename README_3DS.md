# Mega Man X4 — Nintendo 3DS Port

A native Nintendo 3DS port of the [sozud/mmx4](https://github.com/sozud/mmx4) decompilation of *Mega Man X4* (PlayStation, 1997), built on devkitARM, `libctru`, and a custom 3DS platform backend for Psy-Z.

> **Note:** This repository does **not** include any game assets. You must supply your own PlayStation disc image (`.cue` + `.bin`).

## Installation (Real 3DS / Citra / Azahar)

1. Copy `mmx4_3ds.3dsx` to your SD card at:
   ```
   sdmc:/3ds/mmx4/mmx4_3ds.3dsx
   ```
2. Copy your PlayStation *Mega Man X4* disc image (`.cue` and `.bin`) to:
   ```
   sdmc:/3ds/mmx4/mmx4.us.cue   # for US builds (or mmx4.jp.cue / mmx4.eu.cue, or mmx4.cue)
   ```
3. For audio on real hardware, ensure you have dumped your 3DS DSP firmware (`sdmc:/3ds/dspfirm.cdc`, e.g., via DSP1 or Luma3DS Rosalina menu → Miscellaneous options → Dump DSP firmware). Without `dspfirm.cdc`, the game will still run silently.
4. Launch **Mega Man X4** from the Homebrew Launcher!

Memory card saves are stored automatically in `sdmc:/3ds/mmx4/memcards/`.

## Controls

| 3DS Input | PlayStation Action |
|---|---|
| D-Pad / Circle Pad | Move |
| `B` | Cross (Jump) |
| `Y` | Square (Buster / Z-Saber) |
| `A` | Circle (Dash) |
| `X` | Triangle (Special / Giga Attack) |
| `L` / `R` | L1 / R1 (Weapon Switch) |
| `ZL` / `ZR` (New 3DS) | L2 / R2 |
| `START` / `SELECT` | Start / Select |

### Hotkeys

- **`SELECT + R`**: Toggle between **1:1 Pixel-Perfect (320×240 centered)** and **Full Top Screen (400×240)**
- **`SELECT + START`** (or `HOME` menu): Exit cleanly to Homebrew Launcher

## Building from Source

Initialize the `tools/psyz` submodule:

```sh
git submodule update --init --depth=1 tools/psyz
```

Then run the build script (uses local `$DEVKITPRO` if installed, otherwise Docker `devkitpro/devkitarm:latest`):

```sh
./build_3ds.sh us   # or jp, or eu
```

Or invoke CMake directly with devkitPro installed:

```sh
cmake -S . -B build-3ds -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/3DS.cmake" \
  -DCMAKE_BUILD_TYPE=Release \
  -DMMX4_PC_VERSION=us
cmake --build build-3ds --parallel
```

The output `.3dsx` binary is generated at `build-3ds/mmx4_3ds.3dsx`.

## Architecture

All 3DS-specific code is isolated in `src/3ds/` and `cmake/psyz_3ds.cmake` (leaving the upstream `tools/psyz` submodule unmodified):

- `src/3ds/ctr_hal.c` / `ctr_hal.h`: `libctru` hardware abstraction (New 3DS 804MHz speedup, RGB565 top framebuffer, bottom console HUD, HID, NDSP 44.1kHz stereo audio thread).
- `src/3ds/psyz_3ds_gpu.c`: Psy-Z PlayStation GPU rasterizer (1024×512 VRAM, fast paths for 4bpp/8bpp raw sprites and solid fills, incremental triangle stepping) + 64K RGB555→RGB565 LUT column-major presenter for the 3DS top screen.
- `src/3ds/psyz_3ds_audio.c`: Psy-Z software SPU mixer bridged to 3DS NDSP.
- `src/3ds/psyz_3ds_input.c`: 3DS D-Pad/Circle Pad/buttons mapped to PS1 controller.
- `src/3ds/psyz_3ds_file.c`: FAT32-safe POSIX file/directory I/O for `sdmc:/`.
- `src/3ds/fibers_3ds.S`: ARMv6K hard-float cooperative fiber context switcher for MMX4's 4 game threads.
- `src/3ds/main_3ds.c`: Entry point, SD card disc lookup, and bottom-screen HUD.
