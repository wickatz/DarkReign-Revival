#include "render/view3d.h"

#include "core/dk_globals.h"
#include "core/line.h"
#include "render/effects3d.h"
#include "render/models.h"
#include "render/ui_canvas.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <functional>
#include <iterator>
#include <numbers>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace dk::view3d {
namespace {

constexpr double tile = 24, top_bar = 32;
constexpr double degree = std::numbers::pi / 180, usual_tilt = 37 * degree; // From straight down.
constexpr double least_tilt = 12 * degree, most_tilt = 56 * degree;
constexpr double field = 30 * std::numbers::pi / 180; // Of view, from top to bottom.
constexpr double step = 0.30 * tile;                  // Height of one step on the map.
constexpr double farthest = 0.75, closest = 2.5;      // Zoom.
constexpr double margin = 2.5 * tile;
constexpr double reach = 3 * tile, reach_beside_models = 0.8 * tile; // How far sprites come forward, so that slopes don't cut them.
constexpr int max_pages = 6;

// How the camera is turned now. Its right is (turn_c, turn_s) on the map, and down the screen is (-turn_s, turn_c).
double lean = std::sin(usual_tilt), rise = std::cos(usual_tilt), turn_c = 1, turn_s = 0;

Point to_camera(double x, double y) { return {x * turn_c + y * turn_s, y * turn_c - x * turn_s}; }
Point to_map(double x, double y) { return {x * turn_c - y * turn_s, x * turn_s + y * turn_c}; }

struct Ray { double x, y, z; };

struct Shelf { int page, y, height, x; };

struct Standing { float left, top, right, bottom; Point corner; double scale; };

// How a model was shown last, to move on from there.
struct Motion { double heading{}; std::vector<float> parts; std::uint64_t serial{}; };

struct Body { double x{}, y{}, lift{}, z{}, heading{}, radius{}; int model = -1; std::size_t pose{}; };

struct Base { bool set{}; double x{}, y{}, z{}, heading{}; const models::Entry* entry{}; double east[3]{}, south[3]{}, up[3]{}; };

struct Deck { double x, y, z, across, down, slope_x, slope_y; }; // In map pixels, except the slopes.

struct State {
    bool active{};
    int width{}, height{}, scale = 1;
    Size box{};
    Size flat{};      // What a flat view of the window shows, in map pixels.
    double reach{};   // From the middle of the game's view to the end of what the camera may see.
    double yaw{}, wanted_yaw{}, tilt = usual_tilt, wanted_tilt = usual_tilt; // Clockwise on the map, and from straight down.
    double focal{};   // Window pixels for a slope of one.
    Point target{};   // What the camera looks at.
    PATH_POINT view{-1, -1}; // The last view given to the game.
    double zoom = 1, wanted_zoom = 1;
    Point zoom_at{};
    double level{};   // Height of the ground around the target.
    bool terrain_changed = true, new_map = true;
    std::uint64_t terrain_key{};
    std::uint32_t frames{};
    Terrain terrain;
    std::vector<float> plain; // The same without craters.
    std::vector<Dent> dents;
    std::unordered_map<int, std::vector<float>> tops; // The highest places of each model, seen from above.
    std::vector<float> levels; // One for each tile corner, smoothed over a wide area.
    Scene building, current;
    bool finished{};
    std::uint64_t serial{};
    std::vector<Patch> patches;
    std::vector<Shelf> shelves;
    int pages{};
    std::uint32_t generation = 1;
    bool lies{};
    Point footing{};
    std::vector<Standing> standing, shown;
    std::vector<Body> bodies, bodies_shown;
    std::vector<int> expected;
    std::vector<Deck> decks, decks_shown;
    std::unordered_map<const void*, Motion> motions;
    std::chrono::steady_clock::time_point clock;
    double seconds{}; // Since the last scene.
    Base base;
};
State state;
sdl_video::BattleView wanted = sdl_video::BattleView::Models;
#ifdef _WIN32
bool possible = false; // Its presenter has no scene renderer.
#else
bool possible = true;
#endif
Point last_target{};
double last_zoom = 1, last_yaw = 0, last_tilt = usual_tilt;

double distance() { return state.focal / (state.scale * state.zoom); }

double map_w() { return map_width() * tile; }
double map_h() { return map_height() * tile; }

// How far the camera sees from its target over level ground.
struct Extent { double up, down, half_top, half_bottom; };
Extent extent(double zoom) {
    const double away = state.focal / (state.scale * zoom);
    const auto row = [&](double screen_y) { // Up is positive.
        const double slope = screen_y / state.focal;
        return away * slope / (rise - slope * lean); // Towards the top of the map.
    };
    const double up = row(state.height / 2.0), down = -row(-state.height / 2.0);
    const auto half = [&](double ahead) { return state.width / 2.0 * (away + ahead * lean) / state.focal; };
    return {up, down, half(up), half(-down)};
}

// The circle around all the camera sees: how far its middle is up from the target, and its size.
struct Round { double ahead, size; };
Round around(double zoom) {
    const auto seen = extent(zoom);
    const double ahead = std::clamp((seen.half_top * seen.half_top + seen.up * seen.up - seen.half_bottom * seen.half_bottom - seen.down * seen.down) /
                                    (2 * (seen.up + seen.down)), 0.0, seen.up);
    return {ahead, std::max(std::hypot(seen.half_top, seen.up - ahead), std::hypot(seen.half_bottom, seen.down + ahead))};
}

void aim(double yaw, double tilt) {
    lean = std::sin(tilt);
    rise = std::cos(tilt);
    turn_c = std::cos(yaw);
    turn_s = std::sin(yaw);
}

// A flat view over the land can only be had from close by, or the game would have to keep half the map up to date.
double lowest_view(double zoom) {
    const auto fits = [&](double tilt) { aim(state.yaw, tilt); return around(zoom).size <= state.reach + 1; };
    double low = usual_tilt, high = most_tilt;
    if (fits(high)) low = high;
    else for (int i = 0; i < 12; ++i) (fits((low + high) / 2) ? low : high) = (low + high) / 2;
    aim(state.yaw, state.tilt);
    return low;
}

double smooth(double t) { return t * t * (3 - 2 * t); }

int altitude(int x, int y) {
    const auto* cell = Line_GetElement(std::clamp(x, 0, map_width() - 1), std::clamp(y, 0, map_height() - 1), __FILE__, __LINE__);
    return cell->height_word >> 10U & 31U;
}

// How deep a crater is, at a distance in halves of its size.
double depth_of(const Dent& dent, double far) {
    const double deep = 0.10 + 0.30 * (dent.size - tile) / (3 * tile), rim = (far - 0.98) / 0.2;
    return (far < 1 ? deep * (far * far - 1) : 0) + 0.22 * deep * std::exp(-rim * rim);
}

// Puts the craters into the part of the ground given.
void press(const Terrain::Area& area) {
    auto& terrain = state.terrain;
    const int width = terrain.columns * subdivisions + 1;
    for (int j = area.top; j <= area.bottom; ++j)
        std::copy_n(state.plain.begin() + static_cast<std::ptrdiff_t>(j) * width + area.left, area.right - area.left + 1,
                    terrain.heights.begin() + static_cast<std::ptrdiff_t>(j) * width + area.left);
    for (const auto& dent : state.dents) {
        const double x = dent.x / tile * subdivisions, y = dent.y / tile * subdivisions, half = dent.size / 2.4 / tile * subdivisions, reach = half * 1.5;
        for (int j = std::max(area.top, static_cast<int>(std::ceil(y - reach))); j <= std::min<double>(area.bottom, y + reach); ++j)
            for (int i = std::max(area.left, static_cast<int>(std::ceil(x - reach))); i <= std::min<double>(area.right, x + reach); ++i)
                if (const double far = std::hypot(i - x, j - y) / half; far < 1.5)
                    terrain.heights[static_cast<std::size_t>(j) * width + i] += static_cast<float>(depth_of(dent, far));
    }
}

Terrain::Area whole_ground() { return {0, 0, state.terrain.columns * subdivisions, state.terrain.rows * subdivisions}; }

void refresh_terrain() {
    const int columns = map_width(), rows = map_height();
    if (columns <= 0 || rows <= 0) return;
    if (!state.terrain_changed && state.frames++ % (ui_canvas::Editor() ? 4 : 64)) return;
    state.terrain_changed = false;
    std::vector<int> heights;
    heights.reserve(static_cast<std::size_t>(columns + 1) * (rows + 1));
    std::uint64_t key = 14695981039346656037ULL ^ static_cast<unsigned>(columns);
    for (int y = 0; y <= rows; ++y)
        for (int x = 0; x <= columns; ++x) {
            heights.push_back(altitude(x, y));
            key = (key ^ static_cast<unsigned>(heights.back())) * 1099511628211ULL;
        }
    std::vector<std::uint8_t> water;
    water.reserve(heights.size());
    for (int y = 0; y <= rows; ++y)
        for (int x = 0; x <= columns; ++x) {
            const auto* cell = Line_GetElement(std::min(x, columns - 1), std::min(y, rows - 1), __FILE__, __LINE__);
            water.push_back((cell->height_word >> 5U & 31U) == 5 ? 255 : 0); // Where only ships and hovercraft go.
        }
    const bool sea_changed = water != state.terrain.water;
    if (sea_changed) state.terrain.water = std::move(water);
    if (key == state.terrain_key) {
        if (sea_changed) state.terrain.changed.push_back(whole_ground());
        return;
    }
    state.terrain_key = key;
    const auto at = [&](int x, int y) { return static_cast<double>(heights[static_cast<std::size_t>(y) * (columns + 1) + x]); };
    auto& out = state.terrain;
    const bool same = !std::exchange(state.new_map, false) && out.columns == columns && out.rows == rows && !state.plain.empty();
    const auto before = std::exchange(state.plain, {});
    out.columns = columns;
    out.rows = rows;
    out.heights.clear();
    out.heights.reserve(static_cast<std::size_t>(columns * subdivisions + 1) * (rows * subdivisions + 1));
    for (int j = 0; j <= rows * subdivisions; ++j) {
        const int y = std::min(j / subdivisions, rows - 1);
        const double v = smooth(static_cast<double>(j) / subdivisions - y);
        for (int i = 0; i <= columns * subdivisions; ++i) {
            const int x = std::min(i / subdivisions, columns - 1);
            const double u = smooth(static_cast<double>(i) / subdivisions - x);
            const double height = std::lerp(std::lerp(at(x, y), at(x + 1, y), u), std::lerp(at(x, y + 1), at(x + 1, y + 1), u), v);
            out.heights.push_back(static_cast<float>(height * step / tile));
        }
    }
    state.plain = out.heights;
    if (!state.dents.empty()) press(whole_ground());
    if (same) { // The map editor changed a part.
        const int width = columns * subdivisions + 1;
        Terrain::Area area{width, rows * subdivisions + 1, -1, -1};
        for (int j = 0; j <= rows * subdivisions; ++j)
            for (int i = 0; i < width; ++i)
                if (const auto at = static_cast<std::size_t>(j) * width + i; before[at] != state.plain[at])
                    area = {std::min(area.left, i), std::min(area.top, j), std::max(area.right, i), std::max(area.bottom, j)};
        if (area.right >= 0) out.changed.push_back(area);
    } else {
        ++out.version;
        out.changed.clear();
        effects3d::Clear();
    }
    // The camera follows the land slowly: the average over about 20 tiles, twice.
    std::vector<double> soft(heights.begin(), heights.end());
    constexpr int radius = 10;
    for (int pass = 0; pass < 4; ++pass) {
        const bool down = pass & 1;
        const auto source = soft;
        const int length = down ? rows + 1 : columns + 1, lines = down ? columns + 1 : rows + 1;
        const std::ptrdiff_t along = down ? columns + 1 : 1, across = down ? 1 : columns + 1;
        for (int line = 0; line < lines; ++line) {
            const auto value = [&](int i) { return source[line * across + std::clamp(i, 0, length - 1) * along]; };
            double sum = 0;
            for (int i = -radius; i <= radius; ++i) sum += value(i);
            for (int i = 0; i < length; ++i) {
                soft[line * across + i * along] = sum / (2 * radius + 1);
                sum += value(i + radius + 1) - value(i - radius);
            }
        }
    }
    state.levels.assign(soft.begin(), soft.end());
    for (auto& level : state.levels) level *= static_cast<float>(step);
}

double level_at(const Point& place) {
    if (state.levels.empty()) return 0;
    const int columns = state.terrain.columns, rows = state.terrain.rows;
    const double x = std::clamp(place.x / tile, 0.0, columns - 0.001), y = std::clamp(place.y / tile, 0.0, rows - 0.001);
    const int i = static_cast<int>(x), j = static_cast<int>(y);
    const auto at = [&](int a, int b) { return static_cast<double>(state.levels[static_cast<std::size_t>(b) * (columns + 1) + a]); };
    return std::lerp(std::lerp(at(i, j), at(i + 1, j), x - i), std::lerp(at(i, j + 1), at(i + 1, j + 1), x - i), y - j);
}

// How far from an edge of the map the target stays. A turned camera needs to come closer to see the corners.
struct Edge { double left, right, up, down; };
Edge edges() {
    const auto seen = extent(state.zoom);
    const double nearer = 1 - std::abs(turn_s * turn_c);
    const auto toward = [&](double x, double y) {
        const auto way = to_camera(x, y);
        return nearer * std::min(seen.half_bottom / std::max(1e-6, std::abs(way.x)), (way.y < 0 ? seen.up : seen.down) / std::max(1e-6, std::abs(way.y)));
    };
    return {toward(-1, 0), toward(1, 0), toward(0, -1), toward(0, 1)};
}

Point settled(const Point& place) {
    const auto edge = edges();
    const auto keep = [](double value, double low, double high) { return low > high ? (low + high) / 2 : std::clamp(value, low, high); };
    return {keep(place.x, edge.left, map_w() - edge.right), keep(place.y, edge.up, map_h() - edge.down)};
}

// Keep the camera over the map, and the game's view under the camera.
void give_view(int& x, int& y) {
    const auto place = [](double value, double size, int view) {
        return static_cast<int>(std::lround(std::clamp(value, 0.0, std::max(0.0, size - view))));
    };
    state.target = settled(state.target);
    const auto middle = to_map(0, -around(state.zoom).ahead);
    x = place(state.target.x + middle.x - state.box.width / 2.0, map_w(), state.box.width);
    y = place(state.target.y + middle.y - state.box.height / 2.0, map_h(), state.box.height);
    state.view = {x, y};
}

bool can_turn() { return state.active && Look() >= sdl_video::BattleView::Models && models::Available(); }

void look_around() { state.level = level_at(state.target); }

Ray direction(double x, double y) {
    const double across = (x - state.width / 2.0) / state.focal, up = (state.height / 2.0 - y) / state.focal;
    const auto way = to_map(across, -rise * up - lean);
    return {way.x, way.y, lean * up - rise};
}

Point eye_ground() {
    const auto away = to_map(0, distance() * lean);
    return {state.target.x + away.x, state.target.y + away.y};
}
double eye_height() { return state.level + distance() * rise; }

Point on_level(double x, double y) {
    const auto ray = direction(x, y);
    const auto eye = eye_ground();
    const double reach_down = distance() * rise / std::max(-ray.z, 0.05);
    return {eye.x + ray.x * reach_down, eye.y + ray.y * reach_down};
}

constexpr double nearest = 0.25, furthest = 4; // Clipping, in distances to the target.

float clip_depth(double depth) {
    const double n = distance() * nearest, f = distance() * furthest;
    return static_cast<float>((f + n) / (f - n) - 2 * f * n / ((f - n) * std::max(depth, n)));
}

void add(Paint paint, int page, int count) {
    auto& scene = state.building;
    const int first = static_cast<int>(scene.vertices.size()) - count;
    if (!scene.batches.empty()) {
        auto& last = scene.batches.back();
        if (last.paint == paint && last.page == page && last.lies == state.lies && paint != Paint::Ripple) { last.count += count; return; }
    }
    scene.batches.push_back({paint, state.lies, page, first, count});
}

Vertex vertex(const Spot& spot, double depth, double u, double v, double fog_x, double fog_y) {
    return {static_cast<float>(spot.x / state.width * 2 - 1), static_cast<float>(1 - spot.y / state.height * 2), clip_depth(depth),
            static_cast<float>(u / page_side), static_cast<float>(v / page_side),
            static_cast<float>(fog_x / state.box.width), static_cast<float>((fog_y - top_bar) / state.box.height)};
}

void quad(const Vertex& a, const Vertex& b, const Vertex& c, const Vertex& d) {
    auto& out = state.building.vertices;
    out.insert(out.end(), {a, b, c, b, d, c});
}

} // namespace

