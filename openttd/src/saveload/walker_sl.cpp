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

static const SaveLoad _club_lights_desc[] = {
	SLE_VAR(ClubLights, cell, VarTypes::U32),
	SLE_VAR(ClubLights, mode, VarTypes::U8),
};

/** The lights of the pubs' clubs switched (ClubLights); a game saved before has none, all at night only. */
struct WCLBChunkHandler : ChunkHandler {
	WCLBChunkHandler() : ChunkHandler('WCLB', ChunkType::Table) {}

	void Save() const override
	{
		SlTableHeader(_club_lights_desc);
		int index = 0;
		for (ClubLights &l : _club_lights) {
			SlSetArrayIndex(index++);
			SlObject(&l, _club_lights_desc);
		}
	}

	void Load() const override
	{
		const std::vector<SaveLoad> slt = SlTableHeader(_club_lights_desc);
		_club_lights.clear();
		while (SlIterateArray() != -1) {
			ClubLights &l = _club_lights.emplace_back();
			SlObject(&l, slt);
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

static std::vector<uint16_t> _player_walker_items_sl;

static const SaveLoad _player_walker_desc[] = {
	SLE_SSTR(PlayerWalker, name, VarTypes::STR),
	SLE_VAR(PlayerWalker, company, VarTypes::U8),
	SLE_VAR(PlayerWalker, client, VarTypes::U32),
	SLEG_VECTOR("walker_items", _player_walker_items_sl, VarTypes::U16),
	SLE_VAR(PlayerWalker, walker_health, VarTypes::U8),
	SLE_SSTR(PlayerWalker, walker_pet, VarTypes::STR),
	SLE_VAR(PlayerWalker, walker_nurse_until, VarTypes::I32),
	SLE_ARR(PlayerWalker, walker_quick, VarTypes::U8, WALKER_QUICK_KEYS),
	SLE_CONDVAR(PlayerWalker, walker_figure, VarTypes::U8, SaveLoadVersion::WalkerFigure, SaveLoadVersion::MaxVersion),
};

/**
 * The players' own walkers (PlayerWalker): a client joining a network game gets them with the map, who plays which
 * too; a game loaded anew forgets who played them (ForgetWalkerClients()), its players take theirs again by their
 * names. A game saved before has none: the first player of a company gets its company's walker.
 */
struct WPLRChunkHandler : ChunkHandler {
	WPLRChunkHandler() : ChunkHandler('WPLR', ChunkType::Table) {}

	void Save() const override
	{
		SlTableHeader(_player_walker_desc);
		int index = 0;
		for (PlayerWalker &w : _player_walkers) {
			_player_walker_items_sl.assign(w.walker_items.begin(), w.walker_items.end());
			SlSetArrayIndex(index++);
			SlObject(&w, _player_walker_desc);
		}
		_player_walker_items_sl.clear();
	}

	void Load() const override
	{
		const std::vector<SaveLoad> slt = SlTableHeader(_player_walker_desc);
		_player_walkers.clear();
		while (SlIterateArray() != -1) {
			PlayerWalker &w = _player_walkers.emplace_back();
			_player_walker_items_sl.clear();
			SlObject(&w, slt);
			/* The places saved; those it had not yet, as a new walker has them (WalkerStartItems()). */
			std::copy_n(_player_walker_items_sl.begin(), std::min(_player_walker_items_sl.size(), w.walker_items.size()), w.walker_items.begin());
			/* A game from before the fists: the walker has them as a new one (WalkerStartItems()). */
			if (IsSavegameVersionBefore(SaveLoadVersion::WalkerFists)) w.walker_items[to_underlying(WalkerItem::Fists)] = 1;
			/* And from before the robot photographer: it has one too. */
			if (IsSavegameVersionBefore(SaveLoadVersion::WalkerRobot)) w.walker_items[to_underlying(WalkerItem::Robot)] = 1;
		}
		_player_walker_items_sl.clear();
		ForgetWalkerClients();
	}
};

static const SaveLoad _player_grave_desc[] = {
	SLE_SSTR(PlayerGrave, name, VarTypes::STR),
	SLE_VAR(PlayerGrave, company, VarTypes::U8),
	SLE_VAR(PlayerGrave, x, VarTypes::I32),
	SLE_VAR(PlayerGrave, y, VarTypes::I32),
	SLE_VAR(PlayerGrave, date, VarTypes::I32),
};

/** The graves of the players' walkers that died (PlayerGrave); a game saved before has none. */
struct WGRVChunkHandler : ChunkHandler {
	WGRVChunkHandler() : ChunkHandler('WGRV', ChunkType::Table) {}

	void Save() const override
	{
		SlTableHeader(_player_grave_desc);
		int index = 0;
		for (PlayerGrave &g : _player_graves) {
			SlSetArrayIndex(index++);
			SlObject(&g, _player_grave_desc);
		}
	}

	void Load() const override
	{
		const std::vector<SaveLoad> slt = SlTableHeader(_player_grave_desc);
		_player_graves.clear();
		while (SlIterateArray() != -1) SlObject(&_player_graves.emplace_back(), slt);
	}
};

static const SaveLoad _walker_kots_desc[] = {
	SLE_ARR(WalkerKots, killed, VarTypes::U16, MAX_COMPANIES),
};

/** KOTS (WalkerKots): a row of each company, how many of each it killed; a game saved before has none. */
struct WKOTChunkHandler : ChunkHandler {
	WKOTChunkHandler() : ChunkHandler('WKOT', ChunkType::Table) {}

	void Save() const override
	{
		SlTableHeader(_walker_kots_desc);
		for (int i = 0; i < MAX_COMPANIES; i++) {
			SlSetArrayIndex(i);
			SlObject(&_walker_kots[i], _walker_kots_desc);
		}
	}

	void Load() const override
	{
		const std::vector<SaveLoad> slt = SlTableHeader(_walker_kots_desc);
		_walker_kots = {};
		int index;
		while ((index = SlIterateArray()) != -1) {
			WalkerKots k;
			SlObject(&k, slt);
			if (index < MAX_COMPANIES) _walker_kots[index] = k;
		}
	}
};

static const SaveLoad _walker_meeting_desc[] = {
	SLE_VAR(WalkerMeeting, a, VarTypes::U32),
	SLE_VAR(WalkerMeeting, b, VarTypes::U32),
	SLE_VAR(WalkerMeeting, choice_a, VarTypes::U8),
	SLE_VAR(WalkerMeeting, choice_b, VarTypes::U8),
	SLE_VAR(WalkerMeeting, duel, VarTypes::BOOL),
	SLE_CONDVAR(WalkerMeeting, stake_a, VarTypes::U32, SaveLoadVersion::WalkerDuelStake, SaveLoadVersion::MaxVersion),
	SLE_CONDVAR(WalkerMeeting, stake_b, VarTypes::U32, SaveLoadVersion::WalkerDuelStake, SaveLoadVersion::MaxVersion),
};

/** The offers of walkers that met and the duels agreed (WalkerMeeting), for a client joining; a game saved before has none. */
struct WMETChunkHandler : ChunkHandler {
	WMETChunkHandler() : ChunkHandler('WMET', ChunkType::Table) {}

	void Save() const override
	{
		SlTableHeader(_walker_meeting_desc);
		int index = 0;
		for (WalkerMeeting &m : _walker_meetings) {
			SlSetArrayIndex(index++);
			SlObject(&m, _walker_meeting_desc);
		}
	}

	void Load() const override
	{
		const std::vector<SaveLoad> slt = SlTableHeader(_walker_meeting_desc);
		_walker_meetings.clear();
		while (SlIterateArray() != -1) SlObject(&_walker_meetings.emplace_back(), slt);
		ForgetWalkerClients(); // of the clients of another game (WPLR may be loaded before or after)
	}
};

static const WGRVChunkHandler WGRV;
static const WMETChunkHandler WMET;
static const WKOTChunkHandler WKOT;
static const WPLRChunkHandler WPLR;
static const WPLTChunkHandler WPLT;
static const WTNTChunkHandler WTNT;
static const WMSHChunkHandler WMSH;
static const WCLBChunkHandler WCLB;
static const ChunkHandlerRef walker_chunk_handlers[] = {
	WPLT,
	WTNT,
	WMSH,
	WPLR,
	WGRV,
	WKOT,
	WMET,
	WCLB,
};

extern const ChunkHandlerTable _walker_chunk_handlers(walker_chunk_handlers);
