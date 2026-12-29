#ifndef _WIN32
#include "platform/video_gl_scene.h"

#include "platform/video_gl_filters.h"
#include "render/effects3d.h"
#include "render/hd_battle.h"
#include "render/models.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <set>
#include <string>
#include <utility>

namespace dk::video_gl {
namespace {

constexpr int chunk = 16, chunk_side = chunk * view3d::subdivisions, chunk_points = chunk_side + 1;

constexpr const char* precision =
    "#version 100\n"
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
    "precision highp float;\n"
    "#else\n"
    "precision mediump float;\n"
    "#endif\n";

// How much sun reaches a place: 1 in the light. The map keeps depths in four bytes.
constexpr const char* sunlight =
    "uniform sampler2D u_shadow;\n"
    "uniform float u_shadow_side;\n"
    "float shade_at(vec2 at, float depth) { return step(depth, dot(texture2D(u_shadow, at), vec4(1.0, 1.0 / 255.0, 1.0 / 65025.0, 0.0))); }\n"
    "float smooth_shade(vec2 at, float depth) {\n"
    "    vec2 grid = at * u_shadow_side - 0.5, part = fract(grid), step_ = vec2(1.0 / u_shadow_side, 0.0);\n"
    "    vec2 base = (floor(grid) + 0.5) / u_shadow_side;\n"
    "    return mix(mix(shade_at(base, depth), shade_at(base + step_.xy, depth), part.x),\n"
    "               mix(shade_at(base + step_.yx, depth), shade_at(base + step_.xx, depth), part.x), part.y);\n"
    "}\n"
    "float sunlight(vec3 place, float bias) {\n"
    "    vec3 at = place * 0.5 + 0.5;\n"
    "    if (at.x < 0.0 || at.y < 0.0 || at.x > 1.0 || at.y > 1.0) return 1.0;\n"
    "    float depth = at.z - bias, reach = 1.1 / u_shadow_side;\n"
    "    return (smooth_shade(at.xy + vec2(-reach, -reach), depth) + smooth_shade(at.xy + vec2(reach, -reach), depth) +\n"
    "            smooth_shade(at.xy + vec2(-reach, reach), depth) + smooth_shade(at.xy + vec2(reach, reach), depth)) * 0.25;\n"
    "}\n";

// The light and the air of a landscape. The picture has shapes of clouds in red, and waves in green and blue.
constexpr const char* daylight =
    "uniform sampler2D u_air;\n"
    "uniform vec3 u_sunshine, u_sky, u_earth, u_eye;\n"
    "uniform vec4 u_haze, u_drift;\n" // Colour and strength; how far clouds and waves have gone.
    "uniform float u_far;\n" // From the camera to what it looks at.
    "float clouds(vec2 at) {\n"
    "    float shape = texture2D(u_air, at / 41.0 + u_drift.xy).r * 0.68 + texture2D(u_air, at / 13.0 + u_drift.xy * 2.0).r * 0.32;\n"
    "    return 1.0 - 0.34 * smoothstep(0.50, 0.68, shape);\n"
    "}\n"
    "float haze(vec3 place) { return u_haze.a * (1.0 - exp(-max(0.0, length(u_eye - place) / u_far - 1.0))); }\n";

// What fires and explosions add to the light.
constexpr const char* lamplight =
    "uniform vec4 u_lamps[8];\n"
    "uniform vec3 u_lamp_colors[8];\n"
    "uniform float u_lit;\n"
    "vec3 lamplight(vec3 place, vec3 normal, float round) {\n"
    "    vec3 sum = vec3(0.0);\n"
    "    for (int i = 0; i < 8; ++i) {\n"
    "        vec3 way = u_lamps[i].xyz - place;\n"
    "        float far = length(way), near = max(0.0, 1.0 - far / u_lamps[i].w);\n"
    "        sum += u_lamp_colors[i] * (near * near * (round + (1.0 - round) * max(0.0, dot(normal, way) / max(far, 0.05))));\n"
    "    }\n"
    "    return sum;\n"
    "}\n";

constexpr const char* ground_vertex =
    "#version 100\n"
    "attribute vec3 a_position, a_lie;\n" // How steep it is to the east and south, and how much water it is.
    "uniform mat4 u_matrix;\n"
    "uniform mat4 u_light;\n"
    "uniform vec4 u_window;\n"
    "varying vec2 v_at;\n"
    "varying vec3 v_sun, v_world, v_lie;\n"
    "void main() {\n"
    "    v_lie = a_lie;\n"
    "    v_world = a_position;\n"
    "    v_sun = (u_light * vec4(a_position, 1.0)).xyz;\n"
    "    v_at = a_position.xy - u_window.xy;\n"
    "    gl_Position = u_matrix * vec4(a_position, 1.0);\n"
    "}\n";

// The ground is kept as a ring of tiles. Within a tile the enlarged colours change gradually, but
// from one tile to the next they would jump, so half of each jump is spread beside the border.
constexpr const char* ground_fragment =
    "uniform sampler2D u_ground, u_fog;\n"
    "uniform vec4 u_window, u_fog_place;\n"
    "uniform vec2 u_ring, u_map;\n"
    "uniform float u_detail, u_shadows;\n"
    "uniform vec3 u_sun;\n"
    "varying vec2 v_at;\n"
    "varying vec3 v_sun, v_world, v_lie;\n"
    "vec3 tile(vec2 at) {\n"
    "    vec2 ring = mod(at + mod(u_window.xy, u_ring), u_ring);\n"
    "    vec2 edge = vec2(0.5 / (24.0 * u_detail));\n"
    "    return texture2D(u_ground, clamp(ring, edge, u_ring - edge) / u_ring).rgb;\n"
    "}\n"
    "vec3 jump(vec2 border, vec2 away, float side, float span) {\n"
    "    float near = max(0.0, 1.0 - span * 24.0);\n"
    "    if (near <= 0.0) return vec3(0.0);\n"
    "    return (tile(border + away) - tile(border - away)) * near * side * 0.25;\n"
    "}\n"
    "void main() {\n"
    "    if (v_at.x < 0.0 || v_at.y < 0.0 || v_at.x > u_window.z || v_at.y > u_window.w) discard;\n"
    "    vec3 c = tile(v_at);\n"
    "    vec2 border = floor(v_at + 0.5), from = v_at - border;\n"
    "    float edge = 0.5 / (24.0 * u_detail);\n"
    "    c += jump(vec2(border.x, v_at.y), vec2(edge, 0.0), from.x < 0.0 ? 1.0 : -1.0, abs(from.x));\n"
    "    c += jump(vec2(v_at.x, border.y), vec2(0.0, edge), from.y < 0.0 ? 1.0 : -1.0, abs(from.y));\n"
    "    if (u_shadows > 0.0) {\n"
    "        vec3 normal = normalize(vec3(-v_lie.xy, 1.0));\n"
    "        float sun = sunlight(v_sun, 0.0012) * clouds(v_world.xy);\n"
    // Its pictures already have some light and shade on them.
    "        float slope = clamp(1.0 + 0.42 * (dot(normal, u_sun) / u_sun.z - 1.0), 0.62, 1.22);\n"
    "        c *= mix(u_sky.bgr * 1.5, u_sunshine.bgr / 1.17 * slope, sun);\n"
    "        float water = smoothstep(0.55, 0.95, v_lie.z);\n"
    "        if (water > 0.0) {\n"
    "            vec2 wave = texture2D(u_air, v_world.xy / 5.3 + u_drift.zw).gb + texture2D(u_air, v_world.yx / 3.7 - u_drift.zw * 1.3).bg - 1.0;\n"
    "            vec3 surface = normalize(vec3(wave * 1.1, 1.0)), eye = normalize(u_eye - v_world);\n"
    "            float glint = pow(max(dot(surface, normalize(eye + u_sun)), 0.0), 34.0) * sun;\n"
    "            float mirror = 0.05 + 0.6 * pow(1.0 - max(dot(surface, eye), 0.0), 3.0);\n"
    "            c = mix(c, c * (1.0 + 0.35 * (wave.x + wave.y)) + (sqrt(u_sky) * mirror * 0.6 + u_sunshine * glint * 0.8).bgr, water);\n"
    "        }\n"
    "        float top = max(c.r, max(c.g, c.b));\n"
    "        if (top > 0.72) c *= (0.72 + 0.25 * (1.0 - exp((0.72 - top) / 0.40))) / top;\n" // Snow keeps its shape in the sun.
    "        c = mix(c, u_haze.bgr, haze(v_world));\n"
    "    }\n"
    "    if (u_lit > 0.0) c += (c + 0.04) * lamplight(v_world, vec3(0.0, 0.0, 1.0), 0.35).bgr;\n"
    // The outermost pixels of the fog can be missing.
    "    vec2 fog = clamp((clamp(v_world.xy, vec2(0.1), u_map - 0.1) - u_fog_place.xy) / u_fog_place.zw, 0.002, 0.998);\n"
    "    c *= 1.0 - texture2D(u_fog, fog).r;\n"
    "    gl_FragColor = vec4(c, 1.0);\n"
    "}\n";

// The world is east, south and up, in tiles. A part's place comes first, then the model's.
constexpr const char* model_vertex =
    "#version 100\n"
    "attribute vec3 a_position;\n"
    "attribute vec2 a_uv;\n"
    "attribute float a_part;\n"
    "uniform vec4 u_parts[48];\n"
    "uniform vec4 u_model[3];\n"
    "uniform float u_copied;\n" // 1 when the parts are copies of a whole model.
    "uniform mat4 u_matrix, u_light;\n"
    "varying vec2 v_uv;\n"
    "varying vec3 v_world, v_sun, v_turn_x, v_turn_y, v_turn_z;\n"
    "varying float v_height;\n"
    "void main() {\n"
    "    int part = int(a_part + 0.5) * 3;\n"
    "    vec4 px = u_parts[part], py = u_parts[part + 1], pz = u_parts[part + 2], at = vec4(a_position, 1.0);\n"
    "    vec4 local = vec4(dot(px, at), dot(py, at), dot(pz, at), 1.0);\n"
    "    vec3 world = vec3(dot(u_model[0], local), dot(u_model[1], local), dot(u_model[2], local));\n"
    "    v_turn_x = px.xyz * u_model[0].x + py.xyz * u_model[0].y + pz.xyz * u_model[0].z;\n"
    "    v_turn_y = px.xyz * u_model[1].x + py.xyz * u_model[1].y + pz.xyz * u_model[1].z;\n"
    "    v_turn_z = px.xyz * u_model[2].x + py.xyz * u_model[2].y + pz.xyz * u_model[2].z;\n"
    "    v_uv = a_uv;\n"
    "    v_world = world;\n"
    "    v_height = mix(local.z, a_position.z, u_copied);\n"
    "    v_sun = (u_light * vec4(world, 1.0)).xyz;\n"
    "    gl_Position = u_matrix * vec4(world, 1.0);\n"
    "}\n";

constexpr const char* model_fragment =
    "uniform sampler2D u_color, u_surface, u_normal, u_fog;\n"
    "uniform vec4 u_fog_place, u_tint[3];\n"
    "uniform vec3 u_team, u_sun;\n"
    "uniform vec3 u_state;\n" // Opacity, cut, burn.
    "varying vec2 v_uv;\n"
    "varying vec3 v_world, v_sun, v_turn_x, v_turn_y, v_turn_z;\n"
    "varying float v_height;\n"
    "float speckle(vec3 at) {\n"
    "    vec3 cell = floor(at), part = fract(at);\n"
    "    part = part * part * (3.0 - 2.0 * part);\n"
    "    vec4 seed = vec4(0.0, 1.0, 57.0, 58.0) + dot(cell, vec3(1.0, 57.0, 113.0));\n"
    "    vec4 low = fract(sin(seed) * 43758.55), high = fract(sin(seed + 113.0) * 43758.55);\n"
    "    vec4 level = mix(low, high, part.z);\n"
    "    return mix(mix(level.x, level.y, part.x), mix(level.z, level.w, part.x), part.y);\n"
    "}\n"
    "void main() {\n"
    "    float over = v_height - u_state.y;\n"
    "    if (over > 0.0) discard;\n"
    "    vec3 color = texture2D(u_color, v_uv).rgb, surface = texture2D(u_surface, v_uv).rgb;\n"
    "    vec3 bump = texture2D(u_normal, v_uv).rgb * 2.0 - 1.0;\n"
    "    vec3 normal = normalize(vec3(dot(v_turn_x, bump), dot(v_turn_y, bump), dot(v_turn_z, bump)));\n"
    "    float grey = dot(color, vec3(0.3, 0.55, 0.15));\n"
    "    color = mix(color, u_team * min(1.25, grey * 1.35), surface.r);\n"
    "    color *= color;\n"
    "    if (u_state.z > 0.0) {\n"
    "        float soot = smoothstep(0.25, 0.62, speckle(v_world * vec3(3.1, 3.1, 4.3)) * 0.65 + speckle(v_world * 11.0) * 0.35);\n"
    "        color *= mix(1.0, 0.10, soot * u_state.z);\n"
    "        color += vec3(0.55, 0.09, 0.01) * u_state.z * smoothstep(0.80, 0.95, speckle(v_world * 7.0 + 3.0)) * soot;\n"
    "        surface.b *= 1.0 - soot;\n"
    "    }\n"
    "    vec3 eye = normalize(u_eye - v_world);\n"
    "    float facing = dot(normal, u_sun), sun = max(facing, 0.0);\n"
    "    if (sun > 0.0) sun *= sunlight(v_sun, 0.0009 + 0.0012 * (1.0 - facing)) * clouds(v_world.xy);\n"
    "    vec3 sky = mix(u_earth, u_sky, normal.z * 0.5 + 0.5);\n"
    "    float sharp = 1.0 - surface.g, power = 4.0 + 90.0 * sharp * sharp;\n"
    "    float shine = pow(max(dot(normal, normalize(eye + u_sun)), 0.0), power) * (0.05 + sharp * sharp * 0.9);\n"
    "    float rim = pow(1.0 - max(dot(normal, eye), 0.0), 4.0) * sharp;\n"
    "    vec3 metal = mix(vec3(0.35), color * 1.6 + 0.12, surface.b);\n"
    "    vec3 light = color * (sky + u_sunshine * sun) + metal * (shine * sun * 2.2 + rim * 0.35 * sky);\n"
    "    if (u_lit > 0.0) light += (color + 0.02) * lamplight(v_world, normal, 0.15) * 2.2;\n"
    "    float top = max(light.r, max(light.g, light.b));\n"
    "    if (top > 0.6) light *= (1.0 - 0.4 * exp((0.6 - top) / 0.4)) / top;\n" // Bright colours keep their hue.
    "    if (u_state.y < 50.0) light = mix(light, vec3(0.9, 0.42, 0.06), smoothstep(-0.05, -0.01, over) * (1.0 - abs(normal.z)) * 0.8);\n"
    "    light = mix(sqrt(light), u_haze.rgb, haze(v_world));\n"
    "    light = vec3(dot(u_tint[0], vec4(light, 1.0)), dot(u_tint[1], vec4(light, 1.0)), dot(u_tint[2], vec4(light, 1.0)));\n"
    "    light *= 1.0 - texture2D(u_fog, (v_world.xy - u_fog_place.xy) / u_fog_place.zw).r;\n"
    // The trodden earth around a building runs out into the ground.
    "    float low = v_height + 0.03 * speckle(v_world * 9.0) - 0.015, soft = smoothstep(0.008, 0.045, low);\n"
    "    float opacity = u_state.x * mix(1.0, soft, smoothstep(0.7, 0.9, normal.z));\n"
    "    if (opacity < 0.02) discard;\n"
    "    gl_FragColor = vec4(light.bgr, opacity);\n" // The scene is kept in the order of its pictures.
    "}\n";

constexpr const char* shadow_fragment =
    "uniform vec3 u_state;\n"
    "varying float v_height;\n"
    "void main() {\n"
    "    if (v_height > u_state.y) discard;\n"
    "    vec3 depth = fract(gl_FragCoord.z * vec3(1.0, 255.0, 65025.0));\n"
    "    gl_FragColor = vec4(depth - depth.yzz * vec3(1.0 / 255.0, 1.0 / 255.0, 0.0), 1.0);\n"
    "}\n";

constexpr const char* picture_vertex =
    "#version 100\n"
    "attribute vec3 a_position;\n"
    "attribute vec2 a_uv, a_fog;\n"
    "varying vec2 v_uv, v_fog, v_screen;\n"
    "void main() {\n"
    "    v_uv = a_uv;\n"
    "    v_fog = a_fog;\n"
    "    v_screen = a_position.xy * 0.5 + 0.5;\n"
    "    gl_Position = vec4(a_position, 1.0);\n"
    "}\n";

constexpr const char* picture_fragment =
    "uniform sampler2D u_picture, u_fog;\n"
    "varying vec2 v_uv, v_fog;\n"
    "void main() {\n"
    "    vec4 c = texture2D(u_picture, v_uv);\n"
    "    if (c.a < 0.012) discard;\n"
    "    gl_FragColor = vec4(c.rgb * (1.0 - texture2D(u_fog, v_fog).r), c.a);\n"
    "}\n";

// Smoke and fire. Colour is already multiplied by coverage, so that glowing adds to what is behind.
constexpr const char* puff_vertex =
    "#version 100\n"
    "attribute vec3 a_position, a_light;\n"
    "attribute vec4 a_look, a_color;\n" // Heat, fade, turn.
    "attribute vec2 a_uv;\n"
    "uniform mat4 u_matrix;\n"
    "uniform vec4 u_fog_place;\n"
    "varying vec2 v_uv, v_fog;\n"
    "varying vec4 v_look, v_color;\n"
    "varying vec3 v_light;\n"
    "void main() {\n"
    "    v_uv = a_uv;\n"
    "    v_look = a_look;\n"
    "    v_color = a_color;\n"
    "    v_light = a_light;\n"
    "    v_fog = (a_position.xy - u_fog_place.xy) / u_fog_place.zw;\n"
    "    gl_Position = u_matrix * vec4(a_position, 1.0);\n"
    "}\n";

constexpr const char* puff_fragment =
    "uniform sampler2D u_sheet, u_fog;\n"
    "uniform vec3 u_sun_here;\n"
    "varying vec2 v_uv, v_fog;\n"
    "varying vec4 v_look, v_color;\n"
    "varying vec3 v_light;\n"
    "void main() {\n"
    "    vec4 t = texture2D(u_sheet, v_uv);\n"
    "    float body = v_look.y < 0.0 ? t.a : smoothstep(v_look.y, v_look.y + 0.42, t.a);\n"
    "    if (body < 0.004) discard;\n"
    "    vec2 n = t.rg * 2.0 - 1.0;\n"
    "    vec3 normal = vec3(n.x * v_look.z - n.y * v_look.w, n.x * v_look.w + n.y * v_look.z, 0.0);\n"
    "    normal.z = sqrt(max(0.0, 1.0 - dot(normal.xy, normal.xy)));\n"
    "    float sun = max(0.0, dot(normal, u_sun_here));\n"
    "    float heat = v_look.x * body * (0.45 + 0.95 * t.b);\n"
    "    vec3 glow = 1.0 - exp(-v_light * heat * heat);\n"
    "    float cover = body * v_color.a;\n"
    "    vec3 smoke = sqrt(v_color.rgb * (0.42 + 1.15 * sun));\n"
    "    vec3 c = (smoke * cover + glow) * (1.0 - texture2D(u_fog, v_fog).r);\n"
    "    gl_FragColor = vec4(c.bgr, cover);\n"
    "}\n";

constexpr const char* light_fragment =
    "uniform sampler2D u_picture;\n"
    "varying vec2 v_uv;\n"
    "void main() { gl_FragColor = vec4(texture2D(u_picture, v_uv).rgb, 1.0); }\n";

constexpr const char* ripple_fragment =
    "uniform sampler2D u_picture, u_behind;\n"
    "uniform vec2 u_shift, u_turn;\n"
    "varying vec2 v_uv, v_screen;\n"
    "void main() {\n"
    "    vec4 c = texture2D(u_picture, v_uv);\n"
    "    if (c.a < 0.5) discard;\n"
    "    vec2 way = c.bg * 255.0 - 128.0;\n"
    "    vec2 from = v_screen + vec2(way.x * u_turn.x + way.y * u_turn.y, way.y * u_turn.x - way.x * u_turn.y) * u_shift;\n"
    "    gl_FragColor = vec4(texture2D(u_behind, clamp(from, 0.001, 0.999)).rgb * c.r * 2.0, 1.0);\n"
    "}\n";

constexpr const char* copy_fragment =
    "uniform sampler2D u_picture;\n"
    "uniform float u_brightness;\n"
    "uniform vec2 u_texel;\n" // Zero to leave the edges as they are.
    "varying vec2 v_uv;\n"
    "vec3 at(vec2 place) { return texture2D(u_picture, place).rgb; }\n"
    "float light(vec3 color) { return dot(color, vec3(0.114, 0.587, 0.299)); }\n"
    "void main() {\n"
    "    vec3 c = at(v_uv);\n"
    "    if (u_texel.x > 0.0) {\n"
    "        float a = light(at(v_uv + vec2(-0.5, -0.5) * u_texel)), b = light(at(v_uv + vec2(0.5, -0.5) * u_texel));\n"
    "        float d = light(at(v_uv + vec2(-0.5, 0.5) * u_texel)), e = light(at(v_uv + vec2(0.5, 0.5) * u_texel)), m = light(c);\n"
    "        float low = min(m, min(min(a, b), min(d, e))), high = max(m, max(max(a, b), max(d, e)));\n"
    "        if (high - low > max(0.06, high * 0.14)) {\n"
    "            vec2 along = vec2(d + e - a - b, a + d - b - e);\n"
    "            float least = 1.0 / (min(abs(along.x), abs(along.y)) + max((a + b + d + e) * 0.03, 0.008));\n"
    "            along = clamp(along * least, -6.0, 6.0) * u_texel;\n"
    "            vec3 near = (at(v_uv - along / 6.0) + at(v_uv + along / 6.0)) * 0.5;\n"
    "            vec3 wide = near * 0.5 + (at(v_uv - along * 0.5) + at(v_uv + along * 0.5)) * 0.25;\n"
    "            float level = light(wide);\n"
    "            c = level < low || level > high ? near : wide;\n"
    "        }\n"
    "    }\n"
    "    gl_FragColor = vec4(c.bgr * u_brightness, 1.0);\n"
    "}\n";

unsigned build(const GlesFunctions& api, const char* vertex, const std::string& fragment) {
    const auto compile = [&](GLenum kind, const char* text) {
        const auto shader = api.glCreateShader(kind);
        api.glShaderSource(shader, 1, &text, nullptr);
        api.glCompileShader(shader);
        GLint good{};
        api.glGetShaderiv(shader, GL_COMPILE_STATUS, &good);
        if (good) return shader;
        char log[1024]{};
        api.glGetShaderInfoLog(shader, sizeof log, nullptr, log);
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO, "3D view: %s", log);
        api.glDeleteShader(shader);
        return GLuint{};
    };
    const std::string whole = precision + fragment;
    const auto a = compile(GL_VERTEX_SHADER, vertex), b = compile(GL_FRAGMENT_SHADER, whole.c_str());
    GLuint program{};
    if (a && b) {
        program = api.glCreateProgram();
        api.glAttachShader(program, a);
        api.glAttachShader(program, b);
        api.glLinkProgram(program);
        GLint linked{};
        api.glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[1024]{};
            api.glGetProgramInfoLog(program, sizeof log, nullptr, log);
            SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO, "3D view: %s", log);
            api.glDeleteProgram(program);
            program = 0;
        }
    }
    if (a) api.glDeleteShader(a);
    if (b) api.glDeleteShader(b);
    return program;
}

