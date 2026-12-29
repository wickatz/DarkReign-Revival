# Dark Reign for Linux (64-bit)

This is the rebuilt game engine. It has no game files in it: you need your own copy of Dark Reign v1.4 with its expansion, such as the GOG release, unpacked in a folder with `DKREIGN.EXE`, `TACTICS.CFG`, `dark` and `music`.

## Start

1. Install the two libraries it uses. On Debian and Ubuntu: `sudo apt install libsdl2-2.0-0 libsdl2-mixer-2.0-0`
2. If you built the game from source, copy `dark-reign.sh` into the build folder, beside `dkreign-re`.
3. Run `./dark-reign.sh`. The first time, it looks for the game folder near this one, or asks for it.

To use another game folder: `./dark-reign.sh --game "/path/to/the/folder"`

It needs glibc 2.38 or newer (Debian 13, Ubuntu 24.04 or later).

## Good to know

- Higher-resolution pictures and movies are optional. Players can make them from their own copy with `tools/upscale_*.py`; they go in `dark/upscaled` in the game folder.
- With the higher-resolution pictures the battlefield is shown in three dimensions. The mouse wheel zooms. F4 goes through the four looks: the original flat view, a 3D map with the original pictures on it, the same with models for units and buildings but not for trees and rocks, and models for everything. Settings, Display, Battlefield does the same. In the two looks with models, hold the middle mouse button and move the mouse to turn and tilt the camera, or use the comma and period keys to turn and Page Up and Page Down to tilt; the slash key puts it back. All of this works in the map editor too.
- Models are optional too. They are in `dark/upscaled/models.hd`, which `tools/pack_models.py` writes; its help tells what it needs. Whatever has no model stays a picture.
- Saved games are in `save` and settings in `conf`, both in this folder.
- Maps made in the Construction Kit are saved in the game folder, under `dark/scenario`.
- The game fills the screen at first. Change that under Settings, Display.

## Steam

In Steam: Games, Add a Non-Steam Game to My Library, Browse, then choose `dark-reign.sh`. If it is not listed, set the file type to All Files. Do not turn on Proton for it.

## Licence

GPL-3.0-or-later, see `LICENSE`. Based on [DragDay7/DarkReign](https://github.com/DragDay7/DarkReign). Other parts: `THIRD_PARTY_NOTICES.md`.
