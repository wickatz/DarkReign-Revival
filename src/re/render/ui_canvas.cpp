#include "render/ui_canvas.h"

#include "core/dk_globals.h"
#include "net/net_zlib.h"
#include "render/backbuf.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dk::ui_canvas {
namespace {

#include "render/ui_font_data.inc"

constexpr int top_bar = 32, side_bar = 192;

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
    int origin_y{}, logical_top{}; // The battlefield view starts below the top bar.
    double text_scale = 1;
    Rect bounds{};

    int X(int x) const { return static_cast<int>(std::floor(x * scale_x + 0.5)); }
    int Y(int y) const { return origin_y + static_cast<int>(std::floor((y - logical_top) * scale_y + 0.5)); }
    Rect Area(int x, int y, int w, int h) const { return {X(x), Y(y), X(x + w), Y(y + h)}; }
    Rect Clipped(const Clip* clip) const {
        return clip ? intersect(bounds, Area(clip->x, clip->y, clip->width, clip->height)) : bounds;
    }
};

struct Colour { float r, g, b, a; };

struct Art {
    int width{}, height{};
    std::vector<std::uint8_t> index, alpha; // alpha is empty for opaque art.
};

struct Glyph { int width{}, height{}, left{}, above{}; std::vector<std::uint8_t> alpha; };

struct State {
    bool active{};
    int suspended{};
    int width{}, height{}, frame_w{}, frame_h{}, map_scale = 1;
    bool smooth_map{};
    std::vector<std::uint8_t> pixels, map, smoothed;
    int map_w{}, map_h{};
    View interface_view, map_view;
    const View* view{};
    TILE_BITMAP interface_target{};
    std::unordered_map<std::uint64_t, Art> art;
    std::size_t art_bytes{};
    std::unordered_map<std::uint64_t, Glyph> glyphs;
    std::vector<std::int16_t> nearest;
    std::array<SavedVideoColor, 256> palette{};
    std::vector<std::uint8_t> under_cursor;
    Rect cursor{};
};
State state;

std::uint8_t* pixel(int x, int y) { return state.pixels.data() + static_cast<std::size_t>(y) * state.width + x; }

// ---------------------------------------------------------------- colours

void refresh_palette() {
    if (!state.nearest.empty() && std::memcmp(state.palette.data(), saved_video_palette, sizeof saved_video_palette) == 0) return;
    std::memcpy(state.palette.data(), saved_video_palette, sizeof saved_video_palette);
    state.nearest.assign(64 * 64 * 64, -1);
    state.art.clear();
    state.art_bytes = 0;
}

std::uint8_t closest(float r, float g, float b) {
    const auto six = [](float value) { return std::clamp(static_cast<int>(value * (63.0F / 255.0F) + 0.5F), 0, 63); };
    const int red = six(r), green = six(g), blue = six(b);
    auto& entry = state.nearest[static_cast<std::size_t>(red) << 12 | green << 6 | blue];
    if (entry < 0) {
        int best = 0, best_distance = 1 << 30;
        for (int i = 0; i < 256; ++i) {
            const auto& c = state.palette[i];
            const int dr = red * 255 / 63 - c.red, dg = green * 255 / 63 - c.green, db = blue * 255 / 63 - c.blue;
            const int distance = 3 * dr * dr + 6 * dg * dg + 2 * db * db;
            if (distance < best_distance) { best_distance = distance; best = i; }
        }
        entry = static_cast<std::int16_t>(best);
    }
    return static_cast<std::uint8_t>(entry);
}

