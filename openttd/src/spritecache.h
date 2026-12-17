/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file spritecache.h Functions to cache sprites in memory. */

#ifndef SPRITECACHE_H
#define SPRITECACHE_H

#include "gfx_type.h"
#include "spritecache_type.h"
#include "spriteloader/spriteloader.hpp"

/** SpriteAllocator that allocates memory via a unique_ptr array. */
class UniquePtrSpriteAllocator : public SpriteAllocator {
public:
	std::unique_ptr<std::byte[]> data;
	size_t size;
protected:
	void *AllocatePtr(size_t size) override;
};

void *GetRawSprite(SpriteID sprite, SpriteType type, SpriteAllocator *allocator = nullptr, SpriteEncoder *encoder = nullptr);
bool SpriteExists(SpriteID sprite);
bool ReadRawSprite16x(SpriteID sprite, std::vector<uint32_t> &pixels, int &width, int &height, int &x_offs, int &y_offs);
ZoomLevels ReadRawSprite(SpriteID sprite, SpriteLoader::SpriteCollection &collection, bool &is_32bpp);

SpriteType GetSpriteType(SpriteID sprite);
SpriteFile *GetOriginFile(SpriteID sprite);
uint32_t GetSpriteLocalID(SpriteID sprite);
uint GetSpriteCountForFile(const std::string &filename, SpriteID begin, SpriteID end);
SpriteID GetMaxSpriteID();


const Sprite *GetSpriteAtZoom(SpriteID sprite, ZoomLevel zoom);
ZoomLevel SpriteEncodeZoomMin();

inline const Sprite *GetSprite(SpriteID sprite, SpriteType type)
{
	assert(type != SpriteType::Recolour);
	return (Sprite*)GetRawSprite(sprite, type);
}

inline const uint8_t *GetNonSprite(SpriteID sprite, SpriteType type)
{
	assert(type == SpriteType::Recolour);
	return (uint8_t*)GetRawSprite(sprite, type);
}

void GfxInitSpriteMem();
void GfxClearSpriteCache();
void GfxClearFontSpriteCache();
void IncreaseSpriteLRU();

SpriteFile &OpenCachedSpriteFile(const std::string &filename, Subdirectory subdir, bool palette_remap);
std::span<const std::unique_ptr<SpriteFile>> GetCachedSpriteFiles();

void ReadGRFSpriteOffsets(SpriteFile &file);
size_t GetGRFSpriteOffset(uint32_t id);
bool LoadNextSprite(SpriteID load_index, SpriteFile &file, uint file_sprite_id);
bool SkipSpriteData(SpriteFile &file, uint8_t type, uint16_t num);
void DupSprite(SpriteID old_spr, SpriteID new_spr);
/** SpriteCache::green_load_empty of a load layer drawn green whole, which has no empty picture to compare with. */
static constexpr SpriteID GREEN_LOAD_WHOLE = UINT32_MAX;
void SetGreenLoadSprite(SpriteID sprite, SpriteID full, SpriteID empty);
void SetGreenLayerSprite(SpriteID sprite, SpriteID layer);
bool SetTrueColourSprite(SpriteID sprite, SpriteID original, uint16_t colours);
bool SetCutoutSprite(SpriteID sprite, SpriteID stencil, SpriteID texture, int16_t x, int16_t y);
bool SetShiftedSprite(SpriteID sprite, SpriteID original, int16_t dx, int16_t dy);
SpriteID AllocateDerivedSpriteID();
std::string DescribeTrueColourSprite(SpriteID sprite);
std::string DescribeSpriteFilter(SpriteID sprite);
std::pair<uint, uint> GreenLoadPixels(SpriteID sprite);

size_t GetSpriteCacheBytesUsed();
bool GetThreeDObjectSpriteBounds(SpriteID sprite, Rect &bounds);
void PrepareThreeDObjectSprite(SpriteID sprite);
bool ThreeDObjectSpriteMade(SpriteID sprite);
std::string DescribeSpriteLevels(SpriteID sprite);

#endif /* SPRITECACHE_H */
