#include "render/hd_battle.h"

#include "core/dk_globals.h"
#include "render/hd_art.h"
#include "render/models.h"
#include "render/sprite.h"
#include "render/view3d.h"
#include "world/tile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <new>
#include <numbers>
#include <string>
#include <unordered_map>
#include <utility>

namespace dk::hd_battle {
namespace {

constexpr int top_bar = 32, tile_side = 24;
constexpr int detail = 4; // Pixels in the artwork for each original pixel, in both directions.
constexpr int margin = 2; // Original pixels of colour kept around each sprite.
constexpr int shade_levels = static_cast<int>(shade_palette_bytes / 256);

// Team colours are stored as greys. Must match tools/upscale_game_art.py.
constexpr int team_first = 32, team_shades = 8;
constexpr float team_darkest = 40, team_step = 22;

using Pixel = std::uint32_t;

// ---------------------------------------------------------------- colours

struct Rgb { float r{}, g{}, b{}; };

Rgb unpack(Pixel p) { return {static_cast<float>(p >> 16 & 255), static_cast<float>(p >> 8 & 255), static_cast<float>(p & 255)}; }

Pixel pack(float r, float g, float b) {
    const auto channel = [](float value) { return static_cast<Pixel>(std::clamp(value + 0.5F, 0.0F, 255.0F)); };
    return 0xFF000000U | channel(r) << 16 | channel(g) << 8 | channel(b);
}

Pixel palette_color(int index) {
    const auto& c = saved_video_palette[index];
    return 0xFF000000U | static_cast<Pixel>(c.red) << 16 | static_cast<Pixel>(c.green) << 8 | c.blue;
}

// alpha: 0 to 256.
Pixel mix(Pixel under, Pixel over, unsigned alpha) {
    const unsigned keep = 256 - alpha;
    const auto rb = ((under & 0xFF00FFU) * keep + (over & 0xFF00FFU) * alpha) >> 8 & 0xFF00FFU;
    const auto g = ((under & 0xFF00U) * keep + (over & 0xFF00U) * alpha) >> 8 & 0xFF00U;
    return 0xFF000000U | rb | g;
}

// One step of a shade table, for every channel: 256ths of the colour, plus an offset.
struct Tone { float gain = 1, offset = 0; };

Pixel shade(Pixel p, float gain, float offset) {
    const auto c = unpack(p);
    return pack(c.r * gain + offset, c.g * gain + offset, c.b * gain + offset);
}

Tone fit_tone(const std::uint8_t* table) {
    double n = 0, x = 0, y = 0, xx = 0, xy = 0;
    for (int i = 0; i < 256; ++i) {
        const auto from = unpack(palette_color(i)), to = unpack(palette_color(table[i]));
        for (const auto& [a, b] : {std::pair{from.r, to.r}, std::pair{from.g, to.g}, std::pair{from.b, to.b}}) {
            ++n; x += a; y += b; xx += static_cast<double>(a) * a; xy += static_cast<double>(a) * b;
        }
    }
    const double spread = n * xx - x * x;
    if (spread <= 0) return {};
    const double gain = (n * xy - x * y) / spread;
    return {static_cast<float>(gain), static_cast<float>((y - gain * x) / n)};
}

Tint fit_tint(const std::uint8_t* table) {
    double a[4][7]{}; // Normal equations for (r, g, b, 1), with one right side per channel.
    for (int i = 0; i < 256; ++i) {
        const auto from = unpack(palette_color(i)), to = unpack(palette_color(table[i]));
        const double in[]{from.r, from.g, from.b, 1}, out[]{to.r, to.g, to.b};
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) a[row][column] += in[row] * in[column];
            for (int channel = 0; channel < 3; ++channel) a[row][4 + channel] += in[row] * out[channel];
        }
    }
    for (int i = 0; i < 4; ++i) a[i][i] += 1; // Palettes that are all grey still have a solution.
    for (int i = 0; i < 4; ++i) {
        for (int row = 0; row < 4; ++row) {
            if (row == i) continue;
            const double factor = a[row][i] / a[i][i];
            for (int column = i; column < 7; ++column) a[row][column] -= factor * a[i][column];
        }
    }
    Tint tint;
    for (int channel = 0; channel < 3; ++channel)
        for (int i = 0; i < 4; ++i) tint.m[channel][i] = static_cast<float>(a[i][4 + channel] / a[i][i]);
    return tint;
}

// How much of the picture beneath shows through a translucent sprite.
float fit_cover(const std::uint8_t* table, bool under_first) {
    double top = 0, bottom = 0;
    for (int under = 0; under < 256; under += 3) {
        for (int over = 0; over < 256; over += 3) {
            const auto u = unpack(palette_color(under)), o = unpack(palette_color(over));
            const auto r = unpack(palette_color(table[under_first ? under << 8 | over : over << 8 | under]));
            for (const auto& [a, b, c] : {std::tuple{u.r, o.r, r.r}, std::tuple{u.g, o.g, r.g}, std::tuple{u.b, o.b, r.b}}) {
                top += static_cast<double>(c - b) * (a - b);
                bottom += static_cast<double>(a - b) * (a - b);
            }
        }
    }
    return bottom > 0 ? static_cast<float>(std::clamp(top / bottom, 0.0, 1.0)) : 0.0F;
}

// ---------------------------------------------------------------- pictures

struct Plane {
    int width{}, height{};
    std::vector<float> value;
    float& at(int x, int y) { return value[static_cast<std::size_t>(y) * width + x]; }
    float at(int x, int y) const { return value[static_cast<std::size_t>(y) * width + x]; }
};

struct Share { int first; float weight[4]; int count; };

// Which of `from` samples each of `to` samples covers.
std::vector<Share> shares(int from, int to) {
    std::vector<Share> result(to);
    const double ratio = static_cast<double>(from) / to;
    for (int i = 0; i < to; ++i) {
        auto& share = result[i];
        double low = i * ratio, high = low + ratio;
        if (ratio < 1) { low = std::max(0.0, (i + 0.5) * ratio - 0.5); high = low + 1; }
        share.first = std::min(static_cast<int>(low), from - 1);
        share.count = std::clamp(static_cast<int>(std::ceil(high - 1e-6)) - share.first, 1, std::min(4, from - share.first));
        float total = 0;
        for (int k = 0; k < share.count; ++k) {
            const double part = std::min<double>(share.first + k + 1, high) - std::max<double>(share.first + k, low);
            total += share.weight[k] = static_cast<float>(std::max(part, 1e-6));
        }
        for (int k = 0; k < share.count; ++k) share.weight[k] /= total;
    }
    return result;
}

// Resize interleaved channels.
template<class T>
std::vector<float> resize(const T* source, int channels, int width, int height, int out_width, int out_height) {
    const auto across = shares(width, out_width), down = shares(height, out_height);
    std::vector<float> wide(static_cast<std::size_t>(out_width) * height * channels), out(static_cast<std::size_t>(out_width) * out_height * channels);
    for (int y = 0; y < height; ++y) {
        const auto* in = source + static_cast<std::size_t>(y) * width * channels;
        auto* row = wide.data() + static_cast<std::size_t>(y) * out_width * channels;
        for (int x = 0; x < out_width; ++x)
            for (int k = 0; k < across[x].count; ++k)
                for (int c = 0; c < channels; ++c)
                    row[x * channels + c] += static_cast<float>(in[(across[x].first + k) * channels + c]) * across[x].weight[k];
    }
    const int length = out_width * channels;
    for (int y = 0; y < out_height; ++y) {
        auto* row = out.data() + static_cast<std::size_t>(y) * length;
        for (int k = 0; k < down[y].count; ++k) {
            const auto* in = wide.data() + static_cast<std::size_t>(down[y].first + k) * length;
            for (int i = 0; i < length; ++i) row[i] += in[i] * down[y].weight[k];
        }
    }
    return out;
}