// -------------------------------------------------------------------- setup

sdl_video::BattleView Look() noexcept { return possible ? wanted : sdl_video::BattleView::Flat; }
bool Wanted() noexcept { return Look() != sdl_video::BattleView::Flat; }
bool ShowsModels() { return state.active && Look() >= sdl_video::BattleView::Models && models::Available(); }
bool ShowsNature() { return ShowsModels() && Look() == sdl_video::BattleView::Models; }
void GiveUp() noexcept { possible = false; }
void SetLook(sdl_video::BattleView look) noexcept { wanted = look; }
bool Active() noexcept { return state.active; }

Size Configure(int width, int height, int scale) {
    Disable();
    state.active = true;
    state.target = last_target;
    state.zoom = state.wanted_zoom = last_zoom;
    state.width = width;
    state.height = height;
    state.scale = scale;
    state.flat = {(width + scale - 1) / scale, (height + scale - 1) / scale};
    state.focal = height / 2.0 / std::tan(field / 2);
    aim(0, usual_tilt);
    state.reach = around(farthest).size;
    const int side = static_cast<int>(std::ceil(2 * (state.reach + margin)));
    state.box = {side, side}; // The camera can turn in it.
    if (can_turn()) {
        state.yaw = state.wanted_yaw = last_yaw;
        state.tilt = state.wanted_tilt = std::min(last_tilt, lowest_view(state.zoom));
    }
    aim(state.yaw, state.tilt);
    return state.box;
}

