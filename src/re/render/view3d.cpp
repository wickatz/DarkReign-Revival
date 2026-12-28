#include "render/view3d.h"

#include "core/dk_globals.h"
#include "core/line.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

namespace dk::view3d {
namespace {

constexpr double tile = 24, top_bar = 32;
constexpr double tilt = 37 * std::numbers::pi / 180;  // From straight down.
constexpr double field = 30 * std::numbers::pi / 180; // Of view, from top to bottom.
constexpr double step = 0.30 * tile;                  // Height of one step on the map.
constexpr double farthest = 0.75, closest = 2.5;      // Zoom.
constexpr double margin_x = 2 * tile, margin_top = 3 * tile, margin_bottom = 3 * tile;
constexpr double reach = 3 * tile; // How far sprites come forward, so that slopes don't cut them.
constexpr int max_pages = 6;

const double lean = std::sin(tilt), rise = std::cos(tilt);

struct Ray { double x, y, z; };

struct Shelf { int page, y, height, x; };

struct Standing { float left, top, right, bottom; Point corner; double scale; };

struct State {
    bool active{};
    int width{}, height{}, scale = 1;
    Size box{};
    Size flat{};      // What a flat view of the window shows, in map pixels.
    Point offset{};   // From the corner of the game's view to what the camera looks at.
    double focal{};   // Window pixels for a slope of one.
    Point target{};   // What the camera looks at.
    PATH_POINT view{-1, -1}; // The last view given to the game.
    double zoom = 1, wanted_zoom = 1;
    Point zoom_at{};
    double level{};   // Height of the ground around the target.
    bool terrain_changed = true;
    std::uint64_t terrain_key{};
    std::uint32_t frames{};
    Terrain terrain;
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
};
State state;
bool wanted = true;
#ifdef _WIN32
bool possible = false; // Its presenter has no scene renderer.
#else
bool possible = true;
#endif
Point last_target{};
double last_zoom = 1;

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

double smooth(double t) { return t * t * (3 - 2 * t); }

int altitude(int x, int y) {
    const auto* cell = Line_GetElement(std::clamp(x, 0, map_width() - 1), std::clamp(y, 0, map_height() - 1), __FILE__, __LINE__);
    return cell->height_word >> 10U & 31U;
}

void refresh_terrain() {
    const int columns = map_width(), rows = map_height();
    if (columns <= 0 || rows <= 0) return;
    if (!state.terrain_changed && state.frames++ % 64) return;
    state.terrain_changed = false;
    std::vector<int> heights;
    heights.reserve(static_cast<std::size_t>(columns + 1) * (rows + 1));
    std::uint64_t key = 14695981039346656037ULL ^ static_cast<unsigned>(columns);
    for (int y = 0; y <= rows; ++y)
        for (int x = 0; x <= columns; ++x) {
            heights.push_back(altitude(x, y));
            key = (key ^ static_cast<unsigned>(heights.back())) * 1099511628211ULL;
        }
    if (key == state.terrain_key) return;
    state.terrain_key = key;
    const auto at = [&](int x, int y) { return static_cast<double>(heights[static_cast<std::size_t>(y) * (columns + 1) + x]); };
    auto& out = state.terrain;
    ++out.version;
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

// Keep the camera over the map, and the game's view under the camera.
void settle() {
    const auto seen = extent(state.zoom);
    const auto keep = [](double value, double low, double high) { return low > high ? (low + high) / 2 : std::clamp(value, low, high); };
    state.target.x = keep(state.target.x, seen.half_bottom, map_w() - seen.half_bottom);
    state.target.y = keep(state.target.y, seen.up, map_h() - seen.down);
}

void give_view(int& x, int& y) {
    const auto place = [](double value, double size, int view) {
        return static_cast<int>(std::lround(std::clamp(value, 0.0, std::max(0.0, size - view))));
    };
    settle();
    x = place(state.target.x - state.offset.x, map_w(), state.box.width);
    y = place(state.target.y - state.offset.y, map_h(), state.box.height);
    state.view = {x, y};
}

void look_around() { state.level = level_at(state.target); }

Ray direction(double x, double y) {
    const double across = (x - state.width / 2.0) / state.focal, up = (state.height / 2.0 - y) / state.focal;
    return {across, -rise * up - lean, lean * up - rise};
}

Point eye_ground() { return {state.target.x, state.target.y + distance() * lean}; }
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
        if (last.paint == paint && last.page == page && paint != Paint::Ripple) { last.count += count; return; }
    }
    scene.batches.push_back({paint, page, first, count});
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

bool Wanted() noexcept { return wanted && possible; }
void GiveUp() noexcept { possible = false; }
void SetWanted(bool value) noexcept { wanted = value; }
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
    const auto seen = extent(farthest);
    const auto whole = [](double value) { return static_cast<int>(std::ceil(value)); };
    state.box = {whole(2 * (seen.half_top + margin_x)), whole(seen.up + seen.down + margin_top + margin_bottom)};
    state.offset = {state.box.width / 2.0, seen.up + margin_top};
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
    state.target.x += x / state.zoom;
    state.target.y += y / state.zoom;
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
    const auto seen = extent(state.zoom);
    constexpr double little = 0.5;
    return {state.target.x > seen.half_bottom + little, state.target.x < map_w() - seen.half_bottom - little,
            state.target.y > seen.up + little, state.target.y < map_h() - seen.down - little};
}

void Zoom(double steps, double x, double y) {
    if (!state.active) return;
    state.wanted_zoom = std::clamp(state.wanted_zoom * std::pow(1.12, steps), farthest, closest);
    state.zoom_at = {x, y};
}

void TerrainChanged() noexcept { state.terrain_changed = true; }

double Height(double map_x, double map_y) {
    const auto& terrain = state.terrain;
    if (terrain.heights.empty()) return 0;
    const int columns = terrain.columns * subdivisions, rows = terrain.rows * subdivisions;
    const double x = std::clamp(map_x / tile * subdivisions, 0.0, columns - 0.001), y = std::clamp(map_y / tile * subdivisions, 0.0, rows - 0.001);
    const int i = static_cast<int>(x), j = static_cast<int>(y);
    const auto* row = terrain.heights.data() + static_cast<std::size_t>(j) * (columns + 1) + i;
    const auto* below = row + columns + 1;
    return std::lerp(std::lerp<double>(row[0], row[1], x - i), std::lerp<double>(below[0], below[1], x - i), y - j) * tile;
}

Spot Project(double map_x, double map_y, double height) {
    const double x = map_x - state.target.x, y = map_y - state.target.y, z = height - state.level;
    const double depth = std::max(distance() - y * lean - z * rise, distance() * nearest);
    const double scale = state.focal / depth;
    return {state.width / 2.0 + x * scale, state.height / 2.0 - (z * lean - y * rise) * scale, scale, depth};
}

Spot Project(double map_x, double map_y) { return Project(map_x, map_y, Height(map_x, map_y)); }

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
    if (state.zoom != state.wanted_zoom) {
        const auto before = on_level(state.zoom_at.x, state.zoom_at.y);
        state.zoom = std::abs(state.wanted_zoom - state.zoom) < 0.004 ? state.wanted_zoom : std::lerp(state.zoom, state.wanted_zoom, 0.3);
        const auto after = on_level(state.zoom_at.x, state.zoom_at.y);
        state.target.x += before.x - after.x;
        state.target.y += before.y - after.y;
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
    state.standing.clear();
    state.lies = true;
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
    const double depth[4]{0, -lean * tile, -rise * tile, distance() + (ty * lean + tz * rise) * tile};
    const double across[4]{sx, 0, 0, -sx * tx}, up[4]{0, -sy * rise, sy * lean, sy * (ty * rise - tz * lean)};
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
    state.finished = true;
    state.shown = state.standing;
}

void Commit() {
    if (!state.finished) return;
    std::swap(state.building, state.current);
    state.finished = false;
}

const Scene& Current() noexcept { return state.current; }
const Terrain& Ground() noexcept { return state.terrain; }
std::vector<Patch>& Patches() noexcept { return state.patches; }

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
        const auto foot = Project(state.footing.x + origin_x, state.footing.y + origin_y);
        const auto corner = [&](double x, double y) { return Spot{foot.x + (x - state.footing.x) * foot.scale, foot.y + (y - state.footing.y) * foot.scale, 1, 0}; };
        const auto a = corner(left, top), d = corner(left + width, top + height);
        if (d.x < 0 || d.y < 0 || a.x > state.width || a.y > state.height) return;
        const double depth = foot.depth - reach, right = left + width, bottom = top + height;
        quad(vertex(a, depth, u, v, left, top), vertex({d.x, a.y, 1, 0}, depth, u_end, v, right, top),
             vertex({a.x, d.y, 1, 0}, depth, u, v_end, left, bottom), vertex(d, depth, u_end, v_end, right, bottom));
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
    constexpr double cell = 8;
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
