/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file spritecache_internal.h Internal functions to cache sprites in memory. */

#ifndef SPRITECACHE_INTERNAL_H
#define SPRITECACHE_INTERNAL_H

#include "core/math_func.hpp"
#include "gfx_type.h"
#include "spritecache_type.h"
#include "spriteloader/sprite_file_type.hpp"

#include "table/sprites.h"

/* These declarations are internal to spritecache but need to be exposed for unit-tests. */

struct SpriteCache {
	std::unique_ptr<std::byte[]> ptr;
	size_t file_pos = 0;
	SpriteFile *file = nullptr; ///< The file the sprite in this entry can be found in.
	uint32_t length; ///< Length of sprite data.
	uint32_t id = 0;
	uint32_t lru = 0;
	SpriteType type = SpriteType::Invalid; ///< In some cases a single sprite is misused by two NewGRFs. Once as real sprite and once as recolour sprite. If the recolour sprite gets into the cache it might be drawn as real sprite which causes enormous trouble.
	bool warned = false; ///< True iff the user has been warned about incorrect use of this sprite
	SpriteCacheCtrlFlags control_flags{}; ///< Control flags, see SpriteCacheCtrlFlags
	SpriteID green_load_empty = 0; ///< For a loaded vehicle drawn with a green load (SetGreenLoadSprite()): the same vehicle empty, whose difference from this one is the load; GREEN_LOAD_WHOLE for a set's load layer drawn green whole (SetGreenLayerSprite()).
	uint16_t true_colours = 0; ///< For a vehicle drawn in the colours of its set (SetTrueColourSprite()): the colours, a set of true_colour.h; 0 for a picture as it is.
	SpriteID cutout_texture = 0; ///< For a load cut out of a texture by this sprite as the stencil (SetCutoutSprite()): the texture; 0 for a picture as it is.
	int16_t cutout_x = 0; ///< Where in the texture the cut starts, in pixels of the normal zoom.
	int16_t cutout_y = 0; ///< And down.
	int16_t shift_x = 0; ///< For a picture its set moved (SetShiftedSprite()): how far to the right, in sixteenths of a pixel of the normal zoom; 0 for a picture where it is.
	int16_t shift_y = 0; ///< And down.
	uint32_t object_sprite = 0; ///< For a vehicle drawn from a 3D object (SetThreeDVehicleObjectSprite()): its request in three_d_vehicle_object.cpp, from 1; 0 for a sprite of a file.
	bool dropped = false; ///< Thrown out of the full sprite memory (DeleteEntriesFromSpriteCache()) and not loaded since: the diary counts it when it is loaded again.
	ZoomLevel levels_from = ZoomLevel::Min; ///< The finest zoom level its pixels were made for (GetSpriteAtZoom()): a sprite of a set without the finer levels is not doubled up past the zoom it was drawn at; ZoomLevel::Min when every level the game draws is there.
	uint16_t load_tenths = 0; ///< How long it took to read the last time it was read (GetRawSprite()), tenths of a millisecond: one dear to read again not let go of for its age while there is room (IncreaseSpriteLRU()).

	void ClearSpriteData();
};

inline bool IsMapgenSpriteID(SpriteID sprite)
{
	return IsInsideMM(sprite, SPR_MAPGEN_BEGIN, SPR_MAPGEN_END);
}

SpriteCache *AllocateSpriteCache(uint index);

#endif /* SPRITECACHE_INTERNAL_H */
