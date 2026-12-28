#ifndef _WIN32
#include "platform/video_gl_scene.h"

#include "platform/video_gl_filters.h"
#include "render/hd_battle.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>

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

constexpr const char* ground_vertex =
    "#version 100\n"
    "attribute vec3 a_position;\n"
    "uniform mat4 u_matrix;\n"
    "uniform vec4 u_window;\n"
    "varying vec2 v_at;\n"
    "void main() {\n"
    "    v_at = a_position.xy - u_window.xy;\n"
    "    gl_Position = u_matrix * vec4(a_position, 1.0);\n"
    "}\n";

// The ground is kept as a ring of tiles. Within a tile the enlarged colours change gradually, but
// from one tile to the next they would jump, so half of each jump is spread beside the border.
constexpr const char* ground_fragment =
    "uniform sampler2D u_ground, u_fog;\n"
    "uniform vec4 u_window, u_fog_place;\n"
    "uniform vec2 u_ring;\n"
    "uniform float u_detail;\n"
    "varying vec2 v_at;\n"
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
    "    c *= 1.0 - texture2D(u_fog, (v_at + u_window.xy - u_fog_place.xy) / u_fog_place.zw).r;\n"
    "    gl_FragColor = vec4(c, 1.0);\n"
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

constexpr const char* light_fragment =
    "uniform sampler2D u_picture;\n"
    "varying vec2 v_uv;\n"
    "void main() { gl_FragColor = vec4(texture2D(u_picture, v_uv).r); }\n";

constexpr const char* ripple_fragment =
    "uniform sampler2D u_picture, u_behind;\n"
    "uniform vec2 u_shift;\n"
    "varying vec2 v_uv, v_screen;\n"
    "void main() {\n"
    "    vec4 c = texture2D(u_picture, v_uv);\n"
    "    if (c.a < 0.5) discard;\n"
    "    vec2 from = v_screen + (c.bg * 255.0 - 128.0) * u_shift;\n"
    "    gl_FragColor = vec4(texture2D(u_behind, clamp(from, 0.001, 0.999)).rgb * c.r * 2.0, 1.0);\n"
    "}\n";

constexpr const char* copy_fragment =
    "uniform sampler2D u_picture;\n"
    "uniform float u_brightness;\n"
    "varying vec2 v_uv;\n"
    "void main() { gl_FragColor = vec4(texture2D(u_picture, v_uv).bgr * u_brightness, 1.0); }\n";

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

} // namespace

bool SceneRenderer::Prepare() {
    if (prepared_ || failed_) return prepared_;
    ground_.id = build(api_, ground_vertex, ground_fragment);
    picture_.id = build(api_, picture_vertex, picture_fragment);
    light_.id = build(api_, picture_vertex, light_fragment);
    ripple_.id = build(api_, picture_vertex, ripple_fragment);
    copy_.id = build(api_, picture_vertex, copy_fragment);
    failed_ = !ground_.id || !picture_.id || !light_.id || !ripple_.id || !copy_.id;
    if (failed_) return false;
    const auto units = [&](const Program& program, std::initializer_list<const char*> names) {
        api_.glUseProgram(program.id);
        int unit = 0;
        for (const auto* name : names) api_.glUniform1i(api_.glGetUniformLocation(program.id, name), unit++);
    };
    units(ground_, {"u_ground", "u_fog"});
    units(picture_, {"u_picture", "u_fog"});
    units(light_, {"u_picture"});
    units(ripple_, {"u_picture", "u_behind"});
    units(copy_, {"u_picture"});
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

void SceneRenderer::UploadTerrain(const view3d::Terrain& terrain) {
    if (terrain_version_ == terrain.version) return;
    terrain_version_ = terrain.version;
    if (!chunks_.empty()) api_.glDeleteBuffers(static_cast<GLsizei>(chunks_.size()), chunks_.data());
    chunk_columns_ = (terrain.columns + chunk - 1) / chunk;
    chunk_rows_ = (terrain.rows + chunk - 1) / chunk;
    chunks_.assign(static_cast<std::size_t>(chunk_columns_) * chunk_rows_, 0);
    api_.glGenBuffers(static_cast<GLsizei>(chunks_.size()), chunks_.data());
    const int width = terrain.columns * view3d::subdivisions, height = terrain.rows * view3d::subdivisions;
    std::vector<float> points;
    for (int row = 0; row < chunk_rows_; ++row) {
        for (int column = 0; column < chunk_columns_; ++column) {
            points.clear();
            for (int j = 0; j < chunk_points; ++j) {
                for (int i = 0; i < chunk_points; ++i) {
                    const int x = std::min(column * chunk_side + i, width), y = std::min(row * chunk_side + j, height);
                    points.insert(points.end(), {static_cast<float>(x) / view3d::subdivisions, static_cast<float>(y) / view3d::subdivisions,
                                                 terrain.heights[static_cast<std::size_t>(y) * (width + 1) + x]});
                }
            }
            api_.glBindBuffer(GL_ARRAY_BUFFER, chunks_[static_cast<std::size_t>(row) * chunk_columns_ + column]);
            api_.glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(points.size() * sizeof(float)), points.data(), GL_STATIC_DRAW);
        }
    }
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
    api_.glUniform1f(uniform("u_detail"), static_cast<float>(ground.side) / 24);
    api_.glActiveTexture(GL_TEXTURE1);
    api_.glBindTexture(GL_TEXTURE_2D, fog_texture_);
    api_.glActiveTexture(GL_TEXTURE0);
    api_.glBindTexture(GL_TEXTURE_2D, ground_texture_);
    api_.glEnable(GL_DEPTH_TEST);
    api_.glDepthFunc(GL_LEQUAL);
    api_.glDepthMask(GL_TRUE);
    const auto position = static_cast<GLuint>(api_.glGetAttribLocation(id, "a_position"));
    api_.glEnableVertexAttribArray(position);
    api_.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices_);
    for (int row = std::max(0, scene.top / chunk); row < chunk_rows_ && row * chunk < scene.bottom; ++row) {
        for (int column = std::max(0, scene.left / chunk); column < chunk_columns_ && column * chunk < scene.right; ++column) {
            api_.glBindBuffer(GL_ARRAY_BUFFER, chunks_[static_cast<std::size_t>(row) * chunk_columns_ + column]);
            api_.glVertexAttribPointer(position, 3, GL_FLOAT, GL_FALSE, 0, nullptr);
            api_.glDrawElements(GL_TRIANGLES, chunk_side * chunk_side * 6, GL_UNSIGNED_SHORT, nullptr);
        }
    }
    api_.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    api_.glDisableVertexAttribArray(position);
    api_.glDepthMask(GL_FALSE);
}

