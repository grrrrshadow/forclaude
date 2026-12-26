/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file rail_sharing.cpp Tracks shared between companies: the leave, taken back, and what then (rail_sharing.h). */

#include "stdafx.h"
#include "rail_sharing.h"
#include "train.h"
#include "command_func.h"
#include "company_func.h"
#include "economy_func.h"
#include "error.h"
#include "news_func.h"
#include "road_map.h"
#include "road_func.h"
#include "signal_func.h"
#include "strings_func.h"
#include "window_func.h"
#include "pathfinder/yapf/yapf_cache.h"
#include "timer/timer.h"
#include "timer/timer_game_economy.h"

#include "table/strings.h"

#include "safeguards.h"

/** How long a train may stay on tracks whose leave was taken back: three months ("po 3 měsicich zákazu zmizí"). */
static constexpr int RAIL_SHARING_GRACE_DAYS = 91;

/** Is the tile one a train stands on with an owner of its own: a track, a station, a tunnel or bridge, a crossing? */
static bool IsOwnedTrackTile(TileIndex tile)
{
	if (!IsValidTile(tile)) return false;
	switch (GetTileType(tile)) {
		case TileType::Railway:
		case TileType::Station:
		case TileType::TunnelBridge:
			return true;
		case TileType::Road:
			return IsLevelCrossing(tile);
		default:
			return false;
	}
}

/**
 * The owner of tracks the train stands on without leave, a part of it; OWNER_NONE none.
 * @param gone a company whose tracks count as without leave whatever (it is going), INVALID_OWNER none
 */
static Owner TrainOnTracksWithoutLeave(const Train *v, Owner gone = INVALID_OWNER)
{
	for (const Train *u = v; u != nullptr; u = u->Next()) {
		if (!IsOwnedTrackTile(u->tile)) continue;
		const Owner o = GetTileOwner(u->tile);
		if (o == v->owner) continue;
		if (o == gone || !RailSharingAllows(v->owner, o)) return o;
	}
	return OWNER_NONE;
}

/** Does any part of the train stand on tracks of another company? */
static bool TrainOnOthersTracks(const Train *v)
{
	for (const Train *u = v; u != nullptr; u = u->Next()) {
		if (IsOwnedTrackTile(u->tile) && GetTileOwner(u->tile) != v->owner && GetTileOwner(u->tile) != OWNER_NONE) return true;
	}
	return false;
}

/** The trains that are more than a free wagon: those that drive. */
static bool IsDrivenTrain(const Train *v)
{
	return v->IsFrontEngine() && !v->vehstatus.Test(VehState::Crashed);
}

/**
 * The train taken off the map wherever it is, and its price paid to its owner as when sold ("majitel vlaků dostane
 * peníze za vlaky jako když se prodaj"): its path given back, the signals and crossings it held set again.
 */
static void SellTrainOffTheMap(Train *v)
{
	assert(v->Previous() == nullptr);
	Money value = 0;
	std::vector<std::pair<TileIndex, TrackBits>> held;
	for (Train *u = v; u != nullptr; u = u->Next()) {
		value += u->value;
		held.emplace_back(u->tile, u->track);
	}
	const Owner owner = v->owner;
	if (v->IsFrontEngine()) FreeTrainTrackReservation(v);
	delete v;

	SubtractMoneyFromCompany(owner, CommandCost(ExpensesType::NewVehicles, -value));
	for (const auto &[tile, track] : held) {
		if (!IsValidTile(tile)) continue;
		if (IsLevelCrossingTile(tile)) UpdateLevelCrossing(tile);
		if (!IsOwnedTrackTile(tile)) continue;
		TrackBits tracks = track;
		tracks &= TRACK_BIT_ALL;
		for (Track t : tracks) AddTrackToSignalBuffer(tile, t, GetTileOwner(tile));
		UpdateSignalsInBuffer();
	}
}

