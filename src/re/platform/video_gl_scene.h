#pragma once

#include "platform/video_gl.h"
#include "render/view3d.h"

#include <unordered_map>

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
    void UploadTerrain(const view3d::Terrain& terrain);
    void UploadGround();
    void UploadPictures();
    void UploadFog(const view3d::Scene& scene);
    void DrawGround(const view3d::Scene& scene);
    void DrawBatches(const view3d::Scene& scene, bool lying);
    void DrawShadows(const view3d::Scene& scene);
    void DrawModels(const view3d::Scene& scene);
    struct Shape { unsigned vertices{}, indices{}; int count{}, parts{}; unsigned textures[3]{}; bool missing{}; };
    const Shape* FindShape(int model);
    void ReleaseShapes();
    void LeaveShapes(unsigned program);
    void BindShape(const Shape& shape, unsigned program, const view3d::Scene& scene, const view3d::Instance& instance);

    struct Program { unsigned id{}; };
    GlesFunctions& api_;
    bool prepared_{}, failed_{};
    Program ground_, picture_, light_, ripple_, copy_, model_, shadow_;
    std::unordered_map<int, Shape> shapes_;
    bool wait_{}, added_{}; // Whether new models may hold up this picture, and whether it has got one.
    std::unordered_map<std::uint64_t, unsigned> model_textures_;
    unsigned shadow_target_{}, shadow_map_{}, shadow_depth_{};
    unsigned target_{}, color_{}, depth_{}, behind_{};
    int width_{}, height_{};
    std::uint64_t serial_{};
    std::vector<unsigned> chunks_; // One vertex buffer for each square of the map.
    unsigned indices_{}, vertices_{};
    int terrain_version_{}, chunk_columns_{}, chunk_rows_{};
    unsigned ground_texture_{}, fog_texture_{};
    int ground_width_{}, ground_height_{};
    unsigned ground_version_{};
    int fog_width_{}, fog_height_{};
    std::vector<unsigned> pages_;
};

} // namespace dk::video_gl