void blend(std::uint8_t& out, std::uint8_t index, int alpha) {
    if (alpha <= 8) return;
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
    for (std::size_t i = 0; i < image.pixels.size(); ++i) {
        const auto& c = image.pixels[i];
        const float undo = c.a > 0.5F ? 255.0F / c.a : 0.0F; // Colours are weighted by coverage.
        const float r = c.r * undo, g = c.g * undo, b = c.b * undo;
        art.index.push_back(dither ? dithered(r, g, b, static_cast<int>(i % out_w), static_cast<int>(i / out_w)) : closest(r, g, b));
        if (transparent) art.alpha.push_back(static_cast<std::uint8_t>(std::clamp(c.a + 0.5F, 0.0F, 255.0F)));
    }
    state.art_bytes += art.index.size() + art.alpha.size();
    return state.art.insert_or_assign(key, std::move(art)).first->second;
}

void draw(const Art& art, int x, int y, const Rect& clip) {
    const auto area = intersect(clip, {x, y, x + art.width, y + art.height});
    if (area.empty()) return;
    for (int row = area.top; row < area.bottom; ++row) {
        const auto offset = static_cast<std::size_t>(row - y) * art.width + (area.left - x);
        auto* out = pixel(area.left, row);
        const int count = area.right - area.left;
        if (art.alpha.empty()) std::memcpy(out, art.index.data() + offset, count);
        else for (int i = 0; i < count; ++i) blend(out[i], art.index[offset + i], art.alpha[offset + i]);
    }
}

void fill(const Rect& area, int color) {
    if (area.empty()) return;
    for (int y = area.top; y < area.bottom; ++y) std::memset(pixel(area.left, y), color, area.right - area.left);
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

const Glyph& glyph(int code, double em_x, double em_y) {
    const auto key = static_cast<std::uint64_t>(code) | static_cast<std::uint64_t>(em_x * 16 + 0.5) << 8 |
                     static_cast<std::uint64_t>(em_y * 16 + 0.5) << 32;
    if (const auto found = state.glyphs.find(key); found != state.glyphs.end()) return found->second;
    if (state.glyphs.size() > 4096) state.glyphs.clear();
    const auto& source = ui_font_glyphs[code - ui_font_first];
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
    return state.glyphs.insert_or_assign(key, std::move(result)).first->second;
}

// The sheet fonts shade their letters from top to bottom and draw a dark drop
// shadow. Keep both, reading them from the sheet itself.
struct Shading {
    const std::uint8_t* pixels{};
    int height{}, shadow{}, top{}, baseline{};
    std::array<std::uint8_t, 32> rows{};
};

const Shading* shading(int slot) {
    static std::array<Shading, 21> cache{};
    const auto& font = latin_fonts[slot];
    if (!font.pixels || font.height < 8 || font.height > 32 || font.width < 200) return nullptr;
    auto& result = cache[slot];
    if (result.pixels == font.pixels && result.height == font.height) return &result;
    result = {font.pixels, font.height, 0, 0, 0, {}};
    std::array<std::array<int, 256>, 32> counts{};
    std::array<int, 256> total{};
    for (int code = 'A'; code <= 'z'; ++code) {
        for (int y = 0; y < font.height; ++y) {
            for (int x = 0; x < font.widths[code]; ++x) {
                const auto index = font.pixels[y * font.width + font.offsets[code] + x];
                if (!index) continue;
                ++counts[y][index];
                ++total[index];
            }
        }
    }
    int sum = 0;
    for (const int count : total) sum += count;
    if (!sum) return nullptr;
    const auto brightness = [](int i) {
        const auto& c = saved_video_palette[palette_remaps[i]];
        return c.red * 3 + c.green * 6 + c.blue;
    };
    for (int i = 1; i < 256; ++i)
        if (total[i] * 10 > sum && (!result.shadow || brightness(i) < brightness(result.shadow))) result.shadow = i;
    int previous = 0;
    for (int y = 0; y < font.height; ++y) {
        int best = 0;
        for (int i = 1; i < 256; ++i)
            if (i != result.shadow && counts[y][i] > counts[y][best]) best = i;
        if (best) previous = best;
        result.rows[y] = static_cast<std::uint8_t>(previous);
    }
    for (int y = font.height - 1; y >= 0; --y) if (!result.rows[y]) result.rows[y] = result.rows[y + 1];
    // Measure capital height from 'H'.
    result.top = font.height;
    for (int y = 0; y < font.height; ++y) {
        for (int x = 0; x < font.widths['H']; ++x) {
            const auto index = font.pixels[y * font.width + font.offsets['H'] + x];
            if (!index || index == result.shadow) continue;
            result.top = std::min(result.top, y);
            result.baseline = y + 1;
        }
    }
    return result.baseline > result.top ? &result : nullptr;
}

constexpr double capital_height = 0.70; // Saira's capitals, in ems.

double text_width(const std::uint8_t* text, int length, double em) {
    double width = 0;
    for (int i = 0; i < length; ++i)
        if (text[i] >= ui_font_first) width += ui_font_glyphs[text[i] - ui_font_first].advance / 64.0 * em / ui_font_em;
    return width;
}

struct Run {
    const std::uint8_t* text;
    int length;
    double left;
    int baseline;
    double em, narrow, spacing;
    int drop; // Shadow offset in window pixels.
};

template<class Shade>
void draw_text(const Rect& bounds, const Run& run, std::uint8_t shadow, const Shade& shade) {
    for (int pass = 0; pass < 2; ++pass) {
        const int offset = pass ? 0 : run.drop;
        double pen = run.left;
        for (int i = 0; i < run.length; ++i) {
            const int code = run.text[i];
            if (code < ui_font_first) continue;
            const auto& shape = glyph(code, run.em * run.narrow, run.em);
            const int x = static_cast<int>(std::lround(pen)) + shape.left + offset, y = run.baseline - shape.above + offset;
            const auto area = intersect(bounds, {x, y, x + shape.width, y + shape.height});
            for (int row = area.top; row < area.bottom; ++row) {
                const std::uint8_t color = pass ? shade(row) : shadow;
                const auto* alpha = shape.alpha.data() + static_cast<std::size_t>(row - y) * shape.width;
                auto* out = pixel(area.left, row);
                for (int column = area.left; column < area.right; ++column) blend(*out++, color, alpha[column - x]);
            }
            pen += text_width(run.text + i, 1, run.em) * run.narrow + run.spacing;
        }
    }
}

} // namespace