std::vector<std::uint8_t> scale2x(const std::vector<std::uint8_t>& in, int width, int height) {
    std::vector<std::uint8_t> out(in.size() * 4);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const auto at = [&](int dx, int dy) {
                return in[static_cast<std::size_t>(std::clamp(y + dy, 0, height - 1)) * width + std::clamp(x + dx, 0, width - 1)];
            };
            const auto up = at(0, -1), down = at(0, 1), left = at(-1, 0), right = at(1, 0), centre = at(0, 0);
            const bool edge = up != down && left != right;
            auto* p = out.data() + (static_cast<std::size_t>(y) * 2 * width + x) * 2;
            p[0] = edge && up == left ? up : centre;
            p[1] = edge && up == right ? up : centre;
            p[2 * width] = edge && down == left ? down : centre;
            p[2 * width + 1] = edge && down == right ? down : centre;
        }
    }
    return out;
}

// A smooth outline, `detail` times as large, for a mask of ones.
Plane outline(const std::vector<std::uint8_t>& mask, int width, int height) {
    static_assert(detail == 4);
    const auto large = scale2x(scale2x(mask, width, height), width * 2, height * 2);
    Plane plane{width * detail, height * detail, {large.begin(), large.end()}};
    constexpr int reach = 5;
    std::array<float, 2 * reach + 1> kernel;
    float total = 0;
    for (int i = -reach; i <= reach; ++i) total += kernel[i + reach] = std::exp(static_cast<float>(-i * i) / (2 * 1.6F * 1.6F));
    for (auto& weight : kernel) weight /= total;
    // Whole rows at a time, which the compiler turns into vector instructions.
    const int columns = plane.width, rows = plane.height;
    std::vector<float> across(plane.value.size()), row(static_cast<std::size_t>(columns) + 2 * reach);
    for (int y = 0; y < rows; ++y) {
        const float* in = plane.value.data() + static_cast<std::size_t>(y) * columns;
        std::fill_n(row.begin(), reach, in[0]);
        std::copy_n(in, columns, row.begin() + reach);
        std::fill_n(row.end() - reach, reach, in[columns - 1]);
        auto* out = across.data() + static_cast<std::size_t>(y) * columns;
        for (int i = 0; i <= 2 * reach; ++i)
            for (int x = 0; x < columns; ++x) out[x] += kernel[i] * row[x + i];
    }
    std::ranges::fill(plane.value, 0.0F);
    for (int y = 0; y < rows; ++y) {
        auto* out = plane.value.data() + static_cast<std::size_t>(y) * columns;
        for (int i = -reach; i <= reach; ++i) {
            const float* in = across.data() + static_cast<std::size_t>(std::clamp(y + i, 0, rows - 1)) * columns;
            for (int x = 0; x < columns; ++x) out[x] += kernel[i + reach] * in[x];
        }
    }
    for (auto& value : plane.value) value = std::clamp((value - 0.5F) * 2.2F + 0.5F, 0.0F, 1.0F);
    return plane;
}

// ---------------------------------------------------------------- sprites

struct Decoded {
    int width{}, height{};
    std::vector<std::uint8_t> index, covered, team;
    int left{}, top{}, right{}, bottom{}; // Around everything covered; empty when nothing is.
    std::size_t at(int x, int y) const { return static_cast<std::size_t>(y) * width + x; }
};

enum Encoding { pixels, shadow, light };

Decoded decode(const std::uint8_t* source, int width, int height, int encoding) {
    Decoded out{width, height, {}, {}, {}, width, height, 0, 0};
    const auto size = static_cast<std::size_t>(width) * height;
    out.index.resize(size);
    out.covered.resize(size);
    out.team.resize(size);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width;) {
            if (encoding != light && (x += *source++) >= width) break;
            int count = *source++;
            const bool team = encoding == pixels && count & 0x80;
            if (encoding == pixels) count &= 0x7F;
            const int value = encoding == light ? *source++ : 0;
            for (int i = 0; i < count; ++i, ++x) {
                const int index = encoding == pixels ? *source++ : value;
                if (x >= width || (encoding == light && !value)) continue;
                const auto at = out.at(x, y);
                out.index[at] = static_cast<std::uint8_t>(index);
                out.covered[at] = 1;
                out.team[at] = team;
                out.left = std::min(out.left, x);
                out.right = std::max(out.right, x + 1);
                out.top = std::min(out.top, y);
                out.bottom = std::max(out.bottom, y + 1);
            }
        }
    }
    return out;
}

std::uint64_t picture_key(const Decoded& d) {
    const int width = d.right - d.left, height = d.bottom - d.top;
    std::vector<std::uint32_t> value;
    value.reserve(static_cast<std::size_t>(width) * height);
    for (int y = d.top; y < d.bottom; ++y) {
        for (int x = d.left; x < d.right; ++x) {
            const auto at = d.at(x, y);
            value.push_back(!d.covered[at] ? 0 : d.team[at] ? 0x02000000U | d.index[at]
                                                            : 0x01000000U | (palette_color(d.index[at]) & 0xFFFFFFU));
        }
    }
    return hd_art::Fingerprint(reinterpret_cast<const std::uint8_t*>(value.data()), width * 4, height);
}

// A sprite picture, `width` by `height` pixels, placed relative to the sprite's corner.
struct Shape {
    int left{}, top{}, width{}, height{};
    std::vector<Pixel> color;        // Alpha holds the coverage.
    std::vector<std::uint8_t> team;  // How much each pixel takes the team's colour.
    std::vector<std::uint8_t> level; // Lights only: the shade table step.
};

// Where the picture is in the sprite, in original pixels. Models need no more than that.
struct Extent { int left{}, top{}, width{}, height{}; };

struct Placing {
    const models::Entry* entry{};
    const SPRITE* sprite{};
    int frame{}, x{}, y{}; // On the map.
    const std::uint8_t* colors{};
};

struct State {
    int width{}, height{}, scale{}, ground_scale{};
    Placing preview;
    bool scene{}; // view3d shows the pictures.
    std::vector<Pixel> frame, ground, copy;
    int columns{}, rows{};
    std::vector<std::uint8_t> fog;
    bool fogged{};
    bool ready{}; // The tables below match the palette.
    std::array<SavedVideoColor, 256> palette{};
    std::array<Tone, shade_levels> tones{};
    std::array<float, 4> cover{};
    std::unordered_map<const std::uint8_t*, Shape> shapes;
    std::size_t shape_bytes{};
    std::unordered_map<const std::uint8_t*, Extent> extents;
    std::map<std::tuple<const std::uint8_t*, const std::uint8_t*, int>, view3d::Slot> slots;
    std::uint32_t slot_generation{};
    std::unordered_map<const std::uint8_t*, std::vector<Pixel>> textures;
    std::unordered_map<const std::uint8_t*, std::vector<float>> masks;
    std::unordered_map<const std::uint8_t*, Tint> tints;
    std::map<std::tuple<const std::uint8_t*, int, int, const std::uint8_t*, int>, Icon> icons;
};
State state;
Ground upload;
unsigned next_version{};