/**
 * May the train leave wagons where it stands? Not on the tracks or at the stations of another company that has not let
 * it ("jestli ta společnost muže i odpojit vagony u něj"): there they would stand in the other's way.
 */
bool RailSharingMayDetachHere(const Train *v)
{
	for (const Train *u = v; u != nullptr; u = u->Next()) {
		if (IsOwnedTrackTile(u->tile) && !RailSharingMayDetach(v->owner, GetTileOwner(u->tile))) return false;
	}
	return true;
}

/** Before the sharing is turned off: no train may be on another's tracks then, it would be shut in there. */
bool RailSharingSettingChange(int32_t &new_value)
{
	if (_game_mode == GameMode::Menu || new_value != 0 || !_settings_game.economy.rail_sharing) return true;
	for (const Train *v : Train::Iterate()) {
		if (v->Previous() != nullptr) continue;
		if (TrainOnOthersTracks(v)) {
			ShowErrorMessage(GetEncodedString(STR_CONFIG_SETTING_RAIL_SHARING_TRAINS_ON_OTHERS), {}, WarningLevel::Error);
			return false;
		}
	}
	/* The paths they hold into others' tracks given back while they can still be followed; reserved again after. */
	for (const Train *v : Train::Iterate()) {
		if (IsDrivenTrain(v)) FreeTrainTrackReservation(v);
	}
	return true;
}

/** The signals of the whole map set again: with the sharing the tracks of all are one block, without each its own. */
static void UpdateAllSignalBlocks()
{
	Owner last_owner = INVALID_OWNER;
	for (TileIndex tile{0}; tile < Map::Size(); ++tile) {
		if (IsTileType(tile, TileType::Railway) && HasSignals(tile)) {
			const Owner owner = GetTileOwner(tile);
			if (last_owner != INVALID_OWNER && !RailSharingOneSignalBlock(owner, last_owner)) UpdateSignalsInBuffer();
			last_owner = owner;
			for (Track t : GetTrackBits(tile)) {
				if (HasSignalOnTrack(tile, t)) AddTrackToSignalBuffer(tile, t, owner);
			}
		} else if (IsLevelCrossingTile(tile)) {
			UpdateLevelCrossing(tile, false);
		}
	}
	UpdateSignalsInBuffer();
}

/** After the sharing was turned on or off. */
void RailSharingSettingChanged(int32_t new_value)
{
	if (_game_mode == GameMode::Menu) return;
	YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
	UpdateAllSignalBlocks();
	if (new_value == 0) {
		for (Train *v : Train::Iterate()) {
			if (IsDrivenTrain(v) && !v->IsInDepot() && !v->vehstatus.Test(VehState::Stopped)) TryPathReserve(v, true);
		}
	}
	InvalidateWindowClassesData(WindowClass::RailSharing);
	MarkWholeScreenDirty();
}

/**
 * Let the trains of another company on the tracks of the own one, and detach wagons at its stations, or not.
 * @param flags operation to perform
 * @param other the company let or not
 * @param allowed on the tracks
 * @param detach and detaching wagons at the stations (only with allowed)
 */
CommandCost CmdSetRailSharing(DoCommandFlags flags, CompanyID other, bool allowed, bool detach)
{
	if (!_settings_game.economy.rail_sharing) return CMD_ERROR;
	Company *c = Company::GetIfValid(_current_company);
	if (c == nullptr || !Company::IsValidID(other) || other == c->index) return CMD_ERROR;
	if (!allowed) detach = false;

	if (flags.Test(DoCommandFlag::Execute)) {
		const bool was = c->rail_sharing_allowed.Test(other);
		std::vector<Train *> again;
		if (was && !allowed) {
			/* The paths its trains hold given back while they can still be followed, reserved again after: to the
			 * edge of the tracks they may on (RailSharingMayEnter()). */
			for (Train *v : Train::Iterate()) {
				if (v->owner != other || !IsDrivenTrain(v)) continue;
				FreeTrainTrackReservation(v);
				if (!v->IsInDepot() && !v->vehstatus.Test(VehState::Stopped)) again.push_back(v);
			}
			c->rail_sharing_revoked[other.base()] = TimerGameEconomy::date;
		}
		if (allowed) c->rail_sharing_revoked[other.base()] = {};
		c->rail_sharing_allowed.Set(other, allowed);
		c->rail_sharing_detach.Set(other, detach);
		YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
		for (Train *v : again) TryPathReserve(v, true);
		InvalidateWindowClassesData(WindowClass::RailSharing);
		InvalidateWindowData(WindowClass::Company, c->index);
		InvalidateWindowData(WindowClass::Company, other);
	}
	return CommandCost();
}