// -------------------------------------------------------------------- setup

bool Configure(int width, int height, int frame_w, int frame_h, int map_scale, bool smooth_map) {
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
        // The map must fill the smallest view the game supports.
        const int view_w = view.X(frame_w - side_bar), view_h = height - view.Y(top_bar);
        map_scale = std::clamp(map_scale, 1, std::max(1, std::min(view_w / 448, view_h / 448)));
        state.map_scale = map_scale;
        state.map_w = (view_w + map_scale - 1) / map_scale + side_bar;
        state.map_h = (view_h + map_scale - 1) / map_scale + top_bar;
        state.map.assign(static_cast<std::size_t>(state.map_w) * state.map_h, 0);
        auto& map = state.map_view;
        map = {};
        map.logical = state.map.data();
        map.width = state.map_w;
        map.height = state.map_h;
        map.scale_x = map.scale_y = map_scale;
        map.origin_y = view.Y(top_bar);
        map.logical_top = top_bar;
        map.text_scale = std::max<double>(map_scale, view.scale_y);
        map.bounds = {0, map.origin_y, view_w, height};
    } catch (const std::bad_alloc&) {
        Disable();
        return false;
    }
    state.view = &state.interface_view;
    state.art.clear();
    state.art_bytes = 0;
    state.glyphs.clear();
    state.nearest.clear();
    state.cursor = {};
    return state.active = true;
}

void Disable() { state = {}; }
bool Active() noexcept { return state.active; }
int Width() noexcept { return state.width; }
int Height() noexcept { return state.height; }
const std::uint8_t* Pixels() noexcept { return state.pixels.data(); }
void Clear() { std::fill(state.pixels.begin(), state.pixels.end(), 0); }

