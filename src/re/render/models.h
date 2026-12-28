#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// Optional models that take the place of sprites in the three-dimensional view.
//
// They are in <game data>/upscaled/models.hd, written by tools/pack_models.py.
// Sprites without a model stay pictures.
namespace dk::models {

// One unit is a tile. x is east, y is north and z is up; a model faces south.
struct Vertex { float x, y, z, u, v, part; };

// How a model looks in one state of its sprite.
struct State {
    float cut;  // Height above which nothing is built yet, or a large number.
    float burn; // From 0 to 1.
};

constexpr int max_parts = 16;

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;
    int parts{};
    std::vector<float> poses;   // Three rows of four for each part, for each pose.
    std::vector<State> states;  // One for each pose.
};

struct Model {
    std::uint64_t mesh{}, color{}, surface{}, normal{}; // Where they are in the pack.
    float radius{};
};

enum class Role : std::uint32_t {
    Nothing,  // The sprite is part of another one's model.
    Body,
    Attached, // Turns by itself on the body before it.
    Scenery,  // Stands turned any way.
};

struct Entry {
    Role role{};
    int model{};
    float anchor_x{}, anchor_y{}; // The middle of the model in the sprite, in its pixels.
    bool follows{};               // Leans with the ground.
    bool steps{};                 // Goes from pose to pose at once, for what spins.
    float deck[3]{};              // Of a bridge: half its size across and down the map, and how high its deck is.
    bool nature{};                // Trees, rocks and the like, which can stay pictures by themselves.
    bool north{};                 // The bridge is crossed from north to south, not from west to east.
    std::uint32_t still_from{};   // From this frame on the sprite is drawn in one heading only,
    float still_heading{};        // in degrees anticlockwise from east.
    float lift{};                 // How high it flies over the ground.
    float mount[2]{};             // Where the next part turns: how far to the front, and how high.
    std::string terrain;          // The only kind of map it is for, or empty for all others.
    std::vector<std::uint8_t> poses; // For each frame. 255: nothing is shown.
};

bool Available();
// The sprite's file name, and the kind of map, such as SNOW. Null without a model.
const Entry* Find(std::string_view sprite, std::string_view terrain);
int Count();
const Model& Get(int model);
const Mesh* Shape(int model); // Kept. Null when it can't be read.

// Colours; surface: team colour, roughness and metal; normals in the model's own directions.
struct Skin {
    int width{}, height{}; // 0 when it can't be read.
    std::vector<std::uint8_t> rgb;
};
using Skins = std::array<Skin, 3>;
// Unpacking a model's skins takes long enough to notice, so it happens beside the game. Null until
// they are there, unless it may wait. They are handed out once.
std::unique_ptr<Skins> TakeSkins(int model, bool wait);

} // namespace dk::models
