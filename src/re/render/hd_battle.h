#pragma once

#include "core/dk_structs.h"

#include <cstdint>
#include <utility>
#include <vector>

// The battlefield in high resolution and full colour.
//
// The game keeps drawing its own 256-colour battlefield. While this is active,
// each step of that drawing is repeated here with artwork from upscaled/battle.hd:
// ground, sprites, shadows, distortions and fog. Positions are in pixels of the
// game's battlefield frame, whose first 32 rows lie under the top bar.
namespace dk::models { struct Entry; }

namespace dk::hd_battle {

bool Available(); // The player has the artwork.
// width, height: the visible battlefield in game pixels. scale: its zoom.
bool Configure(int width, int height, int scale);
// The same for view3d: ground and sprites are handed to it, and Pixels() stays empty.
bool ConfigureScene(int width, int height, int ground_scale, int sprite_scale);
void Disable();
bool Active() noexcept;
const std::uint32_t* Pixels() noexcept; // 0xAARRGGBB, width * scale by height * scale.

// The ground as a ring of tiles, for view3d: tile (x, y) is at the remainders of the ring's size.
struct Ground {
    const std::uint32_t* pixels{};
    int width{}, height{}, side{}; // side: pixels along a tile.
    unsigned version{};            // Changes with the size.
    std::vector<std::pair<int, int>> changed; // Columns and rows to upload.
};
Ground& GroundForUpload() noexcept;

void Forget(); // Artwork is about to be freed.

// True when the ground must be drawn afresh. Columns and rows are map cells.
bool BeginView(int columns, int rows);
// shades: light at 16 points, 8 pixels apart, in 256ths of a shade table step.
void DrawTile(int column, int row, std::uint32_t tile, const std::uint32_t (&shades)[16]);
void CopyGround(int x, int y, int from_x, int from_y, int width, int height);
// Softens the borders between tiles. x, y: how far the first tile is scrolled out of view.
void FinishGround(int x, int y, int width, int height);
void Black(int x, int y, int width, int height);

void Sprite(const SPRITE* sprite, int frame, int rotation, int x, int y, const std::uint8_t* colors, int effect);
// The same with a model in its place, for view3d. key: see view3d::Figure.
void Model(const void* key, const models::Entry& entry, const SPRITE* sprite, int frame, int rotation, int x, int y,
           const std::uint8_t* colors, int effect);
// A building that is being placed, see-through. It is part of the next picture.
void Preview(const models::Entry& entry, const SPRITE* sprite, int frame, int x, int y, const std::uint8_t* colors);
void PlacePreview(); // Before the scene is finished.
// map: for every pixel the place in a square of `stride` columns it shows, and a shade.
void Distort(const std::uint8_t* map, int x, int y, int side, int stride);
// texture: 256x256 shades. u and v are 16.16 positions in it for the pixel at (x, y).
void Swirl(const std::uint8_t* texture, int x, int y, int left, int top, int right, int bottom,
           std::uint32_t u, std::uint32_t v, std::uint32_t du, std::uint32_t dv);
void Fog(int x, int y, int pitch, int rows, const std::uint8_t* runs);
void FinishFog();

// A sprite in the interface, `width` by `height` window pixels. Null when there is no better version.
struct Icon { int width{}, height{}; std::vector<std::uint32_t> pixels; };
const Icon* FindIcon(const std::uint8_t* source, int source_width, int source_height, int width, int height,
                     const std::uint8_t* colors, int effect);

// How much a see-through sprite (effects 3 to 6) covers what is below it, from 0 to 255.
int Cover(int effect);

// What a table of palette remaps does to full colours.
struct Tint {
    float m[3][4]{};
    std::uint32_t operator()(std::uint32_t color) const;
};
const Tint& FindTint(const std::uint8_t* colors);

} // namespace dk::hd_battle