hd_art::Pack& art() {
    static hd_art::Pack pack("battle.hd");
    return pack;
}

void refresh_palette() {
    static_assert(sizeof state.palette == sizeof saved_video_palette);
    if (state.ready && std::memcmp(state.palette.data(), saved_video_palette, sizeof state.palette) == 0) return;
    state.ready = true;
    Forget();
    std::memcpy(state.palette.data(), saved_video_palette, sizeof state.palette);
    for (int i = 0; i < shade_levels; ++i) state.tones[i] = fit_tone(shade_palette_storage + i * 256);
    state.cover = {fit_cover(terrain_blend_low, false), fit_cover(terrain_blend_low, true),
                   fit_cover(terrain_blend_high, false), fit_cover(terrain_blend_high, true)};
    state.columns = state.rows = 0;
}

// The colours of a picture with `detail` pixels per original pixel, `border` original pixels
// wider than `d` on each side. Greys stand for the team's colours.
std::vector<std::uint8_t> colors_of(const Decoded& d, int border, bool& found) {
    const int width = d.right - d.left + 2 * border, height = d.bottom - d.top + 2 * border;
    hd_art::Picture picture;
    found = art().Load(picture_key(d), picture) && picture.width == width * detail && picture.height == height * detail;
    if (found) return std::move(picture.rgb);
    // Enlarge the original smoothly, after continuing its colours over the border.
    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(width) * height * 3);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int from_x = std::clamp(x - border + d.left, d.left, d.right - 1), from_y = std::clamp(y - border + d.top, d.top, d.bottom - 1);
            auto best = d.at(from_x, from_y);
            for (int reach = 1; reach <= 3 && !d.covered[best]; ++reach)
                for (int dy = -reach; dy <= reach && !d.covered[best]; ++dy)
                    for (int dx = -reach; dx <= reach && !d.covered[best]; ++dx)
                        if (from_x + dx >= d.left && from_x + dx < d.right && from_y + dy >= d.top && from_y + dy < d.bottom)
                            best = d.at(from_x + dx, from_y + dy);
            const auto c = palette_color(d.index[best]);
            const auto grey = static_cast<std::uint8_t>(team_darkest + team_step * static_cast<float>(std::clamp(d.index[best] - team_first, 0, team_shades - 1)));
            auto* out = rgb.data() + (static_cast<std::size_t>(y) * width + x) * 3;
            for (int channel = 0; channel < 3; ++channel)
                out[channel] = d.team[best] ? grey : static_cast<std::uint8_t>(c >> (16 - 8 * channel));
        }
    }
    const auto large = resize(rgb.data(), 3, width, height, width * detail, height * detail);
    rgb.assign(large.begin(), large.end());
    return rgb;
}

std::vector<std::uint8_t> crop(const std::vector<std::uint8_t>& mask, const Decoded& d, int border) {
    const int width = d.right - d.left + 2 * border;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(width) * (d.bottom - d.top + 2 * border));
    for (int y = d.top; y < d.bottom; ++y)
        for (int x = d.left; x < d.right; ++x)
            out[static_cast<std::size_t>(y - d.top + border) * width + x - d.left + border] = mask[d.at(x, y)];
    return out;
}

// Large buildings are drawn as a front part, n*l0.spr, and a top part, t*l0.spr,
// so that units can pass between them. Where the parts meet, continue the front
// part under the smooth edge of the top part, or the ground would shine through.
void close_seam(std::vector<std::uint8_t>& mask, const Decoded& d, const SPRITE* sprite, int frame, int rotation) {
    std::string name = Sprite_Name(sprite);
    const auto start = name.find_last_of("\\/:") + 1;
    if (name.size() < start + 6 || (name[start] | 0x20) != 'n') return;
    const auto tail = name.find_last_of('.');
    if (tail == std::string::npos || tail < 2 || name[tail - 1] != '0' || (name[tail - 2] | 0x20) != 'l') return;
    name[start] = name[start] == 'n' ? 't' : 'T';
    const auto* top = Sprite_Loaded(name.c_str());
    if (!top || Sprite_Caps(top) != pixels || frame >= Sprite_Frames(top) || rotation >= Sprite_Rotations(top)) return;
    int x{}, y{}, top_x{}, top_y{};
    Sprite_Hotspot(sprite, 0, frame, rotation, &x, &y);
    Sprite_Hotspot(top, 0, frame, rotation, &top_x, &top_y);
    const auto other = decode(Sprite_Pixmap(top, frame, rotation), Sprite_XSize(top), Sprite_YSize(top), pixels);
    const int width = d.right - d.left + 2 * margin, height = d.bottom - d.top + 2 * margin;
    const auto original = mask;
    for (int row = 0; row < height; ++row) {
        for (int column = 0; column < width; ++column) {
            const int ox = column - margin + d.left - x + top_x, oy = row - margin + d.top - y + top_y;
            if (ox < 0 || oy < 0 || ox >= other.width || oy >= other.height || !other.covered[other.at(ox, oy)]) continue;
            bool near = false;
            for (int dy = -margin; dy <= margin; ++dy)
                for (int dx = -margin; dx <= margin; ++dx)
                    near |= row + dy >= 0 && row + dy < height && column + dx >= 0 && column + dx < width &&
                            original[static_cast<std::size_t>(row + dy) * width + column + dx];
            if (near) mask[static_cast<std::size_t>(row) * width + column] = 1;
        }
    }
}

template<class T>
std::vector<std::uint8_t> bytes(const std::vector<T>& values, float factor) {
    std::vector<std::uint8_t> out;
    out.reserve(values.size());
    for (const auto value : values) out.push_back(static_cast<std::uint8_t>(std::clamp(static_cast<float>(value) * factor + 0.5F, 0.0F, 255.0F)));
    return out;
}

const Shape& shape(const SPRITE* sprite, int frame, int rotation) {
    const auto* source = Sprite_Pixmap(sprite, frame, rotation);
    if (const auto found = state.shapes.find(source); found != state.shapes.end()) return found->second;
    constexpr std::size_t limit = 192U << 20;
    if (state.shape_bytes > limit) {
        state.shapes.clear();
        state.shape_bytes = 0;
    }
    const int encoding = Sprite_Caps(sprite), scale = state.scale;
    const auto d = decode(source, sprite->width, sprite->height, encoding);
    auto& out = state.shapes[source];
    if (d.right <= d.left) return out;
    const int width = d.right - d.left + 2 * margin, height = d.bottom - d.top + 2 * margin;
    out.left = (d.left - margin) * scale;
    out.top = (d.top - margin) * scale;
    out.width = width * scale;
    out.height = height * scale;
    auto mask = crop(d.covered, d, margin);
    if (encoding == pixels) close_seam(mask, d, sprite, frame, rotation);
    const auto edge = outline(mask, width, height);
    const auto coverage = bytes(resize(edge.value.data(), 1, edge.width, edge.height, out.width, out.height), 255);
    out.color.resize(coverage.size());
    for (std::size_t i = 0; i < coverage.size(); ++i) out.color[i] = static_cast<Pixel>(coverage[i]) << 24;
    if (encoding == pixels) {
        bool found{};
        const auto rgb = resize(colors_of(d, margin, found).data(), 3, width * detail, height * detail, out.width, out.height);
        for (std::size_t i = 0; i < out.color.size(); ++i) out.color[i] |= pack(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]) & 0xFFFFFFU;
        if (std::ranges::find(d.team, 1) != d.team.end()) {
            const auto team = outline(crop(d.team, d, margin), width, height);
            out.team = bytes(resize(team.value.data(), 1, team.width, team.height, out.width, out.height), 255);
        }
    } else if (encoding == light) {
        const auto level = crop(d.index, d, margin);
        const auto large = resize(level.data(), 1, width, height, out.width, out.height);
        out.level = bytes(large, 1);
    }
    state.shape_bytes += out.color.size() * 4 + out.team.size() + out.level.size();
    return out;
}