unsigned new_texture(const GlesFunctions& api, GLenum format, int width, int height) {
    GLuint texture{};
    api.glGenTextures(1, &texture);
    api.glBindTexture(GL_TEXTURE_2D, texture);
    api.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    api.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    api.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    api.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    api.glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), width, height, 0, format, GL_UNSIGNED_BYTE, nullptr);
    return texture;
}

// A picture that repeats, for daylight.
std::vector<std::uint8_t> air_picture(int side) {
    const auto noise = [](int x, int y, int cells, unsigned seed) {
        auto value = static_cast<unsigned>((x % cells + cells) % cells) * 374761393U + static_cast<unsigned>((y % cells + cells) % cells) * 668265263U + seed * 2246822519U;
        value = (value ^ value >> 13) * 1274126177U;
        return static_cast<double>((value ^ value >> 16) & 0xFFFFU) / 65535;
    };
    const auto layer = [&](double x, double y, int cells, unsigned seed) {
        const int i = static_cast<int>(std::floor(x * cells)), j = static_cast<int>(std::floor(y * cells));
        const auto soft = [](double t) { return t * t * (3 - 2 * t); };
        const double u = soft(x * cells - i), v = soft(y * cells - j);
        return std::lerp(std::lerp(noise(i, j, cells, seed), noise(i + 1, j, cells, seed), u), std::lerp(noise(i, j + 1, cells, seed), noise(i + 1, j + 1, cells, seed), u), v);
    };
    const auto sum = [&](double x, double y, int cells, unsigned seed) {
        return layer(x, y, cells, seed) * 0.5 + layer(x, y, cells * 2, seed + 1) * 0.27 + layer(x, y, cells * 4, seed + 2) * 0.15 + layer(x, y, cells * 8, seed + 3) * 0.08;
    };
    std::vector<std::uint8_t> out;
    out.reserve(static_cast<std::size_t>(side) * side * 4);
    const auto byte = [](double value) { return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0, 1.0) * 255)); };
    for (int j = 0; j < side; ++j)
        for (int i = 0; i < side; ++i) {
            const double x = static_cast<double>(i) / side, y = static_cast<double>(j) / side, near = 1.0 / side;
            const auto wave = [&](double a, double b) { return sum(a, b, 9, 40); };
            out.insert(out.end(), {byte(sum(x, y, 4, 7)), byte(0.5 + (wave(x + near, y) - wave(x - near, y)) * 4), byte(0.5 + (wave(x, y + near) - wave(x, y - near)) * 4), 255});
        }
    return out;
}

} // namespace