int MapFrameWidth() noexcept { return state.map_w; }
int MapFrameHeight() noexcept { return state.map_h; }
int MapX(int x) noexcept {
    return state.active ? static_cast<int>(std::floor((x + 0.5) * state.interface_view.scale_x / state.map_scale)) : x;
}
int MapY(int y) noexcept {
    if (!state.active) return y;
    return top_bar + static_cast<int>(std::floor(((y + 0.5) * state.interface_view.scale_y - state.map_view.origin_y) / state.map_scale));
}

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

void BeginMap() {
    if (!state.active) return;
    refresh_palette();
    auto* target = Backbuf_GetBackbuffer();
    state.interface_target = *target;
    target->pixels = state.map.data();
    target->width = state.map_w;
    target->height = state.map_h;
    state.view = nullptr;
}

void BeginMapOverlay() {
    if (!state.active) return;
    const auto area = state.map_view.bounds;
    const std::uint8_t* source = state.map.data() + static_cast<std::size_t>(top_bar) * state.map_w;
    int pitch = state.map_w, scale = state.map_scale;
    if (state.smooth_map && scale >= 2) {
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
    fill(intersect(state.view->Clipped(clip), state.view->Area(x, y, width, height)), color);
}

void Line(const Clip* clip, int x1, int y1, int x2, int y2, int color) {
    if (x1 == x2 || y1 == y2) {
        Box(clip, std::min(x1, x2), std::min(y1, y2), std::abs(x2 - x1) + 1, std::abs(y2 - y1) + 1, color);
        return;
    }
    const auto& view = *state.view;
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
    const auto& view = *state.view;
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
    const auto area = intersect(state.view->Clipped(clip), state.view->Area(x, y, width, height));
    if (area.empty()) return;
    for (int row = area.top; row < area.bottom; ++row)
        for (auto *out = pixel(area.left, row), *end = out + (area.right - area.left); out != end; ++out) *out = colors[*out];
}

void RemapTriangle(const Clip* clip, int x, int y, int width, int height, const std::uint8_t* colors) {
    // The right angle is at (x, y); each side runs left or up when its size is negative.
    const auto& view = *state.view;
    const auto bounds = view.Clipped(clip);
    const int left = width < 0 ? x + width + 1 : x, top = height < 0 ? y + height + 1 : y;
    const auto area = view.Area(left, top, std::abs(width), std::abs(height));
    const double w = area.right - area.left, h = area.bottom - area.top;
    for (int row = std::max(area.top, bounds.top); row < std::min(area.bottom, bounds.bottom); ++row) {
        const double along = (height < 0 ? area.bottom - row - 0.5 : row + 0.5 - area.top) / h;
        const int extent = static_cast<int>(std::lround(w * (1 - along)));
        const int from = std::max(bounds.left, width < 0 ? area.right - extent : area.left);
        const int to = std::min(bounds.right, width < 0 ? area.right : area.left + extent);
        for (int column = from; column < to; ++column) { auto& out = *pixel(column, row); out = colors[out]; }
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
        }
    }
}

void Blit(const Clip* clip, int x, int y, const TILE_BITMAP* source, int sx, int sy, int width, int height,
          bool keyed, const std::uint8_t* colors) {
    if (sx < 0) { x -= sx; width += sx; sx = 0; }
    if (sy < 0) { y -= sy; height += sy; sy = 0; }
    width = std::min(width, source->width - sx);
    height = std::min(height, source->height - sy);
    if (width <= 0 || height <= 0) return;
    refresh_palette();
    const auto& view = *state.view;
    const auto area = view.Area(x, y, width, height);
    const auto bounds = view.Clipped(clip);
    if (area.empty() || intersect(area, bounds).empty()) return;
    static std::vector<std::uint8_t> crop;
    crop.resize(static_cast<std::size_t>(width) * height);
    for (int row = 0; row < height; ++row) {
        const auto* in = source->pixels + static_cast<std::ptrdiff_t>(sy + row) * source->width + sx;
        auto* out = crop.data() + static_cast<std::size_t>(row) * width;
        if (!colors) std::memcpy(out, in, width);
        else for (int i = 0; i < width; ++i) out[i] = keyed && !in[i] ? 0 : colors[in[i]];
    }
    draw(artwork(crop, width, height, area.right - area.left, area.bottom - area.top, keyed), area.left, area.top, bounds);
}

