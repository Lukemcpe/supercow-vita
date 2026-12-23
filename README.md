# Supercow for PS Vita

PS Vita port wrapper for **Supercow** (originally by Nevosoft), built on top of the Marmalade `XE3U` loader from [shadowfight2-vita](https://github.com/franciscoclou/shadowfight2-vita).

> **Note:** This repository contains **no copyrighted game assets or binaries**. You must supply your own legally obtained Android Paid game files.

[1.0.4 changelog · Изменения в 1.0.4](CHANGELOG.md)

## Features

- Single universal VPK with **automatic PS Vita system language detection** (Russian / English)
- **FluxGL 1.1.0** with display-based frame pacing and a live **30 / 60 FPS toggle** via `SELECT`
- **D-pad menu navigation** with Cross to select, Circle to go back and Start to pause or resume
- **Trophies** in the main menu with D-pad navigation across all 13 awards
- **PS TV controller support** with DualShock 3 and 4 detection, reconnection and system pointer input
- **Automatic control visibility**. Use the pad or left stick to hide the movement and jump buttons. Tap the front screen to bring them back. The first touch works immediately.
- **Texture filtering override** (`default` / `linear` / `nearest`)
- Native **SceImeDialog** keyboard input
- OGG music streaming via `stb_vorbis` + `sceAudioOut` with a clean handoff from intro dialogue to map audio
- Automatic in-memory correction for the transition star in supported data packs
- Hardened input queue validation (`sc_queue_guard`) and allocator guards

## Requirements & Installation

Make sure `kubridge.skprx` is loaded and `libshacccg.suprx` is installed. When updating, keep your game files, saves and settings.

1. Install `Supercow.vpk` from the [Releases](https://github.com/Lukemcpe/supercow-vita/releases) page.
2. Copy your own Android **Paid** game files into `ux0:data/supercow/`.

   - `SupercowAndroidPaid.s3e`
   - `uploads.dz`
   - `music/*.ogg` (optional background music)

3. Launch **Supercow** from the LiveArea.

## Controls

| Input | Menu and map | Level |
| --- | --- | --- |
| D-pad | Select menu items and trophies. Move the cursor on the map. | Move left or right. Down looks down. |
| Left stick | Move the cursor | Move left or right |
| Cross (✕) | Start the selected level on the map. Confirm menu items or view trophy requirements. | Jump |
| Circle | Back | Back from pause or a dialog |
| Square | Open trophies from the main menu | Look down |
| Start | Resume from the pause menu | Pause |
| Right stick | Move the cursor | Move the cursor, including in dialogs and on pause |
| L / L1 | Select or drag | Select or drag with the cursor |
| R / R1 | Hold for precise movement | Hold for precise cursor movement |
| Triangle | Show the free cursor | Switch to menu controls |
| Select | Toggle 30 / 60 FPS | Toggle 30 / 60 FPS |

On the supported Paid build, press Cross on the map to start the selected level. Use a stick and L to select another location. In menus, the arrow marks the current selection. Move a stick for a free cursor, then use the D-pad to return to menu navigation.

Press Square or tap the Trophies button in the bottom right of the main menu. Left and Right cycle through trophies. Up and Down move between rows. Press Cross to view the requirements and Circle to return.

Touching the Vita screen hides the cursor. PS TV also supports the system touch pointer.

## Configuration

Edit `ux0:data/supercow/config.txt` and restart the game. The loader creates this file on first launch. Missing keys use the defaults below.

| Key | Values | Default | Description |
| --- | --- | --- | --- |
| `language` | `auto`, `en`, `ru` | `auto` | System language auto-detection or forced language |
| `fps` or `target_fps` | `30`, `60` | `30` | Starting frame rate (can be toggled live with `SELECT`) |
| `vfp_math` | `0`, `1` | `1` | Use hardware float operations in the recognized Paid image. Set to 0 to keep its original helpers. |
| `interpolation` | `0`, `1` | `1` | Preserve fractional time when rendering movement between simulation updates. |
| `fire_particles` | `25`, `50`, `75`, `100` | `50` | Fire particle density as a percentage of the original. |
| `archive_cache_mb` | `0`, `4`, `8` | `8` | Maximum RAM cache for `uploads.dz` in MiB. Zero disables it. |
| `filter` | `default`, `linear`, `nearest` | `default` | Texture filtering override (`default` keeps the game's own setting) |
| `auto_controls` | `0`, `1` | `1` | Follow physical buttons, left stick and real front touch. Select only toggles FPS. |
| `hide_arrows` | `0`, `1` | `0` | Initial visibility (1 hides controls). With `auto_controls = 0` it stays fixed. |

A sample `config.txt` for 60 FPS follows.

```ini
language = auto
target_fps = 60
filter = default
auto_controls = 1
hide_arrows = 0
```

Existing configs default to automatic switching. A simultaneous new touch and button press gives priority to touch. In a debug build, search for `SC_HUD` in `debug.log` to see the input mode, TGA sources and matched texture IDs.

The analog stick deadzone (0–127, default `40`) can be tuned in `ux0:data/supercow/controls.txt` via the `joystick` line.

## Building from Source

Install [VitaSDK](https://vitasdk.org/), CMake, Git, Make and the libraries listed in [the build file](CMakeLists.txt), including vitaShaRK, SceShaccCgExt, math-neon, kubridge, zlib and liblzma. The first build clones [FluxGL 1.1.0](https://github.com/rivalzigzack/FluxGL/tree/61c04eb3394a8e4eaf380edb7c9231892269553b) into `build-flux-deps/FluxGL`. Both builds link that local archive and use the CACHED profile. FluxGL retains the names `vitaGL.h` and `libvitaGL.a` for compatibility.

```bash
bash scripts/build_both.sh
```

The script writes `Supercow.vpk` and `Supercow_debug.vpk` to `build-out/`. On WSL, if the Windows Downloads folder matches your Linux username, it uses `Downloads/supercow_vita_out/` instead. Set `SC_OUT` to override the output directory.

For Docker, run `bash scripts/build.sh release` or `bash scripts/package_release.sh 1.0.4`. The packaging script keeps the unstripped executable in a separate symbols directory. Only distribute the release files.

### Diagnostics

Both VPKs use the same title ID. The release build leaves `ux0:data/supercow/debug.log` untouched. The debug build starts a fresh log on launch. To enable UDP output for debugging, run `SF_LOG_UDP=ON bash scripts/build_both.sh`.

Compare several ten-second `SC_PACE` samples on the same route and FPS setting after the shader cache warms up. The log reports main-loop times in microseconds. `late` counts frames that span more refreshes than the target. `pre_swap_p95` measures time before the buffer swap and final wait. `SC_FLUX` reports skipped texture and program changes and sprite batches. Use `SC_MENU` and `SC_INPUT` to diagnose controller issues.

## Credits & Licenses

- [shadowfight2-vita](https://github.com/franciscoclou/shadowfight2-vita) by Francisco Lourenço provides the loader base (MIT).
- [FluxGL](https://github.com/rivalzigzack/FluxGL) by RivalZigZack builds on [vitaGL](https://github.com/Rinnegatamante/vitaGL) by Rinnegatamante and contributors. See the [credits](https://github.com/rivalzigzack/FluxGL/blob/v1.1.0/CREDITS.md) and [license](https://github.com/rivalzigzack/FluxGL/blob/v1.1.0/COPYING.LESSER).
- [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) by Rinnegatamante provides shader compilation.
- Audio decoding uses `stb_vorbis` (public domain or MIT).
- See [library notices](licenses/README.txt) for additional details.
- Supercow © Nevosoft