void Disable() {
    if (state.active) {
        last_target = state.target;
        last_zoom = state.wanted_zoom;
    }
    const auto terrain_version = state.terrain.version;
    const auto serial = state.serial;
    const auto generation = state.generation;
    state = {};
    state.terrain.version = terrain_version;
    state.serial = serial;
    state.generation = generation + 1;
}

// ------------------------------------------------------------------- camera

void ScrollTo(int& x, int& y) {
    state.target = {x + state.flat.width / 2.0, y + state.flat.height / 2.0};
    give_view(x, y);
}

void ScrollBy(int& x, int& y) {
    // At a closer zoom the same movement would seem faster.
    const auto way = to_map(x / state.zoom, y / state.zoom);
    state.target.x += way.x;
    state.target.y += way.y;
    give_view(x, y);
}

void CentreOn(int& x, int& y) {
    state.target = {static_cast<double>(x), static_cast<double>(y)};
    give_view(x, y);
}

Point Corner() noexcept {
    const auto place = [](double value, double size, int view) { return std::clamp(value - view / 2.0, 0.0, std::max(0.0, size - view)); };
    return {place(state.target.x, map_w(), state.flat.width), place(state.target.y, map_h(), state.flat.height)};
}
Point Centre() noexcept { return state.active ? state.target : last_target; }

Room Free() noexcept {
    const auto can = [](double x, double y) {
        const auto way = to_map(x, y);
        const auto place = settled({state.target.x + way.x, state.target.y + way.y});
        return std::hypot(place.x - state.target.x, place.y - state.target.y) > 0.5;
    };
    return {can(-1, 0), can(1, 0), can(0, -1), can(0, 1)};
}

void SetZoom(double zoom) {
    state.wanted_zoom = last_zoom = std::clamp(zoom, farthest, closest);
    state.zoom_at = {state.width / 2.0, state.height / 2.0};
}

bool CanTurn() noexcept { return can_turn(); }

void Turn(double yaw, double tilt) {
    if (!can_turn()) return;
    state.wanted_yaw += yaw;
    state.wanted_tilt = std::clamp(state.wanted_tilt + tilt, least_tilt, lowest_view(state.wanted_zoom));
    last_yaw = std::remainder(state.wanted_yaw, 2 * std::numbers::pi);
    last_tilt = state.wanted_tilt;
}

void Straighten() {
    if (!can_turn()) return;
    state.wanted_yaw = std::round(state.wanted_yaw / (2 * std::numbers::pi)) * 2 * std::numbers::pi;
    state.wanted_tilt = usual_tilt;
    last_yaw = 0;
    last_tilt = usual_tilt;
}

Point Turned(double x, double y) noexcept { return state.active ? to_camera(x, y) : Point{x, y}; }

void Zoom(double steps, double x, double y) {
    if (!state.active) return;
    state.wanted_zoom = std::clamp(state.wanted_zoom * std::pow(1.12, steps), farthest, closest);
    state.zoom_at = {x, y};
}

void TerrainChanged() noexcept { state.terrain_changed = true; }

void NewMap() noexcept {
    TerrainChanged();
    state.new_map = true;
    state.terrain_key = 0;
    last_yaw = 0;
    last_tilt = usual_tilt;
    state.yaw = state.wanted_yaw = 0;
    state.tilt = state.wanted_tilt = usual_tilt;
    aim(0, usual_tilt);
}

