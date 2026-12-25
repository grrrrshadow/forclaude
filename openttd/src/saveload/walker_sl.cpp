/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file walker_sl.cpp The plants the walkers planted (WalkerPlant, walker_inventory.h), saved and loaded. */

#include "../stdafx.h"

#include "saveload.h"

#include "../walker_inventory.h"
#include "../three_d_animals.h"

#include "../safeguards.h"

static const SaveLoad _walker_plant_desc[] = {
	SLE_VAR(WalkerPlant, x, VarTypes::I32),
	SLE_VAR(WalkerPlant, y, VarTypes::I32),
	SLE_VAR(WalkerPlant, planted, VarTypes::I32),
	SLE_VAR(WalkerPlant, planted_tick, VarTypes::U64),
	SLE_VAR(WalkerPlant, owner, VarTypes::U8),
};

struct WPLTChunkHandler : ChunkHandler {
	WPLTChunkHandler() : ChunkHandler('WPLT', ChunkType::Table) {}

	void Save() const override
	{
		SlTableHeader(_walker_plant_desc);
		int index = 0;
		for (WalkerPlant &p : _walker_plants) {
			SlSetArrayIndex(index++);
			SlObject(&p, _walker_plant_desc);
		}
	}

	void Load() const override
	{
		const std::vector<SaveLoad> slt = SlTableHeader(_walker_plant_desc);
		_walker_plants.clear();
		while (SlIterateArray() != -1) {
			WalkerPlant &p = _walker_plants.emplace_back();
			SlObject(&p, slt);
		}
	}
};

static const SaveLoad _walker_tent_desc[] = {
	SLE_VAR(WalkerTent, tile, VarTypes::U32),
	SLE_VAR(WalkerTent, facing, VarTypes::U16),
	SLE_VAR(WalkerTent, item, VarTypes::U8),
	SLE_VAR(WalkerTent, colour, VarTypes::U8),
	SLE_VAR(WalkerTent, owner, VarTypes::U8),
};

/** The walkers' pitched tents (WalkerTent). */
struct WTNTChunkHandler : ChunkHandler {
	WTNTChunkHandler() : ChunkHandler('WTNT', ChunkType::Table) {}

	void Save() const override
	{
		SlTableHeader(_walker_tent_desc);
		int index = 0;
		for (WalkerTent &t : _walker_tents) {
			SlSetArrayIndex(index++);
			SlObject(&t, _walker_tent_desc);
		}
	}

	void Load() const override
	{
		const std::vector<SaveLoad> slt = SlTableHeader(_walker_tent_desc);
		_walker_tents.clear();
		while (SlIterateArray() != -1) {
			WalkerTent &t = _walker_tents.emplace_back();
			SlObject(&t, slt);
		}
	}
};

/** A mushroom picked, as saved (ThreeDMushroomsPicked()). */
struct PickedMushroom {
	uint64_t key = 0;  ///< which (three_d_animals.cpp MushroomAt::key)
	uint64_t tick = 0; ///< when it was picked, TimerGameTick::counter
};

static const SaveLoad _picked_mushroom_desc[] = {
	SLE_VAR(PickedMushroom, key, VarTypes::U64),
	SLE_VAR(PickedMushroom, tick, VarTypes::U64),
};

/**
 * The mushrooms picked (the player, 25. 12.: "houby stav hry"): a client joining a network game gets them with the
 * map, so that the ones picked are gone for it too. A game saved before has none.
 */
struct WMSHChunkHandler : ChunkHandler {
	WMSHChunkHandler() : ChunkHandler('WMSH', ChunkType::Table) {}

	void Save() const override
	{
		SlTableHeader(_picked_mushroom_desc);
		int index = 0;
		for (const auto &[key, tick] : ThreeDMushroomsPicked()) {
			PickedMushroom m{key, tick};
			SlSetArrayIndex(index++);
			SlObject(&m, _picked_mushroom_desc);
		}
	}

	void Load() const override
	{
		const std::vector<SaveLoad> slt = SlTableHeader(_picked_mushroom_desc);
		std::map<uint64_t, uint64_t> &picked = ThreeDMushroomsPicked();
		picked.clear();
		while (SlIterateArray() != -1) {
			PickedMushroom m;
			SlObject(&m, slt);
			picked[m.key] = m.tick;
		}
	}
};

static const WPLTChunkHandler WPLT;
static const WTNTChunkHandler WTNT;
static const WMSHChunkHandler WMSH;
static const ChunkHandlerRef walker_chunk_handlers[] = {
	WPLT,
	WTNT,
	WMSH,
};

extern const ChunkHandlerTable _walker_chunk_handlers(walker_chunk_handlers);
