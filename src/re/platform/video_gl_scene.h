#pragma once

#include "platform/video_gl.h"
#include "render/models.h"
#include "render/view3d.h"

#include <memory>
#include <unordered_map>
#include <vector>

namespace dk::video_gl {

// Draws view3d's scene with OpenGL ES 2, below the interface.
class SceneRenderer {
public:
    explicit SceneRenderer(GlesFunctions& api) : api_(api) {}
    // Draws the scene into `area`. False when it is not possible; nothing is drawn then.
    bool Draw(const view3d::Scene& scene, Viewport area, int drawable_height, float brightness);
    void Release();
    bool Failed() const noexcept { return failed_; }

private:
    bool Prepare();
    bool Resize(int width, int height);
    void UploadTerrain(view3d::Terrain& terrain);
    void UploadGround();
    void UploadPictures();
    void UploadFog(const view3d::Scene& scene);
    void DrawGround(const view3d::Scene& scene);
    void DrawBatches(const view3d::Scene& scene, bool lying);
    void DrawShadows(const view3d::Scene& scene);
    void DrawModels(const view3d::Scene& scene);
    void DrawPuffs(const view3d::Scene& scene);
    void SetLamps(unsigned program, const view3d::Scene& scene);
    void SetDaylight(unsigned program, const view3d::Scene& scene, int unit);
    struct Shape {
        unsigned vertices{}, indices{};
        int count{}, parts{}, copies{}; // Indices for each of its copies, which take their place from u_parts.
        unsigned textures[3]{};
        bool missing{}, ready{};
        std::unique_ptr<models::Skins> skins; // Until they are uploaded.
    };
    // Where a program for models has its uniforms and attributes.
    struct Places { int parts{}, model{}, state{}, copied{}, team{}, tint{}, attributes[3]{}; };
    // One draw of a shape: a single instance, or the matrices of many that differ in nothing else.
    struct Crowd { const Shape* shape{}; std::vector<float> rows; };
    const Shape* FindShape(int model);
    bool AddTexture(Shape& shape, int model);
    void Gather(const view3d::Scene& scene, bool seen_only);
    void DrawCrowds(const Places& places, bool textured);
    static bool Plain(const view3d::Instance& instance);
    void ReleaseShapes();
    void LeaveShapes(const Places& places);
    void BindBuffers(const Shape& shape, const Places& places);
    void BindShape(const Shape& shape, const Places& places, const view3d::Scene& scene, const view3d::Instance& instance);

    struct Program { unsigned id{}; };
    GlesFunctions& api_;
    bool prepared_{}, failed_{};
    Program ground_, picture_, light_, ripple_, copy_, model_, shadow_, puff_;
    unsigned sheet_{}, puff_indices_{}, puff_vertices_{};
    std::size_t puff_room_{};
    Places model_places_, shadow_places_;
    std::unordered_map<int, Shape> shapes_;
    std::unordered_map<int, Crowd> crowds_;
    bool wait_{}, added_{}; // Whether new models may hold up this picture, and whether it has got a part of one.
    std::unordered_map<std::uint64_t, unsigned> model_textures_;
    unsigned shadow_target_{}, shadow_map_{}, shadow_depth_{};
    unsigned target_{}, color_{}, depth_{}, behind_{};
    int width_{}, height_{};
    std::uint64_t serial_{};
    std::vector<unsigned> chunks_; // One vertex buffer for each square of the map.
    unsigned indices_{}, vertices_{};
    int terrain_version_{}, chunk_columns_{}, chunk_rows_{};
    unsigned ground_texture_{}, fog_texture_{}, air_{};
    int ground_width_{}, ground_height_{};
    unsigned ground_version_{};
    int fog_width_{}, fog_height_{};
    std::vector<unsigned> pages_;
};

} // namespace dk::video_gl