const Extent& extent(const SPRITE* sprite, int frame, int rotation) {
    const auto* source = Sprite_Pixmap(sprite, frame, rotation);
    const auto [at, added] = state.extents.try_emplace(source);
    if (added) {
        const auto d = decode(source, sprite->width, sprite->height, Sprite_Caps(sprite));
        if (d.right > d.left) at->second = {d.left - margin, d.top - margin, d.right - d.left + 2 * margin, d.bottom - d.top + 2 * margin};
    }
    return at->second;
}

using Ramp = std::array<Pixel, 256>;

// The colour of a team for each grey.
Ramp team_ramp(const std::uint8_t* colors) {
    Ramp ramp;
    for (int grey = 0; grey < 256; ++grey) {
        const float at = std::clamp((static_cast<float>(grey) - team_darkest) / team_step, 0.0F, team_shades - 1.0F);
        const int low = std::min(static_cast<int>(at), team_shades - 2);
        ramp[grey] = mix(palette_color(colors[team_first + low]), palette_color(colors[team_first + low + 1]),
                         static_cast<unsigned>((at - static_cast<float>(low)) * 256));
    }
    return ramp;
}

Pixel in_team_colors(Pixel color, unsigned team, const Ramp& ramp) {
    if (team < 4) return color;
    const auto grey = ((color >> 16 & 255) * 5 + (color >> 8 & 255) * 9 + (color & 255) * 2) >> 4;
    return mix(color, ramp[grey], team + (team >> 7));
}

struct Area { int left, top, right, bottom; };

// Calls draw(output, index into the source) for each visible pixel.
template<class Draw>
void each(const Area& place, const Draw& draw) {
    const int left = std::max(place.left, 0), right = std::min(place.right, state.width * state.scale);
    const int width = place.right - place.left;
    for (int y = std::max(place.top, 0); y < std::min(place.bottom, state.height * state.scale); ++y) {
        auto* out = state.frame.data() + static_cast<std::size_t>(y) * state.width * state.scale;
        const auto row = static_cast<std::size_t>(y - place.top) * width;
        for (int x = left; x < right; ++x) draw(out[x], row + (x - place.left));
    }
}

// ---------------------------------------------------------------- ground

const std::vector<Pixel>& texture(const std::uint8_t* source) {
    auto& out = state.textures[source];
    if (!out.empty()) return out;
    Decoded d{tile_side, tile_side, {source, source + tile_side * tile_side}, std::vector<std::uint8_t>(tile_side * tile_side, 1),
              std::vector<std::uint8_t>(tile_side * tile_side), 0, 0, tile_side, tile_side};
    bool found{};
    const int side = tile_side * state.ground_scale;
    const auto rgb = resize(colors_of(d, 0, found).data(), 3, tile_side * detail, tile_side * detail, side, side);
    out.reserve(static_cast<std::size_t>(side) * side);
    for (std::size_t i = 0; i < rgb.size(); i += 3) out.push_back(pack(rgb[i], rgb[i + 1], rgb[i + 2]));
    return out;
}

// Four weights for each pixel, adding up to one.
const std::vector<float>& weights(const std::uint8_t* source) {
    auto& out = state.masks[source];
    if (!out.empty()) return out;
    constexpr int area = tile_side * tile_side;
    std::vector<std::uint8_t> joined;
    for (int i = 0; i < area; ++i) for (int k = 0; k < 4; ++k) joined.push_back(source[k * area + i]);
    out = resize(joined.data(), 4, tile_side, tile_side, tile_side * state.ground_scale, tile_side * state.ground_scale);
    for (std::size_t i = 0; i < out.size(); i += 4) {
        const float total = out[i] + out[i + 1] + out[i + 2] + out[i + 3];
        for (int k = 0; k < 4; ++k) out[i + k] = total > 0 ? out[i + k] / total : 0.25F;
    }
    return out;
}

Tone tone_between(float level) {
    const int low = std::clamp(static_cast<int>(level), 0, shade_levels - 2);
    const float part = std::clamp(level - static_cast<float>(low), 0.0F, 1.0F);
    const auto &a = state.tones[low], &b = state.tones[low + 1];
    return {a.gain + (b.gain - a.gain) * part, a.offset + (b.offset - a.offset) * part};
}

} // namespace

// -------------------------------------------------------------------- setup

bool Available() { return !art().Empty(); }

bool Configure(int width, int height, int scale) {
    Disable();
    if (!Available()) return false;
    state.scale = state.ground_scale = scale;
    state.width = width;
    state.height = height;
    try {
        state.frame.assign(static_cast<std::size_t>(width) * height * scale * scale, 0xFF000000U);
        state.fog.assign(static_cast<std::size_t>(width) * height, 0);
    } catch (const std::bad_alloc&) {
        Disable();
        return false;
    }
    return true;
}

bool ConfigureScene(int width, int height, int ground_scale, int sprite_scale) {
    Disable();
    if (!Available()) return false;
    state.scene = true;
    state.width = width;
    state.height = height;
    state.ground_scale = ground_scale;
    state.scale = sprite_scale;
    state.fog.assign(static_cast<std::size_t>(width) * height, 0);
    return true;
}

void Disable() {
    state = {};
    upload = {};
    upload.version = next_version += 1000;
}
bool Active() noexcept { return state.scene || !state.frame.empty(); }
Ground& GroundForUpload() noexcept { return upload; }
const std::uint32_t* Pixels() noexcept { return state.frame.data(); }

void Forget() {
    state.shapes.clear();
    state.shape_bytes = 0;
    state.extents.clear();
    state.preview = {};
    state.textures.clear();
    state.masks.clear();
    state.tints.clear();
    state.icons.clear();
    state.slots.clear();
    if (state.scene) view3d::ForgetPictures();
}

std::uint32_t Tint::operator()(std::uint32_t color) const {
    const auto c = unpack(color);
    const auto channel = [&](const float (&row)[4]) { return row[0] * c.r + row[1] * c.g + row[2] * c.b + row[3]; };
    return pack(channel(m[0]), channel(m[1]), channel(m[2]));
}

const Tint& FindTint(const std::uint8_t* colors) {
    refresh_palette();
    const auto found = state.tints.find(colors);
    return found != state.tints.end() ? found->second : state.tints.emplace(colors, fit_tint(colors)).first->second;
}

// ------------------------------------------------------------------- ground

