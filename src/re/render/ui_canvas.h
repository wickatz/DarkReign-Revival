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
// map_scale: window pixels per battlefield pixel. A shrink of 2 or more divides
// it, to see more of the map than its original pixels allow.
// full_color: also keep Colors(), and show the battlefield from hd_battle in it.
struct MapScale {
    int scale = 1, shrink = 1;
    bool editor = false; // Use hd_battle at the original size too, and the menus' typefaces.
    int plain = 0; // For the editor in three dimensions, which has a zoom of its own.
    bool operator==(const MapScale&) const = default;
};
// The scale `zoom` steps out from `scale`, counting from 1.
constexpr MapScale ZoomedOut(int scale, int zoom) noexcept {
    for (int step = 1; step < zoom; ++step) {
        if (scale > 1) scale = scale > 2 ? (scale + 1) / 2 : 1;
        else return {1, zoom - step + 1, true};
    }
    return {scale, 1, true};
}
bool Configure(int width, int height, int frame_w, int frame_h, MapScale map_scale, bool smooth_map, bool full_color);
// Menus keep their 640x480 layout, enlarged and centred. The margins continue
// the background picture.
bool ConfigureMenu(int width, int height);
void Disable();
bool Active() noexcept;
bool Menu() noexcept;
bool Editor() noexcept;
double ScaleX() noexcept; // Window pixels per interface pixel.
double ScaleY() noexcept;
int Width() noexcept;
int Height() noexcept;
const std::uint8_t* Pixels() noexcept;
// 0xAARRGGBB for every pixel that has a better colour than its palette entry, or
// zero. Null without full colour.
const std::uint32_t* Colors() noexcept;
void Clear();
void ClearToBlack(); // Colour 0 is not black in every movie.

// The battlefield frame keeps the original margins (32 rows above, 192 columns
// to the right), so its layout is computed like the interface's.
double MapPixel() noexcept; // Battlefield pixels per interface pixel.
int MapFrameWidth() noexcept;
int MapFrameHeight() noexcept;
int MapX(int interface_x) noexcept;
int MapY(int interface_y) noexcept;

// With the battlefield in three dimensions these take the place of the above. The places on
// the map are in its own pixels, from its top left corner.
bool Scene() noexcept;
struct Area { int x{}, y{}, width{}, height{}; };
Area MapArea() noexcept; // The battlefield on the canvas.
PATH_POINT MapPoint(int interface_x, int interface_y);  // The ground under a place on screen.
PATH_POINT ScreenPoint(int map_x, int map_y);           // The other way round.
// The sprite standing at a place on screen, counting from the front: where that would be on the flat map.
bool PickSprite(int interface_x, int interface_y, int index, PATH_POINT& place);
void Zoom(double steps, int interface_x, int interface_y);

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

// Without one, whatever is drawn over a three-dimensional battlefield goes to the ground below it.
// This keeps it together, upright, with its foot at a place in the battlefield frame.
struct Anchor {
    explicit Anchor(PATH_POINT foot) noexcept;
    ~Anchor();
    Anchor(const Anchor&) = delete;
    Anchor& operator=(const Anchor&) = delete;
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
          bool keyed, const std::uint8_t* colors, int opacity = 255);
// Puts the high-resolution version of a sprite, if there is one, over the copy just drawn with Blit.
bool Sprite(const Clip* clip, int x, int y, const std::uint8_t* source, int width, int height,
            const std::uint8_t* colors, int effect, int opacity = 255);
// A font drawn on one sheet: `offsets` and `widths` are indexed by character.
struct SheetFont {
    const std::uint8_t* pixels;
    int width, height;
    std::uint16_t offsets[256], widths[256];

    template<class Font> explicit SheetFont(const Font& font) : pixels(font.pixels), width(font.width), height(font.height) {
        for (int i = 0; i < 256; ++i) {
            offsets[i] = static_cast<std::uint16_t>(font.offsets[i]);
            widths[i] = font.widths[i];
        }
    }
};
// False when the sheet has no outline version. shadowed: the sheet's darkest
// shade is a drop shadow. colors: optional 256-entry remap.
bool Text(const Clip* clip, int x, int y, const char* string, int length, int width, const SheetFont& font, bool shadowed,
          const std::uint8_t* colors);
// A whole picture or movie frame, scaled to the given place in a menu.
void Picture(const std::uint8_t* pixels, int source_width, int source_height, int x, int y, int width, int height, bool margins);
// The colours a menu is drawn for, whatever a fade is showing. RGB, `stride` bytes apart.
void SetPalette(const std::uint8_t* rgb, int stride);

// Capitals that fill the given box, one colour per row, over an engraved edge.
void Label(int x, int y, int width, int height, const char* string, const std::uint8_t* rows, int shade);

void DrawCursor(int x, int y, double fraction_x, double fraction_y, const TILE_BITMAP* cursor);
void RestoreCursor();

} // namespace dk::ui_canvas