static double land(double map_x, double map_y) {
    const auto& terrain = state.terrain;
    if (terrain.heights.empty()) return 0;
    const int columns = terrain.columns * subdivisions, rows = terrain.rows * subdivisions;
    const double x = std::clamp(map_x / tile * subdivisions, 0.0, columns - 0.001), y = std::clamp(map_y / tile * subdivisions, 0.0, rows - 0.001);
    const int i = static_cast<int>(x), j = static_cast<int>(y);
    const auto* row = terrain.heights.data() + static_cast<std::size_t>(j) * (columns + 1) + i;
    const auto* below = row + columns + 1;
    return std::lerp(std::lerp<double>(row[0], row[1], x - i), std::lerp<double>(below[0], below[1], x - i), y - j) * tile;
}

// What crosses a bridge is on its deck.
double Height(double map_x, double map_y) {
    const double height = land(map_x, map_y);
    for (const auto& deck : state.decks_shown)
        if (std::abs(map_x - deck.x) < deck.across && std::abs(map_y - deck.y) < deck.down)
            return std::max(height, deck.z + (map_x - deck.x) * deck.slope_x + (map_y - deck.y) * deck.slope_y);
    return height;
}

Spot Project(double map_x, double map_y, double height) {
    const auto [x, y] = to_camera(map_x - state.target.x, map_y - state.target.y);
    const double z = height - state.level;
    const double depth = std::max(distance() - y * lean - z * rise, distance() * nearest);
    const double scale = state.focal / depth;
    return {state.width / 2.0 + x * scale, state.height / 2.0 - (z * lean - y * rise) * scale, scale, depth};
}

Spot Project(double map_x, double map_y) { return Project(map_x, map_y, Height(map_x, map_y)); }

Spot ProjectFoot(double map_x, double map_y) {
    const Body* nearest{};
    double best = 10; // A foot is only about where the model is.
    for (const auto& body : state.bodies_shown)
        if (const double off = std::max(std::abs(body.x - map_x), std::abs(body.y - map_y)); off < best) {
            best = off;
            nearest = &body;
        }
    return Project(map_x, map_y, Height(map_x, map_y) + (nearest ? nearest->lift * tile : 0));
}

Point Unproject(double x, double y) {
    const auto ray = direction(x, y);
    const auto eye = eye_ground();
    const double from = eye_height();
    if (ray.z >= -0.01) return on_level(x, y);
    const auto place = [&](double t) { return Point{eye.x + ray.x * t, eye.y + ray.y * t}; };
    const auto above = [&](double t) { const auto p = place(t); return from + ray.z * t - Height(p.x, p.y); };
    // Start over the highest ground there can be and go down in steps of a quarter tile.
    double low = std::max(0.0, (from - 32 * step) / -ray.z), high = low;
    const double last = from / -ray.z + tile;
    while (high < last && above(high) > 0) { low = high; high += tile / 4; }
    for (int i = 0; i < 12; ++i) {
        const double middle = (low + high) / 2;
        (above(middle) > 0 ? low : high) = middle;
    }
    return place(high);
}

bool Sees(double map_x, double map_y) {
    const auto spot = Project(map_x, map_y);
    return spot.x >= 0 && spot.y >= 0 && spot.x < state.width && spot.y < state.height;
}

void Outline(Point (&corners)[4]) {
    corners[0] = on_level(0, 0);
    corners[1] = on_level(state.width, 0);
    corners[2] = on_level(state.width, state.height);
    corners[3] = on_level(0, state.height);
}

// -------------------------------------------------------------------- scene

void BeginScene() {
    if (!state.active) return;
    refresh_terrain();
    look_around();
    const bool zooms = state.zoom != state.wanted_zoom, turns = state.yaw != state.wanted_yaw || state.tilt != state.wanted_tilt;
    if (turns || zooms) {
        const auto before = on_level(state.zoom_at.x, state.zoom_at.y);
        const auto approach = [](double& value, double goal, double near, double part) { value = std::abs(goal - value) < near ? goal : std::lerp(value, goal, part); };
        approach(state.zoom, state.wanted_zoom, 0.004, 0.3);
        if (zooms) {
            const auto after = on_level(state.zoom_at.x, state.zoom_at.y);
            state.target.x += before.x - after.x;
            state.target.y += before.y - after.y;
            if (can_turn()) state.wanted_tilt = std::min(state.wanted_tilt, lowest_view(state.wanted_zoom));
        }
        approach(state.yaw, state.wanted_yaw, 0.001, 0.4);
        approach(state.tilt, state.wanted_tilt, 0.001, 0.4);
        if (can_turn()) state.tilt = std::min(state.tilt, lowest_view(state.zoom));
        aim(state.yaw, state.tilt);
        int x{}, y{};
        give_view(x, y);
        view_pixel_origin = {x, y};
        view_tile_coordinates = {x / 24, y / 24};
        view_subtile_offset = {x % 24, y % 24};
        look_around();
    }
    state.finished = false;
    auto& scene = state.building;
    scene.vertices.clear();
    scene.batches.clear();
    scene.fog.clear();
    scene.fog_width = scene.fog_height = 0;
    scene.instances.clear();
    scene.poses.clear();
    state.standing.clear();
    state.bodies.clear();
    state.decks.clear();
    state.lies = true;
    const auto now = std::chrono::steady_clock::now();
    state.seconds = std::min(0.25, std::chrono::duration<double>(now - state.clock).count());
    state.clock = now;
}

static Air air_of(std::string_view landscape) {
    const auto is = [&](std::string_view name) {
        return std::ranges::equal(landscape, name, {}, [](char c) { return std::tolower(static_cast<unsigned char>(c)); });
    };
    if (is("snow")) return {{1.24F, 1.18F, 1.09F}, {0.27F, 0.33F, 0.43F}, {0.22F, 0.23F, 0.26F}, {0.74F, 0.80F, 0.88F, 0.45F}};
    if (is("jungle")) return {{1.32F, 1.19F, 0.94F}, {0.24F, 0.32F, 0.33F}, {0.14F, 0.14F, 0.08F}, {0.55F, 0.63F, 0.58F, 0.50F}};
    if (is("barren")) return {{1.40F, 1.17F, 0.88F}, {0.28F, 0.30F, 0.36F}, {0.23F, 0.16F, 0.10F}, {0.80F, 0.65F, 0.48F, 0.60F}};
    if (is("alien")) return {{1.20F, 1.10F, 1.18F}, {0.27F, 0.28F, 0.43F}, {0.17F, 0.11F, 0.19F}, {0.52F, 0.45F, 0.64F, 0.55F}};
    return {};
}