bool SceneRenderer::Prepare() {
    if (prepared_ || failed_) return prepared_;
    ground_.id = build(api_, ground_vertex, std::string(sunlight) + daylight + lamplight + ground_fragment);
    picture_.id = build(api_, picture_vertex, picture_fragment);
    light_.id = build(api_, picture_vertex, light_fragment);
    ripple_.id = build(api_, picture_vertex, ripple_fragment);
    copy_.id = build(api_, picture_vertex, copy_fragment);
    model_.id = build(api_, model_vertex, std::string(sunlight) + daylight + lamplight + model_fragment);
    puff_.id = build(api_, puff_vertex, puff_fragment);
    shadow_.id = build(api_, model_vertex, shadow_fragment);
    failed_ = !model_.id || !puff_.id || !shadow_.id || !ground_.id || !picture_.id || !light_.id || !ripple_.id || !copy_.id;
    if (failed_) return false;
    const auto units = [&](const Program& program, std::initializer_list<const char*> names) {
        api_.glUseProgram(program.id);
        int unit = 0;
        for (const auto* name : names) api_.glUniform1i(api_.glGetUniformLocation(program.id, name), unit++);
    };
    units(ground_, {"u_ground", "u_fog", "u_shadow", "u_air"});
    units(picture_, {"u_picture", "u_fog"});
    units(puff_, {"u_sheet", "u_fog"});
    units(light_, {"u_picture"});
    units(ripple_, {"u_picture", "u_behind"});
    units(copy_, {"u_picture"});
    units(model_, {"u_color", "u_surface", "u_normal", "u_fog", "u_shadow", "u_air"});
    const auto places = [&](unsigned id) {
        const auto uniform = [&](const char* name) { return api_.glGetUniformLocation(id, name); };
        Places out{uniform("u_parts"), uniform("u_model"), uniform("u_state"), uniform("u_copied"), uniform("u_team"), uniform("u_tint"), {}};
        int i = 0;
        for (const auto* name : {"a_position", "a_uv", "a_part"}) out.attributes[i++] = api_.glGetAttribLocation(id, name);
        return out;
    };
    model_places_ = places(model_.id);
    shadow_places_ = places(shadow_.id);
    constexpr int air_side = 256;
    air_ = new_texture(api_, GL_RGBA, air_side, air_side);
    api_.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    api_.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    api_.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, air_side, air_side, GL_RGBA, GL_UNSIGNED_BYTE, air_picture(air_side).data());
    std::vector<std::uint16_t> indices;
    indices.reserve(static_cast<std::size_t>(chunk_side) * chunk_side * 6);
    for (int y = 0; y < chunk_side; ++y)
        for (int x = 0; x < chunk_side; ++x) {
            const int a = y * chunk_points + x;
            for (const int i : {a, a + 1, a + chunk_points, a + 1, a + chunk_points + 1, a + chunk_points}) indices.push_back(static_cast<std::uint16_t>(i));
        }
    api_.glGenBuffers(1, &indices_);
    api_.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices_);
    api_.glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * 2), indices.data(), GL_STATIC_DRAW);
    api_.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    api_.glGenBuffers(1, &vertices_);
    return prepared_ = true;
}

