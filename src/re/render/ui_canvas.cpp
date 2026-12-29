#include "render/ui_canvas.h"

#include "core/dk_globals.h"
#include "net/net_zlib.h"
#include "render/backbuf.h"
#include "render/hd_art.h"
#include "render/hd_battle.h"
#include "render/view3d.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dk::ui_canvas {
namespace {

#include "render/ui_font_data.inc"

constexpr int top_bar = 32, side_bar = 192;
constexpr int menu_width = 640, menu_height = 480;

struct Rect {
    int left, top, right, bottom;
    bool empty() const { return right <= left || bottom <= top; }
};

Rect intersect(const Rect& a, const Rect& b) {
    return {std::max(a.left, b.left), std::max(a.top, b.top), std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
}

// Maps one logical frame onto the canvas.
struct View {
    const std::uint8_t* logical{};
    int width{}, height{}; // Logical size.
    double scale_x = 1, scale_y = 1;
    int origin_x{};                // Menus are centred.
    int origin_y{}, logical_top{}; // The battlefield view starts below the top bar.
    double text_scale = 1;
    Rect bounds{};
    bool unclipped{}; // Clip rectangles belong to a different view.

    int X(int x) const { return origin_x + static_cast<int>(std::floor(x * scale_x + 0.5)); }
    int Y(int y) const { return origin_y + static_cast<int>(std::floor((y - logical_top) * scale_y + 0.5)); }
    Rect Area(int x, int y, int w, int h) const { return {X(x), Y(y), X(x + w), Y(y + h)}; }
    Rect Clipped(const Clip* clip) const {
        return clip && !unclipped ? intersect(bounds, Area(clip->x, clip->y, clip->width, clip->height)) : bounds;
    }
};

struct Colour { float r, g, b, a; };

struct Art {
    int width{}, height{};
    std::vector<std::uint8_t> index, alpha; // alpha is empty for opaque art.
    std::vector<std::uint32_t> color{}; // Exact colours, only in the map editor.
};

// core is alpha without the outline of the letter.
struct Glyph { int width{}, height{}, left{}, above{}; std::vector<std::uint8_t> alpha, core; };

// The sheet fonts shade their letters from top to bottom, and the in-game ones
// draw a dark drop shadow. The headings have a darker rim instead. All are read
// from the sheet itself.
struct Shading {
    int height{}, shadow{}, rim{}, top{}, baseline{};
    int ground{}; // The colour of an opaque sheet between its letters.
    std::array<std::uint8_t, 48> rows{};
    bool Usable() const { return baseline > top; }
};

struct State {
    bool active{};
    int suspended{};
    int width{}, height{}, frame_w{}, frame_h{}, map_scale = 1, map_shrink = 1;
    bool smooth_map{};
    bool menu{}, editor{};
    std::vector<std::uint8_t> pixels, map, smoothed;
    std::vector<std::uint32_t> colors; // Empty without full colour. See Colors().
    int map_w{}, map_h{};
    View interface_view, map_view;
    const View* view{};
    TILE_BITMAP interface_target{};
    std::unordered_map<std::uint64_t, Art> art;
    std::size_t art_bytes{};
    std::unordered_map<std::uint64_t, Glyph> glyphs;
    std::unordered_map<std::uint64_t, Shading> styles;
    std::unique_ptr<std::atomic<std::int16_t>[]> nearest; // Filled on demand, also by worker threads.
    std::array<std::uint8_t, 256> step{}; // Channel value to table step, and back.
    std::array<std::uint8_t, 64> value{};
    std::array<SavedVideoColor, 256> palette{};
    std::vector<std::uint8_t> under_cursor;
    std::vector<std::uint32_t> colors_under_cursor;
    Rect cursor{};
    bool anchored{};
    PATH_POINT anchor{};
};
State state;

// Kept when the window changes size.
std::array<SavedVideoColor, 256> menu_palette{};

std::uint8_t* pixel(int x, int y) { return state.pixels.data() + static_cast<std::size_t>(y) * state.width + x; }
std::uint32_t* full_color(int x, int y) { return state.colors.empty() ? nullptr : state.colors.data() + static_cast<std::size_t>(y) * state.width + x; }

std::uint32_t entry_color(std::uint8_t index) {
    const auto& c = saved_video_palette[index];
    return 0xFF000000U | static_cast<std::uint32_t>(c.red) << 16 | static_cast<std::uint32_t>(c.green) << 8 | c.blue;
}

constexpr std::uint32_t see_through = 1; // The three-dimensional battlefield shows here. Zero would mean no colour.

std::uint32_t mix_colors(std::uint32_t under, std::uint32_t over, int alpha) {
    if (const int covered = static_cast<int>(under >> 24); covered < 255) {
        const int below = covered * (255 - alpha) / 255, whole = alpha + below;
        if (!whole) return under;
        std::uint32_t result = static_cast<std::uint32_t>(whole) << 24;
        for (const int shift : {0, 8, 16})
            result |= static_cast<std::uint32_t>(((over >> shift & 255) * alpha + (under >> shift & 255) * below) / whole) << shift;
        return result;
    }
    std::uint32_t result = 0xFF000000U;
    for (const int shift : {0, 8, 16}) {
        const int from = under >> shift & 255, to = over >> shift & 255;
        result |= static_cast<std::uint32_t>(from + (to - from) * alpha / 255) << shift;
    }
    return result;
}

// Palette colours now cover this place.
void drop_colors(int x, int y, int count) {
    if (auto* colors = full_color(x, y)) std::fill_n(colors, count, 0U);
}

// ---------------------------------------------------------------- colours

constexpr std::size_t table_size = 64 * 64 * 64;

void refresh_palette() {
    // A menu fades by changing the palette on screen. Its colours are always
    // chosen for the full palette, or every step would need new artwork.
    const auto* current = state.menu ? menu_palette.data() : saved_video_palette;
    if (state.nearest && std::memcmp(state.palette.data(), current, sizeof state.palette) == 0) return;
    std::memcpy(state.palette.data(), current, sizeof state.palette);
    if (!state.nearest) state.nearest = std::make_unique<std::atomic<std::int16_t>[]>(table_size);
    for (std::size_t i = 0; i < table_size; ++i) state.nearest[i].store(-1, std::memory_order_relaxed);
    // Menu art is mostly near-black, so give dark values more of the table.
    for (int i = 0; i < 64; ++i)
        state.value[i] = static_cast<std::uint8_t>(state.menu ? std::lround(i * i * 255.0 / (63 * 63)) : i * 255 / 63);
    for (int i = 0; i < 256; ++i)
        state.step[i] = static_cast<std::uint8_t>(std::lround(state.menu ? std::sqrt(i / 255.0) * 63 : i * 63 / 255.0));
    state.art.clear();
    state.art_bytes = 0;
    state.styles.clear();
    // The panels on screen follow the new palette, as the original pixels do.
    if (state.editor) std::ranges::fill(state.colors, 0U);
}

std::uint8_t closest(float r, float g, float b) {
    const auto step = [](float value) { return state.step[std::clamp(static_cast<int>(value + 0.5F), 0, 255)]; };
    const int red = step(r), green = step(g), blue = step(b);
    auto& entry = state.nearest[static_cast<std::size_t>(red) << 12 | green << 6 | blue];
    int best = entry.load(std::memory_order_relaxed);
    if (best < 0) {
        int best_distance = 1 << 30;
        for (int i = 0; i < 256; ++i) {
            const auto& c = state.palette[i];
            const int dr = state.value[red] - c.red, dg = state.value[green] - c.green, db = state.value[blue] - c.blue;
            const int distance = 3 * dr * dr + 6 * dg * dg + 2 * db * db;
            if (distance < best_distance) { best_distance = distance; best = i; }
        }
        entry.store(static_cast<std::int16_t>(best), std::memory_order_relaxed);
    }
    return static_cast<std::uint8_t>(best);
}

// better: the pixel's place in state.colors, if any.
void blend(std::uint8_t& out, std::uint32_t* better, std::uint8_t index, int alpha) {
    if (alpha <= 8) return;
    if (better && *better) *better = alpha >= 247 ? 0 : mix_colors(*better, entry_color(index), alpha);
    if (alpha >= 247) { out = index; return; }
    const auto& under = state.palette[out];
    const auto& over = state.palette[index];
    const float a = static_cast<float>(alpha) / 255.0F, b = 1.0F - a;
    out = closest(over.red * a + under.red * b, over.green * a + under.green * b, over.blue * a + under.blue * b);
}

std::uint8_t dithered(float r, float g, float b, int x, int y) {
    constexpr int bayer[4][4]{{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    const auto first = closest(r, g, b);
    const auto& near = state.palette[first];
    const float dr = r - near.red, dg = g - near.green, db = b - near.blue;
    // Reflect the error to find the colour on the other side.
    const auto second = closest(r + dr * 1.6F, g + dg * 1.6F, b + db * 1.6F);
    if (first == second) return first;
    const auto& far = state.palette[second];
    const float vr = static_cast<float>(far.red) - near.red, vg = static_cast<float>(far.green) - near.green, vb = static_cast<float>(far.blue) - near.blue;
    const float length = vr * vr + vg * vg + vb * vb;
    if (length > 40 * 40) return first; // Too far apart to blend by eye.
    const float share = (dr * vr + dg * vg + db * vb) / length;
    return share * 16 > static_cast<float>(bayer[y & 3][x & 3]) + 0.5F ? second : first;
}

// ---------------------------------------------------------------- artwork

// Zenju's xBRZ 2x rules, as in the GPU filter (platform/video_gl_filters.cpp),
// with coverage as a fourth channel so sprites get smooth outlines too.
struct Image {
    int width{}, height{};
    std::vector<Colour> pixels;
    const Colour& at(int x, int y) const {
        return pixels[static_cast<std::size_t>(std::clamp(y, 0, height - 1)) * width + std::clamp(x, 0, width - 1)];
    }
};

bool same(const Colour& a, const Colour& b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }

float distance(const Colour& a, const Colour& b) {
    const float r = a.r - b.r, g = a.g - b.g, bl = a.b - b.b;
    const float y = r * 0.2627F + g * 0.6780F + bl * 0.0593F;
    const float cb = (bl - y) * (0.5F / 0.9407F), cr = (r - y) * (0.5F / 0.7373F);
    return std::sqrt(y * y + cb * cb + cr * cr) + std::abs(a.a - b.a);
}

Colour mix(const Colour& a, const Colour& b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

float corner(const Colour& f, const Colour& g, const Colour& j, const Colour& k, const Colour& i, const Colour& c,
             const Colour& n, const Colour& h, const Colour& e, const Colour& o, const Colour& b, const Colour& l) {
    const float jg = distance(i, f) + distance(f, c) + distance(n, k) + distance(k, h) + 4 * distance(j, g);
    const float fk = distance(e, j) + distance(j, o) + distance(b, g) + distance(g, l) + 4 * distance(f, k);
    return jg < fk ? (3.6F * jg < fk ? 2.0F : 1.0F) : 0.0F;
}

Colour blend_corner(const Colour& result, int qx, int qy, float current, float top_right, float bottom_left,
                    const Colour& b, const Colour& c, const Colour& d, const Colour& e, const Colour& f,
                    const Colour& g, const Colour& h, const Colour& i) {
    const auto near_colour = [](const Colour& x, const Colour& y) { return distance(x, y) < 30.0F; };
    if (current == 0 || qx + qy == 0) return result;
    const bool line = current == 2.0F || !(
        (top_right != 0 && !near_colour(e, g)) || (bottom_left != 0 && !near_colour(e, c)) ||
        (!near_colour(e, i) && near_colour(g, h) && near_colour(h, i) && near_colour(i, f) && near_colour(f, c)));
    const Colour& selected = distance(e, f) <= distance(e, h) ? f : h;
    if (!line) return qx * qy == 1 ? mix(result, selected, 0.21F) : result;
    const float fg = distance(f, g), hc = distance(h, c);
    const bool shallow = 2.2F * fg <= hc && !same(e, g) && !same(d, g);
    const bool steep = 2.2F * hc <= fg && !same(e, c) && !same(b, c);
    if (qx * qy == 1) return mix(result, selected, shallow && steep ? 5.0F / 6 : shallow || steep ? 0.75F : 0.5F);
    if ((qx == 0 && shallow) || (qy == 0 && steep)) return mix(result, selected, 0.25F);
    return result;
}

Image enlarge(const Image& in) {
    Image out{in.width * 2, in.height * 2, {}};
    out.pixels.resize(static_cast<std::size_t>(out.width) * out.height);
    for (int y = 0; y < in.height; ++y) {
        for (int x = 0; x < in.width; ++x) {
            const auto p = [&](int dx, int dy) -> const Colour& { return in.at(x + dx, y + dy); };
            const auto &a = p(-1, -1), &b = p(0, -1), &c = p(1, -1), &d = p(-1, 0), &e = p(0, 0), &f = p(1, 0),
                       &g = p(-1, 1), &h = p(0, 1), &i = p(1, 1);
            const auto needs = [&](const Colour& m, const Colour& n) { return !same(e, m) && !same(e, n); };
            float br = 0, tr = 0, tl = 0, bl = 0;
            if (needs(f, h)) br = corner(e, f, h, i, g, c, p(0, 2), p(2, 0), d, p(1, 2), b, p(2, 1));
            if (needs(b, f)) tr = corner(e, b, f, c, i, a, p(2, 0), p(0, -2), h, p(2, -1), d, p(1, -2));
            if (needs(d, b)) tl = corner(e, d, b, a, c, g, p(0, -2), p(-2, 0), f, p(-1, -2), h, p(-2, -1));
            if (needs(h, d)) bl = corner(e, h, d, g, a, i, p(-2, 0), p(0, 2), b, p(-2, 1), f, p(-1, 2));
            for (int qy = 0; qy < 2; ++qy) {
                for (int qx = 0; qx < 2; ++qx) {
                    auto result = blend_corner(e, qx, qy, br, tr, bl, b, c, d, e, f, g, h, i);
                    result = blend_corner(result, 1 - qy, qx, tr, tl, br, d, a, h, e, b, i, f, c);
                    result = blend_corner(result, 1 - qx, 1 - qy, tl, bl, tr, h, g, f, e, d, c, b, a);
                    out.pixels[static_cast<std::size_t>(2 * y + qy) * out.width + 2 * x + qx] =
                        blend_corner(result, qy, 1 - qx, bl, br, tl, f, i, b, e, h, a, d, g);
                }
            }
        }
    }
    return out;
}

struct Weights { int first; std::vector<float> values; };

// Area average when shrinking, linear when enlarging.
std::vector<Weights> resample_weights(int from, int to) {
    std::vector<Weights> result(to);
    const double ratio = static_cast<double>(from) / to, radius = std::max(1.0, ratio) / 2 + (ratio < 1 ? 0.5 : 0);
    for (int i = 0; i < to; ++i) {
        const double centre = (i + 0.5) * ratio;
        const int first = std::max(0, static_cast<int>(std::floor(centre - radius)));
        const int last = std::min(from - 1, static_cast<int>(std::ceil(centre + radius)) - 1);
        auto& weights = result[i];
        weights.first = first;
        float total = 0;
        for (int source = first; source <= last; ++source) {
            const double weight = ratio >= 1
                ? std::min<double>(source + 1, centre + radius) - std::max<double>(source, centre - radius)
                : 1 - std::abs(source + 0.5 - centre);
            weights.values.push_back(static_cast<float>(std::max(0.0, weight)));
            total += weights.values.back();
        }
        for (auto& weight : weights.values) weight /= total;
    }
    return result;
}

Image resample(const Image& in, int width, int height) {
    if (in.width == width && in.height == height) return in;
    const auto columns = resample_weights(in.width, width), rows = resample_weights(in.height, height);
    const auto accumulate = [](Colour& sum, const Colour& value, float weight) {
        sum.r += value.r * weight; sum.g += value.g * weight; sum.b += value.b * weight; sum.a += value.a * weight;
    };
    Image across{width, in.height, std::vector<Colour>(static_cast<std::size_t>(width) * in.height)};
    for (int y = 0; y < in.height; ++y)
        for (int x = 0; x < width; ++x)
            for (std::size_t i = 0; i < columns[x].values.size(); ++i)
                accumulate(across.pixels[static_cast<std::size_t>(y) * width + x],
                           in.at(columns[x].first + static_cast<int>(i), y), columns[x].values[i]);
    Image out{width, height, std::vector<Colour>(static_cast<std::size_t>(width) * height)};
    for (int y = 0; y < height; ++y)
        for (std::size_t i = 0; i < rows[y].values.size(); ++i)
            for (int x = 0; x < width; ++x)
                accumulate(out.pixels[static_cast<std::size_t>(y) * width + x],
                           across.at(x, rows[y].first + static_cast<int>(i)), rows[y].values[i]);
    return out;
}

// Turn the steps of shaded areas into gradients, leaving every real edge alone.
Image soften(const Image& in, int radius) {
    if (radius < 2) return in;
    Image image = in;
    for (const auto& [dx, dy] : {std::pair{1, 0}, std::pair{0, 1}}) {
        const Image source = image;
        for (int y = 0; y < in.height; ++y) {
            for (int x = 0; x < in.width; ++x) {
                const auto& centre = source.at(x, y);
                Colour sum{};
                float total = 0;
                for (int step = -radius; step <= radius; ++step) {
                    const auto& other = source.at(x + dx * step, y + dy * step);
                    const float weight = std::max(0.0F, 1 - distance(centre, other) / 18.0F) * static_cast<float>(radius + 1 - std::abs(step));
                    sum = {sum.r + other.r * weight, sum.g + other.g * weight, sum.b + other.b * weight, sum.a + other.a * weight};
                    total += weight;
                }
                image.pixels[static_cast<std::size_t>(y) * in.width + x] = {sum.r / total, sum.g / total, sum.b / total, sum.a / total};
            }
        }
    }
    return image;
}

const Art& artwork(const std::vector<std::uint8_t>& source, int width, int height, int out_w, int out_h, bool keyed) {
    std::uint64_t key = 1469598103934665603ULL;
    const auto add = [&key](std::uint64_t value) { key = (key ^ value) * 1099511628211ULL; key ^= key >> 29; };
    std::size_t at = 0;
    for (; at + 8 <= source.size(); at += 8) {
        std::uint64_t word;
        std::memcpy(&word, source.data() + at, 8);
        add(word);
    }
    for (; at < source.size(); ++at) add(source[at]);
    add(static_cast<std::uint64_t>(width) << 32 | static_cast<unsigned>(height));
    add(static_cast<std::uint64_t>(out_w) << 32 | static_cast<unsigned>(out_h));
    add(keyed);
    if (const auto found = state.art.find(key); found != state.art.end()) return found->second;

    constexpr std::size_t limit = 48U << 20;
    if (state.art_bytes > limit) {
        state.art.clear();
        state.art_bytes = 0;
    }
    Image image{width, height, {}};
    image.pixels.reserve(source.size());
    bool transparent = false;
    for (const auto index : source) {
        if (keyed && !index) {
            image.pixels.push_back({0, 0, 0, 0});
            transparent = true;
            continue;
        }
        const auto& c = state.palette[index];
        image.pixels.push_back({static_cast<float>(c.red), static_cast<float>(c.green), static_cast<float>(c.blue), 255});
    }
    if (out_w > width || out_h > height) image = enlarge(image);
    if (out_w > width * 2 || out_h > height * 2) image = enlarge(image);
    image = soften(image, image.width / width);
    image = resample(image, out_w, out_h);
    // Spread each colour over its two nearest palette entries. The pattern is
    // finer than an original pixel, and hides the palette's coarse dark greys.
    const bool dither = out_w >= width * 2 && out_h >= height * 2;

    Art art{out_w, out_h, {}, {}};
    art.index.reserve(image.pixels.size());
    if (transparent) art.alpha.reserve(image.pixels.size());
    const bool exact = state.editor && !state.colors.empty();
    if (exact) art.color.reserve(image.pixels.size());
    for (std::size_t i = 0; i < image.pixels.size(); ++i) {
        const auto& c = image.pixels[i];
        const float undo = c.a > 0.5F ? 255.0F / c.a : 0.0F; // Colours are weighted by coverage.
        const float r = c.r * undo, g = c.g * undo, b = c.b * undo;
        art.index.push_back(dither ? dithered(r, g, b, static_cast<int>(i % out_w), static_cast<int>(i / out_w)) : closest(r, g, b));
        if (transparent) art.alpha.push_back(static_cast<std::uint8_t>(std::clamp(c.a + 0.5F, 0.0F, 255.0F)));
        if (exact) {
            const auto level = [](float value) { return static_cast<std::uint32_t>(std::clamp(value + 0.5F, 0.0F, 255.0F)); };
            art.color.push_back(0xFF000000U | level(r) << 16 | level(g) << 8 | level(b));
        }
    }
    state.art_bytes += art.index.size() + art.alpha.size() + art.color.size() * sizeof(std::uint32_t);
    return state.art.insert_or_assign(key, std::move(art)).first->second;
}

void draw(const Art& art, int x, int y, const Rect& clip, int opacity = 255) {
    const auto area = intersect(clip, {x, y, x + art.width, y + art.height});
    if (area.empty()) return;
    for (int row = area.top; row < area.bottom; ++row) {
        const auto offset = static_cast<std::size_t>(row - y) * art.width + (area.left - x);
        auto* out = pixel(area.left, row);
        const int count = area.right - area.left;
        if (art.alpha.empty()) {
            std::memcpy(out, art.index.data() + offset, count);
            if (art.color.empty()) drop_colors(area.left, row, count);
            else std::copy_n(art.color.data() + offset, count, full_color(area.left, row));
        } else if (!art.color.empty()) {
            auto* better = full_color(area.left, row);
            for (int i = 0; i < count; ++i) {
                const int alpha = art.alpha[offset + i] * opacity / 255;
                if (alpha <= 8) continue;
                better[i] = mix_colors(better[i] ? better[i] : entry_color(out[i]), art.color[offset + i], alpha >= 247 ? 255 : alpha);
                blend(out[i], nullptr, art.index[offset + i], alpha);
            }
        } else {
            auto* better = full_color(area.left, row);
            for (int i = 0; i < count; ++i) blend(out[i], better ? better + i : nullptr, art.index[offset + i], art.alpha[offset + i] * opacity / 255);
        }
    }
}

void fill(const Rect& area, int color) {
    if (area.empty()) return;
    for (int y = area.top; y < area.bottom; ++y) {
        std::memset(pixel(area.left, y), color, area.right - area.left);
        drop_colors(area.left, y, area.right - area.left);
    }
}

// ---------------------------------------------------------------- pictures

// The view for drawing at a place in the current frame.
View view_at(double x, double y) {
    if (state.view != &state.map_view || !view3d::Active()) return *state.view;
    if (state.anchored) { x = state.anchor.x; y = state.anchor.y; }
    const auto spot = (state.anchored ? view3d::ProjectFoot : static_cast<view3d::Spot (*)(double, double)>(view3d::Project))(
        x + view_pixel_origin.x, y - top_bar + view_pixel_origin.y);
    View view = state.map_view;
    view.scale_x = view.scale_y = spot.scale;
    view.origin_x += static_cast<int>(std::lround(spot.x - x * spot.scale));
    view.origin_y += static_cast<int>(std::lround(spot.y - (y - top_bar) * spot.scale));
    view.unclipped = true;
    return view;
}

struct Source { const std::uint8_t* rgb; int pitch; double left, top, width, height; };

// Where each output column or row reads from. Beyond the picture it continues
// as a mirror image that fades to black. A picture inside a light frame only
// lets the frame fade out, since a mirror image would double it.
struct Taps {
    int count{};
    std::vector<int> index;
    std::vector<float> weight, light;

    Taps(double from, double length, int out, int start, int inner, bool framed) {
        const double ratio = length / inner, radius = std::max(1.0, ratio) / 2 + (ratio < 1 ? 0.5 : 0);
        count = static_cast<int>(std::ceil(2 * radius)) + 1;
        const int low = static_cast<int>(from), high = static_cast<int>(std::lround(from + length)) - 1;
        for (int i = 0; i < out; ++i) {
            const double centre = from + (i - start + 0.5) * ratio;
            const int first = static_cast<int>(std::floor(centre - radius));
            float total = 0;
            for (int tap = 0; tap < count; ++tap) {
                const int at = first + tap;
                const double share = ratio >= 1 ? std::min<double>(at + 1, centre + radius) - std::max<double>(at, centre - radius)
                                                : 1 - std::abs(at + 0.5 - centre);
                const int mirrored = framed ? at : at < low ? 2 * low - 1 - at : at > high ? 2 * high + 1 - at : at;
                index.push_back(std::clamp(mirrored, low, high));
                weight.push_back(static_cast<float>(std::max(0.0, share)));
                total += weight.back();
            }
            for (int tap = count; tap; --tap) weight[weight.size() - tap] /= total;
            const int beyond = i < start ? start - i : i >= start + inner ? i - start - inner + 1 : 0;
            const int margin = i < start ? start : out - start - inner;
            light.push_back(beyond ? std::pow(1.0F - static_cast<float>(beyond) / static_cast<float>(margin + 1), framed ? 3.0F : 1.4F) : 1.0F);
        }
    }
};

bool light_frame(const Source& source) {
    const auto light = [&](double column) {
        double sum = 0;
        const int rows = static_cast<int>(source.height);
        for (int row = 0; row < rows; ++row) {
            const auto* p = source.rgb + ((static_cast<std::size_t>(source.top) + row) * source.pitch + static_cast<std::size_t>(column)) * 3;
            sum += p[0] * 0.3 + p[1] * 0.6 + p[2] * 0.1;
        }
        return sum / rows > 40;
    };
    return light(source.left) && light(source.left + source.width - 1);
}

// Many backgrounds end in a bright one-pixel line. Leave it outside.
Source without_rim(Source source, double pixel) {
    source.left += pixel;
    source.top += pixel;
    source.width -= 2 * pixel;
    source.height -= 2 * pixel;
    return source;
}

// Scale a colour picture to `inner`, in palette colours. `area` may be larger.
void paint(const Source& source, const Rect& area, const Rect& inner, std::uint8_t* out, int out_pitch) {
    const int width = area.right - area.left, height = area.bottom - area.top;
    const bool framed = (width > inner.right - inner.left || height > inner.bottom - inner.top) && light_frame(source);
    const Taps across(source.left, source.width, width, inner.left - area.left, inner.right - inner.left, framed);
    const Taps down(source.top, source.height, height, inner.top - area.top, inner.bottom - inner.top, framed);
    const auto rows = [&](int from, int to) {
        const int slots = down.count;
        std::vector<std::vector<float>> cache(slots, std::vector<float>(static_cast<std::size_t>(width) * 3));
        std::vector<int> held(slots, -1);
        std::vector<float> sum(static_cast<std::size_t>(width) * 3);
        for (int y = from; y < to; ++y) {
            std::fill(sum.begin(), sum.end(), 0.0F);
            for (int tap = 0; tap < down.count; ++tap) {
                const auto at = static_cast<std::size_t>(y) * down.count + tap;
                const float weight = down.weight[at] * down.light[y];
                if (weight == 0) continue;
                const int row = down.index[at], slot = row % slots;
                auto& line = cache[slot];
                if (held[slot] != row) {
                    held[slot] = row;
                    const auto* in = source.rgb + static_cast<std::size_t>(row) * source.pitch * 3;
                    for (int x = 0; x < width; ++x) {
                        float r = 0, g = 0, b = 0;
                        for (int i = x * across.count, end = i + across.count; i < end; ++i) {
                            const auto* p = in + across.index[i] * 3;
                            r += p[0] * across.weight[i];
                            g += p[1] * across.weight[i];
                            b += p[2] * across.weight[i];
                        }
                        line[x * 3] = r * across.light[x];
                        line[x * 3 + 1] = g * across.light[x];
                        line[x * 3 + 2] = b * across.light[x];
                    }
                }
                for (std::size_t i = 0; i < sum.size(); ++i) sum[i] += line[i] * weight;
            }
            auto* target = out + static_cast<std::size_t>(y) * out_pitch;
            for (int x = 0; x < width; ++x) {
                float r = sum[x * 3], g = sum[x * 3 + 1], b = sum[x * 3 + 2];
                if (const float light = across.light[x] * down.light[y]; light < 1 && !framed) {
                    // Nothing in the margins may look like a second button,
                    // but a bright picture must not end in a hard line.
                    const float near = std::max(0.0F, (light - 0.85F) / 0.15F);
                    const float brightest = 26 + 229 * near * near;
                    const float bright = r * 0.3F + g * 0.6F + b * 0.1F;
                    const float dim = bright > brightest ? brightest / bright : 1.0F;
                    r *= dim; g *= dim; b *= dim;
                }
                target[x] = dithered(r, g, b, x + area.left, y + area.top);
            }
        }
    };
    const int workers = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 4);
    std::vector<std::thread> threads;
    for (int i = 1; i < workers; ++i) threads.emplace_back(rows, height * i / workers, height * (i + 1) / workers);
    rows(0, height / workers);
    for (auto& thread : threads) thread.join();
}

struct Placement { Rect area, inner; };

// A picture as wide as the menu also covers the margins beside it.
Placement placement(int x, int y, int width, int height, bool margins) {
    const auto inner = state.view->Area(x, y, width, height);
    auto area = inner;
    if (margins && x == 0 && width == menu_width) {
        area.left = 0;
        area.right = state.width;
        if (y == 0 && height == menu_height) { area.top = 0; area.bottom = state.height; }
    }
    return {area, inner};
}

std::vector<std::uint8_t> to_rgb(const std::uint8_t* pixels, int width, int height) {
    std::vector<std::uint8_t> rgb;
    rgb.reserve(static_cast<std::size_t>(width) * height * 3);
    for (std::size_t i = 0; i < static_cast<std::size_t>(width) * height; ++i) {
        const auto& c = state.palette[pixels[i]];
        rgb.insert(rgb.end(), {c.red, c.green, c.blue});
    }
    return rgb;
}

// Large or upscaled menu artwork. False leaves it to the general path.
bool menu_picture(const Rect& bounds, int x, int y, const TILE_BITMAP* source, int sx, int sy, int width, int height) {
    const auto fingerprint = hd_art::Fingerprint(source->pixels, source->width, source->height);
    std::uint64_t key = fingerprint;
    for (const int part : {x, y, sx, sy, width, height}) key = (key ^ static_cast<unsigned>(part)) * 1099511628211ULL;
    auto found = state.art.find(key);
    const auto place = placement(x, y, width, height, true);
    if (found == state.art.end()) {
        const auto* better = hd_art::Find(fingerprint);
        if (!better && (width < 256 || height < 128)) return false;
        Art art{place.area.right - place.area.left, place.area.bottom - place.area.top, {}, {}};
        art.index.resize(static_cast<std::size_t>(art.width) * art.height);
        std::vector<std::uint8_t> plain;
        if (!better) plain = to_rgb(source->pixels, source->width, source->height);
        const double scale_x = better ? static_cast<double>(better->width) / source->width : 1;
        const double scale_y = better ? static_cast<double>(better->height) / source->height : 1;
        Source whole{better ? better->rgb.data() : plain.data(), better ? better->width : source->width,
                     sx * scale_x, sy * scale_y, width * scale_x, height * scale_y};
        if (width == menu_width && height == menu_height) whole = without_rim(whole, scale_x);
        paint(whole, place.area, place.inner, art.index.data(), art.width);
        state.art_bytes += art.index.size();
        found = state.art.insert_or_assign(key, std::move(art)).first;
    }
    draw(found->second, place.area.left, place.area.top, bounds);
    return true;
}

// ---------------------------------------------------------------- text

const std::vector<std::uint8_t>& font_atlas() {
    static const auto atlas = [] {
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(ui_font_width) * ui_font_height);
        auto size = static_cast<std::uint32_t>(pixels.size());
        if (zlib_uncompress(pixels.data(), &size, ui_font_pixels, sizeof ui_font_pixels) != 0) std::fill(pixels.begin(), pixels.end(), 0);
        return pixels;
    }();
    return atlas;
}

enum Face { square, heading }; // In the order of tools/generate_ui_font.py.

const Glyph& glyph(Face face, int code, double em_x, double em_y) {
    const auto key = static_cast<std::uint64_t>(face) << 56 | static_cast<std::uint64_t>(code) | static_cast<std::uint64_t>(em_x * 16 + 0.5) << 8 |
                     static_cast<std::uint64_t>(em_y * 16 + 0.5) << 32;
    if (const auto found = state.glyphs.find(key); found != state.glyphs.end()) return found->second;
    if (state.glyphs.size() > 4096) state.glyphs.clear();
    const auto& source = ui_font_glyphs[face][code - ui_font_first];
    const auto& atlas = font_atlas();
    Image image{source.width, ui_font_height, {}};
    for (int y = 0; y < ui_font_height; ++y)
        for (int x = 0; x < source.width; ++x)
            image.pixels.push_back({0, 0, 0, static_cast<float>(atlas[static_cast<std::size_t>(y) * ui_font_width + source.x + x])});
    // Keep the baseline on a whole pixel.
    Glyph result;
    result.width = std::max(1, static_cast<int>(std::lround(source.width * em_x / ui_font_em)));
    result.above = std::max(1, static_cast<int>(std::lround(ui_font_above * em_y / ui_font_em)));
    result.height = std::max(1, static_cast<int>(std::lround(static_cast<double>(result.above) * ui_font_height / ui_font_above)));
    result.left = static_cast<int>(std::floor(source.left * em_x / ui_font_em + 0.5));
    image = resample(image, result.width, result.height);
    result.alpha.reserve(image.pixels.size());
    for (const auto& c : image.pixels) result.alpha.push_back(static_cast<std::uint8_t>(std::clamp(c.a + 0.5F, 0.0F, 255.0F)));
    if (face == heading) {
        // The rim is about half a pixel of the original letters, 14 pixels tall.
        const int reach = std::max(1, static_cast<int>(std::lround(em_y * 0.70 / 14 * 0.45)));
        result.core = result.alpha;
        for (int y = 0; y < result.height; ++y) {
            for (int x = 0; x < result.width; ++x) {
                auto& least = result.core[static_cast<std::size_t>(y) * result.width + x];
                for (int dy = -reach; dy <= reach; ++dy) {
                    for (int dx = -reach; dx <= reach; ++dx) {
                        if (dx * dx + dy * dy > reach * reach) continue;
                        const int at_x = x + dx, at_y = y + dy;
                        const bool inside = at_x >= 0 && at_y >= 0 && at_x < result.width && at_y < result.height;
                        least = std::min(least, inside ? result.alpha[static_cast<std::size_t>(at_y) * result.width + at_x] : std::uint8_t{});
                    }
                }
            }
        }
    }
    return state.glyphs.insert_or_assign(key, std::move(result)).first->second;
}

constexpr int heading_height = 20; // Taller sheets are headings.

const Shading& shading(const SheetFont& font, bool shadowed) {
    const auto key = hd_art::Fingerprint(font.pixels, font.width, font.height) ^ static_cast<std::uint64_t>(shadowed);
    if (const auto found = state.styles.find(key); found != state.styles.end()) return found->second;
    auto& result = state.styles[key];
    if (font.height < 8 || font.height > static_cast<int>(result.rows.size()) || font.width < 200) return result;
    result.height = font.height;
    std::array<std::array<int, 256>, 48> counts{};
    std::array<int, 256> total{};
    int clear = 0;
    for (int code = 'A'; code <= 'z'; ++code) {
        for (int y = 0; y < font.height; ++y) {
            for (int x = 0; x < font.widths[code]; ++x) {
                const auto index = font.pixels[y * font.width + font.offsets[code] + x];
                if (!index) { ++clear; continue; }
                ++counts[y][index];
                ++total[index];
            }
        }
    }
    int sum = 0;
    for (const int count : total) sum += count;
    if (!sum) return result;
    if (!clear) {
        const auto most = std::max_element(total.begin(), total.end());
        result.ground = static_cast<int>(most - total.begin());
        sum -= *most;
        *most = 0;
        for (auto& row : counts) row[result.ground] = 0;
        if (!sum) return result;
    }
    const auto brightness = [shadowed](int i) {
        const auto& c = shadowed ? state.palette[palette_remaps[i]] : state.palette[i];
        return c.red * 3 + c.green * 6 + c.blue;
    };
    if (shadowed)
        for (int i = 1; i < 256; ++i)
            if (total[i] * 10 > sum && (!result.shadow || brightness(i) < brightness(result.shadow))) result.shadow = i;
    if (!shadowed && font.height >= heading_height) {
        std::vector<int> shades;
        for (int i = 1; i < 256; ++i) shades.insert(shades.end(), total[i], i);
        const auto at = shades.begin() + static_cast<std::ptrdiff_t>(shades.size() * 2 / 5);
        std::nth_element(shades.begin(), at, shades.end(), [&](int a, int b) { return brightness(a) < brightness(b); });
        result.rim = *at;
    }
    int previous = 0;
    for (int y = 0; y < font.height; ++y) {
        int best = 0;
        if (shadowed) {
            for (int i = 1; i < 256; ++i) if (i != result.shadow && counts[y][i] > counts[y][best]) best = i;
        } else {
            // The darker shades are the soft edges of the letters, so take one
            // from the brighter part of the row.
            std::vector<int> shades;
            for (int i = 1; i < 256; ++i) shades.insert(shades.end(), counts[y][i], i);
            const auto at = shades.begin() + static_cast<std::ptrdiff_t>(shades.size() * 3 / 4);
            std::nth_element(shades.begin(), at, shades.end(), [&](int a, int b) { return brightness(a) < brightness(b); });
            if (at != shades.end()) best = *at;
        }
        if (best) previous = best;
        result.rows[y] = static_cast<std::uint8_t>(previous);
    }
    for (int y = font.height - 2; y >= 0; --y) if (!result.rows[y]) result.rows[y] = result.rows[y + 1];
    // Measure capital height from 'H'.
    int top = font.height, baseline = 0;
    for (int y = 0; y < font.height; ++y) {
        for (int x = 0; x < font.widths['H']; ++x) {
            const auto index = font.pixels[y * font.width + font.offsets['H'] + x];
            if (!index || index == result.shadow || index == result.ground) continue;
            top = std::min(top, y);
            baseline = y + 1;
        }
    }
    result.top = top;
    result.baseline = baseline;
    // The first and last rows of a soft-edged letter are too dark for a crisp one.
    if (!shadowed && baseline > top + 4)
        for (int y = 0; y < font.height; ++y) result.rows[y] = result.rows[std::clamp(y, top + 1, baseline - 2)];
    return result;
}

constexpr double capital_height = 0.70; // In ems, the same in both faces.

double text_width(Face face, const std::uint8_t* text, int length, double em) {
    double width = 0;
    for (int i = 0; i < length; ++i)
        if (text[i] >= ui_font_first) width += ui_font_glyphs[face][text[i] - ui_font_first].advance / 64.0 * em / ui_font_em;
    return width;
}

struct Run {
    Face face;
    const std::uint8_t* text;
    int length;
    double left;
    int baseline;
    double em, stretch, spacing;
    int drop; // Shadow offset in window pixels; none when zero.
    int rim = 0; // Palette index of the outline; none when zero.
};

template<class Shade>
void draw_text(const Rect& bounds, const Run& run, std::uint8_t shadow, const Shade& shade) {
    enum { drop, rim, fill };
    for (const int pass : {drop, rim, fill}) {
        if ((pass == drop && !run.drop) || (pass == rim && !run.rim)) continue;
        const int offset = pass == drop ? run.drop : 0;
        double pen = run.left;
        for (int i = 0; i < run.length; ++i) {
            const int code = run.text[i];
            if (code < ui_font_first) continue;
            const auto& shape = glyph(run.face, code, run.em * run.stretch, run.em);
            const int x = static_cast<int>(std::lround(pen)) + shape.left + offset, y = run.baseline - shape.above + offset;
            const auto area = intersect(bounds, {x, y, x + shape.width, y + shape.height});
            for (int row = area.top; row < area.bottom; ++row) {
                const std::uint8_t color = pass == fill ? shade(row) : pass == rim ? static_cast<std::uint8_t>(run.rim) : shadow;
                const auto* alpha = (pass == fill && run.rim ? shape.core : shape.alpha).data() + static_cast<std::size_t>(row - y) * shape.width;
                auto* out = pixel(area.left, row);
                auto* better = full_color(area.left, row);
                for (int column = area.left; column < area.right; ++column) blend(*out++, better ? better++ : nullptr, color, alpha[column - x]);
            }
            pen += text_width(run.face, run.text + i, 1, run.em) * run.stretch + run.spacing;
        }
    }
}

} // namespace

// -------------------------------------------------------------------- setup

bool Configure(int width, int height, int frame_w, int frame_h, MapScale wanted, bool smooth_map, bool full_color) {
    if (width < frame_w || height < frame_h || frame_w < 640 || frame_h < 480) return false;
    try {
        state.pixels.assign(static_cast<std::size_t>(width) * height, 0);
        state.width = width;
        state.height = height;
        state.frame_w = frame_w;
        state.frame_h = frame_h;
        state.smooth_map = smooth_map;
        auto& view = state.interface_view;
        view = {};
        view.width = frame_w;
        view.height = frame_h;
        view.scale_x = static_cast<double>(width) / frame_w;
        view.scale_y = static_cast<double>(height) / frame_h;
        view.text_scale = view.scale_y;
        view.bounds = {0, 0, width, height};
        const bool scene = view3d::Wanted() && full_color && (wanted.shrink <= 1 || wanted.plain);
        if (scene && wanted.plain) { wanted.scale = wanted.plain; wanted.shrink = 1; }
        // The map must fill the smallest view the game supports.
        const int shrink = wanted.scale == 1 ? std::max(1, wanted.shrink) : 1;
        const int view_w = view.X(frame_w - side_bar), view_h = height - view.Y(top_bar);
        const int map_scale = std::clamp(wanted.scale, 1, std::max(1, std::min(view_w / 448, view_h / 448)));
        state.map_scale = map_scale;
        state.map_shrink = shrink;
        state.editor = wanted.editor;
        state.map_w = (view_w + map_scale - 1) / map_scale * shrink + side_bar;
        state.map_h = (view_h + map_scale - 1) / map_scale * shrink + top_bar;
        const int detail = std::max(2, map_scale); // Pixels for one of the game's at the normal zoom.
        if (scene) {
            const auto box = view3d::Configure(view_w, view_h, detail);
            state.map_w = box.width + side_bar;
            state.map_h = box.height + top_bar;
        }
        state.map.assign(static_cast<std::size_t>(state.map_w) * state.map_h, 0);
        auto& map = state.map_view;
        map = {};
        map.logical = state.map.data();
        map.width = state.map_w;
        map.height = state.map_h;
        map.scale_x = map.scale_y = static_cast<double>(map_scale) / shrink;
        map.origin_y = view.Y(top_bar);
        map.logical_top = top_bar;
        map.text_scale = std::max<double>(map_scale, view.scale_y);
        map.bounds = {0, map.origin_y, view_w, height};
        if (full_color) state.colors.assign(state.pixels.size(), 0);
        // At its original size the battlefield has no room for more detail.
        if (scene) {
            constexpr int largest = 4096; // Every graphics card takes textures of this size.
            const int ground = std::clamp(largest / (std::max(state.map_w - side_bar, state.map_h - top_bar) + 48), 1, detail);
            hd_battle::ConfigureScene(state.map_w - side_bar, state.map_h - top_bar, ground, std::min(detail + 1, 4));
        } else if (full_color && (map_scale > 1 || wanted.editor)) hd_battle::Configure(state.map_w - side_bar, state.map_h - top_bar, map_scale);
    } catch (const std::bad_alloc&) {
        Disable();
        return false;
    }
    state.view = &state.interface_view;
    return state.active = true;
}

bool ConfigureMenu(int width, int height) {
    if (width < menu_width || height < menu_height) return false;
    try {
        state.pixels.assign(static_cast<std::size_t>(width) * height, 0);
    } catch (const std::bad_alloc&) {
        Disable();
        return false;
    }
    state.menu = true;
    state.width = width;
    state.height = height;
    state.frame_w = menu_width;
    state.frame_h = menu_height;
    auto& view = state.interface_view;
    view = {};
    view.width = menu_width;
    view.height = menu_height;
    view.scale_x = view.scale_y = view.text_scale = std::min(static_cast<double>(width) / menu_width, static_cast<double>(height) / menu_height);
    view.origin_x = (width - static_cast<int>(std::lround(menu_width * view.scale_x))) / 2;
    view.origin_y = (height - static_cast<int>(std::lround(menu_height * view.scale_y))) / 2;
    view.bounds = {0, 0, width, height};
    state.view = &view;
    return state.active = true;
}

void SetPalette(const std::uint8_t* rgb, int stride) {
    for (auto& color : menu_palette) {
        color = {rgb[0], rgb[1], rgb[2], 0};
        rgb += stride;
    }
}

double ScaleX() noexcept { return state.interface_view.scale_x; }
double ScaleY() noexcept { return state.interface_view.scale_y; }
bool Menu() noexcept { return state.active && state.menu; }
bool Editor() noexcept { return state.active && state.editor; }

void Picture(const std::uint8_t* pixels, int source_width, int source_height, int x, int y, int width, int height, bool margins) {
    if (!Menu() || state.suspended) return;
    refresh_palette();
    const auto place = placement(x, y, width, height, margins);
    const auto visible = intersect(place.area, state.view->bounds);
    if (place.area.empty() || visible.left != place.area.left || visible.top != place.area.top ||
        visible.right != place.area.right || visible.bottom != place.area.bottom) return;
    const auto* better = hd_art::Find(hd_art::Fingerprint(pixels, source_width, source_height));
    std::vector<std::uint8_t> plain;
    if (!better) plain = to_rgb(pixels, source_width, source_height);
    const int w = better ? better->width : source_width, h = better ? better->height : source_height;
    Source whole{better ? better->rgb.data() : plain.data(), w, 0, 0, static_cast<double>(w), static_cast<double>(h)};
    if (margins) whole = without_rim(whole, static_cast<double>(w) / source_width);
    paint(whole, place.area, place.inner, pixel(place.area.left, place.area.top), state.width);
}

void Disable() {
    state = {};
    view3d::Disable();
    hd_battle::Disable();
}
bool Active() noexcept { return state.active; }
int Width() noexcept { return state.width; }
int Height() noexcept { return state.height; }
const std::uint8_t* Pixels() noexcept { return state.pixels.data(); }
const std::uint32_t* Colors() noexcept { return state.colors.empty() ? nullptr : state.colors.data(); }
void Clear() {
    std::ranges::fill(state.pixels, std::uint8_t{});
    std::ranges::fill(state.colors, 0U);
}

void ClearToBlack() {
    if (!Menu() || state.suspended) return;
    refresh_palette();
    std::fill(state.pixels.begin(), state.pixels.end(), closest(0, 0, 0));
}

int MapFrameWidth() noexcept { return state.map_w; }
int MapFrameHeight() noexcept { return state.map_h; }
int MapX(int x) noexcept {
    return state.active ? static_cast<int>(std::floor((x + 0.5) * state.interface_view.scale_x / state.map_view.scale_x)) : x;
}
int MapY(int y) noexcept {
    if (!state.active) return y;
    return top_bar + static_cast<int>(std::floor(((y + 0.5) * state.interface_view.scale_y - state.map_view.origin_y) / state.map_view.scale_y));
}
bool Scene() noexcept { return state.active && view3d::Active(); }

Area MapArea() noexcept {
    const auto& area = state.map_view.bounds;
    return {area.left, area.top, area.right - area.left, area.bottom - area.top};
}

namespace {
view3d::Point in_window(int x, int y) {
    return {(x + 0.5) * state.interface_view.scale_x, (y + 0.5) * state.interface_view.scale_y - state.map_view.origin_y};
}
PATH_POINT whole(const view3d::Point& place) { return {static_cast<int>(std::floor(place.x)), static_cast<int>(std::floor(place.y))}; }
} // namespace

PATH_POINT MapPoint(int x, int y) {
    const auto place = in_window(x, y);
    return whole(view3d::Unproject(place.x, place.y));
}

PATH_POINT ScreenPoint(int x, int y) {
    const auto spot = view3d::Project(x, y);
    return whole({spot.x / state.interface_view.scale_x, (spot.y + state.map_view.origin_y) / state.interface_view.scale_y});
}

bool PickSprite(int x, int y, int index, PATH_POINT& found) {
    const auto place = in_window(x, y);
    view3d::Point result;
    if (!view3d::Pick(place.x, place.y, index, result)) return false;
    found = whole(result);
    return true;
}

void Zoom(double steps, int x, int y) {
    if (!Scene()) return;
    const auto area = state.map_view.bounds;
    auto place = in_window(x, y);
    if (place.x < 0 || place.y < 0 || place.x >= area.right || place.y >= area.bottom - area.top)
        place = {area.right / 2.0, (area.bottom - area.top) / 2.0};
    view3d::Zoom(steps, place.x, place.y);
}

Anchor::Anchor(PATH_POINT foot) noexcept { state.anchored = true; state.anchor = foot; }
Anchor::~Anchor() { state.anchored = false; }

double MapPixel() noexcept { return state.active ? state.interface_view.scale_x / state.map_view.scale_x : 1; }

TILE_BITMAP Frame() noexcept {
    return state.active ? TILE_BITMAP{state.pixels.data(), 1, state.width, state.height} : *Backbuf_GetBackbuffer();
}
TILE_BITMAP MapFrame() noexcept {
    return state.active ? TILE_BITMAP{state.map.data(), 1, state.map_w, state.map_h} : *Backbuf_GetBackbuffer();
}

int OpaqueBlack() {
    int best = 1;
    const auto sum = [](int i) { return saved_video_palette[i].red + saved_video_palette[i].green + saved_video_palette[i].blue; };
    for (int i = 2; i < 256; ++i) if (sum(i) < sum(best)) best = i;
    return best;
}

bool Mirrors(const TILE_BITMAP* target) noexcept {
    if (!state.active || state.suspended || !state.view || !target || !target->pixels) return false;
    if (state.view == &state.map_view) return target->pixels == state.map_view.logical;
    const auto* frame = Backbuf_GetBackbuffer();
    return frame && target->pixels == frame->pixels;
}

Suspend::Suspend() noexcept { ++state.suspended; }
Suspend::~Suspend() { --state.suspended; }

// -------------------------------------------------------------- battlefield

namespace {

// Every pixel on the canvas is the average of a square of battlefield pixels.
void shrink_map() {
    const auto area = state.map_view.bounds;
    const int n = state.map_shrink, frame = state.map_w - side_bar, half = n * n / 2;
    const auto* detailed = hd_battle::Active() ? hd_battle::Pixels() : nullptr;
    const auto* plain = state.map.data() + static_cast<std::size_t>(top_bar) * state.map_w;
    std::array<std::uint32_t, 256> colours;
    for (int i = 0; i < 256; ++i) colours[i] = entry_color(static_cast<std::uint8_t>(i));
    const auto rows = [&](int from, int to) {
        for (int y = from; y < to; ++y) {
            auto* out = pixel(area.left, y);
            auto* better = full_color(area.left, y);
            const auto row = static_cast<std::size_t>(y - area.top) * n;
            for (int x = 0; x < area.right - area.left; ++x) {
                unsigned red = half, green = half, blue = half;
                for (int dy = 0; dy < n; ++dy) {
                    const auto* colour = detailed ? detailed + (row + dy) * frame + x * n : nullptr;
                    const auto* index = plain + (row + dy) * state.map_w + x * n;
                    for (int dx = 0; dx < n; ++dx) {
                        const auto c = colour ? colour[dx] : colours[index[dx]];
                        red += c >> 16 & 255;
                        green += c >> 8 & 255;
                        blue += c & 255;
                    }
                }
                red /= n * n; green /= n * n; blue /= n * n;
                if (better) better[x] = 0xFF000000U | red << 16 | green << 8 | blue;
                out[x] = better ? plain[row * state.map_w + x * n]
                                : closest(static_cast<float>(red), static_cast<float>(green), static_cast<float>(blue));
            }
        }
    };
    const int workers = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 4), height = area.bottom - area.top;
    std::vector<std::thread> threads;
    for (int i = 1; i < workers; ++i) threads.emplace_back(rows, area.top + height * i / workers, area.top + height * (i + 1) / workers);
    rows(area.top, area.top + height / workers);
    for (auto& thread : threads) thread.join();
}

} // namespace

void BeginMap() {
    if (!state.active) return;
    refresh_palette();
    auto* target = Backbuf_GetBackbuffer();
    state.interface_target = *target;
    target->pixels = state.map.data();
    target->width = state.map_w;
    target->height = state.map_h;
    state.view = nullptr;
    view3d::BeginScene();
}

void BeginMapOverlay() {
    if (!state.active) return;
    if (view3d::Active()) {
        hd_battle::PlacePreview();
        view3d::FinishScene();
        const auto area = state.map_view.bounds;
        for (int y = area.top; y < area.bottom; ++y) {
            std::fill_n(pixel(area.left, y), area.right - area.left, std::uint8_t{});
            std::fill_n(full_color(area.left, y), area.right - area.left, see_through);
        }
        state.view = &state.map_view;
        return;
    }
    if (state.map_shrink > 1) {
        shrink_map();
        state.view = &state.map_view;
        return;
    }
    const auto area = state.map_view.bounds;
    const std::uint8_t* source = state.map.data() + static_cast<std::size_t>(top_bar) * state.map_w;
    int pitch = state.map_w, scale = state.map_scale;
    if (hd_battle::Active()) {
        const int width = area.right - area.left, frame = (state.map_w - side_bar) * scale;
        for (int y = area.top; y < area.bottom; ++y)
            std::memcpy(full_color(area.left, y), hd_battle::Pixels() + static_cast<std::size_t>(y - area.top) * frame, width * sizeof(std::uint32_t));
    } else {
        for (int y = area.top; y < area.bottom; ++y) drop_colors(area.left, y, area.right - area.left);
    }
    if (state.smooth_map && scale >= 2 && !hd_battle::Active()) {
        // Scale2x keeps every pixel a palette colour, so it works on the indexed frame.
        const int w = state.map_w - side_bar, h = state.map_h - top_bar;
        state.smoothed.resize(static_cast<std::size_t>(w) * h * 4);
        for (int y = 0; y < h; ++y) {
            const auto* row = source + static_cast<std::size_t>(y) * pitch;
            const auto* above = y ? row - pitch : row;
            const auto* below = y + 1 < h ? row + pitch : row;
            auto* upper = state.smoothed.data() + static_cast<std::size_t>(y) * w * 4;
            auto* lower = upper + 2 * w;
            for (int x = 0; x < w; ++x) {
                const auto b = above[x], h_ = below[x], e = row[x], d = row[x ? x - 1 : x], f = row[x + 1 < w ? x + 1 : x];
                const bool edge = b != h_ && d != f;
                upper[2 * x] = edge && d == b ? d : e;
                upper[2 * x + 1] = edge && b == f ? f : e;
                lower[2 * x] = edge && d == h_ ? d : e;
                lower[2 * x + 1] = edge && h_ == f ? f : e;
            }
        }
        source = state.smoothed.data();
        pitch = 2 * w;
        // Sample the doubled frame at half the zoom.
        for (int y = area.top; y < area.bottom; ++y) {
            auto* out = pixel(area.left, y);
            const int from = (y - area.top) * 2 / scale;
            if (y > area.top && from == (y - 1 - area.top) * 2 / scale) {
                std::memcpy(out, out - state.width, area.right - area.left);
                continue;
            }
            const auto* in = source + static_cast<std::size_t>(from) * pitch;
            if (scale == 2) std::memcpy(out, in, area.right - area.left);
            else for (int x = 0; x < area.right - area.left; ++x) out[x] = in[x * 2 / scale];
        }
    } else {
        const int width = area.right - area.left;
        for (int y = area.top; y < area.bottom; ++y) {
            auto* out = pixel(area.left, y);
            const int row = (y - area.top) / scale;
            if ((y - area.top) % scale) {
                std::memcpy(out, out - state.width, width);
                continue;
            }
            const auto* in = source + static_cast<std::size_t>(row) * pitch;
            if (scale == 1) std::memcpy(out, in, width);
            else for (int x = 0; x < width; x += scale) std::memset(out + x, *in++, std::min(scale, width - x));
        }
    }
    state.view = &state.map_view;
}

void EndMap() {
    if (!state.active) return;
    *Backbuf_GetBackbuffer() = state.interface_target;
    state.view = &state.interface_view;
}

// ------------------------------------------------------------------ drawing

void Box(const Clip* clip, int x, int y, int width, int height, int color) {
    const bool everything = state.menu && !clip && x <= 0 && y <= 0 && x + width >= menu_width && y + height >= menu_height;
    const auto view = view_at(x + width / 2.0, y + height / 2.0);
    auto area = view.Area(x, y, width, height);
    if (state.map_shrink > 1 && width > 0 && height > 0) { // Thin lines stay visible on a small map.
        area.right = std::max(area.right, area.left + 1);
        area.bottom = std::max(area.bottom, area.top + 1);
    }
    fill(everything ? view.bounds : intersect(view.Clipped(clip), area), color);
}

namespace {

void stroke(const Rect& bounds, double ax, double ay, double bx, double by, double width, int color) {
    const bool wide = std::abs(bx - ax) >= std::abs(by - ay);
    if (wide ? ax > bx : ay > by) { std::swap(ax, bx); std::swap(ay, by); }
    const double span = wide ? bx - ax : by - ay, slope = span > 0 ? (wide ? by - ay : bx - ax) / span : 0;
    const double thickness = width * std::hypot(1, slope), from = wide ? ax : ay;
    const auto at = [](double value) { return static_cast<int>(std::lround(value)); };
    for (int step = std::max(at(from - width / 2), wide ? bounds.left : bounds.top),
             end = std::min(at(from + span + width / 2), wide ? bounds.right : bounds.bottom); step < end; ++step) {
        const double centre = (wide ? ay : ax) + std::clamp(step + 0.5 - from, 0.0, span) * slope;
        const int first = at(centre - thickness / 2), last = std::max(first + 1, at(centre + thickness / 2));
        fill(intersect(bounds, wide ? Rect{step, first, step + 1, last} : Rect{first, step, last, step + 1}), color);
    }
}

// Darkens or colours what is there. Over the three-dimensional battlefield a cover of one colour does the same.
struct Shade {
    const hd_battle::Tint* tint{}; // None without full colour.
    std::uint32_t cover = 0xFF000000U;
    int alpha{};