// What the sun sees: all the camera does, with some room for what is just outside.
static void light_scene(Scene& scene) {
    constexpr double sun[3]{-0.582, -0.263, 0.770}; // From the top left, as in the game's pictures.
    constexpr double room = 3, deep = 60;
    const double flat = std::hypot(sun[0], sun[1]);
    const double side[3]{-sun[1] / flat, sun[0] / flat, 0};
    const double over[3]{sun[1] * side[2] - sun[2] * side[1], sun[2] * side[0] - sun[0] * side[2], sun[0] * side[1] - sun[1] * side[0]};
    const auto dot = [](const double (&a)[3], double x, double y, double z) { return a[0] * x + a[1] * y + a[2] * z; };
    Point corners[4];
    Outline(corners);
    const double z = state.level / tile;
    double low[2]{1e9, 1e9}, high[2]{-1e9, -1e9};
    for (const auto& corner : corners) {
        const double at[2]{dot(side, corner.x / tile, corner.y / tile, z), dot(over, corner.x / tile, corner.y / tile, z)};
        for (int i = 0; i < 2; ++i) { low[i] = std::min(low[i], at[i] - room); high[i] = std::max(high[i], at[i] + room); }
    }
    const double middle_depth = dot(sun, state.target.x / tile, state.target.y / tile, z);
    // Whole steps, or shadows would shimmer as the camera moves.
    double half[2], centre[2];
    for (int i = 0; i < 2; ++i) {
        half[i] = std::ceil(high[i] - low[i]) / 2;
        const double texel = 2 * half[i] / shadow_side;
        centre[i] = std::floor((high[i] + low[i]) / 2 / texel) * texel;
    }
    for (int column = 0; column < 3; ++column) {
        scene.light[column * 4] = static_cast<float>(side[column] / half[0]);
        scene.light[column * 4 + 1] = static_cast<float>(over[column] / half[1]);
        scene.light[column * 4 + 2] = static_cast<float>(-sun[column] / deep);
        scene.light[column * 4 + 3] = 0;
        scene.sun[column] = static_cast<float>(sun[column]);
    }
    const auto here = to_camera(sun[0], sun[1]);
    scene.sun_here[0] = static_cast<float>(here.x);
    scene.sun_here[1] = static_cast<float>(sun[2] * lean - here.y * rise);
    scene.sun_here[2] = static_cast<float>(sun[2] * rise + here.y * lean);
    scene.light[12] = static_cast<float>(-centre[0] / half[0]);
    scene.light[13] = static_cast<float>(-centre[1] / half[1]);
    scene.light[14] = static_cast<float>(middle_depth / deep);
    scene.light[15] = 1;
    scene.air = air_of(scenario_paths.terrain_name);
    scene.far = static_cast<float>(distance() / tile);
    const auto turned = [now = std::chrono::duration<double>(state.clock.time_since_epoch()).count()](double speed) { return static_cast<float>(std::fmod(now * speed, 1.0)); };
    scene.drift[0] = turned(-0.0060);
    scene.drift[1] = turned(-0.0025);
    scene.drift[2] = turned(0.021);
    scene.drift[3] = turned(0.013);
    const auto eye = eye_ground();
    scene.eye[0] = static_cast<float>(eye.x / tile);
    scene.eye[1] = static_cast<float>(eye.y / tile);
    scene.eye[2] = static_cast<float>(eye_height() / tile);
}

// The corners of everything soft, turned to the camera and in order.
static void place_puffs(Scene& scene) {
    std::ranges::stable_sort(scene.puffs, {}, [](const Puff& p) { return p.flat ? -1e6F : static_cast<float>(to_camera(p.x, p.y).y * lean + p.z * rise); });
    for (const auto& p : scene.puffs) {
        const double far = std::max(1.0, p.size + std::hypot(p.along[0], p.along[1], p.along[2]) + 0.5);
        const auto middle = Project(p.x * tile, p.y * tile, p.z * tile);
        const double room = far * tile * middle.scale;
        if (middle.x < -room || middle.y < -room || middle.x > state.width + room || middle.y > state.height + room) continue;
        double c = std::cos(p.turn), s = std::sin(p.turn), wide = p.size, high = p.size;
        const auto along = to_camera(p.along[0], p.along[1]);
        const double right = along.x, up = -along.y * rise + p.along[2] * lean; // As the camera sees it.
        if (const double length = std::hypot(right, up); p.along[0] != 0 || p.along[1] != 0 || p.along[2] != 0) {
            c = length > 0.001 ? right / length : 1;
            s = length > 0.001 ? up / length : 0;
            wide = std::max<double>(length, p.size);
        }
        // A little nearer, so that the ground and what burns don't cut it.
        const double closer = p.flat ? 0 : std::min(0.55, p.size * 0.7);
        for (const auto& [a, b] : {std::pair{-1, 1}, std::pair{1, 1}, std::pair{-1, -1}, std::pair{1, -1}}) {
            const double x = a * wide * c - b * high * s, y = a * wide * s + b * high * c;
            PuffVertex out{};
            if (p.flat) {
                out.x = static_cast<float>(p.x + x);
                out.y = static_cast<float>(p.y - y);
                out.z = static_cast<float>(Height(out.x * tile, out.y * tile) / tile + 0.1);
            } else {
                const auto way = to_map(x, closer * lean - y * rise);
                out.x = static_cast<float>(p.x + way.x);
                out.y = static_cast<float>(p.y + way.y);
                out.z = static_cast<float>(p.z + y * lean + closer * rise);
            }
            constexpr double inset = 1 - 2.0 / 128;
            out.u = static_cast<float>((p.picture % 4 + a * inset * 0.5 + 0.5) / 4);
            out.v = static_cast<float>((p.picture / 4 + 0.5 - b * inset * 0.5) / 4);
            out.heat = p.heat;
            out.fade = p.fade;
            out.c = static_cast<float>(c);
            out.s = static_cast<float>(s);
            std::copy_n(p.color, 4, out.color);
            std::copy_n(p.light, 3, out.light);
            scene.puff_corners.push_back(out);
        }
    }
}

// The strongest of those in view.
static void choose_lamps(Scene& scene) {
    std::erase_if(scene.lamps, [](const Lamp& lamp) {
        const auto spot = Project(lamp.x * tile, lamp.y * tile, lamp.z * tile);
        const double room = lamp.reach * tile * spot.scale;
        return spot.x < -room || spot.y < -room || spot.x > state.width + room || spot.y > state.height + room;
    });
    std::ranges::stable_sort(scene.lamps, std::greater{}, [](const Lamp& lamp) { return (lamp.color[0] + lamp.color[1] + lamp.color[2]) * lamp.reach; });
    if (scene.lamps.size() > max_lamps) scene.lamps.resize(max_lamps);
}

// Little light gets to the ground close around and under things.
static void shade_feet() {
    static Slot slot;
    static std::uint32_t pages = 0;
    if (pages != state.generation || slot.page < 0) {
        pages = state.generation;
        constexpr int side = 64;
        std::vector<std::uint32_t> pixels(static_cast<std::size_t>(side) * side);
        for (int j = 0; j < side; ++j)
            for (int i = 0; i < side; ++i) {
                const double far = std::hypot(i - 31.5, j - 31.5) / 30, left = std::max(0.0, 1 - far * far);
                const auto value = static_cast<std::uint32_t>(std::lround(127.5 * (1 - 0.42 * left * left)));
                pixels[static_cast<std::size_t>(j) * side + i] = 0xFF000000U | value * 0x010101U;
            }
        slot = AddPicture(side, side, std::move(pixels));
    }
    state.lies = true;
    for (const auto& body : state.bodies) {
        if (body.lift > 0.05 || body.model < 0) continue;
        const double half = body.radius * tile * 1.15;
        // Without its outermost pixels, which would mix with the next picture.
        DrawTurned(Paint::Light, {slot.page, slot.x + 1, slot.y + 1, slot.width - 2, slot.height - 2}, body.x - half - view_pixel_origin.x, body.y - half - view_pixel_origin.y + top_bar, 2 * half, 2 * half, {{0, 0}, {1, 0}, {0, 1}});
    }
}