bool Text(const Clip* clip, int x, int y, const char* string, int length, int width, int slot, const std::uint8_t* colors) {
    const auto* style = shading(slot);
    if (!style || slot > 1) return false; // Slot 2 holds the seven-segment digits.
    refresh_palette();
    const auto& view = *state.view;
    const auto bounds = view.Clipped(clip);
    const double scale = view.text_scale;
    const double em = (style->baseline - style->top) / capital_height * scale;
    const auto* text = reinterpret_cast<const std::uint8_t*>(string);
    const double natural = text_width(text, length, em);
    // Fill the width the game reserved: open the spacing a little, or narrow the letters.
    const double available = width * scale * (view.scale_x / view.scale_y);
    const double narrow = natural > available ? available / natural : 1.0;
    const double spacing = narrow < 1.0 ? 0.0 : std::min((available - natural) / std::max(1, length), 0.6 * scale);
    // Labels on the battlefield may be larger than its zoom; grow them up and out.
    const double grow_x = width * (scale - view.scale_x) / 2, grow_y = style->baseline * (scale - view.scale_y);
    const double left = &view == &state.map_view ? view.X(x) - grow_x : view.X(x);
    const double top = &view == &state.map_view ? view.Y(y) - grow_y : view.Y(y);
    const int baseline = static_cast<int>(std::lround(top + style->baseline * scale));
    const int drop = std::max(1, static_cast<int>(std::lround(scale * 0.75)));

    draw_text(bounds, {text, length, left, baseline, em, narrow, spacing, drop}, colors[style->shadow], [&](int row) {
        return colors[style->rows[std::clamp(static_cast<int>((row + 0.5 - top) / scale), 0, style->height - 1)]];
    });
    return true;
}

void Label(int x, int y, int width, int height, const char* string, const std::uint8_t* rows, int shade) {
    refresh_palette();
    const auto& view = *state.view;
    const auto area = view.Area(x, y, width, height);
    const auto* text = reinterpret_cast<const std::uint8_t*>(string);
    const int length = static_cast<int>(std::strlen(string));
    const double em = (area.bottom - area.top) / capital_height, natural = text_width(text, length, em);
    const double available = area.right - area.left, narrow = std::min(1.0, available / natural);
    const double spacing = length > 1 ? std::max(0.0, available - natural) / (length - 1) : 0;
    const int drop = std::max(1, static_cast<int>(std::lround(view.scale_y * 0.75)));
    draw_text(view.bounds, {text, length, static_cast<double>(area.left), area.bottom, em, narrow, spacing, drop},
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
    for (int row = area.top; row < area.bottom; ++row)
        std::memcpy(state.under_cursor.data() + static_cast<std::size_t>(row - area.top) * width, pixel(area.left, row), width);
    refresh_palette();
    static std::vector<std::uint8_t> image(32 * 32);
    for (int row = 0; row < 32; ++row) std::memcpy(image.data() + row * 32, cursor->pixels + row * cursor->width, 32);
    draw(artwork(image, 32, 32, full.right - full.left, full.bottom - full.top, true), full.left, full.top, view.bounds);
}

void RestoreCursor() {
    const auto area = state.cursor;
    if (area.empty()) return;
    const int width = area.right - area.left;
    for (int row = area.top; row < area.bottom; ++row)
        std::memcpy(pixel(area.left, row), state.under_cursor.data() + static_cast<std::size_t>(row - area.top) * width, width);
    state.cursor = {};
}

} // namespace dk::ui_canvas
