#include "editor/me_layout.h"

#include "core/error.h"
#include "core/dk_globals.h"
#include "core/method_table.h"
#include "editor/me_minimap.h"
#include "editor/me_toggle_button.h"
#include "menus/mm_instant_desktop.h"
#include "menus/mm_instant_dropdown.h"
#include "platform/mouse.h"
#include "render/backbuf.h"
#include "render/font.h"
#include "render/graph.h"
#include "render/ui_canvas.h"
#include "render/view3d.h"
#include "render/video.h"
#include "world/map.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

namespace dk::me_layout {
namespace {

using namespace mm_instant;

constexpr int base_width = 640, base_height = 480, panel_width = 192, top_bar = 32, status_width = 172;
constexpr std::uint32_t popup_layer = 0x40000;

bool entered = false, redraw = false;
int arranged_width = base_width, arranged_height = base_height; // The frame the layers are placed for.

bool draws_with(const Layer& layer, std::uintptr_t draw) { return layer.vtable[0x20 / 4] == draw; }

void shift(Layer* layer, int dx, int dy) {
    auto& rect = layer->rect.coordinates;
    // Menu bars and other groups have no place of their own.
    if (rect.width || rect.height) {
        rect.x += dx;
        rect.y += dy;
    }
    if (draws_with(*layer, method_table::Address(DrawTIScrollDropDown))) {
        auto& box = *reinterpret_cast<DropDown*>(layer);
        for (auto* place : {&box.closed_rect, &box.open_rect}) {
            place->coordinates.x += dx;
            place->coordinates.y += dy;
        }
    } else if (draws_with(*layer, method_table::Address(DrawTIButtonTick))) {
        ShiftTIButtonTick(reinterpret_cast<TIButton*>(layer), dx, dy);
    }
    for (auto* child = layer->child; child; child = child->next) shift(child, dx, dy);
}

void resize_frame(int width, int height) {
    if (!Video_ResizeFrame(width, height)) Error_ReportAt(__FILE__, __LINE__, 4, "Could not resize the map editor to %dx%d.", width, height);
    Backbuf_SyncToVideo();
    if (map_dirty_grid && !Graph_DirtyGridResize(map_dirty_grid, std::max(FrameWidth(), ui_canvas::MapFrameWidth()),
                                                std::max(FrameHeight(), ui_canvas::MapFrameHeight())))
        Error_ReportAt(__FILE__, __LINE__, 3, "Could not resize the map editor's dirty grid.");
    Font_SetClip(0, 0, std::max(FrameWidth(), ui_canvas::MapFrameWidth()), std::max(FrameHeight(), ui_canvas::MapFrameHeight()));
    Mouse_SetBounds(0, 0, FrameWidth() - 1, FrameHeight() - 1);
    igi_interface_viewport = {0, top_bar, FrameWidth() - panel_width, FrameHeight() - top_bar};
    igi_viewport = ui_canvas::Active()
        ? GRAPH_CLIP_RECT{0, top_bar, ui_canvas::MapFrameWidth() - panel_width, ui_canvas::MapFrameHeight() - top_bar}
        : igi_interface_viewport;
    Map_SetViewportSize(igi_viewport.width, igi_viewport.height);
    if (auto* map = map_editor.map_object) {
        const auto& place = igi_interface_viewport;
        map->rect.coordinates = {place.x, place.y, place.width, place.height};
        const auto view = MapView();
        for (auto* brush : {&map_editor.base_brush, &map_editor.terrain_brush.base, &map_editor.object_brush.base,
                            &map_editor.start_brush, &map_editor.region_brush, &map_editor.path_brush.base}) {
            const auto& r = view.coordinates;
            brush->bounds = {brush->bounds.table, r.x, r.y, r.width, r.height};
        }
    }
}

// Plain metal where a larger frame leaves gaps: between the status display and
// the buttons, and below the panels.
struct Filler {
    const char* file;
    LayerRect source;
    int offset; // From the start of the gap.
    Layer* layer{};
};
constexpr int kPlateWidth = 36; // Two diamonds; the plate darkens too much across a wider piece.
auto bar_fillers = [] {
    std::array<Filler, 30> plates{};
    for (int i = 0; i < 30; ++i) plates[i] = {"panels.bmp", {584, 200, kPlateWidth, 32}, i * kPlateWidth};
    return plates;
}();
Filler panel_fillers[]{{"panels.bmp", {576, 156, 192, 140}, 0}, {"panels.bmp", {576, 156, 192, 140}, 140}, {"panels.bmp", {576, 156, 192, 140}, 280}};

template<class Action> void each_filler(Action action) {
    std::ranges::for_each(bar_fillers, action);
    std::ranges::for_each(panel_fillers, action);
}

void construct(Filler& filler) {
    String name;
    ConstructString(&name, nullptr, filler.file);
    const auto source = MakeNativeRect(filler.source);
    Bitmap bitmap{};
    ConstructBitmap(&bitmap, nullptr, &name, &source, 0);
    DestroyString(&name);
    filler.layer = static_cast<Layer*>(AllocateObject(sizeof(BitmapLayer)));
    const auto nowhere = MakeNativeRect({});
    ConstructTILayer(filler.layer, nullptr, "Filler", nullptr, &nowhere, &bitmap);
    DestroyBitmap(&bitmap, nullptr);
    filler.layer->flags &= ~0x10000U; // No tooltip.
    mm_instant_ui::object_add(reinterpret_cast<mm_instant_ui::Object*>(map_editor.root), nullptr,
                              reinterpret_cast<mm_instant_ui::Object*>(filler.layer));
}

bool is_filler(const Layer* layer) {
    const auto same = [layer](const Filler& filler) { return filler.layer == layer; };
    return std::ranges::any_of(bar_fillers, same) || std::ranges::any_of(panel_fillers, same);
}

void place(const Filler& filler, LayerRect gap, bool across) {
    auto& size = across ? gap.width : gap.height;
    auto& start = across ? gap.x : gap.y;
    start += filler.offset;
    size = std::clamp(size - filler.offset, 0, across ? filler.source.width : filler.source.height);
    filler.layer->rect.coordinates = gap;
    auto& source = reinterpret_cast<BitmapLayer*>(filler.layer)->bitmap.rect.coordinates;
    source.width = gap.width;
    source.height = gap.height;
    // An empty picture would be drawn at its full size.
    if (size) filler.layer->flags |= 0x2000U;
    else filler.layer->flags &= ~0x2000U;
}

} // namespace

void Enter() {
    entered = true;
    arranged_width = base_width;
    arranged_height = base_height;
    editor_big_map.zoom = 1;
    each_filler([](Filler& filler) { filler.layer = nullptr; });
    Video_SetEditorZoom(1);
    Video_SetDynamicGameplayMode(true);
    resize_frame(Video_OffScreenXSize(), Video_OffScreenYSize());
}

void Leave() {
    if (!entered) return;
    entered = false;
    popup_centre_x = base_width / 2;
    popup_centre_y = base_height / 2 - 20;
    Video_SetEditorZoom(0);
    Video_SetDynamicGameplayMode(false);
    map_editor.map_object = nullptr; // Already freed.
    resize_frame(base_width, base_height);
    Font_SetClip(0, 0, base_width, base_height);
}

void Arrange() {
    if (!bar_fillers[0].layer)
        each_filler(construct);
    for (const auto& filler : bar_fillers) place(filler, {status_width, 0, FrameWidth() - base_width, top_bar}, true);
    for (const auto& filler : panel_fillers)
        place(filler, {FrameWidth() - panel_width, base_height, panel_width, FrameHeight() - base_height}, false);
    const int dx = FrameWidth() - arranged_width, dy = FrameHeight() - arranged_height;
    popup_centre_x = FrameWidth() / 2;
    popup_centre_y = FrameHeight() / 2 - 20;
    if (dx || dy) {
        for (auto* layer = map_editor.root->child; layer; layer = layer->next) {
            if (layer == map_editor.map_object || layer == map_editor.status_label || is_filler(layer)) continue;
            if (layer->flags & popup_layer) shift(layer, FrameWidth() / 2 - arranged_width / 2, FrameHeight() / 2 - arranged_height / 2);
            else shift(layer, dx, 0);
        }
        if (map_editor.minimap) MeMiniMap_Shift(map_editor.minimap, dx, 0);
    }
    arranged_width = FrameWidth();
    arranged_height = FrameHeight();
}

bool FitWindow() {
    int width, height;
    if (!entered) return false;
    if (!Video_PollGameplayResize(&width, &height)) return std::exchange(redraw, false);
    redraw = false;
    resize_frame(width, height);
    Arrange();
    return true;
}

void SetZoom(int zoom) {
    Video_SetEditorZoom(zoom);
    constexpr double from_afar[]{1, 0.92, 0.84, 0.75};
    view3d::SetZoom(from_afar[std::clamp(zoom, 1, 4) - 1]);
    if (!entered || !ui_canvas::Active() || ui_canvas::Scene()) return;
    const int x = view_pixel_origin.x + igi_viewport.width / 2, y = view_pixel_origin.y + igi_viewport.height / 2;
    resize_frame(FrameWidth(), FrameHeight());
    redraw = true; // The new canvas is empty.
    Map_ScrollTo(x - igi_viewport.width / 2, y - igi_viewport.height / 2);
}

int OverviewZoom() { return ui_canvas::Active() ? 1 : editor_big_map.zoom; }

int FrameWidth() { return Video_OffScreenXSize(); }
int FrameHeight() { return Video_OffScreenYSize(); }

NativeRect MapView() { return MakeNativeRect({igi_viewport.x, igi_viewport.y, igi_viewport.width, igi_viewport.height}); }

double MapDistance(double screen) { return ui_canvas::Active() ? screen * ui_canvas::MapPixel() : screen * editor_big_map.zoom; }
double ScreenDistance(double map) { return map / MapDistance(1); }

} // namespace dk::me_layout
