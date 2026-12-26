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

Owner _rail_sharing_depot_owner = INVALID_OWNER;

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
 * Is the vehicle in the tow of the track owner with a foreign train it was called for (or on the way to it)? Such a tow
 * may anywhere.
 */
bool RailSharingTowIgnoresLeave(const Vehicle *v)
{
	if (v == nullptr || v->type != VehicleType::Train) return false;
	const Train *head = Train::From(v)->First();
	if (!head->IsFrontEngine() || !head->vehicle_flags.Test(VehicleFlag::RescueEngine)) return false;
	const Train *t = Train::GetIfValid(head->rescue_target);
	return t != nullptr && t->foreign_tow_by == head->owner;
}

/** Are the two a tow and the foreign train or rake it was called for: the one coupling of another's ever allowed. */
bool RailSharingTowPair(const Train *a, const Train *b)
{
	for (int i = 0; i < 2; i++) {
		if (a->vehicle_flags.Test(VehicleFlag::RescueEngine) && a->rescue_target == b->index && b->foreign_tow_by == a->owner) return true;
		std::swap(a, b);
	}
	return false;
}

/**
 * May the company call its tow for the foreign train or rake standing on its tracks? Standing ("pohybujici vlaky
 * neodtahnem"), on its tracks, without its leave: a train not let on them, wagons not let be left there.
 */
bool RailSharingForeignTowPossible(const Train *head, Owner by)
{
	if (!_settings_game.economy.rail_sharing || head == nullptr || head->First() != head) return false;
	if (!Company::IsValidID(by) || head->owner == by || !Company::IsValidID(head->owner)) return false;
	if (head->vehstatus.Test(VehState::Crashed) || head->vehicle_flags.Test(VehicleFlag::RescueEngine)) return false;
	if (head->IsFreeWagon()) {
		if (RailSharingMayDetach(head->owner, by)) return false;
	} else {
		if (!head->IsFrontEngine() || head->cur_speed != 0 || RailSharingAllows(head->owner, by)) return false;
	}
	bool on = false;
	for (const Train *u = head; u != nullptr; u = u->Next()) {
		if (u->track == Track::Depot) return false;
		if (IsOwnedTrackTile(u->tile) && GetTileOwner(u->tile) == by) on = true;
	}
	return on;
}

/**
 * The track owner calls its tow for a foreign train or rake standing on its tracks, or calls it off.
 * @param flags operation to perform
 * @param veh_id a vehicle of it
 * @param call call or call off
 */
CommandCost CmdSetForeignTow(DoCommandFlags flags, VehicleID veh_id, bool call)
{
	Train *v = Train::GetIfValid(veh_id);
	if (v == nullptr) return CMD_ERROR;
	Train *head = v->First();
	if (call) {
		if (!RailSharingForeignTowPossible(head, _current_company)) return CMD_ERROR;
	} else {
		if (head->foreign_tow_by != _current_company) return CMD_ERROR;
		/* A tow already coming or with it in hand brings it in. */
		if (Train::IsValidID(head->couple_claim)) return CMD_ERROR;
	}
	if (flags.Test(DoCommandFlag::Execute)) {
		head->foreign_tow_by = call ? _current_company : INVALID_OWNER;
		InvalidateWindowData(WindowClass::VehicleView, head->index);
	}
	return CommandCost();
}

/**
 * The foreign train or rake its tow was called for, brought into a depot and split off it: in a depot of its owner it is
 * left there, standing ("tam je odpojí"); in any other it is sold, the money to its owner.
 */
