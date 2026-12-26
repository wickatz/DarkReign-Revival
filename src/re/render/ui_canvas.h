#pragma once

#include <cstdint>

#include "core/dk_structs.h"

// A full-resolution copy of the in-game interface.
//
// The game lays out and draws its interface on a small logical frame. While the
// canvas is active every drawing call aimed at that frame is repeated here at the
// window's own resolution: lines and boxes are redrawn, artwork is upscaled with
// smooth edges, and text uses an outline typeface. The battlefield is drawn to a
// frame of its own, so its zoom does not depend on the interface size.
namespace dk::ui_canvas {

// width/height: window pixels. frame_w/frame_h: logical interface frame.
// map_scale: window pixels per battlefield pixel.
bool Configure(int width, int height, int frame_w, int frame_h, int map_scale, bool smooth_map);
void Disable();
bool Active() noexcept;
int Width() noexcept;
int Height() noexcept;
const std::uint8_t* Pixels() noexcept;
void Clear();

// The battlefield frame keeps the original margins (32 rows above, 192 columns
// to the right), so its layout is computed like the interface's.
int MapFrameWidth() noexcept;
int MapFrameHeight() noexcept;
int MapX(int interface_x) noexcept;
int MapY(int interface_y) noexcept;

TILE_BITMAP Frame() noexcept;    // The finished picture.
TILE_BITMAP MapFrame() noexcept; // The battlefield alone.

void BeginMap();        // Draw the battlefield: terrain, units, fog.
void BeginMapOverlay(); // Copy it to the canvas, then draw markers and labels over it.
void EndMap();          // Back to the interface frame.

int OpaqueBlack(); // A black that is not colour 0.
bool Mirrors(const TILE_BITMAP* target) noexcept;

// Stops mirroring while a call that has its own full-resolution version runs.
struct Suspend {
    Suspend() noexcept;
    ~Suspend();
    Suspend(const Suspend&) = delete;
    Suspend& operator=(const Suspend&) = delete;
};

using Clip = GRAPH_CLIP_RECT;
void Box(const Clip* clip, int x, int y, int width, int height, int color);
void Line(const Clip* clip, int x1, int y1, int x2, int y2, int color);
void Circle(const Clip* clip, int x, int y, int radius, int color);
void Remap(const Clip* clip, int x, int y, int width, int height, const std::uint8_t* colors);
void RemapTriangle(const Clip* clip, int x, int y, int width, int height, const std::uint8_t* colors);
void Radar(const Clip* clip, int x, int y, const TILE_BITMAP* source, int width, int height, const std::uint8_t* table);
// keyed: colour 0 is transparent. colors: optional 256-entry remap.
void Blit(const Clip* clip, int x, int y, const TILE_BITMAP* source, int sx, int sy, int width, int height,
          bool keyed, const std::uint8_t* colors);
// Text in one of the Latin sheet fonts; false when the slot has no outline version.
bool Text(const Clip* clip, int x, int y, const char* string, int length, int width, int slot, const std::uint8_t* colors);

// Capitals that fill the given box, one colour per row, over an engraved edge.
void Label(int x, int y, int width, int height, const char* string, const std::uint8_t* rows, int shade);

void DrawCursor(int x, int y, double fraction_x, double fraction_y, const TILE_BITMAP* cursor);
void RestoreCursor();

} // namespace dk::ui_canvas
