#pragma once

#include <cstdint>
#include <vector>

// Optional high-resolution versions of the menu artwork.
//
// They are made from the player's own copy of the game by
// tools/upscale_menu_art.py and kept in <game data>/upscaled/menus.hd. Each
// picture is found by a fingerprint of the original pixels, so nothing else
// needs to know which file an image came from.
namespace dk::hd_art {

struct Picture {
    int width{}, height{};
    std::vector<std::uint8_t> rgb;
};

std::uint64_t Fingerprint(const std::uint8_t* pixels, int width, int height) noexcept;

// The most recent picture stays decoded. Null when there is no such picture.
const Picture* Find(std::uint64_t fingerprint);

} // namespace dk::hd_art