    explicit Shade(const std::uint8_t* colors) {
        if (state.colors.empty()) return;
        tint = &hd_battle::FindTint(colors);
        const auto dark = (*tint)(0xFF000000U), light = (*tint)(0xFFFFFFFFU);
        const auto sum = [](std::uint32_t c) { return static_cast<int>((c >> 16 & 255) + (c >> 8 & 255) + (c & 255)); };
        alpha = std::clamp(255 - (sum(light) - sum(dark)) / 3, 1, 255);
        for (const int shift : {0, 8, 16}) cover |= std::min(255U, (dark >> shift & 255) * 255 / alpha) << shift;
    }
    std::uint32_t operator()(std::uint32_t color) const { return color >> 24 == 255 ? (*tint)(color) : mix_colors(color, cover, alpha); }
};

} // namespace

void Line(const Clip* clip, int x1, int y1, int x2, int y2, int color) {
    const auto start = view_at(x1, y1), finish = view_at(x2, y2);
    const bool draped = start.unclipped && !state.anchored; // Each end is at its own place on the ground.
    if (!draped && (x1 == x2 || y1 == y2)) {
        Box(clip, std::min(x1, x2), std::min(y1, y2), std::abs(x2 - x1) + 1, std::abs(y2 - y1) + 1, color);
        return;
    }
    if (draped && state.editor && std::max(std::abs(x2 - x1), std::abs(y2 - y1)) > 24) { // Regions and brushes follow the land.
        const int parts = (std::max(std::abs(x2 - x1), std::abs(y2 - y1)) + 23) / 24;
        const auto between = [parts](int from, int to, int i) { return from + (to - from) * i / parts; };
        for (int i = 0; i < parts; ++i)
            Line(clip, between(x1, x2, i), between(y1, y2, i), between(x1, x2, i + 1), between(y1, y2, i + 1), color);
        return;
    }
    if (draped) {
        const double ax = start.X(x1) + start.scale_x / 2, ay = start.Y(y1) + start.scale_y / 2;
        const double bx = finish.X(x2) + finish.scale_x / 2, by = finish.Y(y2) + finish.scale_y / 2;
        stroke(start.bounds, ax, ay, bx, by, start.scale_x, color);
        return;
    }
    const auto& view = start;
    const auto bounds = view.Clipped(clip);
    const bool wide = std::abs(x2 - x1) >= std::abs(y2 - y1);
    if (wide ? x1 > x2 : y1 > y2) { std::swap(x1, x2); std::swap(y1, y2); }
    const double ax = view.X(x1) + view.scale_x / 2, bx = view.X(x2) + view.scale_x / 2;
    const double ay = view.Y(y1) + view.scale_y / 2, by = view.Y(y2) + view.scale_y / 2;
    // Keep the stroke width even at every angle.
    const double length = std::hypot(bx - ax, by - ay);
    const double thickness = wide ? view.scale_y * length / (bx - ax) : view.scale_x * length / (by - ay);
    const int from = wide ? view.X(x1) : view.Y(y1), to = wide ? view.X(x2 + 1) : view.Y(y2 + 1);
    for (int step = from; step < to; ++step) {
        const double centre = wide ? ay + (step + 0.5 - ax) * (by - ay) / (bx - ax) : ax + (step + 0.5 - ay) * (bx - ax) / (by - ay);
        const int first = static_cast<int>(std::lround(centre - thickness / 2));
        const int last = std::max(first + 1, static_cast<int>(std::lround(centre + thickness / 2)));
        fill(intersect(bounds, wide ? Rect{step, first, step + 1, last} : Rect{first, step, last, step + 1}), color);
    }
}

void Circle(const Clip* clip, int x, int y, int radius, int color) {
    const auto view = view_at(x, y);
    const auto bounds = view.Clipped(clip);
    const double cx = view.X(x) + view.scale_x / 2, cy = view.Y(y) + view.scale_y / 2;
    const double outer = (radius + 0.5) * view.scale_y, inner = std::max(0.0, (radius - 0.5) * view.scale_y);
    const int top = std::max(bounds.top, static_cast<int>(std::floor(cy - outer)));
    const int bottom = std::min(bounds.bottom, static_cast<int>(std::ceil(cy + outer)));
    for (int row = top; row < bottom; ++row) {
        const double dy = row + 0.5 - cy;
        if (std::abs(dy) >= outer) continue;
        const double far = std::sqrt(outer * outer - dy * dy);
        const double near = std::abs(dy) < inner ? std::sqrt(inner * inner - dy * dy) : 0;
        const auto at = [](double value) { return static_cast<int>(std::lround(value)); };
        fill(intersect(bounds, {at(cx - far), row, at(cx - near), row + 1}), color);
        fill(intersect(bounds, {at(cx + near), row, at(cx + far), row + 1}), color);
    }
}

void Remap(const Clip* clip, int x, int y, int width, int height, const std::uint8_t* colors) {
    const auto view = view_at(x + width / 2.0, y + height / 2.0);
    const Shade shade(colors);
    if (view.unclipped && !state.anchored) {
        // A piece of the ground, between its four corners.
        std::array<view3d::Spot, 4> corners;
        for (int i = 0; i < 4; ++i)
            corners[i] = view3d::Project(view_pixel_origin.x + x + (i == 1 || i == 2 ? width : 0),
                                         view_pixel_origin.y + y - top_bar + (i > 1 ? height : 0));
        for (auto& corner : corners) corner.y += state.map_view.origin_y;
        const auto [low, high] = std::ranges::minmax(corners, {}, &view3d::Spot::y);
        for (int row = std::max(view.bounds.top, static_cast<int>(std::lround(low.y)));
             row < std::min(view.bounds.bottom, static_cast<int>(std::lround(high.y))); ++row) {
            double left = 1e9, right = -1e9;
            for (int i = 0; i < 4; ++i) {
                const auto &a = corners[i], &b = corners[(i + 1) % 4];
                const double middle = row + 0.5;
                if ((a.y <= middle) == (b.y <= middle)) continue;
                const double across = std::lerp(a.x, b.x, (middle - a.y) / (b.y - a.y));
                left = std::min(left, across);
                right = std::max(right, across);
            }
            if (left > right) continue;
            const int from = std::max(view.bounds.left, static_cast<int>(std::lround(std::max(left, 0.0))));
            const int to = std::min(view.bounds.right, static_cast<int>(std::lround(right)));
            for (int column = from; column < to; ++column)
                if (auto& out = *full_color(column, row)) out = shade(out);
        }
        return;
    }
    const auto area = intersect(view.Clipped(clip), view.Area(x, y, width, height));
    if (area.empty()) return;
    for (int row = area.top; row < area.bottom; ++row) {
        for (auto *out = pixel(area.left, row), *end = out + (area.right - area.left); out != end; ++out) *out = colors[*out];
        if (shade.tint)
            for (auto *out = full_color(area.left, row), *end = out + (area.right - area.left); out != end; ++out) if (*out) *out = shade(*out);
    }
}

void RemapTriangle(const Clip* clip, int x, int y, int width, int height, const std::uint8_t* colors) {
    // The right angle is at (x, y); each side runs left or up when its size is negative.
    const auto& view = *state.view;
    const auto bounds = view.Clipped(clip);
    const Shade shade(colors);
    const int left = width < 0 ? x + width + 1 : x, top = height < 0 ? y + height + 1 : y;
    const auto area = view.Area(left, top, std::abs(width), std::abs(height));
    const double w = area.right - area.left, h = area.bottom - area.top;
    for (int row = std::max(area.top, bounds.top); row < std::min(area.bottom, bounds.bottom); ++row) {
        const double along = (height < 0 ? area.bottom - row - 0.5 : row + 0.5 - area.top) / h;
        const int extent = static_cast<int>(std::lround(w * (1 - along)));
        const int from = std::max(bounds.left, width < 0 ? area.right - extent : area.left);
        const int to = std::min(bounds.right, width < 0 ? area.right : area.left + extent);
        for (int column = from; column < to; ++column) {
            auto& out = *pixel(column, row);
            out = colors[out];
            if (auto* better = full_color(column, row); better && *better) *better = shade(*better);
        }
    }
}

void Radar(const Clip* clip, int x, int y, const TILE_BITMAP* source, int width, int height, const std::uint8_t* table) {
    const auto& view = *state.view;
    const auto area = intersect(view.Clipped(clip), view.Area(x, y, width, height));
    for (int row = area.top; row < area.bottom; ++row) {
        const int from_y = std::clamp(static_cast<int>((row + 0.5 - view.Y(y)) / view.scale_y), 0, source->height - 1);
        for (int column = area.left; column < area.right; ++column) {
            const int from_x = std::clamp(static_cast<int>((column + 0.5 - view.X(x)) / view.scale_x), 0, source->width - 1);
            auto& out = *pixel(column, row);
            out = palette_remaps[(table[source->pixels[from_y * source->width + from_x]] << 8) | out];
            drop_colors(column, row, 1);
        }
    }
}

void Blit(const Clip* clip, int x, int y, const TILE_BITMAP* source, int sx, int sy, int width, int height,
          bool keyed, const std::uint8_t* colors, int opacity) {
    if (sx < 0) { x -= sx; width += sx; sx = 0; }
    if (sy < 0) { y -= sy; height += sy; sy = 0; }
    width = std::min(width, source->width - sx);
    height = std::min(height, source->height - sy);
    if (width <= 0 || height <= 0) return;
    refresh_palette();
    const auto view = view_at(x + width / 2.0, y + height / 2.0);
    const auto area = view.Area(x, y, width, height);
    const auto bounds = view.Clipped(clip);
    if (area.empty() || intersect(area, bounds).empty()) return;
    if (state.menu && !keyed && !colors && menu_picture(bounds, x, y, source, sx, sy, width, height)) return;
    static std::vector<std::uint8_t> crop;
    crop.resize(static_cast<std::size_t>(width) * height);
    for (int row = 0; row < height; ++row) {
        const auto* in = source->pixels + static_cast<std::ptrdiff_t>(sy + row) * source->width + sx;
        auto* out = crop.data() + static_cast<std::size_t>(row) * width;
        if (!colors) std::memcpy(out, in, width);
        else for (int i = 0; i < width; ++i) out[i] = keyed && !in[i] ? 0 : colors[in[i]];
    }
    draw(artwork(crop, width, height, area.right - area.left, area.bottom - area.top, keyed), area.left, area.top, bounds, opacity);
}

bool Sprite(const Clip* clip, int x, int y, const std::uint8_t* source, int width, int height,
            const std::uint8_t* colors, int effect, int opacity) {
    if (state.colors.empty()) return false;
    const auto view = view_at(x + width / 2.0, y + height / 2.0);
    const auto area = view.Area(x, y, width, height), visible = intersect(area, view.Clipped(clip));
    if (visible.empty()) return false;
    const auto* icon = hd_battle::FindIcon(source, width, height, area.right - area.left, area.bottom - area.top, colors, effect);
    if (!icon) return false;
    for (int row = visible.top; row < visible.bottom; ++row) {
        const auto* in = icon->pixels.data() + static_cast<std::size_t>(row - area.top) * icon->width + (visible.left - area.left);
        const auto* under = pixel(visible.left, row);
        auto* out = full_color(visible.left, row);
        for (int i = 0; i < visible.right - visible.left; ++i)
            if (const int alpha = static_cast<int>(in[i] >> 24) * opacity / 255) out[i] = mix_colors(out[i] ? out[i] : entry_color(under[i]), in[i], alpha);
    }
    return true;
}

bool Text(const Clip* clip, int x, int y, const char* string, int length, int width, const SheetFont& font, bool shadowed,
          const std::uint8_t* colors) {
    if (!font.pixels) return false;
    refresh_palette();
    const auto& style = shading(font, shadowed);
    if (!style.Usable()) return false;
    const auto shade = [colors](int index) { return colors ? colors[index] : static_cast<std::uint8_t>(index); };
    if (style.ground) Box(clip, x, y, width, font.height - 1, shade(style.ground));
    const auto view = view_at(x + width / 2.0, y);
    const bool on_map = state.view == &state.map_view;
    const auto bounds = view.Clipped(clip);
    const double scale = view.text_scale;
    const double em = (style.baseline - style.top) / capital_height * scale;
    const auto* text = reinterpret_cast<const std::uint8_t*>(string);
    const Face face = font.height >= heading_height ? heading : square;
    const double natural = text_width(face, text, length, em);
    // Fill the width the game reserved: the sheets of one style differ a little
    // in width, so stretch or narrow the letters, then open the spacing.
    const double available = width * scale * (view.scale_x / view.scale_y);
    const double stretch = natural > 0 ? std::min(available / natural, 1.12) : 1.0;
    const double spacing = std::clamp((available - natural * stretch) / std::max(1, length), 0.0, 0.6 * scale);
    // Labels on the battlefield may be larger than its zoom; grow them up and out.
    const double grow_x = width * (scale - view.scale_x) / 2, grow_y = style.baseline * (scale - view.scale_y);
    const double left = on_map ? view.X(x) - grow_x : view.X(x);
    const double top = on_map ? view.Y(y) - grow_y : view.Y(y);
    const int baseline = static_cast<int>(std::lround(top + style.baseline * scale));
    const int drop = shadowed ? std::max(1, static_cast<int>(std::lround(scale * 0.75))) : 0;
    // Too small a letter would be all rim.
    const int rim = style.rim && scale >= 1.5 ? shade(style.rim) : 0;
    draw_text(bounds, {face, text, length, left, baseline, em, stretch, spacing, drop, rim}, shade(style.shadow), [&](int row) {
        return shade(style.rows[std::clamp(static_cast<int>((row + 0.5 - top) / scale), 0, style.height - 1)]);
    });
    return true;
}

void Label(int x, int y, int width, int height, const char* string, const std::uint8_t* rows, int shade) {
    refresh_palette();
    const auto& view = *state.view;
    const auto area = view.Area(x, y, width, height);
    const auto* text = reinterpret_cast<const std::uint8_t*>(string);
    const int length = static_cast<int>(std::strlen(string));
    const double em = (area.bottom - area.top) / capital_height, natural = text_width(heading, text, length, em);
    const double available = area.right - area.left, stretch = std::min(1.25, available / natural);
    const double spacing = length > 1 ? std::max(0.0, available - natural * stretch) / (length - 1) : 0;
    const int drop = std::max(1, static_cast<int>(std::lround(view.scale_y * 0.75)));
    draw_text(view.bounds, {heading, text, length, static_cast<double>(area.left), area.bottom, em, stretch, spacing, drop},
              static_cast<std::uint8_t>(shade), [&](int row) {
        return rows[std::clamp(static_cast<int>((row + 0.5 - area.top) / view.scale_y), 0, height - 1)];
    });
}

void DrawCursor(int x, int y, double fraction_x, double fraction_y, const TILE_BITMAP* cursor) {
    auto& view = state.interface_view;
    const int shift_x = static_cast<int>(fraction_x * view.scale_x), shift_y = static_cast<int>(fraction_y * view.scale_y);
    auto full = view.Area(x, y, 32, 32);
    full = {full.left + shift_x, full.top + shift_y, full.right + shift_x, full.bottom + shift_y};
    const auto area = intersect(view.bounds, full);
    state.cursor = area;
    if (area.empty() || !cursor || !cursor->pixels) { state.cursor = {}; return; }
    const int width = area.right - area.left;
    state.under_cursor.resize(static_cast<std::size_t>(width) * (area.bottom - area.top));
    if (!state.colors.empty()) state.colors_under_cursor.resize(state.under_cursor.size());
    for (int row = area.top; row < area.bottom; ++row) {
        const auto at = static_cast<std::size_t>(row - area.top) * width;
        std::memcpy(state.under_cursor.data() + at, pixel(area.left, row), width);
        if (const auto* colors = full_color(area.left, row)) std::copy_n(colors, width, state.colors_under_cursor.data() + at);
    }
    refresh_palette();
    static std::vector<std::uint8_t> image(32 * 32);
    for (int row = 0; row < 32; ++row) std::memcpy(image.data() + row * 32, cursor->pixels + row * cursor->width, 32);
    draw(artwork(image, 32, 32, full.right - full.left, full.bottom - full.top, true), full.left, full.top, view.bounds);
}

void RestoreCursor() {
    const auto area = state.cursor;
    if (area.empty()) return;
    const int width = area.right - area.left;
    for (int row = area.top; row < area.bottom; ++row) {
        const auto at = static_cast<std::size_t>(row - area.top) * width;
        std::memcpy(pixel(area.left, row), state.under_cursor.data() + at, width);
        if (auto* colors = full_color(area.left, row)) std::copy_n(state.colors_under_cursor.data() + at, width, colors);
    }
    state.cursor = {};
}

} // namespace dk::ui_canvas
