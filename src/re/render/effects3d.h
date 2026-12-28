#pragma once

#include "render/view3d.h"

#include <cstdint>
#include <string_view>
#include <vector>

// Fire, smoke, shots and explosions for the three-dimensional view with models.
//
// The game shows them with sprites that change from frame to frame. Here a sprite only says what is
// happening and where. What is seen are many small soft pictures that move by themselves, glow, and
// throw light on what is around them. They never change the game.
namespace dk::effects3d {

struct Recipe;
// What to show in place of a sprite, by its file name. Null for all others.
const Recipe* Find(std::string_view sprite);
// How wide the crater of that name is, in map pixels, or zero.
int Crater(std::string_view sprite);

struct Sighting {
    const void* key{};    // Tells it apart from others, from frame to frame.
    const void* sprite{};
    int frame{};
    double heading{};     // Anticlockwise from east.
    double x{}, y{};      // On the map, in pixels.
    bool attached{};      // Part of a unit or building.
    bool shot{};          // Flies to a target:
    double to_x{}, to_y{};
};
void Show(const Recipe& recipe, const Sighting& sighting);

void DrawCrater(int size, double x, double y); // x, y: the middle, on the map.

// Moves everything on and adds it to the scene.
void Finish(view3d::Scene& scene, double seconds);
void Clear();

// Sixteen small pictures, four in a row: normal (red and green), unevenness and density.
constexpr int sheet_side = 512;
const std::vector<std::uint8_t>& Sheet();

} // namespace dk::effects3d