bool SceneRenderer::Resize(int width, int height) {
    if (target_ && width == width_ && height == height_) return true;
    if (target_) {
        api_.glDeleteFramebuffers(1, &target_);
        api_.glDeleteRenderbuffers(1, &depth_);
        api_.glDeleteTextures(1, &color_);
        if (behind_) api_.glDeleteTextures(1, &behind_);
        behind_ = 0;
    }
    width_ = width;
    height_ = height;
    color_ = new_texture(api_, GL_RGB, width, height);
    api_.glGenRenderbuffers(1, &depth_);
    api_.glBindRenderbuffer(GL_RENDERBUFFER, depth_);
    api_.glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, width, height);
    api_.glGenFramebuffers(1, &target_);
    api_.glBindFramebuffer(GL_FRAMEBUFFER, target_);
    api_.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color_, 0);
    api_.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth_);
    const auto status = api_.glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status == GL_FRAMEBUFFER_COMPLETE) return true;
    SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO, "3D view: no framebuffer (0x%04X)", static_cast<unsigned>(status));
    failed_ = true;
    prepared_ = false;
    return false;
}

void SceneRenderer::UploadTerrain(view3d::Terrain& terrain) {
    const int width = terrain.columns * view3d::subdivisions, height = terrain.rows * view3d::subdivisions;
    std::vector<float> points;
    const auto upload = [&](int row, int column) {
        points.clear();
        for (int j = 0; j < chunk_points; ++j) {
            for (int i = 0; i < chunk_points; ++i) {
                const int x = std::min(column * chunk_side + i, width), y = std::min(row * chunk_side + j, height);
                const auto height_at = [&](int a, int b) { return terrain.heights[static_cast<std::size_t>(std::clamp(b, 0, height)) * (width + 1) + std::clamp(a, 0, width)]; };
                constexpr float steps = view3d::subdivisions / 2.0F;
                const int cell_x = (x + view3d::subdivisions / 2) / view3d::subdivisions, cell_y = (y + view3d::subdivisions / 2) / view3d::subdivisions;
                points.insert(points.end(), {static_cast<float>(x) / view3d::subdivisions, static_cast<float>(y) / view3d::subdivisions, height_at(x, y),
                                             (height_at(x + 1, y) - height_at(x - 1, y)) * steps, (height_at(x, y + 1) - height_at(x, y - 1)) * steps,
                                             terrain.water.empty() ? 0.0F : terrain.water[static_cast<std::size_t>(cell_y) * (terrain.columns + 1) + cell_x] / 255.0F});
            }
        }
        api_.glBindBuffer(GL_ARRAY_BUFFER, chunks_[static_cast<std::size_t>(row) * chunk_columns_ + column]);
        api_.glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(points.size() * sizeof(float)), points.data(), GL_STATIC_DRAW);
    };
    if (terrain_version_ == terrain.version) {
        std::set<std::pair<int, int>> touched; // A new crater changes only a few.
        for (const auto& area : terrain.changed)
            for (int row = std::max(0, (area.top - 2) / chunk_side); row <= (area.bottom + 1) / chunk_side && row < chunk_rows_; ++row)
                for (int column = std::max(0, (area.left - 2) / chunk_side); column <= (area.right + 1) / chunk_side && column < chunk_columns_; ++column) touched.emplace(row, column);
        for (const auto& [row, column] : touched) upload(row, column);
        terrain.changed.clear();
        return;
    }
    terrain.changed.clear();
    terrain_version_ = terrain.version;
    if (!chunks_.empty()) api_.glDeleteBuffers(static_cast<GLsizei>(chunks_.size()), chunks_.data());
    chunk_columns_ = (terrain.columns + chunk - 1) / chunk;
    chunk_rows_ = (terrain.rows + chunk - 1) / chunk;
    chunks_.assign(static_cast<std::size_t>(chunk_columns_) * chunk_rows_, 0);
    api_.glGenBuffers(static_cast<GLsizei>(chunks_.size()), chunks_.data());
    for (int row = 0; row < chunk_rows_; ++row)
        for (int column = 0; column < chunk_columns_; ++column) upload(row, column);
}