/**
 * A company bought or gone (ChangeOwnershipOfCompanyItems()): it lets nobody and is let by nobody any more. Trains of others
 * on its tracks are sold, the money to their owners, when the tracks go with it; when they go to the buyer, the buyer's
 * leave holds, and those it does not let have their three months from today.
 */
void RailSharingCompanyGone(Owner old_owner, Owner new_owner)
{
	for (Company *c : Company::Iterate()) {
		if (c->index == old_owner) continue;
		c->rail_sharing_allowed.Reset(old_owner);
		c->rail_sharing_detach.Reset(old_owner);
		c->rail_sharing_revoked[old_owner.base()] = {};
	}
	if (!_settings_game.economy.rail_sharing) return;

	Company *buyer = Company::GetIfValid(new_owner);
	std::vector<Train *> sell;
	for (Train *v : Train::Iterate()) {
		if (v->Previous() != nullptr || v->owner == old_owner) continue;
		if (TrainOnTracksWithoutLeave(v, old_owner) == OWNER_NONE) continue;
		if (buyer == nullptr) {
			sell.push_back(v);
		} else if (v->owner != buyer->index && !buyer->rail_sharing_allowed.Test(v->owner)) {
			buyer->rail_sharing_revoked[v->owner.base()] = TimerGameEconomy::date;
		}
	}
	for (Train *v : sell) SellTrainOffTheMap(v);
	YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
}

/** Once a month: the trains still on tracks whose leave was taken back three months ago and more are sold, the money to their owners. */
static const IntervalTimer<TimerGameEconomy> _rail_sharing_monthly({TimerGameEconomy::Trigger::Month, TimerGameEconomy::Priority::None}, [](auto)
{
	if (!_settings_game.economy.rail_sharing) return;
	std::vector<std::pair<Train *, Owner>> sell;
	for (Train *v : Train::Iterate()) {
		if (v->Previous() != nullptr || !Company::IsValidID(v->owner)) continue;
		const Owner o = TrainOnTracksWithoutLeave(v);
		if (o == OWNER_NONE) continue;
		const Company *c = Company::GetIfValid(o);
		if (c == nullptr) continue;
		const TimerGameEconomy::Date revoked = c->rail_sharing_revoked[v->owner.base()];
		if (revoked <= TimerGameEconomy::Date{} || (TimerGameEconomy::date - revoked).base() < RAIL_SHARING_GRACE_DAYS) continue;
		sell.emplace_back(v, o);
	}
	for (auto &[v, o] : sell) {
		const Owner owner = v->owner;
		const UnitID unit = v->unitnumber;
		const bool driven = v->IsFrontEngine();
		SellTrainOffTheMap(v);
		if (driven && owner == _local_company) {
			AddNewsItem(GetEncodedString(STR_NEWS_RAIL_SHARING_TRAIN_SOLD, unit, o), NewsType::Advice, NewsStyle::Small, {});
		}
	}
});

/* ---- The test: 'testsdileni' (console) ---- */

#include "console_func.h"
#include "console_type.h"
#include "engine_base.h"
#include "engine_func.h"
#include "depot_base.h"
#include "depot_map.h"
#include "station_map.h"
#include "station_base.h"
#include "order_base.h"
#include "rail_cmd.h"
#include "station_cmd.h"
#include "order_cmd.h"
#include "vehicle_cmd.h"
#include "core/backup_type.hpp"
#include "newgrf_station.h"
#include "rail_sharing_gui.h"