bool BeginView(int columns, int rows) {
    if (!Active()) return false;
    refresh_palette();
    if (state.columns == columns && state.rows == rows) return false;
    state.columns = columns;
    state.rows = rows;
    const int side = tile_side * state.ground_scale;
    state.ground.assign(static_cast<std::size_t>(columns) * side * rows * side, 0xFF000000U);
    upload.changed.clear();
    upload.pixels = state.ground.data();
    upload.width = columns * side;
    upload.height = rows * side;
    upload.side = side;
    ++upload.version;
    return true;
}

void DrawTile(int column, int row, std::uint32_t tile, const std::uint32_t (&shades)[16]) {
    if (!Active() || column >= state.columns || row >= state.rows) return;
    const int side = tile_side * state.ground_scale, pitch = state.columns * side;
    if (state.scene) upload.changed.emplace_back(column, row);
    auto* out = state.ground.data() + static_cast<std::size_t>(row) * side * pitch + static_cast<std::size_t>(column) * side;
    TILE_LAYERS layers;
    Tile_Layers(tile, &layers);
    const Pixel* textures[4]{};
    for (int i = 0; i < (layers.weights ? 4 : 1); ++i) textures[i] = texture(layers.textures[i]).data();
    const float* blend = layers.weights ? weights(layers.weights).data() : nullptr;
    const bool even = std::ranges::all_of(shades, [&](auto level) { return level == shades[0]; });
    const auto flat = tone_between(static_cast<float>(shades[0]) / 256);
    std::vector<Tone> tones(side);
    for (int y = 0; y < side; ++y, out += pitch) {
        if (!even) {
            const float v = std::min((static_cast<float>(y) + 0.5F) / static_cast<float>(8 * state.ground_scale), 2.999F);
            const int section = static_cast<int>(v);
            float points[4];
            for (int i = 0; i < 4; ++i)
                points[i] = std::lerp(static_cast<float>(shades[section * 4 + i]), static_cast<float>(shades[section * 4 + 4 + i]), v - static_cast<float>(section)) / 256;
            for (int x = 0; x < side; ++x) {
                const float u = std::min((static_cast<float>(x) + 0.5F) / static_cast<float>(8 * state.ground_scale), 2.999F);
                const int part = static_cast<int>(u);
                tones[x] = tone_between(std::lerp(points[part], points[part + 1], u - static_cast<float>(part)));
            }
        }
        for (int x = 0; x < side; ++x) {
            const auto at = static_cast<std::size_t>(y) * side + x;
            const auto& tone = even ? flat : tones[x];
            if (!blend) { out[x] = shade(textures[0][at], tone.gain, tone.offset); continue; }
            Rgb sum;
            for (int i = 0; i < 4; ++i) {
                const float weight = blend[at * 4 + i];
                const auto c = unpack(textures[i][at]);
                sum = {sum.r + c.r * weight, sum.g + c.g * weight, sum.b + c.b * weight};
            }
            out[x] = pack(sum.r * tone.gain + tone.offset, sum.g * tone.gain + tone.offset, sum.b * tone.gain + tone.offset);
        }
    }
}

void CopyGround(int x, int y, int from_x, int from_y, int width, int height) {
    if (state.frame.empty() || state.ground.empty()) return;
    y -= top_bar;
    width = std::min(width, state.width - x);
    height = std::min(height, state.height - y);
    if (width <= 0 || height <= 0) return;
    const auto scale = static_cast<std::size_t>(state.scale), pitch = state.columns * tile_side * scale, frame = state.width * scale;
    for (std::size_t row = 0; row < height * scale; ++row)
        std::memcpy(state.frame.data() + (y * scale + row) * frame + x * scale,
                    state.ground.data() + (from_y * scale + row) * pitch + from_x * scale, width * scale * sizeof(Pixel));
}

void FinishGround(int x, int y, int width, int height) {
    if (state.frame.empty()) return;
    // Within a tile the enlarged colours change gradually, but from one tile to
    // the next they would still jump by a whole original pixel. Spread half of
    // each jump over the pixels beside the border.
    const int scale = state.scale, pitch = state.width * scale;
    width = std::min(width, state.width) * scale;
    height = std::min(height, state.height) * scale;
    const auto soften = [scale](Pixel* first, std::ptrdiff_t across) {
        const Pixel before = first[-across], after = first[0];
        if (before == after) return;
        for (int step = 0; step < scale; ++step) {
            for (const bool far : {false, true}) {
                auto& out = first[far ? step * across : -(step + 1) * across];
                Pixel result = 0xFF000000U;
                for (const int shift : {0, 8, 16}) {
                    const int jump = static_cast<int>(after >> shift & 255) - static_cast<int>(before >> shift & 255);
                    const int change = jump * (scale - step) / (4 * scale);
                    result |= static_cast<Pixel>(std::clamp(static_cast<int>(out >> shift & 255) + (far ? -change : change), 0, 255)) << shift;
                }
                out = result;
            }
        }
    };
    for (int row = 0; row < height; ++row)
        for (int column = (tile_side - x) * scale; column <= width - scale; column += tile_side * scale)
            soften(state.frame.data() + static_cast<std::size_t>(row) * pitch + column, 1);
    for (int row = (tile_side - y) * scale; row <= height - scale; row += tile_side * scale)
        for (int column = 0; column < width; ++column)
            soften(state.frame.data() + static_cast<std::size_t>(row) * pitch + column, pitch);
}

void Black(int x, int y, int width, int height) {
    if (state.frame.empty()) return;
    const int scale = state.scale;
    y -= top_bar;
    each({x * scale, y * scale, (x + width) * scale, (y + height) * scale}, [](Pixel& out, std::size_t) { out = 0xFF000000U; });
}

// ------------------------------------------------------------------ sprites

