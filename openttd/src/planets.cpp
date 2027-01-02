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
#include "mars_houses.h"
#include "tile_type.h"
#include "core/math_func.hpp"

#include "tile_map.h"
#include "water_map.h"

#include "safeguards.h"

static void MakePlanetSquares();
static void PlanetTowns();

/** The planet this player looks at (not of the game state, each player's own): the main view shows only it, the rest is
 * dark (the player 2. 1.: "bude na marsu tak bude zatmavene vypnute kreslení hlavni herni plochy. bude na hlavni herni
 * ploše tak zatmavime mars"). It follows where the main view is sent (ShowPlanetOfPoint). */
Planet _shown_planet = Planet::Earth;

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

/**
 * Will the map being generated get the strip (CutPlanetStrip(), AddPlanetStrip())? Asked before it is there: the towns
 * of the planets are then not put on the main area.
 * @return whether it gets it
 */
bool PlanetStripComing()
{
	return HasPlanetStrip() || Map::SizeX() >= PLANET_SIDE;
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
	_shown_planet = Planet::Earth;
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
 * Is the tile on the planet this player looks at? Every tile is, in a game without the strip.
 * @param tile the tile
 * @return whether it is drawn as it is (else dark, as the void)
 */
bool IsTileShown(TileIndex tile)
{
	if (!HasPlanetStrip()) return true;
	return PlanetOfTile(tile) == _shown_planet;
}

/**
 * The main view is sent to a point of the world (ScrollWindowTo(): a vehicle followed there, a click in a list, the
 * map): the planet there is the one shown from now on. The void of the strip leaves it as it was.
 * @param x world x, pixels
 * @param y world y, pixels
 */
void ShowPlanetOfPoint(int x, int y)
{
	if (!HasPlanetStrip()) return;
	const int tx = x / static_cast<int>(TILE_SIZE), ty = y / static_cast<int>(TILE_SIZE);
	if (tx < 0 || ty < 0 || tx >= static_cast<int>(Map::SizeX()) || ty >= static_cast<int>(Map::SizeY())) return;
	if (ty < static_cast<int>(MainAreaRows())) { _shown_planet = Planet::Earth; return; }
	for (uint slot = 0; slot < PLANET_SLOTS; slot++) {
		if (PlanetArea(slot).Contains(TileXY(tx, ty))) { _shown_planet = static_cast<Planet>(slot); return; }
	}
}

/**
 * Keep a point of the world (the ground under the middle of the main view) on the planet shown.
 * @param[in,out] x world x, pixels
 * @param[in,out] y world y, pixels
 * @param margin how far past the planet's edges it may go, pixels
 */
void ClampToShownPlanet(int &x, int &y, int margin)
{
	if (!HasPlanetStrip()) return;
	int x0 = 0, y0 = 0, x1 = Map::SizeX() * TILE_SIZE, y1 = MainAreaRows() * TILE_SIZE;
	if (_shown_planet != Planet::Earth) {
		TileArea a = PlanetArea(to_underlying(_shown_planet));
		if (a.w == 0) { _shown_planet = Planet::Earth; return ClampToShownPlanet(x, y, margin); }
		x0 = TileX(a.tile) * TILE_SIZE; y0 = TileY(a.tile) * TILE_SIZE;
		x1 = x0 + a.w * TILE_SIZE; y1 = y0 + a.h * TILE_SIZE;
	}
	x = Clamp(x, x0 - margin, x1 + margin);
	y = Clamp(y, y0 - margin, y1 + margin);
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
		PlanetTowns();
		return;
	}
	const uint main_rows = Map::SizeY();
	const uint size_y = GrownSizeY();
	if (size_y == 0) return;

	Map::GrowY(size_y);
	/* What the economy scales by the map's size was set up for the map before it grew (StartupEconomy() comes first
	 * in GenerateWorld()); a game loaded from the save sets it up for the grown map (economy_sl.cpp), so the server of
	 * a new game changed the industries' production at another pace than every player who joined it: a desync within
	 * seconds (2. 1. 2027). */
	extern void StartupIndustryDailyChanges(bool init_counter);
	StartupIndustryDailyChanges(false);
	_settings_game.game_creation.main_map_y = main_rows;
	_shown_planet = Planet::Earth;
	for (uint y = main_rows; y < size_y; y++) {
		for (uint x = 0; x < Map::SizeX(); x++) MakeVoid(TileXY(x, y));
	}
	MakePlanetSquares();
	PlanetTowns();
	Debug(map, 1, "Planets: main area {}x{}, strip to {} rows, {} squares", Map::SizeX(), main_rows, size_y, PLANET_SLOTS);
}

/** The towns of the planets: economy.mars_towns Mars towns on Mars. */
static void PlanetTowns()
{
	extern uint GeneratePlanetTowns(TileArea area, uint32_t house_set, uint count);
	const uint made = GeneratePlanetTowns(PlanetArea(to_underlying(Planet::Mars)), MARS_HOUSES_GRFID, _settings_game.economy.mars_towns);
	Debug(map, 1, "Planets: {} Mars towns on Mars", made);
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
