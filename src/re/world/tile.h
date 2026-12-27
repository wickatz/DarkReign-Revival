#pragma once

#include "core/dk_structs.h"

namespace dk {

void Tile_SetPackClass(const std::int32_t* pack_class);
void Tile_TextureMipmap(std::uint8_t* output, const std::uint8_t* input, unsigned level);
void Tile_MaskMipmap(std::uint8_t* output, const std::uint8_t* input, unsigned level);
void Tile_SetupMipmaps();
std::int32_t Tile_Init(const char* filename);
void Tile_Done();
std::uint32_t Tile_Pixmap(TILE_BITMAP* bitmap, std::uint32_t mip, std::uint32_t id);

// What a tile is made of: one 24x24 texture, or four and their weights, one after another.
struct TILE_LAYERS {
    const std::uint8_t* textures[4];
    const std::uint8_t* weights; // Null for a single texture.
};
void Tile_Layers(std::uint32_t id, TILE_LAYERS* layers);

std::uint32_t Tile_AvgColor(std::uint32_t id);
std::int32_t Tile_AnimationDelay();
std::int32_t Tile_AnimationsOnScreen();
std::int32_t Tile_NrTiles();
std::int32_t Tile_Get(std::int32_t id);
std::int32_t Tile_Id(std::int32_t tile);
const std::uint8_t* Tile_MaskPixmap(std::int32_t level);

} // namespace dk