namespace {

const std::uint8_t* source_of(const SPRITE* sprite, int frame, int rotation) { return Sprite_Pixmap(sprite, frame, rotation); }

using Key = std::tuple<const std::uint8_t*, const std::uint8_t*, int>;

view3d::Slot* find_slot(const Key& key) {
    if (state.slot_generation != view3d::PageGeneration()) {
        state.slots.clear();
        state.slot_generation = view3d::PageGeneration();
    }
    const auto found = state.slots.find(key);
    return found == state.slots.end() ? nullptr : &found->second;
}

view3d::Slot& new_slot(const Key& key, int width, int height, std::vector<Pixel>&& pixels) {
    const auto slot = view3d::AddPicture(width, height, std::move(pixels));
    if (slot.page < 0) { // Full. Start afresh; what is drawn before this frame ends may miss.
        view3d::ForgetPictures();
        state.slots.clear();
        state.slot_generation = view3d::PageGeneration();
    }
    return state.slots[key] = slot;
}

// What a light does, for view3d::Paint::Light: half the factor in every channel.
Pixel light_value(const Tone& tone, unsigned coverage) {
    const float middle = 110; // The offset has no place in a factor, so make it right for middle tones.
    const float factor = 1 + (tone.gain + tone.offset / middle - 1) * static_cast<float>(coverage) / 256;
    return static_cast<Pixel>(std::clamp(factor * 127.5F + 0.5F, 0.0F, 255.0F)) * 0x01010101U;
}

// Darkening the ground with a table is the same as covering it with one colour.
Pixel shadow_color(const Tint& tint) {
    const auto dark = unpack(tint(0xFF000000U)), light = unpack(tint(0xFFFFFFFFU));
    const float keep = std::clamp((light.r + light.g + light.b - dark.r - dark.g - dark.b) / 765, 0.0F, 0.99F), cover = 1 - keep;
    return (pack(dark.r / cover, dark.g / cover, dark.b / cover) & 0xFFFFFFU) | static_cast<Pixel>(cover * 255) << 24;
}

void stand_sprite(const Shape& s, const std::uint8_t* source, int encoding, int x, int y, const std::uint8_t* colors, int effect) {
    const auto paint = encoding == light ? view3d::Paint::Light : view3d::Paint::Picture;
    // Most pictures don't depend on the team.
    const bool colored = encoding != light && (effect == 1 || effect == 2 || !s.team.empty());
    const Key key{source, colored ? colors : nullptr, effect};
    auto* slot = find_slot(key);
    if (!slot) {
        std::vector<Pixel> out(s.color.size());
        const auto coverage = [&](std::size_t i) { return (s.color[i] >> 24) + (s.color[i] >> 31); };
        if (encoding == light) {
            for (std::size_t i = 0; i < out.size(); ++i)
                out[i] = s.level[i] && s.level[i] < shade_levels ? light_value(state.tones[s.level[i]], coverage(i)) : light_value({}, 0);
        } else if (effect == 2) {
            const auto shade = shadow_color(FindTint(colors));
            for (std::size_t i = 0; i < out.size(); ++i) out[i] = (shade & 0xFFFFFFU) | ((shade >> 24) * coverage(i) >> 8) << 24;
        } else {
            const auto ramp = s.team.empty() ? Ramp{} : team_ramp(colors);
            const auto* tint = effect == 1 ? &FindTint(colors) : nullptr;
            const auto stipple = palette_color(rgb555_palette_indices[0x3DEF]);
            const auto strength = effect >= 3 && effect <= 6
                ? static_cast<unsigned>((1 - state.cover[(effect < 5 ? 0 : 2) + (effect & 1 ? 0 : 1)]) * 256) : 256U;
            for (std::size_t i = 0; i < out.size(); ++i) {
                auto color = tint ? (*tint)(s.color[i]) : s.team.empty() ? s.color[i] : in_team_colors(s.color[i], s.team[i], ramp);
                if (effect == 8) color = mix(color, stipple, 128);
                out[i] = (color & 0xFFFFFFU) | std::min(255U, coverage(i) * strength >> 8) << 24;
            }
        }
        slot = &new_slot(key, s.width, s.height, std::move(out));
    }
    const double scale = state.scale;
    view3d::Draw(paint, *slot, x + s.left / scale, y + s.top / scale, s.width / scale, s.height / scale);
}

void lay_ripple(const std::uint8_t* map, int x, int y, int side, int stride) {
    const Key key{map, nullptr, -1 - side};
    auto* slot = find_slot(key);
    if (!slot) {
        std::vector<Pixel> out(static_cast<std::size_t>(side) * side);
        for (int row = 0; row < side; ++row) {
            for (int column = 0; column < side; ++column) {
                const auto* at = map + (static_cast<std::size_t>(row) * side + std::min(column, (side & ~1) - 1)) * 4;
                const int offset = at[0] | at[1] << 8;
                const auto shift = [](int value) { return static_cast<Pixel>(std::clamp(static_cast<int>(static_cast<float>(value) * view3d::ripple_step) + 128, 0, 255)); };
                const auto light = light_value(tone_between(at[2]), 256) & 255U;
                out[static_cast<std::size_t>(row) * side + column] = 0xFF000000U | shift(offset % stride - column) << 16 | shift(offset / stride - row) << 8 | light;
            }
        }
        slot = &new_slot(key, side, side, std::move(out));
    }
    view3d::Lie();
    view3d::Draw(view3d::Paint::Ripple, *slot, x, y, side, side);
}

} // namespace

void Sprite(const SPRITE* sprite, int frame, int rotation, int x, int y, const std::uint8_t* colors, int effect) {
    const int encoding = Sprite_Caps(sprite);
    if (!Active() || effect == 7 || (encoding == shadow && effect != 2) || (encoding == light && effect != 9) ||
        (encoding == pixels && effect > 8)) return;
    const auto& s = shape(sprite, frame, rotation);
    if (s.color.empty()) return;
    if (state.scene) { stand_sprite(s, source_of(sprite, frame, rotation), encoding, x, y, colors, effect); return; }
    const int left = x * state.scale + s.left, top = (y - top_bar) * state.scale + s.top;
    const Area place{left, top, left + s.width, top + s.height};
    const auto coverage = [&](std::size_t i) { return (s.color[i] >> 24) + (s.color[i] >> 31); };
    if (encoding == light) {
        const auto& tones = state.tones;
        each(place, [&](Pixel& out, std::size_t i) {
            const int level = s.level[i];
            if (level && level < shade_levels) out = mix(out, shade(out, tones[level].gain, tones[level].offset), coverage(i));
        });
        return;
    }
    if (effect == 2) {
        const auto& tint = FindTint(colors);
        each(place, [&](Pixel& out, std::size_t i) { if (const auto alpha = coverage(i)) out = mix(out, tint(out), alpha); });
        return;
    }
    const auto ramp = s.team.empty() ? Ramp{} : team_ramp(colors);
    const auto color = [&](std::size_t i) { return s.team.empty() ? s.color[i] : in_team_colors(s.color[i], s.team[i], ramp); };
    if (effect == 0) {
        each(place, [&](Pixel& out, std::size_t i) {
            const auto alpha = coverage(i);
            if (alpha >= 252) out = color(i) | 0xFF000000U;
            else if (alpha > 3) out = mix(out, color(i), alpha);
        });
    } else if (effect == 1) {
        const auto& tint = FindTint(colors);
        each(place, [&](Pixel& out, std::size_t i) { if (const auto alpha = coverage(i)) out = mix(out, tint(s.color[i]), alpha); });
    } else if (effect == 8) {
        const auto stipple = palette_color(rgb555_palette_indices[0x3DEF]);
        each(place, [&](Pixel& out, std::size_t i) { if (const auto alpha = coverage(i)) out = mix(out, mix(color(i), stipple, 128), alpha); });
    } else {
        // 3 and 5 look the table up with the sprite first, 4 and 6 with the picture beneath first.
        const float through = state.cover[(effect < 5 ? 0 : 2) + (effect & 1 ? 0 : 1)];
        const auto strength = static_cast<unsigned>((1 - through) * 256);
        each(place, [&](Pixel& out, std::size_t i) {
            if (const auto alpha = coverage(i) * strength >> 8) out = mix(out, color(i), alpha);
        });
    }
}

static view3d::Figure figure_of(const void* key, const models::Entry& entry, const SPRITE* sprite, int frame, int rotation, int x, int y,
                                const std::uint8_t* colors) {
    view3d::Figure figure;
    figure.key = key;
    figure.entry = &entry;
    figure.frame = frame;
    figure.heading = static_cast<std::uint32_t>(frame) >= entry.still_from ? entry.still_heading * std::numbers::pi / 180
        : Sprite_Rotations(sprite) > 1 ? rotation * 2 * std::numbers::pi / Sprite_Rotations(sprite)
                                       : std::numbers::pi * 3 / 2; // South, the way it was modelled.
    figure.x = x + entry.anchor_x;
    figure.y = y + entry.anchor_y;
    auto& look = figure.look;
    constexpr int team_color = 3; // Of the shades, one that the light makes like the pictures.
    const auto team = unpack(palette_color(colors[team_first + team_color]));
    look.team[0] = team.r / 255;
    look.team[1] = team.g / 255;
    look.team[2] = team.b / 255;
    return figure;
}

