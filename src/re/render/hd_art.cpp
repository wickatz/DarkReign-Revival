#include "render/hd_art.h"

#include "core/dk_globals.h"
#ifndef _WIN32
#include "platform/dk_platform_posix.h"
#endif

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wconversion"
#endif
#include "third_party/stb/stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace dk::hd_art {
namespace {

// File layout, little endian: "DKHD", version, count, then count entries of
// {fingerprint, offset, size}, then the JPEG files.
struct Entry { std::uint32_t offset, size; };
struct CloseFile { void operator()(std::FILE* file) const { std::fclose(file); } };

struct Pack {
    std::unique_ptr<std::FILE, CloseFile> file;
    std::unordered_map<std::uint64_t, Entry> entries;

    Pack() {
        std::string path = std::string(tactics_save_state.data_directory) + "\\upscaled\\menus.hd";
#ifndef _WIN32
        path = posix::ResolveAssetPath(path.c_str(), false);
        if (path.empty()) return;
#endif
        file.reset(std::fopen(path.c_str(), "rb"));
        if (!file) return;
        std::uint32_t header[3]{};
        constexpr std::uint32_t limit = 1U << 16;
        if (std::fread(header, sizeof header, 1, file.get()) != 1 || std::memcmp(header, "DKHD", 4) != 0 ||
            header[1] != 1 || header[2] > limit) {
            file.reset();
            return;
        }
        for (std::uint32_t i = 0; i < header[2]; ++i) {
            std::uint64_t key{};
            Entry entry{};
            if (std::fread(&key, sizeof key, 1, file.get()) != 1 || std::fread(&entry, sizeof entry, 1, file.get()) != 1) break;
            entries.emplace(key, entry);
        }
    }
};

Pack& pack() {
    static Pack value;
    return value;
}

} // namespace

std::uint64_t Fingerprint(const std::uint8_t* pixels, int width, int height) noexcept {
    std::uint64_t key = 1469598103934665603ULL;
    const auto add = [&key](std::uint64_t value) { key = (key ^ value) * 1099511628211ULL; key ^= key >> 29; };
    const auto size = static_cast<std::size_t>(width) * height;
    std::size_t at = 0;
    for (; at + 8 <= size; at += 8) {
        std::uint64_t word;
        std::memcpy(&word, pixels + at, 8);
        add(word);
    }
    for (; at < size; ++at) add(pixels[at]);
    add(static_cast<std::uint64_t>(width) << 32 | static_cast<unsigned>(height));
    return key;
}

const Picture* Find(std::uint64_t fingerprint) {
    static Picture picture;
    static std::uint64_t current = 0;
    auto& source = pack();
    const auto found = source.entries.find(fingerprint);
    if (found == source.entries.end()) return nullptr;
    if (current == fingerprint && !picture.rgb.empty()) return &picture;
    const auto [offset, size] = found->second;
    constexpr std::uint32_t largest = 32U << 20;
    if (!size || size > largest) return nullptr;
    std::vector<std::uint8_t> bytes(size);
    if (std::fseek(source.file.get(), static_cast<long>(offset), SEEK_SET) != 0 ||
        std::fread(bytes.data(), size, 1, source.file.get()) != 1) return nullptr;
    int width = 0, height = 0, channels = 0;
    const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> decoded(
        stbi_load_from_memory(bytes.data(), static_cast<int>(size), &width, &height, &channels, 3), stbi_image_free);
    if (!decoded) {
        source.entries.erase(found);
        return nullptr;
    }
    picture.width = width;
    picture.height = height;
    picture.rgb.assign(decoded.get(), decoded.get() + static_cast<std::size_t>(width) * height * 3);
    current = fingerprint;
    return &picture;
}

} // namespace dk::hd_art
