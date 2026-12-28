#include "render/effects3d.h"

#include "core/dk_globals.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <random>
#include <string>
#include <unordered_map>

namespace dk::effects3d {

namespace {

constexpr double tile = 24;
constexpr double pi = std::numbers::pi;

struct Color { float r{}, g{}, b{}; };
constexpr Color fire{3.0F, 1.0F, 0.24F}, pale{3.0F, 2.6F, 2.1F}, red{3.4F, 0.35F, 0.2F}, blue{0.45F, 1.1F, 3.6F}, cyan{0.3F, 2.4F, 3.2F},
    green{0.3F, 3.2F, 1.0F}, violet{1.5F, 0.7F, 3.6F}, yellow{3.2F, 2.2F, 0.5F}, acid{2.4F, 1.5F, 0.15F}, none{};
constexpr Color soot{0.055F, 0.05F, 0.047F}, grey{0.30F, 0.29F, 0.28F}, white_smoke{0.62F, 0.61F, 0.60F}, dust{0.33F, 0.27F, 0.21F},
    metal{0.34F, 0.34F, 0.35F}, blood{0.28F, 0.01F, 0.01F};

enum Picture { puffs = 0, flames = 8, glow = 10, streak = 11, ring = 12, star = 13, bolt = 14, chunk = 15 };

enum class Kind {
    Nothing,  // Shown by something else.
    Blast,    // Fire, then smoke, with sparks and pieces.
    Burst,    // The same without smoke, in any colour.
    Sparks,
    Lightning,
    Wave,     // A ring that runs over the ground.
    Fire,     // These two burn on while the sprite is there.
    Smoke,
    Puff,     // One cloud.
    Pieces,
    Bolt,     // Shots.
    Orb,
    Missile,
    Shell,
};

} // namespace

struct Recipe {
    const char* name; // The first letters of the sprites it is for.
    Kind kind;
    float size;       // In tiles, about half of what is seen. Of shots their length.
    Color light, body;
};

namespace {

// The first that fits counts.
constexpr Recipe recipes[]{
    // Explosions.
    {"ecexplg1", Kind::Burst, 1.3F, blue, none},
    {"ecexplg", Kind::Blast, 1.5F, fire, soot},
    {"ecexpmd", Kind::Blast, 1.2F, fire, soot},
    {"ecexpsm", Kind::Blast, 0.5F, fire, soot},
    {"ecexpsp0", Kind::Sparks, 0.9F, fire, none},
    {"ecexpsp1", Kind::Blast, 2.2F, fire, soot},
    {"eoexpsp1", Kind::Blast, 2.0F, fire, soot},
    {"eoblalg", Kind::Blast, 1.7F, fire, soot},
    {"eoblamd", Kind::Blast, 1.3F, fire, soot},
    {"eoblatr", Kind::Blast, 0.6F, fire, soot},
    {"eooutex", Kind::Blast, 0.75F, fire, grey},
    {"eofarex", Kind::Blast, 1.4F, fire, dust},
    {"eoiarex", Kind::Blast, 1.6F, fire, soot},
    {"eosktex", Kind::Blast, 0.55F, fire, dust},
    {"eobpfsm", Kind::Blast, 0.8F, fire, grey},
    {"eorfgex", Kind::Burst, 1.0F, acid, none},
    {"efgebex", Kind::Burst, 0.8F, cyan, none},
    {"eifurex", Kind::Burst, 1.0F, violet, none},
    {"eotacex", Kind::Burst, 1.1F, violet, none},
    {"eoncnex", Kind::Burst, 1.0F, blue, none},
    {"eolasex2", Kind::Burst, 0.8F, red, none},
    {"eolasex3", Kind::Burst, 0.8F, red, none},
    {"eolasex", Kind::Burst, 0.45F, red, none},
    {"eopamex", Kind::Burst, 0.45F, red, none},
    {"eoplsex0", Kind::Burst, 0.7F, green, none},
    {"eoplsex", Kind::Burst, 0.95F, green, none},
    {"eochfex", Kind::Sparks, 1.1F, pale, metal},
    {"eorgnex0", Kind::Sparks, 0.9F, yellow, none},
    {"eorgnex", Kind::Sparks, 0.6F, yellow, none},
    {"eothnex", Kind::Lightning, 0.9F, blue, none},
    {"eowcost", Kind::Lightning, 0.7F, blue, none},
    {"eoiempw", Kind::Wave, 3.6F, red, none},
    {"lite", Kind::Nothing, 0, none, none}, // The explosions themselves shine.
    // Fire and smoke.
    {"ecfirlg", Kind::Fire, 1.1F, fire, soot},
    {"ecfir", Kind::Fire, 0.8F, fire, soot},
    {"eofirlg", Kind::Fire, 0.95F, fire, soot},
    {"eofir", Kind::Fire, 0.6F, fire, soot},
    {"eomedfl", Kind::Fire, 1.15F, fire, soot},
    {"eosmlfl", Kind::Fire, 0.75F, fire, soot},
    {"ecsmolg0", Kind::Smoke, 0.9F, none, soot},
    {"ecsmolg1", Kind::Smoke, 0.9F, none, soot},
    {"ecsmolg", Kind::Smoke, 1.0F, fire, soot},
    {"ecsmosm", Kind::Smoke, 0.5F, none, soot},
    {"eomedsm", Kind::Smoke, 0.7F, none, white_smoke},
    {"eosmopf", Kind::Puff, 0.55F, none, grey},
    {"eosmosm", Kind::Puff, 0.4F, none, white_smoke},
    {"eovapex", Kind::Puff, 0.4F, none, grey},
    // Pieces.
    {"eodeblg", Kind::Pieces, 1.4F, none, soot},
    {"eodeb", Kind::Pieces, 0.8F, none, soot},
    {"ecprj005", Kind::Pieces, 0.3F, none, metal},
    {"splat", Kind::Pieces, 0.35F, none, blood},
    // Shots.
    {"ecprj001", Kind::Bolt, 0.8F, blue, none},
    {"ecprj003", Kind::Missile, 0.6F, fire, metal},
    {"ecprj004", Kind::Orb, 0.3F, blue, none},
    {"ecprj006", Kind::Missile, 0.5F, fire, metal},
    {"ecprj007", Kind::Missile, 0.6F, fire, metal},
    {"ecprjsp1", Kind::Orb, 0.2F, blue, none},
    {"ecprjsp3", Kind::Bolt, 0.4F, blue, none},
    {"ecprj", Kind::Orb, 0.18F, fire, none},
    {"efgebpr", Kind::Orb, 0.24F, cyan, none},
    {"eochfpr", Kind::Shell, 0.3F, pale, metal},
    {"eofarpr", Kind::Shell, 0.6F, none, metal},
    {"eoiarpr", Kind::Shell, 0.7F, fire, soot},
    {"eoifury", Kind::Orb, 0.2F, violet, none},
    {"eolaspr0", Kind::Bolt, 0.75F, red, none},
    {"eolaspr2", Kind::Bolt, 0.55F, red, none},
    {"eolaspr", Kind::Bolt, 1.1F, red, none},
    {"eolgtpr", Kind::Bolt, 0.9F, red, none},
    {"eomispr", Kind::Missile, 0.68F, fire, metal},
    {"eoncnpr", Kind::Orb, 0.22F, blue, none},
    {"eoomktr", Kind::Orb, 0.3F, blue, none},
    {"eoorbpr", Kind::Bolt, 1.0F, pale, none},
    {"eoplspr0", Kind::Orb, 0.2F, green, none},
    {"eoplspr", Kind::Orb, 0.32F, green, none},
    {"eorfgpr", Kind::Orb, 0.26F, acid, none},
    {"eorgnpr0", Kind::Bolt, 0.7F, yellow, none},
    {"eorgnpr1", Kind::Bolt, 0.7F, yellow, none},
    {"eorgnpr4", Kind::Bolt, 0.7F, yellow, none},
    {"eorgnpr", Kind::Bolt, 1.3F, yellow, none},
    {"eoskypr", Kind::Orb, 0.55F, green, none},
    {"eotacpr", Kind::Orb, 0.35F, violet, none},
    {"eothnpr", Kind::Orb, 0.35F, blue, none},
};

// ---------------------------------------------------------------- particles

struct Vector { double x{}, y{}, z{}; };
Vector operator+(const Vector& a, const Vector& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vector operator*(const Vector& a, double s) { return {a.x * s, a.y * s, a.z * s}; }

struct Particle {
    int picture{};
    Vector at, speed;         // In tiles, and in tiles a second.
    float gravity{}, drag{};  // Drag: how much of the speed is lost, for each second.
    float from = 0.2F, to = 0.2F; // Size.
    float life = 1, age{};
    float turn{}, spin{};
    float heat{}, cools = 1;  // Seconds until it no longer glows.
    Color light, body;
    float cover{};            // How much it hides.
    float pull{};             // Length of a streak along its speed, in seconds.
    bool flat{};              // Lies on the ground.
};

struct Lamp { Vector at; Color light; float reach{}, strength{}, life{}, age{}; };

struct Track {
    const void* sprite{};
    int frame{};
    std::uint64_t serial{};
    double due{}, travelled{};
    Vector from, at;
    bool flies{};
};

struct State {
    std::vector<Particle> particles, now; // now: for a single picture.
    std::vector<Lamp> lamps, lamps_now;
    std::unordered_map<const void*, Track> tracks;
    std::uint64_t serial = 1;
    double seconds{}, clock{};
    std::minstd_rand random;
    std::uint32_t pages{};
    std::array<std::array<view3d::Slot, 4>, 8> craters;
};
State state;

constexpr std::size_t most = 1400;

double chance(double low, double high) { return std::uniform_real_distribution<double>(low, high)(state.random); }
float range(double low, double high) { return static_cast<float>(chance(low, high)); }

Vector somewhere(double size) { // In a ball.
    for (;;) {
        const Vector v{chance(-1, 1), chance(-1, 1), chance(-1, 1)};
        if (v.x * v.x + v.y * v.y + v.z * v.z <= 1) return v * size;
    }
}

double ground(double x, double y) { return view3d::Height(x * tile, y * tile) / tile; }

void add(const Particle& particle) { if (state.particles.size() < most) state.particles.push_back(particle); }

Particle cloud(const Vector& at, const Vector& speed, double from, double to, double life, const Color& body, double cover) {
    Particle p;
    p.picture = puffs + static_cast<int>(chance(0, 7.99));
    p.at = at;
    p.speed = speed;
    p.drag = 1.8F;
    p.from = static_cast<float>(from);
    p.to = static_cast<float>(to);
    p.life = static_cast<float>(life);
    p.turn = range(0, 2 * pi);
    p.spin = range(-0.5, 0.5);
    p.body = body;
    p.cover = static_cast<float>(cover);
    return p;
}

Particle shine(const Vector& at, double size, double life, const Color& light, double heat, int picture = glow) {
    Particle p;
    p.picture = picture;
    p.at = at;
    p.from = p.to = static_cast<float>(size);
    p.life = static_cast<float>(life);
    p.light = light;
    p.heat = static_cast<float>(heat);
    p.cools = p.life;
    return p;
}

void sparks(const Vector& at, double size, int count, const Color& light) {
    for (int i = 0; i < count; ++i) {
        auto p = shine(at, 0.05 + 0.025 * size, chance(0.25, 0.75), light, 1.5, streak);
        auto way = somewhere(1);
        way.z = std::abs(way.z) + 0.35;
        p.speed = way * (size * chance(2.0, 4.5) + 0.8);
        p.gravity = 5;
        p.drag = 1.2F;
        p.pull = 0.05F;
        add(p);
    }
}

void pieces(const Vector& at, double size, int count, const Color& body) {
    for (int i = 0; i < count; ++i) {
        Particle p;
        p.picture = chunk;
        p.at = at;
        auto way = somewhere(1);
        way.z = std::abs(way.z) * 1.2 + 0.5;
        p.speed = way * (std::sqrt(size) * chance(1.6, 3.2));
        p.gravity = 6.5F;
        p.drag = 0.3F;
        p.from = p.to = static_cast<float>((0.045 + 0.05 * chance(0, 1)) * std::sqrt(size));
        p.life = range(0.7, 1.4);
        p.turn = range(0, 2 * pi);
        p.spin = range(-12, 12);
        p.body = body;
        p.cover = 1;
        add(p);
    }
}

void lamp(const Vector& at, const Color& light, double reach, double strength, double life) {
    state.lamps.push_back({at + Vector{0, 0, 0.35}, light, static_cast<float>(reach), static_cast<float>(strength), static_cast<float>(life), 0});
}

void lamp_now(const Vector& at, const Color& light, double reach, double strength) {
    state.lamps_now.push_back({at + Vector{0, 0, 0.1}, light, static_cast<float>(reach), static_cast<float>(strength), 1, 0});
}

void blast(const Vector& at, double size, const Color& light, const Color& body) {
    const double above = at.z - ground(at.x, at.y);
    add(shine(at + Vector{0, 0, 0.1}, size * 1.9, 0.14, pale, 1.1));
    add(shine(at + Vector{0, 0, 0.1}, size * 1.5, 0.10, pale, 1.3, star));
    const int fires = 5 + static_cast<int>(size * 7);
    for (int i = 0; i < fires; ++i) {
        const auto off = somewhere(0.32 * size);
        auto p = cloud(at + Vector{off.x, off.y, std::abs(off.z)}, {off.x * 5, off.y * 5, std::abs(off.z) * 4 + size * chance(0.3, 1.0)},
                       size * chance(0.22, 0.34), size * chance(0.5, 0.75), chance(0.7, 1.35), body, 0.9);
        p.drag = 3.2F;
        p.light = light;
        p.heat = range(1.2, 1.7);
        p.cools = range(0.35, 0.7);
        add(p);
    }
    const int smokes = 3 + static_cast<int>(size * 4);
    for (int i = 0; i < smokes; ++i) {
        const auto off = somewhere(0.4 * size);
        add(cloud(at + Vector{off.x, off.y, 0.1 + std::abs(off.z)}, {off.x + 0.12, off.y, chance(0.35, 0.9) * (0.5 + size * 0.5)},
                  size * chance(0.25, 0.4), size * chance(0.7, 1.05), chance(1.3, 2.8), body, 0.5));
    }
    if (above < 0.6) {
        const int around = 5 + static_cast<int>(size * 5);
        for (int i = 0; i < around; ++i) {
            const double angle = (i + chance(0, 1)) * 2 * pi / around, x = std::cos(angle), y = std::sin(angle);
            auto p = cloud({at.x + x * 0.3 * size, at.y + y * 0.3 * size, at.z - above + 0.12}, {x * size * 2.4, y * size * 2.4, 0.15}, 0.16 * size, 0.55 * size,
                           chance(0.6, 1.2), dust, 0.38);
            p.drag = 3;
            add(p);
        }
        Particle p; // Its shadow on the ground.
        p.picture = glow;
        p.at = {at.x + 0.25 * size, at.y + 0.1 * size, 0};
        p.from = static_cast<float>(size);
        p.to = static_cast<float>(size * 1.5);
        p.life = 1.6F;
        p.cover = 0.45F;
        p.flat = true;
        add(p);
    }
    sparks(at, size, 5 + static_cast<int>(size * 9), light);
    if (size > 0.7) pieces(at, size, static_cast<int>(size * 7), soot);
    lamp(at, light, 2.2 + 2.6 * size, 1.5, 0.35 + 0.3 * size);
}

void burst(const Vector& at, double size, const Color& light) {
    add(shine(at, size * 1.7, 0.16, light, 1.5));
    add(shine(at, size * 1.3, 0.12, light, 1.6, star));
    const int count = 4 + static_cast<int>(size * 6);
    for (int i = 0; i < count; ++i) {
        const auto off = somewhere(0.3 * size);
        auto p = cloud(at + off, off * 6, size * 0.2, size * chance(0.4, 0.65), chance(0.3, 0.65), none, 0);
        p.drag = 3;
        p.light = light;
        p.heat = range(0.9, 1.4);
        p.cools = p.life;
        add(p);
    }
    auto p = shine(at, size * 0.3, 0.4, light, size > 0.75 ? 0.6 : 0.4, ring);
    p.to = static_cast<float>(size * 1.35);
    p.flat = true;
    add(p);
    sparks(at, size, 4 + static_cast<int>(size * 6), light);
    lamp(at, light, 1.8 + 2.2 * size, 1.1, 0.4);
}

void begin(const Recipe& recipe, const Vector& at) {
    const double size = recipe.size;
    switch (recipe.kind) {
    case Kind::Blast: blast(at, size, recipe.light, recipe.body); break;
    case Kind::Burst: burst(at, size, recipe.light); break;
    case Kind::Sparks:
        add(shine(at, size * 0.9, 0.12, recipe.light, 1.3, star));
        sparks(at, size, 8 + static_cast<int>(size * 12), recipe.light);
        for (int i = 0; i < 3; ++i) add(cloud(at, somewhere(0.5) + Vector{0, 0, 0.3}, 0.1, 0.35 * size, chance(0.4, 0.8), grey, 0.3));
        lamp(at, recipe.light, 1.6 + size, 0.7, 0.22);
        break;
    case Kind::Wave: {
        auto p = shine(at, size * 0.1, 0.9, recipe.light, 1.4, ring);
        p.to = static_cast<float>(size);
        p.flat = true;
        add(p);
        lamp(at, recipe.light, size * 1.2, 0.8, 0.9);
        break;
    }
    case Kind::Puff:
        for (int i = 0; i < 4; ++i)
            add(cloud(at + somewhere(0.2 * size), somewhere(0.25) + Vector{0.1, 0, 0.4}, size * 0.3, size * chance(0.7, 1.1), chance(0.7, 1.4), recipe.body, 0.45));
        break;
    case Kind::Pieces: pieces(at, size, 5 + static_cast<int>(size * 9), recipe.body); break;
    default: break;
    }
}

// What goes on as long as its sprite is there. due: the time that has passed since the last piece.
void go_on(const Recipe& recipe, Track& track) {
    const double size = recipe.size;
    const auto& at = track.at;
    track.due += state.seconds;
    if (recipe.kind == Kind::Fire) {
        for (; track.due > 0; track.due -= 0.045) {
            const auto off = somewhere(0.3 * size);
            auto p = cloud({at.x + off.x, at.y + off.y * 0.6, at.z + 0.06 + std::abs(off.z) * 0.4}, {0.1, -0.02, size * chance(1.1, 2.0)}, size * chance(0.36, 0.55), size * 0.16,
                           chance(0.35, 0.7), recipe.body, 0.12);
            p.picture = flames + (chance(0, 1) < 0.5 ? 0 : 1);
            p.turn = range(-0.3, 0.3);
            p.drag = 0.6F;
            p.light = recipe.light;
            p.heat = range(1.0, 1.5);
            p.cools = p.life * 1.3F;
            add(p);
            if (chance(0, 1) < 0.28)
                add(cloud(at + Vector{off.x, off.y, size * 0.8}, {0.25, -0.05, size * chance(0.7, 1.1) + 0.2}, size * 0.22, size * chance(0.5, 0.8), chance(0.9, 1.8), recipe.body, 0.34));
            if (chance(0, 1) < 0.08) {
                auto spark = shine(at, 0.045, chance(0.5, 1.0), recipe.light, 1.4, streak);
                spark.speed = somewhere(0.5) + Vector{0.1, 0, 1.6};
                spark.pull = 0.05F;
                add(spark);
            }
        }
        const double flicker = 0.75 + 0.15 * std::sin(state.clock * 13 + at.x * 7) + 0.1 * std::sin(state.clock * 29 + at.y * 5);
        lamp_now(at + Vector{0, 0, 0.3}, recipe.light, 1.5 + 1.8 * size, 0.55 * flicker);
    } else if (recipe.kind == Kind::Smoke) {
        for (; track.due > 0; track.due -= 0.13) {
            const auto off = somewhere(0.12 * size);
            auto p = cloud({at.x + off.x, at.y + off.y, at.z + 0.05}, {0.22 + off.x, -0.06 + off.y, chance(0.75, 1.1) * (0.5 + size * 0.6)}, size * 0.17, size * chance(0.5, 0.75),
                           chance(1.5, 2.5), recipe.body, 0.62);
            p.drag = 0.35F;
            if (recipe.light.r > 0) {
                p.light = recipe.light;
                p.heat = 1.25F;
                p.cools = 0.45F;
            }
            add(p);
        }
        if (recipe.light.r > 0) lamp_now(at, recipe.light, 1.6, 0.4);
    } else if (recipe.kind == Kind::Lightning) {
        for (; track.due > 0; track.due -= 0.06) {
            auto p = shine(at + somewhere(0.15 * size) + Vector{0, 0, 0.1}, size * chance(0.7, 1.1), 0.09, recipe.light, 1.5, bolt);
            p.turn = range(0, 2 * pi);
            add(p);
        }
        state.now.push_back(shine(at, size * 1.2, 1, recipe.light, 0.7));
        lamp_now(at, recipe.light, 1.5 + 2 * size, chance(0.5, 1.1));
    }
}

void fly(const Recipe& recipe, Track& track, const Vector& before, const Vector& way) {
    const double size = recipe.size;
    const auto& at = track.at;
    const double moved = std::hypot(at.x - before.x, at.y - before.y, at.z - before.z);
    const auto line = [&](const Vector& middle, double length, double width, const Color& light, double heat, const Color& body, double cover) {
        auto p = shine(middle, width, 1, light, heat, streak);
        p.speed = way * length;
        p.pull = 1;
        p.body = body;
        p.cover = static_cast<float>(cover);
        state.now.push_back(p);
    };
    const auto trail = [&](double apart, const auto& leave) {
        track.travelled += moved;
        while (track.travelled > apart) {
            track.travelled -= apart;
            const double back = moved > 0 ? std::min(1.0, track.travelled / moved) : 0;
            leave(Vector{std::lerp(at.x, before.x, back), std::lerp(at.y, before.y, back), std::lerp(at.z, before.z, back)});
        }
    };
    switch (recipe.kind) {
    case Kind::Bolt:
        line(at, std::max(size, moved * 0.8), 0.15, recipe.light, 0.75, none, 0);
        line(at, std::max(size, moved * 0.8) * 0.9, 0.06, recipe.light, 2.0, none, 0);
        lamp_now(at, recipe.light, 1.9, 0.6);
        break;
    case Kind::Orb: {
        const double beat = 1 + 0.12 * std::sin(state.clock * 37);
        state.now.push_back(shine(at, size * 2.3 * beat, 1, recipe.light, 0.85));
        auto p = shine(at, size * beat, 1, recipe.light, 1.9, puffs + static_cast<int>(state.clock * 20) % 8);
        p.turn = static_cast<float>(state.clock * 9);
        state.now.push_back(p);
        trail(0.12, [&](const Vector& place) {
            auto left = shine(place, size * 0.9, 0.24, recipe.light, 0.95);
            left.to = static_cast<float>(size * 0.2);
            add(left);
        });
        lamp_now(at, recipe.light, 1.8 + size * 2, 0.75);
        break;
    }
    case Kind::Missile:
        trail(0.11, [&](const Vector& place) {
            auto p = cloud(place + way * (-size * 0.5), somewhere(0.12) + Vector{0, 0, 0.05}, 0.07, 0.24, chance(0.5, 1.0), white_smoke, 0.42);
            p.light = recipe.light;
            p.heat = 1.1F;
            p.cools = 0.12F;
            add(p);
        });
        line(at + way * (-size * 0.62), size * 0.6, 0.12, recipe.light, 1.8, none, 0);
        line(at, size, 0.11, none, 0, recipe.body, 1);
        lamp_now(at + way * -size, recipe.light, 1.6, 0.55);
        break;
    case Kind::Shell:
        if (recipe.light.r > 0) {
            trail(0.13, [&](const Vector& place) {
                auto p = cloud(place, somewhere(0.2), size * 0.35, size * 0.6, chance(0.35, 0.7), recipe.body, 0.3);
                p.light = recipe.light;
                p.heat = 1.3F;
                p.cools = 0.3F;
                add(p);
            });
            state.now.push_back(shine(at, size * 0.9, 1, recipe.light, 1.2));
            lamp_now(at, recipe.light, 2.2, 0.7);
        } else {
            trail(0.2, [&](const Vector& place) { add(cloud(place, somewhere(0.05), 0.05, 0.15, 0.45, grey, 0.3)); });
        }
        line(at, size, 0.13, none, 0, recipe.body, 1);
        break;
    default: break;
    }
}

bool flying(Kind kind) { return kind >= Kind::Bolt; }

} // namespace

const Recipe* Find(std::string_view sprite) {
    if (const auto slash = sprite.find_last_of("\\/:"); slash != std::string_view::npos) sprite.remove_prefix(slash + 1);
    static std::unordered_map<std::string, const Recipe*> known;
    const std::string name(sprite);
    const auto [at, added] = known.try_emplace(name);
    if (added) {
        std::string low(name);
        for (auto& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        const auto found = std::ranges::find_if(recipes, [&](const Recipe& recipe) { return low.starts_with(recipe.name); });
        if (found != std::end(recipes)) at->second = found;
    }
    return at->second;
}

int Crater(std::string_view sprite) {
    if (const auto slash = sprite.find_last_of("\\/:"); slash != std::string_view::npos) sprite.remove_prefix(slash + 1);
    if (sprite.size() < 8 || (sprite[0] | 32) != 'a' || (sprite[1] | 32) != 'o' || (sprite[2] | 32) != 'c' || (sprite[3] | 32) != 't' || (sprite[4] | 32) != 'r' ||
        sprite[5] != '0' || sprite[6] != '0') return 0;
    constexpr int sizes[]{24, 48, 72, 72, 96}; // The others are the remains of bridges.
    const int kind = sprite[7] - '0';
    return kind >= 0 && kind < 5 ? sizes[kind] : 0;
}

void Show(const Recipe& recipe, const Sighting& sighting) {
    if (recipe.kind == Kind::Nothing) return;
    auto& track = state.tracks[sighting.key];
    const bool fresh = track.serial + 1 < state.serial || track.sprite != sighting.sprite;
    const bool flies = flying(recipe.kind);
    // Some effects start again from their first frame.
    const bool again = !fresh && !flies && sighting.frame < track.frame && sighting.frame == 0;
    track.serial = state.serial;
    track.sprite = sighting.sprite;
    track.frame = sighting.frame;
    if (!flies) {
        const auto place = view3d::Locate(sighting.x, sighting.y, sighting.attached);
        track.at = {place.x / tile, place.y / tile, place.z / tile};
        // What has been going on for a while when it comes into view is not worth starting.
        if ((fresh || again) && sighting.frame < 5) begin(recipe, track.at);
        if (fresh) track.due = 0;
        go_on(recipe, track);
        return;
    }
    constexpr double muzzle = 0.42; // Height of most barrels.
    const double x = sighting.x / tile, y = sighting.y / tile;
    if (fresh) {
        track.from = {x, y, muzzle + view3d::Lift(sighting.x, sighting.y)};
        track.travelled = 0;
    }
    double part = 1, high = 0;
    double target = muzzle;
    if (sighting.shot) {
        const double to_x = sighting.to_x / tile, to_y = sighting.to_y / tile;
        const double done = std::hypot(x - track.from.x, y - track.from.y), left = std::hypot(to_x - x, to_y - y), whole = done + left;
        part = whole > 0.01 ? done / whole : 1;
        target = 0.3 + view3d::Lift(sighting.to_x, sighting.to_y);
        if (recipe.kind == Kind::Shell) high = std::min(3.0, whole * 0.22) * 4 * part * (1 - part);
    }
    // On the flat picture a barrel is drawn above where it is.
    const double lifted = track.from.z > muzzle ? 0 : 0.75 * muzzle * (1 - part);
    const Vector wanted{x, y + lifted, ground(x, y) + std::lerp(track.from.z, target, part) + high};
    const auto before = fresh ? wanted : track.at;
    if (fresh) {
        track.at = wanted;
    } else { // It moves in steps.
        const double share = 1 - std::exp(-state.seconds * 28);
        track.at = before + Vector{wanted.x - before.x, wanted.y - before.y, wanted.z - before.z} * share;
    }
    Vector way{track.at.x - before.x, track.at.y - before.y, track.at.z - before.z};
    const double length = std::hypot(way.x, way.y, way.z);
    way = length > 0.02 ? way * (1 / length) : Vector{std::cos(sighting.heading), -std::sin(sighting.heading), 0};
    fly(recipe, track, before, way);
}

void Clear() {
    state.particles.clear();
    state.now.clear();
    state.lamps.clear();
    state.lamps_now.clear();
    state.tracks.clear();
}

void Finish(view3d::Scene& scene, double seconds) {
    // Only as much of the last picture's time counts as has passed for the game.
    for (auto& p : state.particles) {
        p.age += static_cast<float>(seconds);
        const double keep = std::exp(-p.drag * seconds);
        p.speed = p.speed * keep;
        p.speed.z -= p.gravity * seconds;
        p.at = p.at + p.speed * seconds;
        p.turn += p.spin * static_cast<float>(seconds);
        if (p.gravity > 0) {
            if (const double floor = ground(p.at.x, p.at.y) + 0.03; p.at.z < floor && p.speed.z < 0) {
                p.at.z = floor;
                p.speed = {p.speed.x * 0.45, p.speed.y * 0.45, -p.speed.z * 0.3};
                p.spin *= 0.4F;
            }
        }
    }
    std::erase_if(state.particles, [](const Particle& p) { return p.age >= p.life; });
    for (auto& l : state.lamps) l.age += static_cast<float>(seconds);
    std::erase_if(state.lamps, [](const Lamp& l) { return l.age >= l.life; });

    scene.puffs.clear();
    const auto show = [&](const Particle& p) {
        const float t = std::clamp(p.age / p.life, 0.0F, 1.0F);
        view3d::Puff out;
        out.x = static_cast<float>(p.at.x);
        out.y = static_cast<float>(p.at.y);
        out.z = static_cast<float>(p.at.z);
        out.size = std::lerp(p.from, p.to, 1 - (1 - t) * (1 - t));
        out.turn = p.turn;
        out.picture = p.picture;
        out.flat = p.flat;
        out.along[0] = static_cast<float>(p.speed.x * p.pull / 2);
        out.along[1] = static_cast<float>(p.speed.y * p.pull / 2);
        out.along[2] = static_cast<float>(p.speed.z * p.pull / 2);
        const float cooled = std::clamp(1 - p.age / p.cools, 0.0F, 1.0F);
        out.heat = p.heat * (p.picture >= glow ? std::sqrt(cooled) : cooled);
        out.fade = p.picture < glow ? 0.04F + 0.55F * t * t : -1;
        const float fades = p.picture == chunk ? std::min(1.0F, (1 - t) * 4) : p.picture < glow ? std::min(1.0F, (1 - t) * 1.6F) * std::min(1.0F, p.age * 12 + 0.35F) : 1 - t;
        out.color[0] = p.body.r;
        out.color[1] = p.body.g;
        out.color[2] = p.body.b;
        out.color[3] = p.pull == 1 ? p.cover : p.cover * fades;
        out.light[0] = p.light.r;
        out.light[1] = p.light.g;
        out.light[2] = p.light.b;
        scene.puffs.push_back(out);
    };
    for (const auto& p : state.particles) show(p);
    for (const auto& p : state.now) show(p);
    scene.lamps.clear();
    for (const auto* list : {&state.lamps, &state.lamps_now})
        for (const auto& l : *list) {
            const float t = l.life > 0 ? 1 - l.age / l.life : 1, strength = l.strength * t * t / 3;
            scene.lamps.push_back({static_cast<float>(l.at.x), static_cast<float>(l.at.y), static_cast<float>(l.at.z), l.reach,
                                   {l.light.r * strength, l.light.g * strength, l.light.b * strength}});
        }
    state.now.clear();
    state.lamps_now.clear();
    std::erase_if(state.tracks, [](const auto& track) { return track.second.serial + 8 < state.serial; });
    ++state.serial;
    state.seconds = seconds;
    state.clock += seconds;
}

// ------------------------------------------------------------------ pictures

namespace {

double level(int x, int y, unsigned seed) {
    auto n = static_cast<unsigned>(x) * 374761393U + static_cast<unsigned>(y) * 668265263U + seed * 2147483647U;
    n = (n ^ n >> 13U) * 1274126177U;
    return static_cast<double>((n ^ n >> 16U) & 0xFFFFU) / 65535;
}

double noise(double x, double y, unsigned seed) {
    const int i = static_cast<int>(std::floor(x)), j = static_cast<int>(std::floor(y));
    const auto soft = [](double t) { return t * t * (3 - 2 * t); };
    const double u = soft(x - i), v = soft(y - j);
    return std::lerp(std::lerp(level(i, j, seed), level(i + 1, j, seed), u), std::lerp(level(i, j + 1, seed), level(i + 1, j + 1, seed), u), v);
}

double clouds(double x, double y, unsigned seed) { // From 0 to 1.
    double sum = 0, weight = 0.5, whole = 0;
    for (int i = 0; i < 4; ++i) {
        sum += noise(x, y, seed + i) * weight;
        whole += weight;
        weight *= 0.5;
        x = x * 2.03 + 7.1;
        y = y * 2.03 + 3.7;
    }
    return sum / whole;
}

double ease(double low, double high, double value) {
    const double t = std::clamp((value - low) / (high - low), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

} // namespace

const std::vector<std::uint8_t>& Sheet() {
    static const auto sheet = [] {
        constexpr int side = sheet_side / 4;
        std::vector<std::uint8_t> out(static_cast<std::size_t>(sheet_side) * sheet_side * 4);
        std::minstd_rand random(5);
        const auto pick = [&](double low, double high) { return std::uniform_real_distribution<double>(low, high)(random); };
        std::vector<double> high(static_cast<std::size_t>(side) * side), uneven(high.size());
        for (int picture = 0; picture < 16; ++picture) {
            struct Ball { double x, y, r; };
            std::vector<Ball> balls;
            struct Line { double x0, y0, x1, y1, w; };
            std::vector<Line> lines;
            if (picture < flames) {
                balls.push_back({0, 0, 0.55});
                for (int i = 0; i < 15; ++i) {
                    const double angle = pick(0, 2 * pi), far = std::sqrt(pick(0.05, 1)) * 0.55, r = pick(0.16, 0.36);
                    balls.push_back({std::cos(angle) * far, std::sin(angle) * far, std::min(r, 0.93 - far)});
                }
            } else if (picture == bolt) {
                for (int i = 0; i < 6; ++i) {
                    double x = 0, y = 0, angle = i * pi / 3 + pick(-0.4, 0.4);
                    for (int j = 0; j < 7; ++j) {
                        const double way = angle + pick(-0.9, 0.9), x1 = x + std::cos(way) * 0.13, y1 = y + std::sin(way) * 0.13;
                        lines.push_back({x, y, x1, y1, 0.035 * (1 - j / 8.0)});
                        x = x1;
                        y = y1;
                    }
                }
            }
            const auto seed = static_cast<unsigned>(picture * 17 + 3);
            for (int j = 0; j < side; ++j) {
                for (int i = 0; i < side; ++i) {
                    const double x = (i + 0.5) / side * 2 - 1, y = 1 - (j + 0.5) / side * 2, r = std::hypot(x, y);
                    const double rough = clouds(x * 3 + 10, y * 3 + 10, seed);
                    double value = 0, spread = 0.55;
                    if (picture < flames) {
                        const double wx = x + (clouds(x * 4 + 20, y * 4, seed + 50) - 0.5) * 0.22, wy = y + (clouds(x * 4, y * 4 + 20, seed + 70) - 0.5) * 0.22;
                        for (const auto& ball : balls) {
                            const double d = ball.r * ball.r - (wx - ball.x) * (wx - ball.x) - (wy - ball.y) * (wy - ball.y);
                            if (d > 0) value = std::max(value, std::sqrt(d) + ball.r * 0.4 * (ball.r < 0.5));
                        }
                        value = value * (0.72 + 0.56 * rough) * 1.5 * (1 - ease(0.8, 0.98, r));
                        spread = rough;
                    } else if (picture < glow) {
                        const double lean = (clouds(y * 2.2 + 5, picture * 3.0, seed) - 0.5) * 0.7 * (y + 1);
                        const double t = (y + 1) / 2, wide = 0.62 * std::sqrt(std::max(0.0, t + 0.04)) * std::pow(std::max(0.0, 1 - t), 0.75) * 1.7;
                        value = wide > 0 ? std::max(0.0, 1 - std::abs(x - lean) / wide) * (0.65 + 0.7 * clouds(x * 4, y * 2.4 - 3, seed + 9)) * 1.3 : 0;
                        value *= ease(-0.99, -0.8, y);
                        spread = 0.35 + 0.65 * std::clamp(value * 0.7 + 0.45 * (1 - t), 0.0, 1.0);
                    } else if (picture == glow) {
                        value = std::pow(std::max(0.0, 1 - r), 2.0);
                    } else if (picture == streak) {
                        value = std::exp(-y * y * 9) * ease(-1, 0.2, x) * (1 - ease(0.82, 0.98, x)) * (1 - ease(0.8, 1, std::abs(y)));
                    } else if (picture == ring) {
                        const double d = (r - 0.82) / (r < 0.82 ? 0.16 : 0.055);
                        value = std::exp(-d * d) * (0.6 + 0.6 * rough) * (1 - ease(0.94, 0.99, r));
                    } else if (picture == star) {
                        const double angle = std::atan2(y, x), rays = 0.35 + 0.65 * std::pow(noise(angle * 5 + 20, 1, seed), 2) * 1.4;
                        value = std::pow(std::max(0.0, 1 - r / rays * 0.95), 1.5) * (1 - ease(0.8, 0.98, r));
                    } else if (picture == bolt) {
                        for (const auto& l : lines) {
                            const double dx = l.x1 - l.x0, dy = l.y1 - l.y0, t = std::clamp(((x - l.x0) * dx + (y - l.y0) * dy) / (dx * dx + dy * dy), 0.0, 1.0);
                            const double d = std::hypot(x - l.x0 - dx * t, y - l.y0 - dy * t) / l.w;
                            value = std::max(value, std::exp(-d * d) + 0.25 / (1 + d * d * 0.4));
                        }
                        value *= 1 - ease(0.8, 0.98, r);
                    } else {
                        const double edge = 0.62 + 0.25 * std::sin(std::atan2(y, x) * 3 + 1) * 0.6 + 0.1 * std::sin(std::atan2(y, x) * 5);
                        value = 1 - ease(edge - 0.06, edge + 0.06, r);
                    }
                    const auto at = static_cast<std::size_t>(j) * side + i;
                    high[at] = std::clamp(value, 0.0, 1.2);
                    uneven[at] = spread;
                }
            }
            for (int j = 0; j < side; ++j) {
                for (int i = 0; i < side; ++i) {
                    const auto at = [&](int a, int b) { return high[static_cast<std::size_t>(std::clamp(b, 0, side - 1)) * side + std::clamp(a, 0, side - 1)]; };
                    double nx = 0, ny = 0;
                    if (picture < flames) {
                        nx = (at(i - 2, j) - at(i + 2, j)) * side / 14;
                        ny = (at(i, j + 2) - at(i, j - 2)) * side / 14;
                    } else if (picture == streak) {
                        ny = 1 - (j + 0.5) / side * 2; // Round.
                    } else if (picture == chunk) {
                        nx = 0.5;
                        ny = i + j < side ? 0.7 : -0.5;
                    }
                    const double length = std::hypot(nx, ny, 1.0);
                    auto* to = out.data() + (static_cast<std::size_t>(picture / 4 * side + j) * sheet_side + picture % 4 * side + i) * 4;
                    const auto byte = [](double value) { return static_cast<std::uint8_t>(std::clamp(value, 0.0, 1.0) * 255 + 0.5); };
                    to[0] = byte(nx / length * 0.5 + 0.5);
                    to[1] = byte(ny / length * 0.5 + 0.5);
                    to[2] = byte(uneven[static_cast<std::size_t>(j) * side + i]);
                    to[3] = byte(at(i, j));
                }
            }
        }
        return out;
    }();
    return sheet;
}

// How a crater changes the light: half the factor for each channel.
static std::vector<std::uint32_t> crater_picture(int side, unsigned seed) {
    std::vector<double> high(static_cast<std::size_t>(side) * side);
    const auto far = [&](double x, double y) { return std::hypot(x, y) * (0.88 + 0.3 * clouds(x * 2 + 30, y * 2 + 30, seed)); };
    const auto place = [&](int i) { return ((i + 0.5) / side * 2 - 1) * 1.5; }; // 1 is the edge of the bowl.
    for (int j = 0; j < side; ++j)
        for (int i = 0; i < side; ++i) {
            const double x = place(i), y = place(j), r = far(x, y), rim = (r - 1.02) / 0.16;
            high[static_cast<std::size_t>(j) * side + i] = (r < 1 ? 0.5 * (r * r - 1) : 0) + 0.12 * std::exp(-rim * rim) + 0.10 * clouds(x * 6 + 9, y * 6 + 9, seed + 4) * (1 - ease(0.9, 1.45, r));
        }
    std::vector<std::uint32_t> out(high.size());
    for (int j = 0; j < side; ++j)
        for (int i = 0; i < side; ++i) {
            const auto at = [&](int a, int b) { return high[static_cast<std::size_t>(std::clamp(b, 0, side - 1)) * side + std::clamp(a, 0, side - 1)]; };
            const double steep = side / 6.0;
            const double sx = (at(i + 1, j) - at(i - 1, j)) * steep, sy = (at(i, j + 1) - at(i, j - 1)) * steep, length = std::hypot(sx, sy, 1.0);
            const double lit = (0.582 * sx + 0.263 * sy + 0.770) / length / 0.770;
            const double x = place(i), y = place(j), r = far(x, y), angle = std::atan2(y, x);
            const double rays = noise(angle * 4 + 40, 2, seed + 8), burnt = 1 - ease(0.55 + 0.25 * rays, 1.0 + 0.45 * rays, r);
            const double edge = 1 - ease(1.15, 1.48, std::hypot(x, y)), shade = std::lerp(1.0, std::clamp(0.35 + 0.65 * lit, 0.25, 1.5), edge);
            const double earth = 0.75 + 0.5 * clouds(x * 9, y * 9 + 60, seed + 6);
            const double soil[3]{0.52 * earth, 0.43 * earth, 0.36 * earth}; // What is dug up is darker.
            std::uint32_t color = 0xFF000000U;
            for (int k = 0; k < 3; ++k) {
                const double value = shade * std::lerp(1.0, soil[k], burnt * edge);
                color |= static_cast<std::uint32_t>(std::clamp(value * 127.5 + 0.5, 0.0, 255.0)) << (16 - k * 8);
            }
            out[static_cast<std::size_t>(j) * side + i] = color;
        }
    return out;
}

void DrawCrater(int size, double x, double y) {
    if (state.pages != view3d::PageGeneration()) {
        state.pages = view3d::PageGeneration();
        state.craters = {};
    }
    const auto variant = (static_cast<unsigned>(static_cast<int>(x)) * 73U ^ static_cast<unsigned>(static_cast<int>(y)) * 151U) >> 3U & 3U;
    auto& slot = state.craters[static_cast<std::size_t>(size / 24)][variant];
    if (slot.page < 0) {
        const int side = std::min(256, size * 3);
        slot = view3d::AddPicture(side, side, crater_picture(side, variant * 31 + static_cast<unsigned>(size)));
        if (slot.page < 0) return;
    }
    const double wide = size * 1.25, left = x - wide / 2 - view_pixel_origin.x, top = y - wide / 2 - view_pixel_origin.y + 32;
    view3d::Lie();
    // Without its outermost pixels, which would mix with the next picture.
    view3d::Draw(view3d::Paint::Light, {slot.page, slot.x + 1, slot.y + 1, slot.width - 2, slot.height - 2}, left, top, wide, wide);
}

} // namespace dk::effects3d