void SceneRenderer::UploadGround() {
    auto& ground = hd_battle::GroundForUpload();
    if (!ground.pixels) return;
    if (ground.version != ground_version_ || !ground_texture_) {
        if (ground_texture_) api_.glDeleteTextures(1, &ground_texture_);
        ground_texture_ = new_texture(api_, GL_RGBA, ground.width, ground.height);
        ground_version_ = ground.version;
        ground_width_ = ground.width;
        ground_height_ = ground.height;
        api_.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, ground.width, ground.height, GL_RGBA, GL_UNSIGNED_BYTE, ground.pixels);
        ground.changed.clear();
        return;
    }
    api_.glBindTexture(GL_TEXTURE_2D, ground_texture_);
    static std::vector<std::uint32_t> square;
    const int side = ground.side;
    for (const auto& [column, row] : ground.changed) {
        square.clear();
        for (int y = 0; y < side; ++y) {
            const auto* from = ground.pixels + static_cast<std::size_t>(row * side + y) * ground.width + column * side;
            square.insert(square.end(), from, from + side);
        }
        api_.glTexSubImage2D(GL_TEXTURE_2D, 0, column * side, row * side, side, side, GL_RGBA, GL_UNSIGNED_BYTE, square.data());
    }
    ground.changed.clear();
}

void SceneRenderer::UploadPictures() {
    auto& patches = view3d::Patches();
    for (const auto& patch : patches) {
        while (static_cast<int>(pages_.size()) <= patch.page) {
            const auto texture = new_texture(api_, GL_RGBA, view3d::page_side, view3d::page_side);
            pages_.push_back(texture);
        }
        api_.glBindTexture(GL_TEXTURE_2D, pages_[patch.page]);
        api_.glTexSubImage2D(GL_TEXTURE_2D, 0, patch.x, patch.y, patch.width, patch.height, GL_RGBA, GL_UNSIGNED_BYTE, patch.pixels.data());
    }
    patches.clear();
}

void SceneRenderer::UploadFog(const view3d::Scene& scene) {
    static const std::uint8_t clear = 0;
    const int width = scene.fog.empty() ? 1 : scene.fog_width, height = scene.fog.empty() ? 1 : scene.fog_height;
    api_.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (!fog_texture_ || width != fog_width_ || height != fog_height_) {
        if (fog_texture_) api_.glDeleteTextures(1, &fog_texture_);
        fog_texture_ = new_texture(api_, GL_LUMINANCE, width, height);
        fog_width_ = width;
        fog_height_ = height;
    }
    api_.glBindTexture(GL_TEXTURE_2D, fog_texture_);
    api_.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_LUMINANCE, GL_UNSIGNED_BYTE, scene.fog.empty() ? &clear : scene.fog.data());
    api_.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

void SceneRenderer::DrawGround(const view3d::Scene& scene) {
    const auto id = ground_.id;
    const auto uniform = [&](const char* name) { return api_.glGetUniformLocation(id, name); };
    const auto& ground = hd_battle::GroundForUpload();
    if (!ground_texture_ || ground.side <= 0) return;
    api_.glUseProgram(id);
    api_.glUniformMatrix4fv(uniform("u_matrix"), 1, GL_FALSE, scene.matrix);
    api_.glUniform4f(uniform("u_window"), static_cast<float>(scene.left), static_cast<float>(scene.top),
                     static_cast<float>(scene.right - scene.left), static_cast<float>(scene.bottom - scene.top));
    api_.glUniform4f(uniform("u_fog_place"), scene.fog_x, scene.fog_y, scene.fog_w, scene.fog_h);
    api_.glUniform2f(uniform("u_ring"), static_cast<float>(ground_width_ / ground.side), static_cast<float>(ground_height_ / ground.side));
    api_.glUniform2f(uniform("u_map"), static_cast<float>(view3d::Ground().columns), static_cast<float>(view3d::Ground().rows));
    api_.glUniform1f(uniform("u_detail"), static_cast<float>(ground.side) / 24);
    const bool shadows = scene.models && shadow_map_;
    api_.glUniform1f(uniform("u_shadows"), shadows ? 1.0F : 0.0F);
    api_.glUniform1f(uniform("u_shadow_side"), static_cast<float>(view3d::shadow_side));
    api_.glUniformMatrix4fv(uniform("u_light"), 1, GL_FALSE, scene.light);
    SetLamps(id, scene);
    SetDaylight(id, scene, 3);
    api_.glUniform3fv(uniform("u_sun"), 1, scene.sun);
    api_.glActiveTexture(GL_TEXTURE2);
    api_.glBindTexture(GL_TEXTURE_2D, shadows ? shadow_map_ : fog_texture_);
    api_.glActiveTexture(GL_TEXTURE1);
    api_.glBindTexture(GL_TEXTURE_2D, fog_texture_);
    api_.glActiveTexture(GL_TEXTURE0);
    api_.glBindTexture(GL_TEXTURE_2D, ground_texture_);
    api_.glEnable(GL_DEPTH_TEST);
    api_.glDepthFunc(GL_LEQUAL);
    api_.glDepthMask(GL_TRUE);
    const auto position = static_cast<GLuint>(api_.glGetAttribLocation(id, "a_position"));
    const auto lie = static_cast<GLuint>(api_.glGetAttribLocation(id, "a_lie"));
    api_.glEnableVertexAttribArray(position);
    api_.glEnableVertexAttribArray(lie);
    api_.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices_);
    for (int row = std::max(0, scene.top / chunk); row < chunk_rows_ && row * chunk < scene.bottom; ++row) {
        for (int column = std::max(0, scene.left / chunk); column < chunk_columns_ && column * chunk < scene.right; ++column) {
            api_.glBindBuffer(GL_ARRAY_BUFFER, chunks_[static_cast<std::size_t>(row) * chunk_columns_ + column]);
            constexpr GLsizei stride = 6 * sizeof(float);
            api_.glVertexAttribPointer(position, 3, GL_FLOAT, GL_FALSE, stride, nullptr);
            api_.glVertexAttribPointer(lie, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(3 * sizeof(float)));
            api_.glDrawElements(GL_TRIANGLES, chunk_side * chunk_side * 6, GL_UNSIGNED_SHORT, nullptr);
        }
    }
    api_.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    api_.glDisableVertexAttribArray(position);
    api_.glDisableVertexAttribArray(lie);
    api_.glDepthMask(GL_FALSE);
}