static CompanyID _testsdileni_b = CompanyID::Invalid();
static VehicleID _testsdileni_train = VehicleID::Invalid();
static TileIndex _testsdileni_strip = INVALID_TILE;

/**
 * 'testsdileni': two companies on one straight line, the west half the player's with its depot, the east half another's
 * with a station and a depot; the player's train ordered to the other's station and back. 'testsdileni stav' where the
 * train is and whose track it is on, 'zakaz' / 'povol' the other takes its leave back or gives it.
 */
bool ConTestRailSharing(std::span<std::string_view> argv)
{
	const std::string_view what = argv.size() > 1 ? argv[1] : std::string_view{};
	Company *b = Company::GetIfValid(_testsdileni_b);
	if (what == "stav") {
		const Train *t = Train::GetIfValid(_testsdileni_train);
		if (t == nullptr) {
			IConsolePrint(CC_DEFAULT, "testsdileni: vlak neni (prodan nebo nepostaven)");
			return true;
		}
		const int dx = IsValidTile(_testsdileni_strip) ? static_cast<int>(TileX(t->tile)) - static_cast<int>(TileX(_testsdileni_strip)) : -1;
		IConsolePrint(CC_DEFAULT, "testsdileni: vlak na x+{} (koleje firmy {}), rychlost {}, rozkaz {} cil {}, stoji {}, v depu {}", dx,
				GetTileOwner(t->tile).base(), t->cur_speed, to_underlying(t->current_order.GetType()), t->current_order.GetDestination().base(),
				t->vehstatus.Test(VehState::Stopped), t->IsInDepot());
		return true;
	}
	if (what == "zakaz" || what == "povol" || what == "odpojit") {
		if (b == nullptr) return false;
		AutoRestoreBackup cur(_current_company, b->index);
		CommandCost r = Command<Commands::SetRailSharing>::Do(DoCommandFlag::Execute, _local_company, what != "zakaz", what == "odpojit");
		IConsolePrint(CC_DEFAULT, "testsdileni: {} {}", what, r.Succeeded() ? "ok" : "selhalo");
		return true;
	}
	if (what == "okno") {
		ShowRailSharingWindow(argv.size() > 2 && argv[2] == "b" && b != nullptr ? b->index : _local_company);
		return true;
	}
	if (what == "vypni") {
		int32_t v = 0;
		const bool ok = RailSharingSettingChange(v);
		if (ok) {
			_settings_game.economy.rail_sharing = false;
			RailSharingSettingChanged(0);
		}
		IConsolePrint(CC_DEFAULT, "testsdileni: vypnuti {}", ok ? "ok" : "odmitnuto");
		return true;
	}

	/* The flattest clear run of tiles along the X axis. */
	static const uint LEN = 40;
	TileIndex strip = INVALID_TILE;
	for (uint y = 8; y < Map::SizeY() - 8 && strip == INVALID_TILE; y++) {
		uint run = 0;
		int z0 = 0;
		for (uint x = 2; x < Map::SizeX() - 2; x++) {
			TileIndex t = TileXY(x, y);
			bool ok = (IsTileType(t, TileType::Clear) || IsTileType(t, TileType::Trees)) && GetTileSlope(t) == SLOPE_FLAT;
			int z = ok ? GetTileZ(t) : -1;
			if (ok && (run == 0 || z == z0)) {
				if (run == 0) z0 = z;
				if (++run == LEN) {
					strip = TileXY(x - LEN + 1, y);
					break;
				}
			} else {
				run = 0;
			}
		}
	}
	if (strip == INVALID_TILE) {
		IConsolePrint(CC_ERROR, "testsdileni: no flat strip");
		return true;
	}
	_testsdileni_strip = strip;
	const uint x0 = TileX(strip), y0 = TileY(strip);

	extern Company *DoStartupNewCompany(bool is_ai, CompanyID company);
	b = DoStartupNewCompany(false, CompanyID::Invalid());
	if (b == nullptr) {
		IConsolePrint(CC_ERROR, "testsdileni: no second company");
		return true;
	}
	_testsdileni_b = b->index;
	b->money = 100000000;

	_settings_game.economy.rail_sharing = true;
	RailSharingSettingChanged(1);

	TileIndex depot_a = TileXY(x0, y0), depot_b = TileXY(x0 + LEN - 1, y0), st_tile = TileXY(x0 + 28, y0);
	bool ok = Command<Commands::BuildRailDepot>::Do(DoCommandFlag::Execute, depot_a, RAILTYPE_RAIL, DiagDirection::SW).Succeeded() &&
			Command<Commands::BuildRailLong>::Do(DoCommandFlag::Execute, TileXY(x0 + 19, y0), TileXY(x0 + 1, y0), RAILTYPE_RAIL, Track::X, false, true).Succeeded() &&
			Command<Commands::BuildSignal>::Do(DoCommandFlag::Execute, TileXY(x0 + 10, y0), Track::X, SignalType::Path, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, 0).Succeeded();
	{
		AutoRestoreBackup cur(_current_company, b->index);
		ok = ok && Command<Commands::BuildRailDepot>::Do(DoCommandFlag::Execute, depot_b, RAILTYPE_RAIL, DiagDirection::NE).Succeeded() &&
				Command<Commands::BuildRailLong>::Do(DoCommandFlag::Execute, TileXY(x0 + LEN - 2, y0), TileXY(x0 + 20, y0), RAILTYPE_RAIL, Track::X, false, true).Succeeded() &&
				Command<Commands::BuildRailStation>::Do(DoCommandFlag::Execute, st_tile, RAILTYPE_RAIL, Axis::X, 1, 4, STAT_CLASS_DFLT, 0, StationID::Invalid(), false).Succeeded() &&
				Command<Commands::SetRailSharing>::Do(DoCommandFlag::Execute, _local_company, true, false).Succeeded();
	}
	UpdateSignalsInBuffer();
	if (!ok) {
		IConsolePrint(CC_ERROR, "testsdileni: building failed");
		return true;
	}

	EngineID loco = EngineID::Invalid();
	for (const Engine *e : Engine::IterateType(VehicleType::Train)) {
		if (!e->company_avail.Test(_local_company) || !RailVehInfo(e->index)->railtypes.Test(RAILTYPE_RAIL)) continue;
		if (RailVehInfo(e->index)->railveh_type == RailVehicleType::Wagon) continue;
		loco = e->index;
		break;
	}
	auto [cost, veh, un1, un2, un3] = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, depot_a, loco, true, INVALID_CARGO, ClientID::Invalid);
	if (cost.Failed()) {
		IConsolePrint(CC_ERROR, "testsdileni: no train");
		return true;
	}
	_testsdileni_train = veh;
	Order there{};
	there.MakeGoToStation(GetStationIndex(st_tile));
	Order back{};
	back.MakeGoToDepot(DestinationID(GetDepotIndex(depot_a)), OrderDepotTypeFlag::PartOfOrders, OrderNonStopFlags{}, OrderDepotActionFlags{});
	CommandCost o1 = Command<Commands::InsertOrder>::Do(DoCommandFlag::Execute, veh, 0, there);
	CommandCost o2 = Command<Commands::InsertOrder>::Do(DoCommandFlag::Execute, veh, 1, back);
	Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, veh, false);
	IConsolePrint(CC_DEFAULT, "testsdileni: postaveno na ({},{}), firma B {}, vlak {}, rozkaz do cizi stanice {}, domu {}", x0, y0, b->index.base(), veh.base(),
			o1.Succeeded() ? "ok" : "odmitnut", o2.Succeeded() ? "ok" : "odmitnut");
	return true;
}