void FinishScene() {
    if (!state.active) return;
    auto& scene = state.building;
    scene.serial = ++state.serial;
    scene.width = state.width;
    scene.height = state.height;
    // The same as Project, for heights and places in tiles.
    const double n = distance() * nearest, f = distance() * furthest;
    const double sx = 2 * state.focal / state.width * tile, sy = 2 * state.focal / state.height * tile;
    const double tx = state.target.x / tile, ty = state.target.y / tile, tz = state.level / tile;
    const auto here = to_camera(tx, ty);
    const double depth[4]{turn_s * lean * tile, -turn_c * lean * tile, -rise * tile, distance() + (here.y * lean + tz * rise) * tile};
    const double across[4]{sx * turn_c, sx * turn_s, 0, -sx * here.x}, up[4]{sy * turn_s * rise, -sy * turn_c * rise, sy * lean, sy * (here.y * rise - tz * lean)};
    for (int column = 0; column < 4; ++column) {
        auto* out = scene.matrix + column * 4;
        out[0] = static_cast<float>(across[column]);
        out[1] = static_cast<float>(up[column]);
        out[2] = static_cast<float>(depth[column] * (f + n) / (f - n) - (column == 3 ? 2 * f * n / (f - n) : 0));
        out[3] = static_cast<float>(depth[column]);
    }
    scene.fog_x = static_cast<float>(view_pixel_origin.x / tile);
    scene.fog_y = static_cast<float>(view_pixel_origin.y / tile);
    scene.fog_w = static_cast<float>(state.box.width / tile);
    scene.fog_h = static_cast<float>(state.box.height / tile);
    scene.left = view_tile_coordinates.x;
    scene.top = view_tile_coordinates.y;
    scene.right = std::min(map_width(), scene.left + (state.box.width + 23) / 24 + 1);
    scene.bottom = std::min(map_height(), scene.top + (state.box.height + 23) / 24 + 1);
    scene.ripple_scale = static_cast<float>(state.scale * state.zoom);
    scene.turn[0] = static_cast<float>(turn_c);
    scene.turn[1] = static_cast<float>(turn_s);
    scene.models = ShowsModels();
    if (scene.models) shade_feet();
    scene.expected = state.expected;
    scene.puffs.clear();
    scene.lamps.clear();
    scene.puff_corners.clear();
    if (scene.models) {
        light_scene(scene);
        effects3d::Finish(scene, state.seconds);
        place_puffs(scene);
        choose_lamps(scene);
    } else {
        effects3d::Clear();
    }
    state.finished = true;
    state.shown = state.standing;
    state.bodies_shown = state.bodies;
    state.decks_shown = state.decks;
    std::erase_if(state.motions, [](const auto& motion) { return motion.second.serial + 30 < state.serial; });
}

void Commit() {
    if (!state.finished) return;
    std::swap(state.building, state.current);
    state.finished = false;
}

const Scene& Current() noexcept { return state.current; }
Terrain& Ground() noexcept { return state.terrain; }
std::vector<Patch>& Patches() noexcept { return state.patches; }

void Expect(std::vector<int>&& models) { state.expected = std::move(models); }

void SetDents(std::vector<Dent>&& dents) {
    const auto key = [](const Dent& dent) { return std::tuple{dent.y, dent.x, dent.size}; };
    std::ranges::sort(dents, {}, key);
    std::vector<Dent> different;
    std::ranges::set_symmetric_difference(dents, state.dents, std::back_inserter(different), {}, key, key);
    if (different.empty()) return;
    state.dents = std::move(dents);
    if (state.plain.empty()) return;
    const auto whole = whole_ground();
    for (const auto& dent : different) {
        const double x = dent.x / tile * subdivisions, y = dent.y / tile * subdivisions, reach = dent.size / 2.4 / tile * subdivisions * 1.5 + 1;
        const Terrain::Area area{std::clamp(static_cast<int>(x - reach), 0, whole.right), std::clamp(static_cast<int>(y - reach), 0, whole.bottom),
                                 std::clamp(static_cast<int>(x + reach), 0, whole.right), std::clamp(static_cast<int>(y + reach), 0, whole.bottom)};
        press(area);
        state.terrain.changed.push_back(area);
    }
}

void Stand(int x, int y) {
    state.lies = false;
    state.footing = {static_cast<double>(x), static_cast<double>(y)};
}

void Lie() { state.lies = true; }

// ----------------------------------------------------------------- pictures

void ForgetPictures() {
    state.shelves.clear();
    state.patches.clear();
    state.pages = 0;
    ++state.generation;
}

std::uint32_t PageGeneration() noexcept { return state.generation; }

Slot AddPicture(int width, int height, std::vector<std::uint32_t>&& pixels) {
    if (width <= 0 || height <= 0 || width > page_side || height > page_side) return {};
    Shelf* best{};
    for (auto& shelf : state.shelves)
        if (shelf.height >= height && shelf.height <= height * 5 / 4 + 8 && shelf.x + width <= page_side &&
            (!best || shelf.height < best->height)) best = &shelf;
    if (!best) {
        int page = -1, y = 0;
        const int tall = std::min(page_side, (height + 7) / 8 * 8);
        for (int i = 0; i < state.pages && page < 0; ++i) {
            int used = 0;
            for (const auto& shelf : state.shelves) if (shelf.page == i) used = std::max(used, shelf.y + shelf.height);
            if (used + tall <= page_side) { page = i; y = used; }
        }
        if (page < 0) {
            if (state.pages == max_pages) return {};
            page = state.pages++;
        }
        best = &state.shelves.emplace_back(Shelf{page, y, tall, 0});
    }
    const Slot slot{best->page, best->x, best->y, width, height};
    best->x += width;
    state.patches.push_back({slot.page, slot.x, slot.y, width, height, std::move(pixels)});
    return slot;
}

void Draw(Paint paint, const Slot& slot, double left, double top, double width, double height) {
    if (!state.active || slot.page < 0) return;
    const double origin_x = view_pixel_origin.x, origin_y = view_pixel_origin.y - top_bar;
    const double u = slot.x, v = slot.y, u_end = u + slot.width, v_end = v + slot.height;
    if (!state.lies) {
        const auto foot = ProjectFoot(state.footing.x + origin_x, state.footing.y + origin_y);
        const auto corner = [&](double x, double y) { return Spot{foot.x + (x - state.footing.x) * foot.scale, foot.y + (y - state.footing.y) * foot.scale, 1, 0}; };
        const auto a = corner(left, top), d = corner(left + width, top + height);
        if (d.x < 0 || d.y < 0 || a.x > state.width || a.y > state.height) return;
        const double depth = foot.depth - (ShowsModels() ? reach_beside_models : reach), right = left + width, bottom = top + height;
        const auto part = [&](const Spot& spot, double pu, double pv, double x, double y) { // Its fog is that of the ground behind it.
            const auto way = to_map(x - state.footing.x, y - state.footing.y);
            return vertex(spot, depth, pu, pv, state.footing.x + way.x, state.footing.y + way.y);
        };
        quad(part(a, u, v, left, top), part({d.x, a.y, 1, 0}, u_end, v, right, top),
             part({a.x, d.y, 1, 0}, u, v_end, left, bottom), part(d, u_end, v_end, right, bottom));
        add(paint, slot.page, 6);
        if (paint == Paint::Picture)
            state.standing.push_back({static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(d.x), static_cast<float>(d.y),
                                      {left + origin_x, top + origin_y}, foot.scale});
        return;
    }
    DrawTurned(paint, slot, left, top, width, height, {{0, 0}, {1, 0}, {0, 1}});
}