void RailSharingPutDownTowed(Train *casualty, TileIndex depot)
{
	casualty->foreign_tow_by = INVALID_OWNER;
	casualty->rescue_deadline = {};
	casualty->couple_claim = VehicleID::Invalid();
	casualty->current_order.Free();
	casualty->SetDestTile(INVALID_TILE);
	casualty->vehstatus.Set(VehState::Stopped);
	casualty->cur_speed = 0;
	casualty->subspeed = 0;
	if (casualty->IsFrontEngine()) casualty->ConsistChanged(CCF_ARRANGE);
	if (GetTileOwner(depot) == casualty->owner) {
		InvalidateWindowData(WindowClass::VehicleView, casualty->index);
		SetWindowDirty(WindowClass::VehicleDepot, depot);
		return;
	}
	SellTrainOffTheMap(casualty);
	SetWindowDirty(WindowClass::VehicleDepot, depot);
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
		if (!IsDrivenTrain(v)) continue;
		FreeTrainTrackReservation(v);
		v->ReserveTrackUnderConsist();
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
				/* The ground under it stays its own: freed, a standing train's platform read as empty and another
				 * booked its way through it. */
				v->ReserveTrackUnderConsist();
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
	for (Train *v : Train::Iterate()) {
		if (v->foreign_tow_by == old_owner) v->foreign_tow_by = INVALID_OWNER;
	}
	if (!_settings_game.economy.rail_sharing) return;

	Company *buyer = Company::GetIfValid(new_owner);
	std::vector<Train *> sell;
	for (Train *v : Train::Iterate()) {
		if (v->Previous() != nullptr || v->owner == old_owner) continue;
		if (RailSharingTowIgnoresLeave(v)) continue;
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
		/* A call no longer holding: it left, or the leave was given again. */
		if (v->foreign_tow_by != INVALID_OWNER && !Train::IsValidID(v->couple_claim) && !RailSharingForeignTowPossible(v, v->foreign_tow_by)) {
			v->foreign_tow_by = INVALID_OWNER;
		}
		/* A tow with a foreign train in hand is on its errand, not without leave. */
		if (RailSharingTowIgnoresLeave(v)) continue;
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
#include "train_cmd.h"

static CompanyID _testsdileni_a = CompanyID::Invalid();
static CompanyID _testsdileni_b = CompanyID::Invalid();

/** A command of the test as the company: over the network in a network game (the test's server console), else here. */
template <Commands Tcmd, typename... Targs>
static bool TestCmd(CompanyID c, Targs... args)
{
	if (_networking) {
		Command<Tcmd>::SendNet(STR_NULL, c, args...);
		return true;
	}
	AutoRestoreBackup cur(_current_company, c);
	return Command<Tcmd>::Do(DoCommandFlag::Execute, args...).Succeeded();
}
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
		IConsolePrint(CC_DEFAULT, "testsdileni: vlak na x+{} (koleje firmy {}), rychlost {}, rozkaz {} cil {}, stoji {}, v depu {}, tazen {}, odtah zavolan {}", dx,
				GetTileOwner(t->tile).base(), t->cur_speed, to_underlying(t->current_order.GetType()), t->current_order.GetDestination().base(),
				t->vehstatus.Test(VehState::Stopped), t->IsInDepot(), t->First() != t, t->foreign_tow_by.base());
		return true;
	}
	if (what == "zakaz" || what == "povol" || what == "odpojit") {
		if (b == nullptr) return false;
		const bool r = TestCmd<Commands::SetRailSharing>(b->index, _testsdileni_a, what != "zakaz", what == "odpojit");
		IConsolePrint(CC_DEFAULT, "testsdileni: {} {}", what, r ? "ok" : "selhalo");
		return true;
	}
	if (what == "zastav") {
		Train *t = Train::GetIfValid(_testsdileni_train);
		if (t == nullptr) return true;
		const bool r = TestCmd<Commands::StartStopVehicle>(t->owner, t->index, false);
		IConsolePrint(CC_DEFAULT, "testsdileni: zastav {}", r ? "ok" : "selhalo");
		return true;
	}
	if (what == "odpoj") {
		Train *t = Train::GetIfValid(_testsdileni_train);
		if (t == nullptr) return true;
		AutoRestoreBackup cur(_current_company, t->owner);
		const bool ok = TryDecoupleAtStation(t, 0, false, OrderLoadType::NoLoad, OrderUnloadType::NoUnload, 0);
		IConsolePrint(CC_DEFAULT, "testsdileni: odpoj {}", ok ? "ok" : "neodpojeno");
		return true;
	}
	if (what == "rada") {
		for (const Train *w : Train::Iterate()) {
			if (!w->IsFreeWagon() || w->Previous() != nullptr) continue;
			IConsolePrint(CC_DEFAULT, "testsdileni: rada {} firmy {} na x+{} (koleje firmy {}), v depu {}, tazena {}, odtah zavolan {}", w->index.base(), w->owner.base(),
					static_cast<int>(TileX(w->tile)) - static_cast<int>(TileX(_testsdileni_strip)), GetTileOwner(w->tile).base(), w->track == Track::Depot, false, w->foreign_tow_by.base());
		}
		for (const Train *w : Train::Iterate()) {
			if (w->IsWagon() && w->Previous() != nullptr && w->owner != w->First()->owner) {
				IConsolePrint(CC_DEFAULT, "testsdileni: vagon {} firmy {} tazen vlakem firmy {}", w->index.base(), w->owner.base(), w->First()->owner.base());
			}
		}
		return true;
	}
	if (what == "zavolej") {
		/* The tow built with the line ('testsdileni mp'): only the call, over the network in a network game. */
		Train *t = Train::GetIfValid(_testsdileni_train);
		if (b == nullptr || t == nullptr) return true;
		const bool r = TestCmd<Commands::SetForeignTow>(b->index, t->index, true);
		IConsolePrint(CC_DEFAULT, "testsdileni: zavolej {}", r ? "poslano" : "odmitnuto");
		return true;
	}
	if (what == "odtah") {
		/* B's tow in its depot, called for the player's train; 'odtah prodej' with the player's line cut first, so no
		 * road to its own depot: sold in B's. */
		Train *t = Train::GetIfValid(_testsdileni_train);
		if (b == nullptr || t == nullptr || !IsValidTile(_testsdileni_strip)) return true;
		const uint x0 = TileX(_testsdileni_strip), y0 = TileY(_testsdileni_strip);
		if (argv.size() > 2 && argv[2] == "prodej") {
			AutoRestoreBackup cur_a(_current_company, _testsdileni_a);
			CommandCost cut = Command<Commands::RemoveRail>::Do(DoCommandFlag::Execute, TileXY(x0 + 3, y0), Track::X);
			IConsolePrint(CC_DEFAULT, "testsdileni: trat hrace prerusena {}", cut.Succeeded() ? "ok" : "selhalo");
		}
		AutoRestoreBackup cur(_current_company, b->index);
		EngineID loco = EngineID::Invalid();
		for (const Engine *e : Engine::IterateType(VehicleType::Train)) {
			if (!e->company_avail.Test(b->index) || !RailVehInfo(e->index)->railtypes.Test(RAILTYPE_RAIL)) continue;
			if (RailVehInfo(e->index)->railveh_type == RailVehicleType::Wagon) continue;
			loco = e->index;
			break;
		}
		auto [cost, tow, un1, un2, un3] = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, TileXY(x0 + 39, y0), loco, true, INVALID_CARGO, ClientID::Invalid);
		CommandCost r1 = cost.Succeeded() ? Command<Commands::SetRescueEngine>::Do(DoCommandFlag::Execute, tow, true) : cost;
		if (r1.Succeeded()) Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, tow, false);
		Train *target = t;
		if (argv.size() > 2 && argv[2] == "vagony") {
			for (Train *w : Train::Iterate()) {
				if (w->IsFreeWagon() && w->Previous() == nullptr && w->owner == _testsdileni_a) target = w;
			}
		}
		CommandCost r2 = Command<Commands::SetForeignTow>::Do(DoCommandFlag::Execute, target->index, true);
		IConsolePrint(CC_DEFAULT, "testsdileni: odtahovka B {} ({}), zavolana {} (penize hrace {})", tow.base(), r1.Succeeded() ? "ok" : GetString(r1.GetErrorMessage()),
				r2.Succeeded() ? "ok" : "odmitnuto", Company::Get(_testsdileni_a)->money);
		return true;
	}
	if (what == "penize") {
		IConsolePrint(CC_DEFAULT, "testsdileni: penize hrace {}, vlaku hrace {}", Company::Get(_testsdileni_a)->money,
				[] { int n = 0; for (const Train *t : Train::Iterate()) if (t->owner == _testsdileni_a) n++; return n; }());
		return true;
	}
	if (what == "okno") {
		ShowRailSharingWindow(argv.size() > 2 && argv[2] == "b" && b != nullptr ? b->index : _testsdileni_a);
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
	/* The player's company; on a dedicated server, where there is none, one made. */
	_testsdileni_a = _local_company;
	if (!Company::IsValidID(_testsdileni_a)) {
		Company *a = DoStartupNewCompany(false, CompanyID::Invalid());
		if (a == nullptr) return true;
		a->money = 100000000;
		_testsdileni_a = a->index;
	}
	AutoRestoreBackup cur_a(_current_company, _testsdileni_a);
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
				Command<Commands::SetRailSharing>::Do(DoCommandFlag::Execute, _testsdileni_a, true, false).Succeeded();
	}
	UpdateSignalsInBuffer();
	if (!ok) {
		IConsolePrint(CC_ERROR, "testsdileni: building failed");
		return true;
	}

	EngineID loco = EngineID::Invalid();
	for (const Engine *e : Engine::IterateType(VehicleType::Train)) {
		if (!e->company_avail.Test(_testsdileni_a) || !RailVehInfo(e->index)->railtypes.Test(RAILTYPE_RAIL)) continue;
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
	if (what == "vagon" || what == "mp") {
		EngineID wagon = EngineID::Invalid();
		for (const Engine *e : Engine::IterateType(VehicleType::Train)) {
			if (!e->company_avail.Test(_testsdileni_a) || !RailVehInfo(e->index)->railtypes.Test(RAILTYPE_RAIL)) continue;
			if (RailVehInfo(e->index)->railveh_type != RailVehicleType::Wagon) continue;
			wagon = e->index;
			break;
		}
		auto [wcost, wveh, w1, w2, w3] = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, depot_a, wagon, true, INVALID_CARGO, ClientID::Invalid);
		CommandCost mv = wcost.Succeeded() ? Command<Commands::MoveRailVehicle>::Do(DoCommandFlag::Execute, wveh, veh, false) : wcost;
		IConsolePrint(CC_DEFAULT, "testsdileni: vagon {}", mv.Succeeded() ? "pripojen" : GetString(mv.GetErrorMessage()));
	}
	Order there{};
	there.MakeGoToStation(GetStationIndex(st_tile));
	if (what == "mp") there.SetLoadType(OrderLoadType::FullLoadAny);
	Order back{};
	back.MakeGoToDepot(DestinationID(GetDepotIndex(depot_a)), OrderDepotTypeFlag::PartOfOrders, OrderNonStopFlags{}, OrderDepotActionFlags{});
	CommandCost o1 = Command<Commands::InsertOrder>::Do(DoCommandFlag::Execute, veh, 0, there);
	CommandCost o2 = Command<Commands::InsertOrder>::Do(DoCommandFlag::Execute, veh, 1, back);
	Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, veh, false);
	if (what == "mp") {
		AutoRestoreBackup cur(_current_company, b->index);
		EngineID bloco = EngineID::Invalid();
		for (const Engine *e : Engine::IterateType(VehicleType::Train)) {
			if (!e->company_avail.Test(b->index) || !RailVehInfo(e->index)->railtypes.Test(RAILTYPE_RAIL)) continue;
			if (RailVehInfo(e->index)->railveh_type == RailVehicleType::Wagon) continue;
			bloco = e->index;
			break;
		}
		auto [tcost, tow, t1, t2, t3] = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, depot_b, bloco, true, INVALID_CARGO, ClientID::Invalid);
		const bool on = tcost.Succeeded() && Command<Commands::SetRescueEngine>::Do(DoCommandFlag::Execute, tow, true).Succeeded() &&
				Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, tow, false).Succeeded();
		IConsolePrint(CC_DEFAULT, "testsdileni: odtahovka B {}", on ? "v pohotovosti" : "NE");
	}
	IConsolePrint(CC_DEFAULT, "testsdileni: postaveno na ({},{}), firma B {}, vlak {}, rozkaz do cizi stanice {}, domu {}", x0, y0, b->index.base(), veh.base(),
			o1.Succeeded() ? "ok" : "odmitnut", o2.Succeeded() ? "ok" : "odmitnut");
	return true;
}
