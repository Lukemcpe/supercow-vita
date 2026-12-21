# Supercow for PS Vita

PS Vita port wrapper for **Supercow** (originally by Nevosoft), built on top of the Marmalade `XE3U` loader from [shadowfight2-vita](https://github.com/franciscoclou/shadowfight2-vita).

> **Note:** This repository contains **no copyrighted game assets or binaries**. You must supply your own legally obtained Android Paid game files.

[Changelog in English and Russian](CHANGELOG.md)

## Features

- Single universal VPK with **automatic PS Vita system language detection** (Russian / English)
- **Live 30 / 60 FPS toggle** via `SELECT`
- **Analog stick & D-pad support**, plus **Circle (`O`)** and **D-pad Down** mapped to look-down
- **Menu and map cursor** with stick and D-pad navigation, drag support and a precision mode
- **PS TV controller support** with DualShock 3 and 4 detection, reconnection and system pointer input
- **Automatic control visibility**. Use the pad or left stick to hide the movement and jump buttons. Tap the front screen to bring them back. The first touch works immediately.
- **Texture filtering override** (`default` / `linear` / `nearest`)
- Native **SceImeDialog** keyboard input
- OGG music streaming via `stb_vorbis` + `sceAudioOut` with a clean handoff from intro dialogue to map audio
- Automatic in-memory correction for the transition star in supported data packs
- Hardened input queue validation (`sc_queue_guard`) and allocator guards

## Requirements & Installation

1. Install `Supercow.vpk` from the [Releases](https://github.com/Lukemcpe/supercow-vita/releases) page.
2. Copy your own Android **Paid** game files into `ux0:data/supercow/`.

   - `SupercowAndroidPaid.s3e`
   - `uploads.dz`
   - `music/*.ogg` (optional background music)

3. Launch **Supercow** from the LiveArea.

## Controls

| Input | Menu and map | Level |
| --- | --- | --- |
| Left stick or D-pad | Move the cursor | Move left or right. D-pad Down looks down. |
| Cross (✕) | Select or hold to drag | Jump |
| Circle | — | Look down |
| Start | — | Pause |
| Right stick | Move the cursor | Move the cursor, including in dialogs and on pause |
| L / L1 | Select or drag | Select or drag with the cursor |
| R / R1 | Hold for precise movement | Hold for precise cursor movement |
| Triangle | Switch to gameplay controls | Switch to menu controls |
| Select | Toggle 30 / 60 FPS | Toggle 30 / 60 FPS |

The game switches modes automatically. If a screen uses the wrong mode, press Triangle. A touch on the Vita screen hides the cursor. PS TV can also use the system touch pointer.

## Configuration (`ux0:data/supercow/config.txt`)

The config file is generated on first launch. Edit it and restart the game to apply changes.

| Key | Values | Default | Description |
| --- | --- | --- | --- |
| `language` | `auto`, `en`, `ru` | `auto` | System language auto-detection or forced language |
| `fps` or `target_fps` | `30`, `60` | `30` | Starting frame rate (can be toggled live with `SELECT`) |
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

Requires [VitaSDK](https://vitasdk.org/), `vitaGL`, and `vitaShaRK`.

Run the build script to create `Supercow.vpk` and `Supercow_debug.vpk`. Check the WSL output directory in the script before running it.

```bash
./scripts/build_both.sh
```

The release build leaves `ux0:data/supercow/debug.log` untouched. The debug build starts a new log on launch and sends diagnostics over UDP.

## Credits & Licenses

- Loader base: [shadowfight2-vita](https://github.com/franciscoclou/shadowfight2-vita) by Francisco Lourenço (**MIT License**)
- Graphics & shaders: [vitaGL](https://github.com/Rinnegatamante/vitaGL) and [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) by Rinnegatamante (**LGPL License**)
- Audio decoding: `stb_vorbis` (Public Domain / MIT)
- Supercow © Nevosoft