void DrawTurned(Paint paint, const Slot& slot, double left, double top, double width, double height, const Point (&corners)[3]) {
    if (!state.active || slot.page < 0) return;
    const double origin_x = view_pixel_origin.x, origin_y = view_pixel_origin.y - top_bar;
    const auto middle = Project(left + width / 2 + origin_x, top + height / 2 + origin_y);
    const double reach_x = width * middle.scale, reach_y = height * middle.scale;
    if (middle.x + reach_x < 0 || middle.y + reach_y < 0 || middle.x - reach_x > state.width || middle.y - reach_y > state.height) return;
    const double cell = std::max({8.0, width / 6, height / 6}) < 12 ? 8 : 12;
    const int columns = std::clamp(static_cast<int>(std::ceil(width / cell)), 1, 64), rows = std::clamp(static_cast<int>(std::ceil(height / cell)), 1, 64);
    static std::vector<Vertex> grid;
    grid.clear();
    for (int j = 0; j <= rows; ++j) {
        for (int i = 0; i <= columns; ++i) {
            const double p = static_cast<double>(i) / columns, q = static_cast<double>(j) / rows;
            const double x = left + width * p, y = top + height * q;
            const auto spot = Project(x + origin_x, y + origin_y);
            const double u = corners[0].x + (corners[1].x - corners[0].x) * p + (corners[2].x - corners[0].x) * q;
            const double v = corners[0].y + (corners[1].y - corners[0].y) * p + (corners[2].y - corners[0].y) * q;
            grid.push_back(vertex(spot, spot.depth - 0.35 * tile, slot.x + u * slot.width, slot.y + v * slot.height, x, y));
        }
    }
    for (int j = 0; j < rows; ++j)
        for (int i = 0; i < columns; ++i) {
            const auto* a = grid.data() + j * (columns + 1) + i;
            quad(a[0], a[1], a[columns + 1], a[columns + 2]);
        }
    add(paint, slot.page, columns * rows * 6);
}

namespace {

constexpr int top_side = 32;

// The highest place of the model over each square, a little more than its radius in every direction.
const std::vector<float>& tops_of(const Body& body) {
    const auto [found, added] = state.tops.try_emplace(body.model);
    auto& out = found->second;
    if (!added) return out;
    out.assign(static_cast<std::size_t>(top_side) * top_side, 0);
    const auto* mesh = models::Shape(body.model);
    if (!mesh) return out;
    const auto* pose = mesh->poses.data() + body.pose * mesh->parts * 12;
    std::vector<std::array<double, 3>> places;
    for (const auto& v : mesh->vertices) {
        const auto* m = pose + static_cast<std::size_t>(v.part) * 12;
        const auto row = [&](int i) { return static_cast<double>(m[i * 4] * v.x + m[i * 4 + 1] * v.y + m[i * 4 + 2] * v.z + m[i * 4 + 3]); };
        places.push_back({(row(0) / body.radius + 1) / 2 * top_side, (row(1) / body.radius + 1) / 2 * top_side, row(2)});
    }
    for (std::size_t i = 0; i + 2 < mesh->indices.size(); i += 3) {
        const auto &a = places[mesh->indices[i]], &b = places[mesh->indices[i + 1]], &c = places[mesh->indices[i + 2]];
        const double area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
        if (std::abs(area) < 1e-6) continue;
        const auto [left, right] = std::minmax({a[0], b[0], c[0]});
        const auto [low, high] = std::minmax({a[1], b[1], c[1]});
        for (int y = std::max(0, static_cast<int>(low - 0.5)); y < top_side && y + 0.5 <= high; ++y)
            for (int x = std::max(0, static_cast<int>(left - 0.5)); x < top_side && x + 0.5 <= right; ++x) {
                const double px = x + 0.5, py = y + 0.5;
                const double v = ((px - a[0]) * (c[1] - a[1]) - (py - a[1]) * (c[0] - a[0])) / area, w = ((b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0])) / area;
                if (v < 0 || w < 0 || v + w > 1) continue;
                auto& top = out[static_cast<std::size_t>(y) * top_side + x];
                top = std::max(top, static_cast<float>(a[2] + (b[2] - a[2]) * v + (c[2] - a[2]) * w));
            }
    }
    return out;
}

} // namespace

double Lift(double map_x, double map_y) {
    double best = 1.1 * tile, lift = 0;
    for (const auto& body : state.bodies_shown)
        if (const double off = std::hypot(body.x - map_x, body.y - map_y); body.lift > 0 && off < best) {
            best = off;
            lift = body.lift;
        }
    return lift;
}

Place3 Locate(double map_x, double map_y, bool attached) {
    constexpr double drawn = 18; // Pixels up the picture for a tile of height.
    const Body* nearest{};
    double best = 1e9;
    for (const auto& body : state.bodies_shown) {
        if (body.model < 0) continue;
        const double off = std::hypot(body.x - map_x, body.y - map_y) / (body.radius * tile + 6);
        if (off < 1 && off < best) { best = off; nearest = &body; }
    }
    if (nearest) {
        const auto& body = *nearest;
        if (body.lift > 0) return {map_x, map_y, (body.z + 0.12) * tile};
        const auto& tops = tops_of(body);
        const double turn = -(body.heading + std::numbers::pi / 2), c = std::cos(turn), s = std::sin(turn);
        for (double z = *std::ranges::max_element(tops); z > 0.08; z -= 0.05) {
            const double x = (map_x - body.x) / tile, y = -(map_y + z * drawn - body.y) / tile; // North is up in a model.
            const int i = static_cast<int>(std::floor(((x * c - y * s) / body.radius + 1) / 2 * top_side)), j = static_cast<int>(std::floor(((x * s + y * c) / body.radius + 1) / 2 * top_side));
            if (i < 0 || j < 0 || i >= top_side || j >= top_side || tops[static_cast<std::size_t>(j) * top_side + i] < z) continue;
            return {map_x, map_y + z * drawn, (body.z + z) * tile};
        }
    }
    const double z = attached ? 0.4 : 0.12;
    return {map_x, map_y + (attached ? z * drawn : 0), Height(map_x, map_y) + z * tile};
}

bool Modelled(int map_x, int map_y) {
    return std::ranges::any_of(state.bodies_shown, [&](const Body& body) { return std::abs(body.x - map_x) <= 4 && std::abs(body.y - map_y) <= 4; });
}

void Touch(double left, double top, double width, double height) {
    if (!state.active) return;
    const double origin_x = view_pixel_origin.x, origin_y = view_pixel_origin.y - top_bar;
    const auto foot = ProjectFoot(state.footing.x + origin_x, state.footing.y + origin_y);
    const double x = foot.x + (left - state.footing.x) * foot.scale, y = foot.y + (top - state.footing.y) * foot.scale;
    state.standing.push_back({static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + width * foot.scale), static_cast<float>(y + height * foot.scale),
                              {left + origin_x, top + origin_y}, foot.scale});
}

