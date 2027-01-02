/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */


/** @file planets.cpp The planets' strip beyond the main area (planets.h). */

#include "stdafx.h"
#include "planets.h"
#include "map_func.h"
#include "settings_type.h"
#include "clear_map.h"
#include "void_map.h"
#include "debug.h"

#include "tile_map.h"
#include "water_map.h"

#include "safeguards.h"

static void MakePlanetSquares();

/**
 * How many rows along Y the main area has: all of the map in a game without the strip.
 * @return the rows of the main area
 */
uint MainAreaRows()
{
	const uint rows = _settings_game.game_creation.main_map_y;
	return rows == 0 || rows > Map::SizeY() ? Map::SizeY() : rows;
}

/**
 * Has this game the planets' strip?
 * @return whether the map is longer than its main area
 */
bool HasPlanetStrip()
{
	return MainAreaRows() < Map::SizeY();
}

/**
 * The square of a planet in the strip: side by side along X from the west edge, as many as the width takes, the next
 * row of squares below.
 * @param slot the square's number, 0 .. PLANET_SLOTS - 1
 * @return its tiles, the void ring included; empty when the game has no strip
 */
TileArea PlanetArea(uint slot)
{
	if (!HasPlanetStrip() || slot >= PLANET_SLOTS) return TileArea(TileIndex{0}, 0, 0);
	const uint per_row = std::max(1U, Map::SizeX() / PLANET_SIDE);
	const uint x = (slot % per_row) * PLANET_SIDE;
	const uint y = MainAreaRows() + (slot / per_row) * PLANET_SIDE;
	if (x + PLANET_SIDE > Map::SizeX() || y + PLANET_SIDE > Map::SizeY()) return TileArea(TileIndex{0}, 0, 0);
	return TileArea(TileXY(x, y), PLANET_SIDE, PLANET_SIDE);
}

/**
 * On which planet is the tile?
 * @param tile the tile
 * @return Planet::Earth in the main area (and in the void of the strip), else the planet of the square it is in
 */
Planet PlanetOfTile(TileIndex tile)
{
	if (TileY(tile) < MainAreaRows()) return Planet::Earth;
	for (uint slot = 0; slot < PLANET_SLOTS; slot++) {
		if (PlanetArea(slot).Contains(tile)) return static_cast<Planet>(slot);
	}
	return Planet::Earth;
}

/** How many rows of squares the strip needs at the map's width. */
static uint SquareRows()
{
	const uint per_row = std::max(1U, Map::SizeX() / PLANET_SIDE);
	return (PLANET_SLOTS + per_row - 1) / per_row;
}

/** The map's length along Y once the strip is added, or 0 when it would be longer than a map can be. */
static uint GrownSizeY()
{
	uint size_y = Map::SizeY();
	while (size_y < Map::SizeY() + SquareRows() * PLANET_SIDE) size_y *= 2;
	return size_y > MAX_MAP_SIZE ? 0 : size_y;
}

/**
 * A map already as long as a map can be (4096) gets the strip cut off its own south end instead (the player 2. 1.: "mapa
 * 4096, useknem pruh 128 pro mars a planety"): called once the land is made and before the towns, industries and trees,
 * so that nothing is put there; the squares come after them (AddPlanetStrip). The land before the cut is let down to the height 0 at the cut, a height a tile, as at
 * the map's edge; what is lowered becomes bare land (a river or a lake there would be left on a slope).
 */
void CutPlanetStrip()
{
	_settings_game.game_creation.main_map_y = 0;
	if (Map::SizeX() < PLANET_SIDE || GrownSizeY() != 0) return;   // the strip is added after (AddPlanetStrip)
	const uint main_rows = Map::SizeY() - SquareRows() * PLANET_SIDE;
	_settings_game.game_creation.main_map_y = main_rows;   // before the void: SetTileType allows it there then
	for (uint y = main_rows - 1; y < Map::SizeY(); y++) {
		for (uint x = 0; x < Map::SizeX(); x++) MakeVoid(TileXY(x, y));
	}
	for (uint k = 1; k <= MAX_TILE_HEIGHT + 1 && k < main_rows; k++) {
		const uint y = main_rows - 1 - k;
		for (uint x = 0; x < Map::SizeX(); x++) {
			TileIndex t = TileXY(x, y);
			if (TileHeight(t) <= k - 1) continue;
			SetTileHeight(t, k - 1);
			if (!IsTileType(t, TileType::Void)) MakeClear(t, ClearGround::Grass, 3);
		}
	}
	/* A tile's slope is also of its neighbours' heights: water left on a slope by the lowering (a shore that is no more
	 * a shore's slope, a river) becomes bare land, in the band and the row before it. */
	for (uint k = 0; k <= MAX_TILE_HEIGHT + 3 && k < main_rows; k++) {
		const uint y = main_rows - 1 - k;
		for (uint x = 0; x < Map::SizeX(); x++) {
			TileIndex t = TileXY(x, y);
			if (!IsTileType(t, TileType::Water)) continue;
			if (GetTileSlope(t) != SLOPE_FLAT) {
				MakeClear(t, ClearGround::Grass, 3);
			} else if (IsCoastTile(t)) {
				/* A shore let down flat: the sea at the height 0, else bare land. */
				if (TileHeight(t) == 0) { MakeSea(t); } else { MakeClear(t, ClearGround::Grass, 3); }
			}
		}
	}
	Debug(map, 1, "Planets: strip cut off the map, main area {}x{}", Map::SizeX(), main_rows);
}

/**
 * Make the map longer by the planets' strip, once the main area is generated (genworld.cpp, a new game only); a map
 * that had it cut off (CutPlanetStrip) keeps that.
 */
void AddPlanetStrip()
{
	if (Map::SizeX() < PLANET_SIDE) return;
	if (HasPlanetStrip()) {
		/* Cut off the map before the towns (CutPlanetStrip): the squares now, after the towns, industries and trees. */
		MakePlanetSquares();
		return;
	}
	const uint main_rows = Map::SizeY();
	const uint size_y = GrownSizeY();
	if (size_y == 0) return;

	Map::GrowY(size_y);
	_settings_game.game_creation.main_map_y = main_rows;
	for (uint y = main_rows; y < size_y; y++) {
		for (uint x = 0; x < Map::SizeX(); x++) MakeVoid(TileXY(x, y));
	}
	MakePlanetSquares();
	Debug(map, 1, "Planets: main area {}x{}, strip to {} rows, {} squares", Map::SizeX(), main_rows, size_y, PLANET_SLOTS);
}

/** The squares in the strip: flat bare land inside their void ring (the planet's own ground comes later). */
static void MakePlanetSquares()
{
	for (uint slot = 0; slot < PLANET_SLOTS; slot++) {
		TileArea a = PlanetArea(slot);
		if (a.w == 0) continue;
		const uint x0 = TileX(a.tile), y0 = TileY(a.tile);
		for (uint y = y0 + 1; y < y0 + a.h - 1; y++) {
			for (uint x = x0 + 1; x < x0 + a.w - 1; x++) {
				TileIndex t = TileXY(x, y);
				/* The corners of the tiles on the ring stay at 0, so the land's edge slopes down to the void. */
				const bool edge = x == x0 + 1 || y == y0 + 1;
				SetTileHeight(t, edge ? 0 : 1);
				MakeClear(t, ClearGround::Grass, 0);   // bare earth; the planet's own ground comes with its drawing
			}
		}
	}
}