void SceneRenderer::DrawBatches(const view3d::Scene& scene, bool lying) {
    using view3d::Paint;
    if (scene.vertices.empty()) return;
    api_.glBindBuffer(GL_ARRAY_BUFFER, vertices_);
    if (lying) api_.glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(scene.vertices.size() * sizeof(view3d::Vertex)), scene.vertices.data(), GL_STREAM_DRAW);
    api_.glEnable(GL_BLEND);
    unsigned program = 0;
    GLint places[3]{-1, -1, -1};
    const auto leave = [&] { for (auto& place : places) if (place >= 0) { api_.glDisableVertexAttribArray(static_cast<GLuint>(place)); place = -1; } };
    for (const auto& batch : scene.batches) {
        if ((batch.lies && batch.paint != Paint::Ripple) != lying || batch.page < 0 || batch.page >= static_cast<int>(pages_.size())) continue;
        const auto wanted = batch.paint == Paint::Picture ? picture_.id : batch.paint == Paint::Light ? light_.id : ripple_.id;
        if (batch.paint == Paint::Ripple) {
            api_.glActiveTexture(GL_TEXTURE1);
            if (!behind_) behind_ = new_texture(api_, GL_RGB, width_, height_);
            api_.glBindTexture(GL_TEXTURE_2D, behind_);
            api_.glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, width_, height_);
        }
        if (wanted != program) {
            leave();
            program = wanted;
            api_.glUseProgram(program);
            constexpr const char* names[]{"a_position", "a_uv", "a_fog"};
            constexpr std::size_t offsets[]{offsetof(view3d::Vertex, x), offsetof(view3d::Vertex, u), offsetof(view3d::Vertex, fog_u)};
            for (int i = 0; i < 3; ++i) {
                places[i] = api_.glGetAttribLocation(program, names[i]);
                if (places[i] < 0) continue;
                api_.glEnableVertexAttribArray(static_cast<GLuint>(places[i]));
                api_.glVertexAttribPointer(static_cast<GLuint>(places[i]), i ? 2 : 3, GL_FLOAT, GL_FALSE, sizeof(view3d::Vertex),
                                           reinterpret_cast<const void*>(offsets[i]));
            }
            if (batch.paint == Paint::Picture) {
                api_.glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                api_.glActiveTexture(GL_TEXTURE1);
                api_.glBindTexture(GL_TEXTURE_2D, fog_texture_);
            } else if (batch.paint == Paint::Light) {
                api_.glBlendFunc(GL_DST_COLOR, GL_SRC_COLOR);
            } else {
                api_.glBlendFunc(GL_ONE, GL_ZERO);
                const float shift = scene.ripple_scale / view3d::ripple_step;
                api_.glUniform2f(api_.glGetUniformLocation(program, "u_shift"), shift / static_cast<float>(width_), -shift / static_cast<float>(height_));
                api_.glUniform2f(api_.glGetUniformLocation(program, "u_turn"), scene.turn[0], scene.turn[1]);
            }
        }
        api_.glActiveTexture(GL_TEXTURE0);
        api_.glBindTexture(GL_TEXTURE_2D, pages_[batch.page]);
        api_.glDrawArrays(GL_TRIANGLES, batch.first, batch.count);
    }
    leave();
    api_.glDisable(GL_BLEND);
}

// Uploads the next of a model's textures. False when it has them all.
bool SceneRenderer::AddTexture(Shape& shape, int model) {
    const auto& source = models::Get(model);
    const std::uint64_t pictures[]{source.color, source.surface, source.normal};
    for (int i = 0; i < 3; ++i) {
        if (shape.textures[i]) continue;
        auto& texture = model_textures_[pictures[i]];
        shape.textures[i] = texture;
        if (texture) continue;
        auto skin = std::move((*shape.skins)[i]);
        if (!skin.width) skin = {1, 1, {128, 128, 255}};
        texture = shape.textures[i] = new_texture(api_, GL_RGB, 1, 1);
        api_.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        api_.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, skin.width, skin.height, 0, GL_RGB, GL_UNSIGNED_BYTE, skin.rgb.data());
        api_.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (!(skin.width & (skin.width - 1)) && !(skin.height & (skin.height - 1))) {
            api_.glGenerateMipmap(GL_TEXTURE_2D);
            api_.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        }
        return true;
    }
    return false;
}

const SceneRenderer::Shape* SceneRenderer::FindShape(int model) {
    auto& shape = shapes_[model];
    if (shape.ready) return &shape;
    if (shape.missing) return nullptr;
    // One texture for each picture is little enough not to be noticed.
    if (!wait_ && added_) return nullptr;
    const auto* mesh = models::Shape(model);
    if (!mesh) { shape.missing = true; return nullptr; }
    if (!shape.skins) shape.skins = models::TakeSkins(model, wait_);
    if (!shape.skins) return nullptr;
    added_ = true;
    while (AddTexture(shape, model)) if (!wait_) return nullptr;
    shape.skins.reset();
    // As many copies as one draw can place.
    const auto points = mesh->vertices.size();
    shape.parts = mesh->parts;
    shape.count = static_cast<int>(mesh->indices.size());
    shape.copies = mesh->parts > 1 ? 1 : std::clamp(static_cast<int>(65535 / points), 1, models::max_parts);
    auto vertices = mesh->vertices;
    auto indices = mesh->indices;
    for (int copy = 1; copy < shape.copies; ++copy) {
        for (auto vertex : mesh->vertices) {
            vertex.part = static_cast<float>(copy);
            vertices.push_back(vertex);
        }
        for (const auto index : mesh->indices) indices.push_back(static_cast<std::uint16_t>(index + copy * points));
    }
    api_.glGenBuffers(1, &shape.vertices);
    api_.glBindBuffer(GL_ARRAY_BUFFER, shape.vertices);
    api_.glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(models::Vertex)), vertices.data(), GL_STATIC_DRAW);
    api_.glGenBuffers(1, &shape.indices);
    api_.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, shape.indices);
    api_.glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * 2), indices.data(), GL_STATIC_DRAW);
    shape.ready = true;
    return &shape;
}

void SceneRenderer::BindBuffers(const Shape& shape, const Places& places) {
    api_.glBindBuffer(GL_ARRAY_BUFFER, shape.vertices);
    api_.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, shape.indices);
    constexpr std::size_t offsets[]{offsetof(models::Vertex, x), offsetof(models::Vertex, u), offsetof(models::Vertex, part)};
    constexpr int sizes[]{3, 2, 1};
    for (int i = 0; i < 3; ++i) {
        const auto place = places.attributes[i];
        if (place < 0) continue;
        api_.glEnableVertexAttribArray(static_cast<GLuint>(place));
        api_.glVertexAttribPointer(static_cast<GLuint>(place), sizes[i], GL_FLOAT, GL_FALSE, sizeof(models::Vertex), reinterpret_cast<const void*>(offsets[i]));
    }
}

// Everything that differs between instances. The program and its attributes are in use.
void SceneRenderer::BindShape(const Shape& shape, const Places& places, const view3d::Scene& scene, const view3d::Instance& instance) {
    api_.glUniform4fv(places.parts, shape.parts * 3, scene.poses.data() + instance.pose);
    api_.glUniform4fv(places.model, 3, instance.matrix);
    const float state[]{instance.opacity, instance.cut, instance.burn};
    api_.glUniform3fv(places.state, 1, state);
    api_.glUniform1f(places.copied, 0);
    BindBuffers(shape, places);
}

// Whether nothing but its place tells it from others of its model.
bool SceneRenderer::Plain(const view3d::Instance& instance) {
    constexpr view3d::Instance plain{};
    return instance.nature && instance.opacity == 1 && instance.burn == 0 && instance.cut > 50 && std::ranges::equal(instance.tint, plain.tint);
}

// Trees and rocks are many, so those of one model are drawn together.
void SceneRenderer::Gather(const view3d::Scene& scene, bool seen_only) {
    for (auto& [model, crowd] : crowds_) crowd.rows.clear();
    for (const auto& instance : scene.instances) {
        if (!Plain(instance) || (seen_only && !instance.seen)) continue;
        const auto* shape = FindShape(instance.model);
        if (!shape) continue;
        auto& crowd = crowds_[instance.model];
        crowd.shape = shape;
        const auto* pose = scene.poses.data() + instance.pose;
        for (int row = 0; row < 3; ++row) {
            const auto* m = instance.matrix + row * 4;
            for (int column = 0; column < 4; ++column)
                crowd.rows.push_back(m[0] * pose[column] + m[1] * pose[4 + column] + m[2] * pose[8 + column] + (column == 3 ? m[3] : 0));
        }
    }
}

