#pragma once

#include "platform/video_gl.h"
#include "render/view3d.h"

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
    void DrawBatches(const view3d::Scene& scene);

    struct Program { unsigned id{}; };
    GlesFunctions& api_;
    bool prepared_{}, failed_{};
    Program ground_, picture_, light_, ripple_, copy_;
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
