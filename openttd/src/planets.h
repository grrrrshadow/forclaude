/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */


/** @file planets.h The planets' strip: squares of the map beyond the main area, reached only through space.
 *
 * The player (2. 1.): "ten čtvereček 128x 128 marsu musi byt součast plochy , bude synchronizovany, bude se tam litat do
 * stanice nakladat. normalni herni plocha. jen ji umistime jinam/ skryjem ... hlavni plocha bude kolik zvoli hrač a
 * vygeneruje se větší o tolik kolik potřebujem, navic bude pruh 128 a zbytek pruhu zustane ladem nevyužity. když da hrač
 * svou mapu 128 x128 tak bude několik pruhu pro každou planetu."
 *
 * The map the player chose is generated as it always was; then it is made longer along Y (Map::GrowY, so no tile moves)
 * by as many rows as PLANET_SLOTS squares of PLANET_SIDE need at its width, rounded up to the power of 2 the map wants.
 * The new rows are void, except the squares: a square is ordinary land of the same game (synchronised, saved, built on)
 * with a void ring about it, so nothing drives off it. game_creation.main_map_y keeps how long the main area is. */

#ifndef PLANETS_H
#define PLANETS_H

#include "tilearea_type.h"

static constexpr uint PLANET_SIDE = 128; ///< A planet's square, tiles along each side, its void ring included.
static constexpr uint PLANET_SLOTS = 4; ///< How many squares the strip has room for: Mars first, more planets later.

/** The planets, by their square in the strip. */
enum class Planet : uint8_t {
	Earth = 0xFF, ///< The main area (not a square).
	Mars = 0, ///< The first square.
};

uint MainAreaRows();
bool HasPlanetStrip();
TileArea PlanetArea(uint slot);
Planet PlanetOfTile(TileIndex tile);
extern Planet _shown_planet;
bool IsTileShown(TileIndex tile);
void ShowPlanetOfPoint(int x, int y);
void ClampToShownPlanet(int &x, int &y, int margin);
bool PlanetStripComing();
void CutPlanetStrip();
void AddPlanetStrip();

#endif /* PLANETS_H */
