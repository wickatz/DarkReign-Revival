#include "render/models.h"

#include "render/hd_art.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace dk::models {
namespace {

constexpr std::uint64_t catalogue_key = 1;
constexpr std::uint32_t version = 2;

hd_art::Pack& pack() {
    static hd_art::Pack pack("models.hd");
    return pack;
}

class Reader {
public:
    explicit Reader(const std::vector<std::uint8_t>& bytes) : bytes_(bytes) {}
    template<class T>
    T Get() {
        T value{};
        Get(&value, 1);
        return value;
    }
    template<class T>
    void Get(T* out, std::size_t count) {
        const auto size = count * sizeof(T);
        if (!good_ || bytes_.size() - at_ < size) { good_ = false; return; }
        if (size) std::memcpy(out, bytes_.data() + at_, size);
        at_ += size;
    }
    // False when there can't be this many.
    template<class T>
    bool Get(std::vector<T>& out, std::size_t count) {
        if (!good_ || (bytes_.size() - at_) / sizeof(T) < count) return good_ = false;
        out.resize(count);
        Get(out.data(), count);
        return true;
    }
    bool Good() const { return good_; }

private:
    const std::vector<std::uint8_t>& bytes_;
    std::size_t at_{};
    bool good_ = true;
};

struct Catalogue {
    std::vector<Model> models;
    std::unordered_multimap<std::string, Entry> entries;
};

Catalogue read_catalogue() {
    std::vector<std::uint8_t> bytes;
    if (!pack().Read(catalogue_key, bytes)) return {};
    Reader in(bytes);
    if (in.Get<std::uint32_t>() != version) return {};
    Catalogue out;
    const auto models = in.Get<std::uint32_t>();
    for (std::uint32_t i = 0; i < models && in.Good(); ++i) {
        Model model;
        for (auto* key : {&model.mesh, &model.color, &model.surface, &model.normal}) *key = in.Get<std::uint64_t>();
        model.radius = in.Get<float>();
        out.models.push_back(model);
    }
    const auto sprites = in.Get<std::uint32_t>();
    for (std::uint32_t i = 0; i < sprites && in.Good(); ++i) {
        char name[17]{};
        in.Get(name, 16);
        Entry entry;
        entry.role = static_cast<Role>(in.Get<std::uint32_t>());
        entry.model = in.Get<std::int32_t>();
        entry.anchor_x = in.Get<float>();
        entry.anchor_y = in.Get<float>();
        const auto ways = in.Get<std::uint32_t>();
        entry.follows = (ways & 1U) != 0;
        entry.steps = (ways & 2U) != 0;
        entry.north = (ways & 4U) != 0;
        entry.nature = (ways & 8U) != 0;
        in.Get(entry.deck, 3);
        entry.still_from = in.Get<std::uint32_t>();
        entry.still_heading = in.Get<float>();
        entry.lift = in.Get<float>();
        in.Get(entry.mount, 2);
        char terrain[17]{};
        in.Get(terrain, 16);
        entry.terrain = terrain;
        const auto frames = in.Get<std::uint32_t>();
        in.Get(entry.poses, frames);
        if (in.Good() && (entry.role == Role::Nothing || (entry.model >= 0 && entry.model < static_cast<int>(out.models.size()) && !entry.poses.empty())))
            out.entries.emplace(name, std::move(entry));
    }
    return in.Good() ? std::move(out) : Catalogue{};
}

const Catalogue& catalogue() {
    static const Catalogue result = read_catalogue();
    return result;
}

} // namespace

bool Available() { return !catalogue().entries.empty(); }

static std::string lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

