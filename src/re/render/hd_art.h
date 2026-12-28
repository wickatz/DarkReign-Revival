#pragma once

#include <cstdint>
#include <cstdio>
#include <memory>
#include <unordered_map>
#include <vector>

// Optional high-resolution versions of the game's artwork.
//
// They are made from the player's own copy of the game by the scripts
// tools/upscale_menu_art.py and tools/upscale_game_art.py, and kept in
// <game data>/upscaled. Each picture is found by a fingerprint of the original
// pixels, so nothing else needs to know which file an image came from.
namespace dk::hd_art {

struct Picture {
    int width{}, height{};
    std::vector<std::uint8_t> rgb;
};

std::uint64_t Fingerprint(const std::uint8_t* pixels, int width, int height) noexcept;

class Pack {
public:
    explicit Pack(const char* name);
    bool Contains(std::uint64_t fingerprint) const { return entries_.contains(fingerprint); }
    bool Empty() const { return entries_.empty(); }
    // False when there is no such picture.
    bool Load(std::uint64_t fingerprint, Picture& picture);

    bool Read(std::uint64_t fingerprint, std::vector<std::uint8_t>& bytes); // As it is in the file.

private:
    struct Entry { std::uint32_t offset, size; };
    struct CloseFile { void operator()(std::FILE* file) const { std::fclose(file); } };
    std::unique_ptr<std::FILE, CloseFile> file_;
    std::unordered_map<std::uint64_t, Entry> entries_;
};

// A picture for the menus. The most recent one stays decoded. Null when there is none.
const Picture* Find(std::uint64_t fingerprint);

} // namespace dk::hd_art