void Place(const Figure& figure) {
    const auto& entry = *figure.entry;
    if (!state.active || entry.role == models::Role::Nothing) return;
    const bool attached = entry.role == models::Role::Attached && state.base.set;
    if (!attached) state.base.set = false;
    const auto frame = static_cast<std::size_t>(std::clamp<int>(figure.frame, 0, static_cast<int>(entry.poses.size()) - 1));
    const auto* mesh = models::Shape(entry.model);
    const std::size_t pose = entry.poses[frame];
    if (!mesh || pose >= mesh->states.size()) return;
    auto& base = state.base;
    const double x = figure.x + view_pixel_origin.x, y = figure.y + view_pixel_origin.y - top_bar;
    if (!attached) {
        base = {true, x / tile, y / tile, Height(x, y) / tile + entry.lift, 0, &entry, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        if (entry.follows) {
            constexpr double span = 0.45 * tile;
            const double slope_x = (Height(x + span, y) - Height(x - span, y)) / (2 * span), slope_y = (Height(x, y + span) - Height(x, y - span)) / (2 * span);
            const double length = std::hypot(slope_x, slope_y, 1.0), along = std::hypot(1.0, slope_x);
            const double up[3]{-slope_x / length, -slope_y / length, 1 / length}, east[3]{1 / along, 0, slope_x / along};
            for (int i = 0; i < 3; ++i) {
                base.up[i] = up[i];
                base.east[i] = east[i];
                base.south[i] = up[(i + 1) % 3] * east[(i + 2) % 3] - up[(i + 2) % 3] * east[(i + 1) % 3];
            }
        }
        const double reach = models::Get(entry.model).radius * 0.6;
        if (entry.role == models::Role::Body && !entry.follows && entry.lift == 0 && entry.deck[0] == 0 && reach > 0.6) {
            // A building stays level, so where the ground rises beside it, it is raised a little too instead of sinking in.
            constexpr int around = 8;
            double raised = 0;
            for (int i = 0; i < around; ++i) {
                const double angle = i * 2 * std::numbers::pi / around;
                raised += std::max(0.0, land(x + std::cos(angle) * reach * tile, y + std::sin(angle) * reach * tile) / tile - base.z);
            }
            base.z += raised / around;
        }
        if (entry.deck[0] > 0) {
            // A bridge lies from bank to bank.
            const double across = entry.deck[0] * tile, down = entry.deck[1] * tile;
            const double length = entry.north ? down : across, width = entry.north ? across : down;
            const auto bank = [&](double at) {
                const auto place = [&](double beside) { return entry.north ? land(x + beside, y + at) : land(x + at, y + beside); };
                return (place(-width * 0.6) + place(0) + place(width * 0.6)) / 3;
            };
            const double from = bank(-length), to = bank(length), z = (from + to) / 2 + 0.05 * tile, slope = (to - from) / (2 * length);
            const double along = std::hypot(1.0, slope);
            state.decks.push_back({x, y, z, across, down, entry.north ? 0 : slope, entry.north ? slope : 0});
            base.z = z / tile - entry.deck[2];
            auto* way = entry.north ? base.south : base.east;
            const int axis = entry.north ? 1 : 0;
            way[axis] = 1 / along;
            way[2] = slope / along;
            base.up[axis] = -slope / along;
            base.up[2] = 1 / along;
        }
        state.bodies.push_back({x, y, entry.lift, base.z, figure.heading, models::Get(entry.model).radius, entry.role == models::Role::Body ? entry.model : -1, pose});
    }
    const auto spot = Project(base.x * tile, base.y * tile, base.z * tile);
    // What is outside can still throw a shadow into the picture.
    const double radius = models::Get(entry.model).radius * tile * spot.scale, shadow = radius + 1.5 * tile * spot.scale;
    if (spot.x < -shadow || spot.y < -shadow || spot.x > state.width + shadow || spot.y > state.height + shadow) return;

    double heading = figure.heading, size = 1;
    if (entry.role == models::Role::Scenery) {
        // Always the same for one place on the map.
        const auto place = static_cast<unsigned>(static_cast<int>(x) * 73856093) ^ static_cast<unsigned>(static_cast<int>(y) * 19349663);
        heading = (place >> 4 & 1023U) * std::numbers::pi / 512;
        size = 0.88 + (place >> 14 & 255U) * 0.24 / 255;
    }
    // The game's sprites turn and move in steps.
    auto& motion = state.motions[figure.key];
    const auto* wanted_parts = mesh->poses.data() + pose * mesh->parts * 12;
    const auto count = static_cast<std::size_t>(mesh->parts) * 12;
    if (!motion.serial || motion.parts.size() != count) {
        motion.heading = heading;
        motion.parts.assign(wanted_parts, wanted_parts + count);
    } else {
        motion.heading += std::remainder(heading - motion.heading, 2 * std::numbers::pi) * (1 - std::exp(-state.seconds * 11));
        const auto part_step = entry.steps ? 1.0F : static_cast<float>(1 - std::exp(-state.seconds * 16));
        for (std::size_t i = 0; i < count; ++i) motion.parts[i] = std::lerp(motion.parts[i], wanted_parts[i], part_step);
    }
    motion.serial = state.serial + 1;

    auto& scene = state.building;
    auto instance = figure.look;
    instance.model = entry.model;
    instance.nature = entry.nature && mesh->parts == 1;
    instance.pose = scene.poses.size();
    instance.seen = spot.x > -radius && spot.y > -radius && spot.x < state.width + radius && spot.y < state.height + radius;
    instance.cut = mesh->states[pose].cut;
    instance.burn = mesh->states[pose].burn;
    scene.poses.insert(scene.poses.end(), motion.parts.begin(), motion.parts.end());
    // A model faces south, and its y goes north.
    const double turn = motion.heading + std::numbers::pi / 2, c = std::cos(turn) * size, s = std::sin(turn) * size;
    double origin[3]{base.x, base.y, base.z};
    if (attached) {
        const double ahead = base.entry->mount[0], high = base.entry->mount[1];
        for (int i = 0; i < 3; ++i) origin[i] += (base.east[i] * std::cos(base.heading) - base.south[i] * std::sin(base.heading)) * ahead + base.up[i] * high;
    } else {
        base.heading = motion.heading;
    }
    for (int i = 0; i < 3; ++i) {
        auto* row = instance.matrix + i * 4;
        row[0] = static_cast<float>(base.east[i] * c - base.south[i] * s);
        row[1] = static_cast<float>(-base.east[i] * s - base.south[i] * c);
        row[2] = static_cast<float>(base.up[i] * size);
        row[3] = static_cast<float>(origin[i]);
    }
    scene.instances.push_back(instance);
}

void SetFog(int width, int height, const std::vector<std::uint8_t>& fog) {
    if (!state.active) return;
    state.building.fog_width = width;
    state.building.fog_height = height;
    state.building.fog = fog;
}

bool Pick(double x, double y, int index, Point& place) {
    for (auto it = state.shown.rbegin(); it != state.shown.rend(); ++it) {
        if (x < it->left || y < it->top || x >= it->right || y >= it->bottom || index--) continue;
        place = {it->corner.x + (x - it->left) / it->scale, it->corner.y + (y - it->top) / it->scale};
        return true;
    }
    return false;
}

} // namespace dk::view3d
