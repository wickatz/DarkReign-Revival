#pragma once

#include "render/video_display.h"

#include <cstdint>
#include <vector>

// The battlefield in three dimensions.
//
// The game still plays on its flat map. While this is active, the ground is drawn
// as a landscape with the map's own heights, seen by a tilted camera, and every
// sprite stands or lies on it, or has a model in its place. The game believes in a larger view that covers all
// the camera sees, so it keeps finding, sorting and uncovering things by itself.
//
// Units: a map pixel is 1/24 tile; heights are in map pixels too. Screen positions
// are window pixels from the top left corner of the battlefield.
namespace dk::models { struct Entry; }

namespace dk::view3d {

struct Point { double x{}, y{}; };
struct Spot { double x{}, y{}, scale = 1, depth{}; }; // scale: window pixels per map pixel there.
struct Size { int width{}, height{}; };

sdl_video::BattleView Look() noexcept; // What the player wants, as far as it is possible.
void SetLook(sdl_video::BattleView look) noexcept;
bool Wanted() noexcept;
void GiveUp() noexcept; // The graphics card can't show it.

// width, height: the battlefield on screen. scale: window pixels per map pixel at the
// normal zoom. Returns the size of the view the game has to keep up to date, in map pixels.
Size Configure(int width, int height, int scale);
void Disable();
bool Active() noexcept;

// ------------------------------------------------------------------- camera

// These return where the game's own large view goes: near the edges of the map the camera
// can move further than that.
// ScrollTo takes the corner a flat view of the same window would have, so that saved games
// and bookmarks mean the same in both.
void ScrollTo(int& x, int& y);
void ScrollBy(int& x, int& y);
void CentreOn(int& x, int& y); // x, y: a place on the map, then the view.
Point Corner() noexcept;       // For ScrollTo, later. Always on the map.
Point Centre() noexcept;       // What the camera looks at. Kept after Disable.
struct Room { bool left, right, up, down; };
Room Free() noexcept; // Where the camera can still move.
// steps: positive to come closer. The ground under (x, y) stays where it is.
void Zoom(double steps, double x, double y);
// Clockwise on the map, and away from straight down, in radians. Only with models: pictures have no other sides.
bool CanTurn() noexcept;
void Turn(double yaw, double tilt);
void Straighten(); // North is up again.
Point Turned(double x, double y) noexcept; // A direction on the map as the camera sees it: right and down.
void SetZoom(double zoom); // 1 is the normal one.
void TerrainChanged() noexcept;
void NewMap() noexcept;

Spot Project(double map_x, double map_y);             // A place on the ground.
Spot Project(double map_x, double map_y, double height);
Spot ProjectFoot(double map_x, double map_y);         // The same, but where what flies there is.
Point Unproject(double x, double y);                  // The ground under a place on screen.
double Height(double map_x, double map_y);
bool Sees(double map_x, double map_y);
void Outline(Point (&corners)[4]); // The part of the map in view, clockwise from the top left.

// -------------------------------------------------------------------- scene

struct Vertex { float x, y, z, u, v, fog_u, fog_v; }; // Position in clip space.
enum class Paint : std::uint8_t {
    Picture, // Colour with coverage.
    Light,   // Multiplies what is there by twice its value.
    Ripple,  // Shows what is there from somewhere else. Red and green: how far, blue: light.
};
struct Batch { Paint paint; bool lies; int page, first, count; };
struct Patch { int page, x, y, width, height; std::vector<std::uint32_t> pixels; };
constexpr int page_side = 2048, shadow_side = 2048;
constexpr float ripple_step = 3; // Values per map pixel in a ripple, around 128.

// A model in the scene.
struct Instance {
    int model{};
    float matrix[12]{};   // Three rows, from the model to tiles (x, y, height).
    std::size_t pose{};   // Where its parts start in Scene::poses.
    float team[3]{};      // The player's colour.
    float tint[12]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}; // Three rows, for the finished colour.
    float opacity = 1;
    bool nature{};        // One of many trees or rocks.
    bool seen{};          // False when only its shadow is in the picture.
    float cut{}, burn{};  // See models::State.
};

// A small soft picture that faces the camera or lies on the ground: part of a cloud, a flame, a spark.
struct Puff {
    float x{}, y{}, z{}, size{}, turn{}; // In tiles.
    float along[3]{};  // Half of a streak. All zero when it is round.
    int picture{};     // Of effects3d::Sheet.
    bool flat{};
    float heat{}, fade{}; // How much it glows, and how much of its edge is gone.
    float color[4]{};  // Of its smoke, with coverage.
    float light[3]{};  // Of its glow.
};
struct PuffVertex { float x, y, z, u, v, heat, fade, c, s, color[4], light[3]; };
struct Lamp { float x{}, y{}, z{}, reach{}, color[3]{}; }; // Shines on what is around it.
constexpr int max_lamps = 8;
// The light of a landscape, as red, green and blue.
struct Air {
    float sunshine[3]{1.28F, 1.17F, 1.02F};
    float sky[3]{0.27F, 0.31F, 0.38F}, earth[3]{0.15F, 0.12F, 0.10F}; // What comes from above and below without the sun.
    float haze[4]{}; // Far away. The last is how much.
};

