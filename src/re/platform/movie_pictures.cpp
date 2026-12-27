#include "platform/movie_pictures.h"

#ifdef DARKREIGN_DAV1D

#include "core/dk_globals.h"
#include "core/tlog.h"
#ifndef _WIN32
#include "platform/dk_platform_posix.h"
#endif

#include <dav1d/dav1d.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace dk::movie {
namespace {

// File layout, little endian: "DKMV", version, count, then the entries. Each
// entry's offset leads to the sizes of its AV1 temporal units, one per picture,
// followed by the units themselves.
struct Entry {
    char name[16]; // Lower case, padded with zeros.
    std::uint32_t movie_frames, pictures;
    std::uint16_t width, height, per_frame, fills_window;
    std::uint32_t offset, size;
};
static_assert(sizeof(Entry) == 40);

constexpr std::uint32_t max_entries = 256, max_pictures = 100000, max_unit = 8U << 20;
constexpr std::uint16_t max_side = 4096;
constexpr std::size_t pictures_ahead = 3;

struct CloseFile { void operator()(std::FILE* file) const { std::fclose(file); } };
using File = std::unique_ptr<std::FILE, CloseFile>;

std::string base_name(std::string_view path) {
    std::string name(path.substr(path.find_last_of("/\\") + 1));
    std::ranges::transform(name, name.begin(), [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 32) : ch; });
    return name;
}

File open_pack() {
    std::string path = std::string(tactics_save_state.data_directory) + "\\upscaled\\movies.hd";
#ifndef _WIN32
    path = posix::ResolveAssetPath(path.c_str(), false);
    if (path.empty()) return {};
#endif
    return File(std::fopen(path.c_str(), "rb"));
}

} // namespace

struct Pictures::State {
    File file;
    Entry entry{};
    std::vector<std::uint32_t> sizes;
    std::size_t next_unit = 0;
    Dav1dContext* decoder{};
    Dav1dData data{};
    std::deque<Dav1dPicture> ready;
    Dav1dPicture shown{};
    video_gl::VideoPicture view{};
    bool drained = false, failed = false;

    ~State() {
        for (auto& picture : ready) dav1d_picture_unref(&picture);
        if (shown.data[0]) dav1d_picture_unref(&shown);
        if (data.sz) dav1d_data_unref(&data);
        if (decoder) dav1d_close(&decoder);
    }

    bool read_unit() {
        const auto size = sizes[next_unit++];
        auto* bytes = dav1d_data_create(&data, size);
        return bytes && std::fread(bytes, size, 1, file.get()) == 1;
    }

    // Decodes one more picture. False at the end or after an error.
    bool decode() {
        while (!failed && !drained) {
            if (!data.sz && next_unit < sizes.size() && !read_unit()) break;
            if (data.sz) {
                const int sent = dav1d_send_data(decoder, &data);
                if (sent < 0 && sent != DAV1D_ERR(EAGAIN)) break;
            }
            // Once everything has been sent, this drains the decoder.
            const bool finishing = !data.sz && next_unit == sizes.size();
            Dav1dPicture picture{};
            const int received = dav1d_get_picture(decoder, &picture);
            if (received == 0) {
                if (picture.p.layout != DAV1D_PIXEL_LAYOUT_I420 || picture.p.bpc != 8 ||
                    picture.p.w != entry.width || picture.p.h != entry.height) {
                    dav1d_picture_unref(&picture);
                    break;
                }
                ready.push_back(picture);
                return true;
            }
            if (received != DAV1D_ERR(EAGAIN)) break;
            if (finishing) {
                drained = true;
                return false;
            }
        }
        failed = !drained;
        return false;
    }
};

Pictures::Pictures(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
Pictures::~Pictures() = default;
unsigned Pictures::per_frame() const noexcept { return state_->entry.per_frame; }
bool Pictures::fills_window() const noexcept { return state_->entry.fills_window != 0; }

std::unique_ptr<Pictures> Pictures::Open(const char* movie_path, unsigned movie_frames) {
    auto state = std::make_unique<State>();
    state->file = open_pack();
    auto* file = state->file.get();
    std::uint32_t header[3]{};
    if (!file || std::fread(header, sizeof header, 1, file) != 1 || std::memcmp(header, "DKMV", 4) != 0 ||
        header[1] != 1 || header[2] > max_entries) return {};
    const auto name = base_name(movie_path);
    auto& entry = state->entry;
    bool found = false;
    for (std::uint32_t i = 0; i < header[2] && !found; ++i) {
        if (std::fread(&entry, sizeof entry, 1, file) != 1) return {};
        found = name == std::string_view(entry.name, strnlen(entry.name, sizeof entry.name));
    }
    if (!found || entry.movie_frames != movie_frames || !entry.per_frame || entry.per_frame > 16 ||
        entry.pictures != movie_frames * entry.per_frame || entry.pictures > max_pictures ||
        !entry.width || entry.width > max_side || !entry.height || entry.height > max_side ||
        std::fseek(file, static_cast<long>(entry.offset), SEEK_SET) != 0) return {};
    state->sizes.resize(entry.pictures);
    if (std::fread(state->sizes.data(), sizeof(std::uint32_t), entry.pictures, file) != entry.pictures ||
        std::ranges::any_of(state->sizes, [](std::uint32_t size) { return !size || size > max_unit; })) return {};

    Dav1dSettings settings;
    dav1d_default_settings(&settings);
    settings.n_threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 4);
    settings.max_frame_delay = std::min(settings.n_threads, 3);
    settings.frame_size_limit = static_cast<unsigned>(max_side) * max_side;
    settings.logger.callback = nullptr;
    if (dav1d_open(&state->decoder, &settings) < 0) return {};
    if (!state->decode()) {
        tlog(2, "Could not decode the high-resolution pictures for %s", name.c_str());
        return {};
    }
    return std::unique_ptr<Pictures>(new Pictures(std::move(state)));
}

void Pictures::Prepare() {
    if (state_->ready.size() < pictures_ahead) state_->decode();
}

const video_gl::VideoPicture* Pictures::Next() {
    auto& state = *state_;
    if (state.ready.empty() && !state.decode()) return nullptr;
    if (state.shown.data[0]) dav1d_picture_unref(&state.shown);
    state.shown = state.ready.front();
    state.ready.pop_front();
    for (int i = 0; i < 3; ++i) {
        state.view.planes[i] = static_cast<const std::uint8_t*>(state.shown.data[i]);
        state.view.strides[i] = static_cast<int>(state.shown.stride[i ? 1 : 0]);
    }
    state.view.width = state.shown.p.w;
    state.view.height = state.shown.p.h;
    return &state.view;
}

} // namespace dk::movie

#else

namespace dk::movie {

struct Pictures::State {};
Pictures::Pictures(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
Pictures::~Pictures() = default;
std::unique_ptr<Pictures> Pictures::Open(const char*, unsigned) { return {}; }
unsigned Pictures::per_frame() const noexcept { return 1; }
bool Pictures::fills_window() const noexcept { return false; }
void Pictures::Prepare() {}
const video_gl::VideoPicture* Pictures::Next() { return nullptr; }

} // namespace dk::movie

#endif