void SceneRenderer::DrawBatches(const view3d::Scene& scene) {
    using view3d::Paint;
    if (scene.vertices.empty()) return;
    api_.glBindBuffer(GL_ARRAY_BUFFER, vertices_);
    api_.glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(scene.vertices.size() * sizeof(view3d::Vertex)), scene.vertices.data(), GL_STREAM_DRAW);
    api_.glEnable(GL_BLEND);
    unsigned program = 0;
    GLint places[3]{-1, -1, -1};
    const auto leave = [&] { for (auto& place : places) if (place >= 0) { api_.glDisableVertexAttribArray(static_cast<GLuint>(place)); place = -1; } };
    for (const auto& batch : scene.batches) {
        if (batch.page < 0 || batch.page >= static_cast<int>(pages_.size())) continue;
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
                api_.glBlendFunc(GL_DST_COLOR, GL_SRC_ALPHA);
            } else {
                api_.glBlendFunc(GL_ONE, GL_ZERO);
                const float shift = scene.ripple_scale / view3d::ripple_step;
                api_.glUniform2f(api_.glGetUniformLocation(program, "u_shift"), shift / static_cast<float>(width_), -shift / static_cast<float>(height_));
            }
        }
        api_.glActiveTexture(GL_TEXTURE0);
        api_.glBindTexture(GL_TEXTURE_2D, pages_[batch.page]);
        api_.glDrawArrays(GL_TRIANGLES, batch.first, batch.count);
    }
    leave();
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
        UploadTerrain(view3d::Ground());
        UploadGround();
        UploadPictures();
        UploadFog(scene);
        api_.glBindFramebuffer(GL_FRAMEBUFFER, target_);
        api_.glViewport(0, 0, width_, height_);
        api_.glDepthMask(GL_TRUE);
        api_.glClearColor(0, 0, 0, 1);
        api_.glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        DrawGround(scene);
        DrawBatches(scene);
        api_.glDisable(GL_DEPTH_TEST);
        api_.glDepthMask(GL_TRUE);
        api_.glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    constexpr view3d::Vertex corners[]{{-1, -1, 0, 0, 0, 0, 0}, {1, -1, 0, 1, 0, 0, 0}, {-1, 1, 0, 0, 1, 0, 0}, {1, 1, 0, 1, 1, 0, 0}};
    api_.glBindBuffer(GL_ARRAY_BUFFER, vertices_);
    api_.glBufferData(GL_ARRAY_BUFFER, sizeof corners, corners, GL_STREAM_DRAW);
    api_.glUseProgram(copy_.id);
    api_.glUniform1f(api_.glGetUniformLocation(copy_.id, "u_brightness"), brightness);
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

void SceneRenderer::Release() {
    for (auto* program : {&ground_, &picture_, &light_, &ripple_, &copy_}) if (program->id) api_.glDeleteProgram(program->id);
    for (const auto texture : {color_, behind_, ground_texture_, fog_texture_}) if (texture) api_.glDeleteTextures(1, &texture);
    if (!pages_.empty()) api_.glDeleteTextures(static_cast<GLsizei>(pages_.size()), pages_.data());
    if (!chunks_.empty()) api_.glDeleteBuffers(static_cast<GLsizei>(chunks_.size()), chunks_.data());
    for (const auto buffer : {indices_, vertices_}) if (buffer) api_.glDeleteBuffers(1, &buffer);
    if (target_) {
        api_.glDeleteFramebuffers(1, &target_);
        api_.glDeleteRenderbuffers(1, &depth_);
    }
}

} // namespace dk::video_gl
#endif