struct Scene {
    std::uint64_t serial{}; // Zero while there is nothing to show.
    int width{}, height{};
    float matrix[16]{};     // From tiles (x, y, height) to clip space.
    int left{}, top{}, right{}, bottom{}; // The tiles that are drawn.
    float fog_x{}, fog_y{}, fog_w{}, fog_h{}; // The place of the fog on the map, in tiles.
    int fog_width{}, fog_height{};
    float ripple_scale{}, turn[2]{1, 0};
    std::vector<std::uint8_t> fog;
    std::vector<Vertex> vertices;
    std::vector<Batch> batches;
    bool models{};
    float light[16]{};      // From tiles to the picture that the sun sees.
    float sun[3]{};         // Towards it.
    float sun_here[3]{};    // The same as the camera sees it: right, up and nearer.
    float eye[3]{}, far{1}; // And how far it is from what it looks at.
    Air air;
    float drift[4]{};       // Of clouds and waves.
    std::vector<Instance> instances;
    std::vector<float> poses;
    std::vector<Puff> puffs;
    std::vector<PuffVertex> puff_corners; // Four for each, the farthest first.
    std::vector<Lamp> lamps;
    std::vector<int> expected; // Models that may soon be seen.
};

// The ground as a grid of heights in tiles, `subdivisions` steps to the tile.
constexpr int subdivisions = 4;
struct Terrain {
    int version{}, columns{}, rows{};
    std::vector<float> heights;
    std::vector<std::uint8_t> water; // For each corner of a tile, 255 where it is.
    struct Area { int left, top, right, bottom; }; // In steps, with both ends.
    std::vector<Area> changed; // Since the last upload, without a new version.
};

void BeginScene();  // At the start of the game's drawing.
void FinishScene(); // Everything on the ground is drawn.
void Commit();      // Show the finished scene from now on.
const Scene& Current() noexcept;
Terrain& Ground() noexcept;
std::vector<Patch>& Patches() noexcept; // Pictures for the pages, until they are uploaded.

// Where the next sprites belong. x, y: their footing, in the pixels of the game's view.
void Expect(std::vector<int>&& models); // What is on the map, in view or not.
struct Dent { int x, y, size; }; // A crater, in map pixels.
void SetDents(std::vector<Dent>&& dents); // All there are.
void Stand(int x, int y);
void Lie();

struct Slot { int page = -1, x{}, y{}, width{}, height{}; };
// Empty when the pages are full; they are then cleared for the next frame.
Slot AddPicture(int width, int height, std::vector<std::uint32_t>&& pixels);
std::uint32_t PageGeneration() noexcept; // Changes when every slot becomes invalid.
void ForgetPictures();
// left, top, width, height: in the game's view. angle and step only for turned pictures.
void Draw(Paint paint, const Slot& slot, double left, double top, double width, double height);
// Lies on the ground, with its own place in the picture for each corner: top left, top right, bottom left.
void DrawTurned(Paint paint, const Slot& slot, double left, double top, double width, double height, const Point (&corners)[3]);

// A sprite that has a model.
struct Figure {
    const void* key{}; // Tells it apart from others like it, from frame to frame.
    const models::Entry* entry{};
    int frame{};
    double heading{};  // Anticlockwise from the right, in radians.
    double x{}, y{};   // The middle, in the game's view.
    Instance look;     // Its colours.
};
bool ShowsModels();
bool ShowsNature(); // Also those of trees and rocks.
void Place(const Figure& figure);
void Touch(double left, double top, double width, double height); // The mouse finds it here, for Pick.
bool Modelled(int map_x, int map_y); // A model with its own shadow stood here a moment ago.
// Where on the models or the ground a place on the flat map is. attached: it belongs to a model.
struct Place3 { double x{}, y{}, z{}; };
Place3 Locate(double map_x, double map_y, bool attached);
double Lift(double map_x, double map_y); // How high what is there flies, in tiles.
void SetFog(int width, int height, const std::vector<std::uint8_t>& fog);

// The sprite standing at a place on screen, as the place on the flat map its picture would be.
bool Pick(double x, double y, int index, Point& place);

} // namespace dk::view3d
