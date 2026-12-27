#pragma once

#include <cstdint>
#include <memory>

#include "platform/video_gl.h"

// Optional high-resolution pictures for the game's movies.
//
// They are made from the player's own copy of the game by
// tools/upscale_movies.py and kept in <game data>/upscaled/movies.hd. The
// original file still supplies the sound and the timing.
namespace dk::movie {

class Pictures {
public:
    // Null when there are none for this file, or no decoder was built in.
    static std::unique_ptr<Pictures> Open(const char* movie_path, unsigned movie_frames);
    ~Pictures();
    Pictures(const Pictures&) = delete;
    Pictures& operator=(const Pictures&) = delete;

    unsigned per_frame() const noexcept; // Pictures shown during each frame of the movie.
    bool fills_window() const noexcept;  // A wide picture whose edges may be cropped.
    void Prepare();                      // Decodes ahead a little. Call it while waiting.
    // Null after the last picture or an error. Valid until the next call.
    const video_gl::VideoPicture* Next();

private:
    struct State;
    explicit Pictures(std::unique_ptr<State> state) noexcept;
    std::unique_ptr<State> state_;
};

} // namespace dk::movie