void SceneRenderer::DrawCrowds(const Places& places, bool textured) {
    constexpr view3d::Instance plain{};
    constexpr float whole[]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, state[]{1, 1000, 0};
    api_.glUniform4fv(places.model, 3, whole);
    api_.glUniform3fv(places.state, 1, state);
    api_.glUniform1f(places.copied, 1);
    if (textured) {
        api_.glUniform3fv(places.team, 1, plain.team);
        api_.glUniform4fv(places.tint, 3, plain.tint);
    }
    for (const auto& [model, crowd] : crowds_) {
        if (crowd.rows.empty()) continue;
        const auto& shape = *crowd.shape;
        for (int i = 0; textured && i < 3; ++i) {
            api_.glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + i));
            api_.glBindTexture(GL_TEXTURE_2D, shape.textures[i]);
        }
        BindBuffers(shape, places);
        const int many = static_cast<int>(crowd.rows.size() / 12);
        for (int first = 0; first < many; first += shape.copies) {
            const int copies = std::min(shape.copies, many - first);
            api_.glUniform4fv(places.parts, copies * 3, crowd.rows.data() + static_cast<std::size_t>(first) * 12);
            api_.glDrawElements(GL_TRIANGLES, shape.count * copies, GL_UNSIGNED_SHORT, nullptr);
        }
    }
}

void SceneRenderer::DrawShadows(const view3d::Scene& scene) {
    constexpr int side = view3d::shadow_side;
    if (!shadow_target_) {
        shadow_map_ = new_texture(api_, GL_RGBA, side, side);
        api_.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        api_.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        api_.glGenRenderbuffers(1, &shadow_depth_);
        api_.glBindRenderbuffer(GL_RENDERBUFFER, shadow_depth_);
        api_.glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, side, side);
        api_.glGenFramebuffers(1, &shadow_target_);
        api_.glBindFramebuffer(GL_FRAMEBUFFER, shadow_target_);
        api_.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, shadow_map_, 0);
        api_.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, shadow_depth_);
    }
    api_.glBindFramebuffer(GL_FRAMEBUFFER, shadow_target_);
    api_.glViewport(0, 0, side, side);
    api_.glDisable(GL_BLEND);
    api_.glEnable(GL_DEPTH_TEST);
    api_.glDepthFunc(GL_LEQUAL);
    api_.glDepthMask(GL_TRUE);
    api_.glClearColor(1, 1, 1, 1);
    api_.glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    api_.glUseProgram(shadow_.id);
    api_.glUniformMatrix4fv(api_.glGetUniformLocation(shadow_.id, "u_matrix"), 1, GL_FALSE, scene.light);
    Gather(scene, false);
    DrawCrowds(shadow_places_, false);
    for (const auto& instance : scene.instances) {
        if (instance.opacity < 1 || Plain(instance)) continue;
        const auto* shape = FindShape(instance.model);
        if (!shape) continue;
        BindShape(*shape, shadow_places_, scene, instance);
        api_.glDrawElements(GL_TRIANGLES, shape->count, GL_UNSIGNED_SHORT, nullptr);
    }
    LeaveShapes(shadow_places_);
}

void SceneRenderer::LeaveShapes(const Places& places) {
    for (const auto place : places.attributes) if (place >= 0) api_.glDisableVertexAttribArray(static_cast<GLuint>(place));
    api_.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
}

void SceneRenderer::DrawModels(const view3d::Scene& scene) {
    if (scene.instances.empty()) return;
    const auto id = model_.id;
    const auto uniform = [&](const char* name) { return api_.glGetUniformLocation(id, name); };
    api_.glUseProgram(id);
    api_.glUniformMatrix4fv(uniform("u_matrix"), 1, GL_FALSE, scene.matrix);
    api_.glUniformMatrix4fv(uniform("u_light"), 1, GL_FALSE, scene.light);
    SetLamps(id, scene);
    api_.glUniform4f(uniform("u_fog_place"), scene.fog_x, scene.fog_y, scene.fog_w, scene.fog_h);
    api_.glUniform3fv(uniform("u_sun"), 1, scene.sun);
    SetDaylight(id, scene, 5);
    api_.glUniform1f(uniform("u_shadow_side"), static_cast<float>(view3d::shadow_side));
    api_.glActiveTexture(GL_TEXTURE3);
    api_.glBindTexture(GL_TEXTURE_2D, fog_texture_);
    api_.glActiveTexture(GL_TEXTURE4);
    api_.glBindTexture(GL_TEXTURE_2D, shadow_map_);
    api_.glEnable(GL_DEPTH_TEST);
    api_.glDepthMask(GL_TRUE);
    api_.glEnable(GL_BLEND);
    api_.glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    Gather(scene, true);
    DrawCrowds(model_places_, true);
    for (const bool see_through : {false, true}) {
        for (const auto& instance : scene.instances) {
            if (!instance.seen || (instance.opacity < 1) != see_through || Plain(instance)) continue;
            const auto* shape = FindShape(instance.model);
            if (!shape) continue;
            for (int i = 0; i < 3; ++i) {
                api_.glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + i));
                api_.glBindTexture(GL_TEXTURE_2D, shape->textures[i]);
            }
            BindShape(*shape, model_places_, scene, instance);
            api_.glUniform3fv(model_places_.team, 1, instance.team);
            api_.glUniform4fv(model_places_.tint, 3, instance.tint);
            if (see_through) { // Only its nearest side is seen, not what is inside.
                api_.glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                api_.glDrawElements(GL_TRIANGLES, shape->count, GL_UNSIGNED_SHORT, nullptr);
                api_.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            }
            api_.glDrawElements(GL_TRIANGLES, shape->count, GL_UNSIGNED_SHORT, nullptr);
        }
    }
    LeaveShapes(model_places_);
    api_.glDisable(GL_BLEND);
    api_.glDepthMask(GL_FALSE);
    api_.glActiveTexture(GL_TEXTURE0);
}

// The program is in use.
void SceneRenderer::SetDaylight(unsigned program, const view3d::Scene& scene, int unit) {
    const auto uniform = [&](const char* name) { return api_.glGetUniformLocation(program, name); };
    const auto& air = scene.air;
    api_.glUniform3fv(uniform("u_sunshine"), 1, air.sunshine);
    api_.glUniform3fv(uniform("u_sky"), 1, air.sky);
    api_.glUniform3fv(uniform("u_earth"), 1, air.earth);
    api_.glUniform4f(uniform("u_haze"), air.haze[0], air.haze[1], air.haze[2], air.haze[3]);
    api_.glUniform4f(uniform("u_drift"), scene.drift[0], scene.drift[1], scene.drift[2], scene.drift[3]);
    api_.glUniform1f(uniform("u_far"), scene.far);
    api_.glUniform3fv(uniform("u_eye"), 1, scene.eye);
    api_.glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + unit));
    api_.glBindTexture(GL_TEXTURE_2D, air_);
}

// The program is in use.
void SceneRenderer::SetLamps(unsigned program, const view3d::Scene& scene) {
    float places[view3d::max_lamps * 4]{}, colors[view3d::max_lamps * 3]{};
    for (std::size_t i = 0; i < view3d::max_lamps; ++i) {
        places[i * 4 + 3] = 1;
        if (i >= scene.lamps.size()) continue;
        const auto& lamp = scene.lamps[i];
        const float place[]{lamp.x, lamp.y, lamp.z, lamp.reach};
        std::copy_n(place, 4, places + i * 4);
        std::copy_n(lamp.color, 3, colors + i * 3);
    }
    api_.glUniform1f(api_.glGetUniformLocation(program, "u_lit"), scene.lamps.empty() ? 0.0F : 1.0F);
    api_.glUniform4fv(api_.glGetUniformLocation(program, "u_lamps"), view3d::max_lamps, places);
    api_.glUniform3fv(api_.glGetUniformLocation(program, "u_lamp_colors"), view3d::max_lamps, colors);
}