void Model(const void* key, const models::Entry& entry, const SPRITE* sprite, int frame, int rotation, int x, int y,
           const std::uint8_t* colors, int effect) {
    if (!Active() || !state.scene || effect == 2 || effect == 7 || effect > 8 || Sprite_Caps(sprite) != pixels) return;
    auto figure = figure_of(key, entry, sprite, frame, rotation, x, y, colors);
    auto& look = figure.look;
    if (effect == 1) {
        const auto& tint = FindTint(colors);
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 4; ++column) look.tint[row * 4 + column] = tint.m[row][column] / (column == 3 ? 255.0F : 1.0F);
    } else if (effect == 8) {
        const auto stipple = unpack(palette_color(rgb555_palette_indices[0x3DEF]));
        const float grey[3]{stipple.r, stipple.g, stipple.b};
        for (int row = 0; row < 3; ++row) {
            look.tint[row * 5] = 0.5F;
            look.tint[row * 4 + 3] = grey[row] / 510;
        }
    } else if (effect >= 3) {
        look.opacity = 1 - state.cover[(effect < 5 ? 0 : 2) + (effect & 1 ? 0 : 1)];
    }
    view3d::Place(figure);
    if (entry.role != models::Role::Attached) {
        const auto& s = extent(sprite, frame, rotation);
        if (s.width) view3d::Touch(x + s.left, y + s.top, s.width, s.height);
    }
}

void Preview(const models::Entry& entry, const SPRITE* sprite, int frame, int x, int y, const std::uint8_t* colors) {
    state.preview = {&entry, sprite, frame, x + view_pixel_origin.x, y + view_pixel_origin.y, colors};
}

void PlacePreview() {
    const auto p = std::exchange(state.preview, {});
    if (!p.entry || !Active() || !state.scene || !view3d::ShowsModels()) return;
    static const int key{};
    auto figure = figure_of(&key, *p.entry, p.sprite, p.frame, 0, p.x - view_pixel_origin.x, p.y - view_pixel_origin.y, p.colors);
    figure.look.opacity = 0.7F;
    view3d::Place(figure);
}

int Cover(int effect) {
    refresh_palette();
    return static_cast<int>(std::lround((1 - state.cover[(effect < 5 ? 0 : 2) + (effect & 1 ? 0 : 1)]) * 255));
}

const Icon* FindIcon(const std::uint8_t* source, int source_width, int source_height, int width, int height,
                     const std::uint8_t* colors, int effect) {
    if (!Available() || effect > 1) return nullptr;
    refresh_palette();
    const auto key = std::tuple{source, width, height, colors, effect};
    if (const auto found = state.icons.find(key); found != state.icons.end())
        return found->second.pixels.empty() ? nullptr : &found->second;
    if (state.icons.size() > 512) state.icons.clear();
    auto& icon = state.icons[key];
    const auto d = decode(source, source_width, source_height, pixels);
    if (d.right <= d.left) return nullptr;
    bool found{};
    const auto rgb = colors_of(d, margin, found);
    if (!found) return nullptr;
    const int inner_w = d.right - d.left, inner_h = d.bottom - d.top;
    const bool solid = std::ranges::count(d.covered, 1) == static_cast<std::ptrdiff_t>(inner_w) * inner_h;
    const auto edge = outline(crop(d.covered, d, margin), inner_w + 2 * margin, inner_h + 2 * margin);
    const bool teamed = std::ranges::find(d.team, 1) != d.team.end();
    const auto team = teamed ? outline(crop(d.team, d, margin), inner_w + 2 * margin, inner_h + 2 * margin) : Plane{};
    // Place the picture in the full sprite, then resize everything at once.
    const int full_w = source_width * detail, full_h = source_height * detail, pitch = edge.width;
    std::vector<std::uint8_t> full(static_cast<std::size_t>(full_w) * full_h * 5);
    for (int y = 0; y < full_h; ++y) {
        for (int x = 0; x < full_w; ++x) {
            const int from_x = x - (d.left - margin) * detail, from_y = y - (d.top - margin) * detail;
            if (from_x < 0 || from_y < 0 || from_x >= edge.width || from_y >= edge.height) continue;
            const auto at = static_cast<std::size_t>(from_y) * pitch + from_x;
            auto* out = full.data() + (static_cast<std::size_t>(y) * full_w + x) * 5;
            std::memcpy(out, rgb.data() + at * 3, 3);
            const bool inside = x >= d.left * detail && x < d.right * detail && y >= d.top * detail && y < d.bottom * detail;
            out[3] = solid ? inside ? 255 : 0 : static_cast<std::uint8_t>(edge.value[at] * 255);
            if (teamed) out[4] = static_cast<std::uint8_t>(team.value[at] * 255);
        }
    }
    const auto small = resize(full.data(), 5, full_w, full_h, width, height);
    const auto ramp = team_ramp(colors);
    const auto* tint = effect == 1 ? &FindTint(colors) : nullptr;
    icon.width = width;
    icon.height = height;
    for (std::size_t i = 0; i < small.size(); i += 5) {
        auto color = pack(small[i], small[i + 1], small[i + 2]);
        color = tint ? (*tint)(color) : in_team_colors(color, static_cast<unsigned>(small[i + 4]), ramp);
        icon.pixels.push_back((color & 0xFFFFFFU) | static_cast<Pixel>(small[i + 3] + 0.5F) << 24);
    }
    return &icon;
}

// ------------------------------------------------------------------ effects

void Distort(const std::uint8_t* map, int x, int y, int side, int stride) {
    if (!Active()) return;
    if (state.scene) { refresh_palette(); lay_ripple(map, x, y, side, stride); return; }
    const int scale = state.scale, width = state.width * scale, height = state.height * scale, span = side * scale;
    const int left = x * scale, top = (y - top_bar) * scale;
    state.copy.resize(static_cast<std::size_t>(span) * span);
    for (int row = 0; row < span; ++row) {
        const auto* in = state.frame.data() + static_cast<std::size_t>(std::clamp(top + row, 0, height - 1)) * width;
        for (int column = 0; column < span; ++column)
            state.copy[static_cast<std::size_t>(row) * span + column] = in[std::clamp(left + column, 0, width - 1)];
    }
    struct Shift { float x, y, level; };
    const auto shift = [&](int column, int row) -> Shift {
        column = std::clamp(column, 0, (side & ~1) - 1);
        row = std::clamp(row, 0, side - 1);
        const auto* at = map + (static_cast<std::size_t>(row) * side + column) * 4;
        const int offset = at[0] | at[1] << 8;
        return {static_cast<float>(offset % stride - column), static_cast<float>(offset / stride - row), static_cast<float>(at[2])};
    };
    each({left, top, left + span, top + span}, [&](Pixel& out, std::size_t i) {
        const int column = static_cast<int>(i % span), row = static_cast<int>(i / span);
        const float u = (static_cast<float>(column) + 0.5F) / static_cast<float>(scale) - 0.5F;
        const float v = (static_cast<float>(row) + 0.5F) / static_cast<float>(scale) - 0.5F;
        const int u0 = static_cast<int>(std::floor(u)), v0 = static_cast<int>(std::floor(v));
        const float fu = u - static_cast<float>(u0), fv = v - static_cast<float>(v0);
        const Shift corners[]{shift(u0, v0), shift(u0 + 1, v0), shift(u0, v0 + 1), shift(u0 + 1, v0 + 1)};
        const auto between = [&](float Shift::*part) {
            return std::lerp(std::lerp(corners[0].*part, corners[1].*part, fu), std::lerp(corners[2].*part, corners[3].*part, fu), fv);
        };
        const int from_x = std::clamp(column + static_cast<int>(std::lround(between(&Shift::x) * static_cast<float>(scale))), 0, span - 1);
        const int from_y = std::clamp(row + static_cast<int>(std::lround(between(&Shift::y) * static_cast<float>(scale))), 0, span - 1);
        const auto tone = tone_between(between(&Shift::level));
        out = shade(state.copy[static_cast<std::size_t>(from_y) * span + from_x], tone.gain, tone.offset);
    });
}

