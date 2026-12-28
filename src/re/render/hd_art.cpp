#include "render/hd_art.h"

#include "core/dk_globals.h"
#ifndef _WIN32
#include "platform/dk_platform_posix.h"
#endif

#include <cstring>
#include <string>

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

// File layout, little endian: "DKHD", version, count, then count entries of
// {fingerprint, offset, size}, then the JPEG files.
Pack::Pack(const char* name) {
    std::string path = std::string(tactics_save_state.data_directory) + "\\upscaled\\" + name;
#ifndef _WIN32
    path = posix::ResolveAssetPath(path.c_str(), false);
    if (path.empty()) return;
#endif
    file_.reset(std::fopen(path.c_str(), "rb"));
    if (!file_) return;
    std::uint32_t header[3]{};
    constexpr std::uint32_t limit = 1U << 16;
    if (std::fread(header, sizeof header, 1, file_.get()) != 1 || std::memcmp(header, "DKHD", 4) != 0 ||
        header[1] != 1 || header[2] > limit) {
        file_.reset();
        return;
    }
    for (std::uint32_t i = 0; i < header[2]; ++i) {
        std::uint64_t key{};
        Entry entry{};
        if (std::fread(&key, sizeof key, 1, file_.get()) != 1 || std::fread(&entry, sizeof entry, 1, file_.get()) != 1) break;
        entries_.emplace(key, entry);
    }
}

bool Pack::Read(std::uint64_t fingerprint, std::vector<std::uint8_t>& bytes) {
    const auto found = entries_.find(fingerprint);
    if (found == entries_.end()) return false;
    const auto [offset, size] = found->second;
    constexpr std::uint32_t largest = 32U << 20;
    if (!size || size > largest) return false;
    bytes.resize(size);
    return std::fseek(file_.get(), static_cast<long>(offset), SEEK_SET) == 0 && std::fread(bytes.data(), size, 1, file_.get()) == 1;
}

bool Pack::Load(std::uint64_t fingerprint, Picture& picture) {
    std::vector<std::uint8_t> bytes;
    if (!Read(fingerprint, bytes)) return false;
    int width = 0, height = 0, channels = 0;
    const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> decoded(
        stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &channels, 3), stbi_image_free);
    if (!decoded) {
        entries_.erase(fingerprint);
        return false;
    }
    picture.width = width;
    picture.height = height;
    picture.rgb.assign(decoded.get(), decoded.get() + static_cast<std::size_t>(width) * height * 3);
    return true;
}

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
    static Pack pack("menus.hd");
    static Picture picture;
    static std::uint64_t current = 0;
    if (current == fingerprint && !picture.rgb.empty()) return &picture;
    if (!pack.Load(fingerprint, picture)) return nullptr;
    current = fingerprint;
    return &picture;
}

} // namespace dk::hd_art