const Entry* Find(std::string_view sprite, std::string_view terrain) {
    if (const auto slash = sprite.find_last_of("\\/:"); slash != std::string_view::npos) sprite.remove_prefix(slash + 1);
    if (const auto dot = sprite.find('.'); dot != std::string_view::npos) sprite = sprite.substr(0, dot);
    const auto& entries = catalogue().entries;
    const auto kind = lower(terrain);
    const Entry* any{};
    const auto [first, last] = entries.equal_range(lower(sprite));
    for (auto i = first; i != last; ++i) {
        if (i->second.terrain == kind) return &i->second;
        if (i->second.terrain.empty()) any = &i->second;
    }
    return any;
}

int Count() { return static_cast<int>(catalogue().models.size()); }
const Model& Get(int model) { return catalogue().models[static_cast<std::size_t>(model)]; }

static bool read_mesh(int model, Mesh& mesh) {
    std::vector<std::uint8_t> bytes;
    if (!pack().Read(Get(model).mesh, bytes)) return false;
    Reader in(bytes);
    const auto vertices = in.Get<std::uint32_t>(), indices = in.Get<std::uint32_t>(), parts = in.Get<std::uint32_t>(), poses = in.Get<std::uint32_t>();
    if (!in.Good() || vertices > 65536 || !parts || parts > max_parts || !poses || poses > 255) return false;
    mesh.parts = static_cast<int>(parts);
    if (!in.Get(mesh.vertices, vertices) || !in.Get(mesh.indices, indices) || !in.Get(mesh.poses, static_cast<std::size_t>(poses) * parts * 12) ||
        !in.Get(mesh.states, poses)) return false;
    return std::ranges::all_of(mesh.indices, [&](auto i) { return i < vertices; }) &&
        std::ranges::all_of(mesh.vertices, [&](const auto& v) { return v.part >= 0 && v.part < static_cast<float>(parts); });
}

const Mesh* Shape(int model) {
    static std::mutex mutex; // The game and the picture may ask from different threads.
    const std::lock_guard lock(mutex);
    static std::unordered_map<int, Mesh> meshes;
    const auto [at, added] = meshes.try_emplace(model);
    if (added && !read_mesh(model, at->second)) at->second = {};
    return at->second.vertices.empty() ? nullptr : &at->second;
}

namespace {

std::unique_ptr<Skins> unpack(hd_art::Pack& from, const Model& model) {
    auto skins = std::make_unique<Skins>();
    const std::uint64_t keys[]{model.color, model.surface, model.normal};
    for (std::size_t i = 0; i < skins->size(); ++i) {
        hd_art::Picture picture;
        if (from.Load(keys[i], picture)) (*skins)[i] = {picture.width, picture.height, std::move(picture.rgb)};
    }
    return skins;
}

// Unpacks one model after the other. It reads the file by itself.
class Unpacker {
public:
    ~Unpacker() {
        {
            const std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_one();
        if (thread_.joinable()) thread_.join();
    }
    std::unique_ptr<Skins> Take(int model) {
        const std::lock_guard lock(mutex_);
        const auto [at, added] = skins_.try_emplace(model);
        if (!added) {
            if (!at->second) return {};
            auto skins = std::move(at->second);
            skins_.erase(at);
            return skins;
        }
        waiting_.push_back(model);
        if (!thread_.joinable()) thread_ = std::thread([this] { Work(); });
        wake_.notify_one();
        return {};
    }

private:
    void Work() {
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return stop_ || !waiting_.empty(); });
            if (stop_) return;
            const int model = waiting_.front();
            waiting_.pop_front();
            lock.unlock();
            auto skins = unpack(pack_, Get(model));
            lock.lock();
            skins_[model] = std::move(skins);
        }
    }

    hd_art::Pack pack_{"models.hd"};
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<int> waiting_;
    std::unordered_map<int, std::unique_ptr<Skins>> skins_; // Empty while it is being unpacked.
    bool stop_{};
    std::thread thread_;
};

} // namespace

std::unique_ptr<Skins> TakeSkins(int model, bool wait) {
    if (wait) return unpack(pack(), Get(model));
    static Unpacker unpacker;
    return unpacker.Take(model);
}

} // namespace dk::models