void SceneRenderer::DrawPuffs(const view3d::Scene& scene) {
    const auto many = std::min<std::size_t>(scene.puff_corners.size() / 4, 16000);
    if (!many) return;
    if (!sheet_) {
        constexpr int side = effects3d::sheet_side;
        sheet_ = new_texture(api_, GL_RGBA, side, side);
        api_.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, side, side, GL_RGBA, GL_UNSIGNED_BYTE, effects3d::Sheet().data());
        api_.glGenBuffers(1, &puff_indices_);
        api_.glGenBuffers(1, &puff_vertices_);
    }
    api_.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, puff_indices_);
    if (many > puff_room_) {
        puff_room_ = std::min<std::size_t>(many * 2, 16000);
        std::vector<std::uint16_t> indices;
        for (std::size_t i = 0; i < puff_room_ * 4; i += 4)
            for (const std::size_t corner : {0, 1, 2, 1, 3, 2}) indices.push_back(static_cast<std::uint16_t>(i + corner));
        api_.glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * 2), indices.data(), GL_STATIC_DRAW);
    }
    const auto id = puff_.id;
    api_.glUseProgram(id);
    api_.glUniformMatrix4fv(api_.glGetUniformLocation(id, "u_matrix"), 1, GL_FALSE, scene.matrix);
    api_.glUniform3fv(api_.glGetUniformLocation(id, "u_sun_here"), 1, scene.sun_here);
    api_.glUniform4f(api_.glGetUniformLocation(id, "u_fog_place"), scene.fog_x, scene.fog_y, scene.fog_w, scene.fog_h);
    api_.glActiveTexture(GL_TEXTURE1);
    api_.glBindTexture(GL_TEXTURE_2D, fog_texture_);
    api_.glActiveTexture(GL_TEXTURE0);
    api_.glBindTexture(GL_TEXTURE_2D, sheet_);
    api_.glEnable(GL_BLEND);
    api_.glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    api_.glEnable(GL_DEPTH_TEST);
    api_.glDepthMask(GL_FALSE);
    api_.glBindBuffer(GL_ARRAY_BUFFER, puff_vertices_);
    api_.glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(many * 4 * sizeof(view3d::PuffVertex)), scene.puff_corners.data(), GL_STREAM_DRAW);
    struct Part { const char* name; int size; std::size_t offset; };
    constexpr Part parts[]{{"a_position", 3, offsetof(view3d::PuffVertex, x)}, {"a_uv", 2, offsetof(view3d::PuffVertex, u)}, {"a_look", 4, offsetof(view3d::PuffVertex, heat)},
                           {"a_color", 4, offsetof(view3d::PuffVertex, color)}, {"a_light", 3, offsetof(view3d::PuffVertex, light)}};
    GLint places[std::size(parts)];
    for (std::size_t i = 0; i < std::size(parts); ++i) {
        places[i] = api_.glGetAttribLocation(id, parts[i].name);
        if (places[i] < 0) continue;
        api_.glEnableVertexAttribArray(static_cast<GLuint>(places[i]));
        api_.glVertexAttribPointer(static_cast<GLuint>(places[i]), parts[i].size, GL_FLOAT, GL_FALSE, sizeof(view3d::PuffVertex), reinterpret_cast<const void*>(parts[i].offset));
    }
    api_.glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(many * 6), GL_UNSIGNED_SHORT, nullptr);
    for (const auto place : places) if (place >= 0) api_.glDisableVertexAttribArray(static_cast<GLuint>(place));
    api_.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    api_.glDisable(GL_BLEND);
}

bool SceneRenderer::Draw(const view3d::Scene& scene, Viewport area, int drawable_height, float brightness) {
    if (!scene.serial || !Prepare()) return false;
    api_.glActiveTexture(GL_TEXTURE0);
    api_.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    if (serial_ != scene.serial) {
        if (!Resize(scene.width, scene.height)) {
            api_.glBindFramebuffer(GL_FRAMEBUFFER, 0);
            return false;
        }
        serial_ = scene.serial;
        wait_ = view3d::Ground().version != terrain_version_; // A new map. Everything is there from the start.
        added_ = false;
        if (wait_) ReleaseShapes(); // Those of the map before.
        UploadTerrain(view3d::Ground());
        UploadGround();
        UploadPictures();
        UploadFog(scene);
        if (scene.models) DrawShadows(scene);
        api_.glBindFramebuffer(GL_FRAMEBUFFER, target_);
        api_.glViewport(0, 0, width_, height_);
        api_.glDepthMask(GL_TRUE);
        api_.glClearColor(0, 0, 0, 1);
        api_.glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        DrawGround(scene);
        DrawBatches(scene, true); // What lies on the ground is below everything else.
        if (scene.models) DrawModels(scene);
        DrawPuffs(scene);
        DrawBatches(scene, false);
        for (const int model : scene.expected) if (!added_ && !wait_) FindShape(model);
        api_.glDisable(GL_DEPTH_TEST);
        api_.glDepthMask(GL_TRUE);
        api_.glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    constexpr view3d::Vertex corners[]{{-1, -1, 0, 0, 0, 0, 0}, {1, -1, 0, 1, 0, 0, 0}, {-1, 1, 0, 0, 1, 0, 0}, {1, 1, 0, 1, 1, 0, 0}};
    api_.glBindBuffer(GL_ARRAY_BUFFER, vertices_);
    api_.glBufferData(GL_ARRAY_BUFFER, sizeof corners, corners, GL_STREAM_DRAW);
    api_.glUseProgram(copy_.id);
    api_.glUniform1f(api_.glGetUniformLocation(copy_.id, "u_brightness"), brightness);
    api_.glUniform2f(api_.glGetUniformLocation(copy_.id, "u_texel"), scene.models ? 1.0F / static_cast<float>(width_) : 0, scene.models ? 1.0F / static_cast<float>(height_) : 0);
    api_.glActiveTexture(GL_TEXTURE0);
    api_.glBindTexture(GL_TEXTURE_2D, color_);
    api_.glViewport(area.x, drawable_height - area.y - area.h, area.w, area.h);
    const auto position = static_cast<GLuint>(api_.glGetAttribLocation(copy_.id, "a_position"));
    const auto uv = static_cast<GLuint>(api_.glGetAttribLocation(copy_.id, "a_uv"));
    api_.glEnableVertexAttribArray(position);
    api_.glEnableVertexAttribArray(uv);
    api_.glVertexAttribPointer(position, 3, GL_FLOAT, GL_FALSE, sizeof(view3d::Vertex), nullptr);
    api_.glVertexAttribPointer(uv, 2, GL_FLOAT, GL_FALSE, sizeof(view3d::Vertex), reinterpret_cast<const void*>(offsetof(view3d::Vertex, u)));
    api_.glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    api_.glDisableVertexAttribArray(position);
    api_.glDisableVertexAttribArray(uv);
    api_.glBindBuffer(GL_ARRAY_BUFFER, 0); // The interface is drawn without buffers.
    return true;
}

void SceneRenderer::ReleaseShapes() {
    for (const auto& [model, shape] : shapes_)
        for (const auto buffer : {shape.vertices, shape.indices}) if (buffer) api_.glDeleteBuffers(1, &buffer);
    for (const auto& [key, texture] : model_textures_) if (texture) api_.glDeleteTextures(1, &texture);
    shapes_.clear();
    crowds_.clear();
    model_textures_.clear();
}

void SceneRenderer::Release() {
    for (auto* program : {&ground_, &picture_, &light_, &ripple_, &copy_, &model_, &shadow_, &puff_}) if (program->id) api_.glDeleteProgram(program->id);
    for (const auto texture : {color_, behind_, ground_texture_, fog_texture_, sheet_}) if (texture) api_.glDeleteTextures(1, &texture);
    if (!pages_.empty()) api_.glDeleteTextures(static_cast<GLsizei>(pages_.size()), pages_.data());
    if (!chunks_.empty()) api_.glDeleteBuffers(static_cast<GLsizei>(chunks_.size()), chunks_.data());
    for (const auto buffer : {indices_, vertices_, puff_indices_, puff_vertices_}) if (buffer) api_.glDeleteBuffers(1, &buffer);
    if (target_) {
        api_.glDeleteFramebuffers(1, &target_);
        api_.glDeleteRenderbuffers(1, &depth_);
    }
    ReleaseShapes();
    if (shadow_target_) {
        api_.glDeleteFramebuffers(1, &shadow_target_);
        api_.glDeleteRenderbuffers(1, &shadow_depth_);
        api_.glDeleteTextures(1, &shadow_map_);
    }
}

} // namespace dk::video_gl
#endif
