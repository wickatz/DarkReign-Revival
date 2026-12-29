# Dark Reign in the browser (experimental)

The page holds no game files. You point it at your own copy, and the files stay on your computer.

## Build

Built with Emscripten 7.0.5:

```sh
python3 tools/project.py deps
emcmake cmake -S . -B artifacts/web -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS="-m64 -pthread -fwasm-exceptions" -DCMAKE_CXX_FLAGS="-m64 -pthread -fwasm-exceptions"
ninja -C artifacts/web darkreign
cp ports/web/index.html ports/web/serve.py artifacts/web/
```

`-DDARKREIGN_DAV1D_ROOT=FOLDER` adds the optional decoder for movies made by `tools/upscale_movies.py`. It needs dav1d 1.5.1 built for wasm64.

## Play

1. Run `python3 artifacts/web/serve.py`. Your browser opens the page. The page needs two special headers, which this small server sends, so it does not work when opened as a plain file.
2. Press **Choose game folder** and pick the folder with `DKREIGN.EXE` in it.

It needs a current version of Chrome or Edge. Saved games and maps are kept in that browser; clearing the site's data deletes them. Multiplayer is not available.

With the higher-resolution pictures installed, the battlefield is shown in three dimensions. The mouse wheel zooms, and F4 goes through the four looks: the original flat view, a 3D map with the original pictures on it, the same with models for units and buildings but not for trees and rocks, and models for everything. The models are in `dark/upscaled/models.hd`. In the two looks with models, hold the middle mouse button and move the mouse to turn and tilt the camera, or use the comma and period keys to turn and Page Up and Page Down to tilt; the slash key puts it back. All of this works in the map editor too.