void Swirl(const std::uint8_t* texture, int x, int y, int left, int top, int right, int bottom,
           std::uint32_t u, std::uint32_t v, std::uint32_t du, std::uint32_t dv) {
    if (!Active()) return;
    if (state.scene) {
        refresh_palette();
        const Key key{texture, nullptr, -1};
        auto* slot = find_slot(key);
        if (!slot) {
            std::vector<Pixel> out(256 * 256);
            for (std::size_t i = 0; i < out.size(); ++i) {
                const auto column = i % 256, row = i / 256; // Nothing may show past the edge.
                const bool rim = !column || !row || column == 255 || row == 255;
                out[i] = rim ? light_value({}, 0) : light_value(tone_between(texture[i]), 256);
            }
            slot = &new_slot(key, 256, 256, std::move(out));
        }
        const double across = right - left, down = bottom - top;
        const auto place = [](double value) { return value / 65536 / 256; };
        const double u0 = static_cast<std::int32_t>(u), v0 = static_cast<std::int32_t>(v), us = static_cast<std::int32_t>(du), vs = static_cast<std::int32_t>(dv);
        view3d::DrawTurned(view3d::Paint::Light, *slot, x + left, y + top, across, down,
                           {{place(u0), place(v0)}, {place(u0 + us * across), place(v0 + vs * across)}, {place(u0 - vs * down), place(v0 + us * down)}});
        return;
    }
    const int scale = state.scale, span = (right - left) * scale;
    const auto number = [](std::uint32_t value) { return static_cast<double>(static_cast<std::int32_t>(value)) / 65536; };
    const double step_u = number(du) / scale, step_v = number(dv) / scale;
    const auto level = [&](int column, int row) {
        return column < 0 || row < 0 || column > 255 || row > 255 ? 32.0F : static_cast<float>(texture[row * 256 + column]);
    };
    each({(x + left) * scale, (y + top - top_bar) * scale, (x + right) * scale, (y + bottom - top_bar) * scale}, [&](Pixel& out, std::size_t i) {
        const double along = static_cast<double>(i % span), down = static_cast<double>(i / span);
        const double at_u = number(u) + along * step_u - down * step_v, at_v = number(v) + along * step_v + down * step_u;
        if (at_u < 0 || at_v < 0 || at_u >= 256 || at_v >= 256) return;
        const int u0 = static_cast<int>(at_u), v0 = static_cast<int>(at_v);
        const auto fu = static_cast<float>(at_u - u0), fv = static_cast<float>(at_v - v0);
        const auto tone = tone_between(std::lerp(std::lerp(level(u0, v0), level(u0 + 1, v0), fu), std::lerp(level(u0, v0 + 1), level(u0 + 1, v0 + 1), fu), fv));
        out = shade(out, tone.gain, tone.offset);
    });
}

// ---------------------------------------------------------------------- fog

constexpr std::uint8_t half_fog = 100, full_fog = 255; // The game darkens every other pixel for half fog.

void Fog(int x, int y, int pitch, int rows, const std::uint8_t* runs) {
    if (!Active()) return;
    y -= top_bar;
    for (int row = 0; row < rows; ++row, ++y, runs += pitch) {
        if (y < 0 || y >= state.height) continue;
        auto* out = state.fog.data() + static_cast<std::size_t>(y) * state.width;
        const auto* run = runs;
        for (int at = x; at < state.width;) {
            const auto value = *run++;
            const int count = value & 0x3F, kind = value & 0xC0;
            if (kind == 0xC0) break; // The end of the row.
            if (kind) {
                const int from = std::max(at, 0), to = std::min(at + count, state.width);
                if (to > from) std::memset(out + from, kind == 0x80 ? full_fog : half_fog, to - from);
                state.fogged = true;
            }
            at += count;
        }
    }
}

void FinishFog() {
    if (!Active() || !state.fogged) return;
    state.fogged = false;
    const int width = state.width, height = state.height, scale = state.scale;
    // Soften the edges a little, then interpolate.
    static std::vector<std::uint8_t> soft;
    soft.resize(state.fog.size());
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* rows[3];
        for (int i = 0; i < 3; ++i) rows[i] = state.fog.data() + static_cast<std::size_t>(std::clamp(y + i - 1, 0, height - 1)) * width;
        auto* out = soft.data() + static_cast<std::size_t>(y) * width;
        for (int x = 0; x < width; ++x) {
            const int left = std::max(x - 1, 0), right = std::min(x + 1, width - 1);
            int sum = 0;
            for (const auto* row : rows) sum += row[left] + row[x] + row[right];
            out[x] = static_cast<std::uint8_t>(sum / 9);
        }
    }
    if (state.scene) {
        view3d::SetFog(width, height, soft);
        std::ranges::fill(state.fog, std::uint8_t{});
        return;
    }
    std::vector<int> column_of(width * scale), part_of(width * scale);
    const auto split = [scale](int at, int& whole, int& part) {
        const int fixed = (2 * at + 1) * 128 / scale - 128; // In 256ths of an original pixel.
        whole = fixed >> 8;
        part = fixed & 255;
    };
    for (int x = 0; x < width * scale; ++x) split(x, column_of[x], part_of[x]);
    for (int y = 0; y < height * scale; ++y) {
        int row{}, part{};
        split(y, row, part);
        const auto* above = soft.data() + static_cast<std::size_t>(std::max(row, 0)) * width;
        const auto* below = soft.data() + static_cast<std::size_t>(std::min(row + 1, height - 1)) * width;
        auto* out = state.frame.data() + static_cast<std::size_t>(y) * width * scale;
        for (int x = 0; x < width * scale; ++x) {
            const int left = std::max(column_of[x], 0), right = std::min(column_of[x] + 1, width - 1);
            const int a = above[left], b = above[right], c = below[left], d = below[right];
            if (!(a | b | c | d)) continue;
            const int dark = ((a * (256 - part_of[x]) + b * part_of[x]) * (256 - part) + (c * (256 - part_of[x]) + d * part_of[x]) * part) >> 16;
            const auto keep = static_cast<unsigned>(255 - dark + (dark < 128));
            out[x] = 0xFF000000U | ((out[x] & 0xFF00FFU) * keep >> 8 & 0xFF00FFU) | ((out[x] & 0xFF00U) * keep >> 8 & 0xFF00U);
        }
    }
    std::ranges::fill(state.fog, std::uint8_t{});
}

} // namespace dk::hd_battle
