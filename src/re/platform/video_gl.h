#pragma once

#include "render/video_display.h"

#include <cstdint>
#include <string>
#ifdef DARKREIGN_PORTMASTER
#include <optional>
#endif

struct SDL_Window;

namespace dk::video_gl {

enum class FrameFormat { Rgba, Indexed8 };
struct FilterProgram;
struct PixelFilterPrograms;
class SceneRenderer;

struct Viewport {
    int x{}, y{}, w{}, h{};
};

// One 4:2:0 picture of a movie, BT.709 with 16 to 235 for black to white.
struct VideoPicture {
    const std::uint8_t* planes[3]{};
    int strides[3]{};
    int width{}, height{};
};

struct Point {
    int x{}, y{};
};

bool IsDesktopVersionSupported(const char* version) noexcept;
Viewport FitViewport(int frame_w, int frame_h, int drawable_w, int drawable_h) noexcept;
Point LogicalToClient(Viewport viewport, int x, int y, int frame_w, int frame_h,
                      int drawable_w, int drawable_h, int client_w, int client_h) noexcept;

#ifdef DARKREIGN_PORTMASTER
std::optional<Point> TouchToLogical(Viewport viewport, float x, float y, int frame_w, int frame_h,
                                    int drawable_w, int drawable_h) noexcept;
#endif

#ifndef _WIN32
struct GlesFunctions;
const char* GlesVertexShaderSource() noexcept;
const char* GlesFragmentShaderSource() noexcept;
const char* GlesIndexedFragmentShaderSource() noexcept;
#endif

// The window owner calls all presenter operations on its own thread.
// The context belongs to the window, independent of the current frame texture.
class Presenter {
public:
    static bool RequestAttributes(std::string& error);
    static SDL_Window* CreateGlWindow(const char* title, int width, int height,
                                      std::uint32_t flags, std::string& error);
    bool Open(SDL_Window* window, std::string& info, std::string& error);
    void Close();
    bool AllocateFrame(int width, int height, bool linear, std::string& error,
                       FrameFormat format = FrameFormat::Rgba);
    bool SetScalingFilter(sdl_video::ScalingFilter filter, std::string& error);
    void ReleaseFrame();
    bool Draw(const std::uint32_t* argb, Viewport viewport, int drawable_height, std::string* error = nullptr);
    // Shows view3d's scene in `area` from the next frame on, with the parts of the frame that are not
    // opaque over it. False without a scene, or where it is not available, as on Windows.
    bool SetScene(bool shown, Viewport area = {}, float brightness = 1);
    bool SceneFailed() const; // Not on this graphics card.
    bool DrawIndexed(const std::uint8_t* indices, const std::uint32_t* palette_argb, bool palette_dirty,
                     Viewport viewport, int drawable_height, std::string* error);
    // A movie picture is drawn over the finished frame, across the whole
    // drawable. fill: crop it to leave no margins. Not available on Windows.
    bool SetVideo(const VideoPicture& picture);
    bool DrawVideo(int drawable_width, int drawable_height, bool fill, float opacity, float brightness);
    void ReleaseVideo();
    bool Swap(std::string* error = nullptr);
    int SwapInterval() const noexcept { return swap_interval_; }
    bool HasFrame() const noexcept { return texture_ != 0; }

private:
    bool PreparePixelFilter(sdl_video::ScalingFilter filter, FrameFormat format, std::string& error);
    const FilterProgram* UsePixelFilter(Viewport viewport, FrameFormat format);
    void ReleasePixelFilters(bool context_current) noexcept;
    void UpdateFrameSampling();
#ifdef _WIN32
    void ActivateSourceTexture() const;
    void FinishPixelFilter() const;
#endif
    SDL_Window* window_ = nullptr;
    void* context_ = nullptr;
    PixelFilterPrograms* pixel_filters_ = nullptr;
    sdl_video::ScalingFilter scaling_filter_ = sdl_video::ScalingFilter::Off;
    unsigned texture_ = 0;
    int width_ = 0;
    int height_ = 0;
    bool linear_sampling_ = false;
    // Validate the first draw after allocation or a filter change, not steady state.
    bool check_frame_error_ = true;
#ifndef _WIN32
    bool DrawGlesFrame(Viewport viewport, int drawable_height, FrameFormat format, std::string* error);
    void RestoreTextures();
    GlesFunctions* gles_ = nullptr;
    SceneRenderer* scene_ = nullptr;
    bool scene_shown_ = false;
    Viewport scene_area_{};
    float scene_brightness_ = 1;
    unsigned over_program_ = 0;
    unsigned program_ = 0;
    int position_location_ = -1;
    int uv_location_ = -1;
    unsigned indexed_program_ = 0;
    unsigned palette_texture_ = 0;
    int indexed_position_location_ = -1;
    int indexed_uv_location_ = -1;
    bool palette_uploaded_ = false;
    unsigned video_program_ = 0;
    unsigned video_textures_[3]{};
    int video_width_ = 0, video_height_ = 0;
    int video_strides_[3]{};
    FrameFormat frame_format_ = FrameFormat::Rgba;
#endif
    int swap_interval_ = 0;
};

} // namespace dk::video_gl
