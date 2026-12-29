# Dark Reign Revival

A remaster-style fork of [DragDay7/DarkReign](https://github.com/DragDay7/DarkReign), the C++ reconstruction of *Dark Reign: The Future of War* and *Rise of the Shadowhand* (v1.4). DragDay7 made the engine this is built on. This fork adds a three-dimensional battlefield, a sharp, separately scaled interface, a full-window map editor and an experimental browser version.

You need your own copy of the game. No game files are included.

| Snow, with the camera turned | Desert |
| :---: | :---: |
| ![A battle on a snow map in three dimensions](images/revival-3d-snow.jpg) | ![A battle on a desert map in three dimensions](images/revival-3d-desert.jpg) |
| **Jungle** | **Map editor in 3D** |
| ![A battle on a jungle map in three dimensions](images/revival-3d-jungle.jpg) | ![The map editor showing a map in three dimensions](images/revival-3d-editor.jpg) |

These four show the 3D view with an optional model pack that is not included, see [The 3D view](#the-3d-view). The next four show the original artwork.

| In game | Mission select |
| :---: | :---: |
| ![The first mission at 1920x1080 with the scaled interface](images/revival-game.png) | ![The mission wheel filling a 1920x1080 window](images/revival-missions.png) |
| **Main menu** | **Map editor** |
| ![The main menu filling a 1920x1080 window](images/revival-menu.png) | ![The map editor filling a 1920x1080 window](images/revival-editor.png) |

## What this fork adds

- **A battlefield in three dimensions**, with real height, light and shadows, units and buildings as models, and a camera that turns and tilts. See [The 3D view](#the-3d-view).
- **Interface at window resolution:** the sidebar, text and buttons are drawn sharp at 1080p, 1440p and 4K. **Interface size** and **Map zoom** are separate settings under Settings, Display.
- **Full-window menus**, with the picture continued into the sides of a wide window.
- **Two new typefaces**, Revival Square and Revival Heading, redrawn by hand after the 1997 game's lettering. They are free to use elsewhere: [download the font pack](fonts/revival-fonts.zip) ([SIL Open Font License](fonts/OFL.txt)).
- **Map editor at window size**, with four zoom levels and several fixes.
- **An experimental browser version** for Chrome and Edge. See [ports/web](ports/web/README.md).
- **A Linux start script** that also works as a non-Steam game. See [ports/linux](ports/linux/README.md).
- **Optional higher-resolution art and movies**, which players can make from their own copy with the `tools/upscale_*.py` scripts. The results are made from the game's artwork, so please don't publish them.

Tested on Linux and in Chrome. The Windows and PortMaster versions have not been tested with these changes.

DragDay7's separate Enhanced Visuals preview is not part of this fork.

## The 3D view

Press `F4`, or use Settings, Display, **Battlefield**, to go through four looks while playing:

1. The original flat view.
2. A 3D map with the original units, buildings and trees standing on it as pictures.
3. Units and buildings as models, with trees and rocks as pictures.
4. Everything as models.

The mouse wheel zooms. In the two looks with models, hold the middle mouse button and move the mouse to turn and tilt the camera, or use `,` and `.` to turn and `Page Up` and `Page Down` to tilt. `/` puts it back. All of this works in the map editor too.

Explosions, fire, smoke and shots light up their surroundings, craters dent the ground, and snow, desert, jungle and alien maps each have their own light. The rules of the game are unchanged.

The 3D view needs files that are **not included**, because they are made from the game's artwork and designs. Without them the game keeps its flat view.

- `dark/upscaled/battle.hd`, higher-resolution pictures, is needed for all three 3D looks. Players can make it from their own copy with `tools/upscale_game_art.py`.
- `dark/upscaled/models.hd` is needed for the models. `tools/pack_models.py` packs models that you made yourself, and its help describes the format. Whatever has no model stays a picture.

The 3D view has been tried on Linux and in Chrome. Multiplayer has not been tested with it.

## Game Assets & Requirements

No commercial game assets, maps, audio, or original binaries are included in this repository. You need a legitimately owned copy of the official English **GOG v1.4** release of *Dark Reign + Expansion*.

- At startup, `dkreign-re` reads static data tables directly from the original `dkreign.exe` without executing it.
- Both official English GOG v1.4 executables (the packed original and GOG's updated executable) are supported.
- Running a standalone build requires `dkreign.exe`, `TACTICS.CFG`, `dark/`, `music/`, and optional `servers.dat` in the game directory (or `gamedata/` on Linux).

---

## Settings & Runtime Options

All user preferences are configured from **Game Settings** in the main menu and saved to `TACTICS.CFG`.

- **Display:** Choose **Resolution**, **Display Mode** (Windowed / Borderless / Fullscreen), **Screen**, **Interface size**, **Map zoom** (`1x`–`4x`), and **Scaling Filter** (**OFF**, **2xSaI**, **2xBRZ**, **HQ4x**).
  - **Interface size** and **Map zoom** are independent, and both can be automatic. Menus keep their 640×480 layout and are drawn at the window's resolution.
  - Pixel-art filters run on the GPU and apply only when upscaling (`2xBRZ` is omitted on PortMaster for performance).
  - Press `Alt+Enter` at any time to toggle borderless fullscreen.
  - CLI flags `--linear` and `--nearest` choose texture sampling when **Scaling Filter** is **OFF** (default: `--nearest`).
- **Gameplay:** Configure **Game Speed**, **Scroll Speed**, **Edge Scroll**, **Mouse Capture**, and **Run in Background**.
  - When **Mouse Capture** is enabled in windowed mode, middle-click temporarily releases the cursor; clicking inside the window recaptures it.
  - **Run in Background** keeps single-player matches running when the window loses focus (multiplayer always continues in the background to prevent disconnects).
- **Audio:** Independent **Sound Effects** and **Music** volume sliders.

## Building from Source

### Windows (x64)

**Prerequisites:** Desktop OpenGL 2.1+ driver, Python 3.11+, CMake 3.24+, Visual Studio 2022 (C++ tools & Windows SDK, or Ninja), and an owned GOG v1.4 installation.

```powershell
# Stage assets into runtime/future-of-war (original install is untouched) and build
py -3 -B tools/project.py setup --install 'C:\Games\Dark Reign' --target darkreign --parallel 1

# Run the reconstructed executable
py -3 -B tools/project.py run --mode native
```

To build a standalone release package in `artifacts/dist/darkreign/` (`dkreign-re.exe`, `README-RUN.txt`, `SHA256SUMS.txt`):

```powershell
py -3 -B tools/project.py package
```

### Linux (x86_64 & ARM64)

**Prerequisites:** OpenGL ES 2.0 driver, CMake 3.24+, Python 3.11+, and an owned GOG v1.4 installation.

Install build dependencies (Debian / Ubuntu):

```sh
sudo apt install build-essential cmake ninja-build pkg-config python3 git curl libsdl2-dev libsdl2-mixer-dev
```

Fetch pinned dependencies and build:

```sh
python3 -B tools/project.py deps
cmake -S . -B artifacts/build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build artifacts/build-linux --parallel
```

Stage game assets into `artifacts/build-linux/gamedata/` (either copy `dkreign.exe`, `TACTICS.CFG`, `dark/`, `music/`, and optional `servers.dat` manually, or use the staging helper) and run:

```sh
python3 -B ports/portmaster/stage_gog.py /path/to/gog-dark-reign artifacts/build-linux/gamedata
cd artifacts/build-linux
./dkreign-re
```

### PortMaster (ARM64 Handhelds)

Cross-compilation, packaging, and device documentation live in:

- [ports/portmaster/package/BUILD.md](ports/portmaster/package/BUILD.md)
- [ports/portmaster/README.md](ports/portmaster/README.md)

---

## Testing & Verification

**Windows:**

```powershell
ctest --test-dir artifacts/build -C Release --output-on-failure
py -3 -B -m unittest discover -s tests
```

**Linux:**

```sh
ctest --test-dir artifacts/build-linux --output-on-failure
```

For multiplayer diagnostics and the verified cross-platform matrix, see [docs/multiplayer-verification.md](docs/multiplayer-verification.md).

---

## Contributing

[CONTRIBUTING.md](CONTRIBUTING.md) holds the original project's rules. Fixes that also apply to the original belong in [DragDay7/DarkReign](https://github.com/DragDay7/DarkReign).

## Credits

- **DragDay7** — creator of the engine reconstruction that this fork is built on.
- **[wickatz](https://github.com/wickatz)** — direction and testing of this fork.
- **Claude** (Anthropic) — wrote the changes in this fork, under wickatz's direction.
- Third-party parts, including stb_image, dav1d, Real-ESRGAN and RIFE — see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- Original *Dark Reign: The Future of War* created by Auran and published by Activision.

> The original project and this fork were both developed with AI assistance.

## License & Legal Notice

The reconstruction code, build system, tests, and tooling in this repository are licensed under the **GNU General Public License v3.0 or later** (`GPL-3.0-or-later`); see [LICENSE](LICENSE). Third-party notices (including vendored `zlib 1.0.4`) are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

*Dark Reign: The Future of War* is a trademark of its respective owners (Activision / Auran). This is an independent preservation and reimplementation project and is not affiliated with or endorsed by Activision or Auran. No commercial game assets, maps, audio, middleware DLLs, original binaries, or extracted binary data tables are distributed in this repository; a legitimately owned copy of the official GOG Dark Reign v1.4 release is required.
