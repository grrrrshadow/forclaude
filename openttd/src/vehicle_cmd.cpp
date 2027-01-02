/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file vehicle_cmd.cpp Commands for vehicles. */

#include "stdafx.h"
#include "vehicle_config.h"
#include "roadveh.h"
#include "news_func.h"
#include "airport.h"
#include "command_func.h"
#include "company_func.h"
#include "train.h"
#include "road_on_rail.h"
#include "industry.h"
#include "effectvehicle_func.h"
#include "aircraft.h"
#include "newgrf_text.h"
#include "vehicle_func.h"
#include "tunnel_map.h"
#include "string_func.h"
#include "depot_map.h"
#include "vehiclelist.h"
#include "engine_func.h"
#include "articulated_vehicles.h"
#include "autoreplace_gui.h"
#include "group.h"
#include "order_backup.h"
#include "ship.h"
#include "newgrf.h"
#include "company_base.h"
#include "core/random_func.hpp"
#include "vehicle_cmd.h"
#include "console_func.h"
#include "aircraft_cmd.h"
#include "autoreplace_cmd.h"
#include "group_cmd.h"
#include "order_cmd.h"
#include "roadveh_cmd.h"
#include "train_cmd.h"
#include "ship_cmd.h"
#include "cab_drive.h"
#include "economy_func.h"
#include "station_base.h"
#include "cargotype.h"
#include "station_map.h"
#include "road.h"
#include <charconv>

#include "table/strings.h"

#include "safeguards.h"

/**
 * @name Tables used to find the right error message for a certain vehicle type.
 * @see vehicle_func.h
 * @{
 */
/** When can't buy such vehicle. */
VehicleTypeIndexArray<const StringID> _veh_build_msg_table = {
	STR_ERROR_CAN_T_BUY_TRAIN,
	STR_ERROR_CAN_T_BUY_ROAD_VEHICLE,
	STR_ERROR_CAN_T_BUY_SHIP,
	STR_ERROR_CAN_T_BUY_AIRCRAFT,
};

/** When can't sell such vehicle. */
VehicleTypeIndexArray<const StringID> _veh_sell_msg_table = {
	STR_ERROR_CAN_T_SELL_TRAIN,
	STR_ERROR_CAN_T_SELL_ROAD_VEHICLE,
	STR_ERROR_CAN_T_SELL_SHIP,
	STR_ERROR_CAN_T_SELL_AIRCRAFT,
};

/** When can't sell all vehicles in depot. */
VehicleTypeIndexArray<const StringID> _veh_sell_all_msg_table = {
	STR_ERROR_CAN_T_SELL_ALL_TRAIN,
	STR_ERROR_CAN_T_SELL_ALL_ROAD_VEHICLE,
	STR_ERROR_CAN_T_SELL_ALL_SHIP,
	STR_ERROR_CAN_T_SELL_ALL_AIRCRAFT,
};

/** When can't autoreplace such vehicle. */
VehicleTypeIndexArray<const StringID> _veh_autoreplace_msg_table = {
	STR_ERROR_CAN_T_AUTOREPLACE_TRAIN,
	STR_ERROR_CAN_T_AUTOREPLACE_ROAD_VEHICLE,
	STR_ERROR_CAN_T_AUTOREPLACE_SHIP,
	STR_ERROR_CAN_T_AUTOREPLACE_AIRCRAFT,
};

/** When can't refit such vehicle. */
VehicleTypeIndexArray<const StringID> _veh_refit_msg_table = {
	STR_ERROR_CAN_T_REFIT_TRAIN,
	STR_ERROR_CAN_T_REFIT_ROAD_VEHICLE,
	STR_ERROR_CAN_T_REFIT_SHIP,
	STR_ERROR_CAN_T_REFIT_AIRCRAFT,
};

/** When can't send to depot such vehicle. */
VehicleTypeIndexArray<const StringID> _send_to_depot_msg_table = {
	STR_ERROR_CAN_T_SEND_TRAIN_TO_DEPOT,
	STR_ERROR_CAN_T_SEND_ROAD_VEHICLE_TO_DEPOT,
	STR_ERROR_CAN_T_SEND_SHIP_TO_DEPOT,
	STR_ERROR_CAN_T_SEND_AIRCRAFT_TO_HANGAR,
};
/** @} */


/**
 * Build a vehicle.
 * @param flags for command
 * @param tile tile of depot where the vehicle is built
 * @param eid vehicle type being built.
 * @param use_free_vehicles use free vehicles when building the vehicle.
 * @param cargo refit cargo type.
 * @param client_id User
 * @return the cost of this operation + the new vehicle ID + the refitted capacity + the refitted mail capacity (aircraft) or an error
 */
std::tuple<CommandCost, VehicleID, uint, uint16_t, CargoArray> CmdBuildVehicle(DoCommandFlags flags, TileIndex tile, EngineID eid, bool use_free_vehicles, CargoType cargo, ClientID client_id)
{
	/* Elementary check for valid location. */
	if (!IsDepotTile(tile) || !IsTileOwner(tile, _current_company)) return { CMD_ERROR, VehicleID::Invalid(), 0, 0, {} };

	VehicleType type = GetDepotVehicleType(tile);

	/* Validate the engine type. */
	if (!IsEngineBuildable(eid, type, _current_company)) return { CommandCost(STR_ERROR_RAIL_VEHICLE_NOT_AVAILABLE + to_underlying(type)), VehicleID::Invalid(), 0, 0, {} };

	/* Validate the cargo type */
	if (cargo >= NUM_CARGO && IsValidCargoType(cargo)) return { CMD_ERROR, VehicleID::Invalid(), 0, 0, {} };

	const Engine *e = Engine::Get(eid);
	CommandCost value(ExpensesType::NewVehicles, e->GetCost());

	/* Engines without valid cargo should not be available */
	CargoType default_cargo = e->GetDefaultCargoType();
	if (!IsValidCargoType(default_cargo)) return { CMD_ERROR, VehicleID::Invalid(), 0, 0, {} };

	bool refitting = IsValidCargoType(cargo) && cargo != default_cargo;

	/* Check whether the number of vehicles we need to build can be built according to pool space. */
	uint num_vehicles;
	switch (type) {
		case VehicleType::Train:    num_vehicles = (e->VehInfo<RailVehicleInfo>().railveh_type == RailVehicleType::Multihead ? 2 : 1) + CountArticulatedParts(eid); break;
		case VehicleType::Road:     num_vehicles = 1 + CountArticulatedParts(eid); break;
		case VehicleType::Ship:     num_vehicles = 1; break;
		case VehicleType::Aircraft: num_vehicles = e->VehInfo<AircraftVehicleInfo>().subtype & AIR_CTOL ? 2 : 3; break;
		default: NOT_REACHED(); // Safe due to IsDepotTile()
	}
	if (!Vehicle::CanAllocateItem(num_vehicles)) return { CommandCost(STR_ERROR_TOO_MANY_VEHICLES_IN_GAME), VehicleID::Invalid(), 0, 0, {} };

	/* Check whether we can allocate a unit number. Autoreplace does not allocate
	 * an unit number as it will (always) reuse the one of the replaced vehicle
	 * and (train) wagons don't have an unit number in any scenario. */
	UnitID unit_num = (flags.Test(DoCommandFlag::QueryCost) || flags.Test(DoCommandFlag::AutoReplace) || (type == VehicleType::Train && e->VehInfo<RailVehicleInfo>().railveh_type == RailVehicleType::Wagon)) ? 0 : GetFreeUnitNumber(type);
	if (unit_num == UINT16_MAX) return { CommandCost(STR_ERROR_TOO_MANY_VEHICLES_IN_GAME), VehicleID::Invalid(), 0, 0, {} };

	/* If we are refitting we need to temporarily purchase the vehicle to be able to
	 * test it. */
	DoCommandFlags subflags = flags;
	if (refitting && !flags.Test(DoCommandFlag::Execute)) subflags.Set({DoCommandFlag::Execute, DoCommandFlag::AutoReplace});

	/* Vehicle construction needs random bits, so we have to save the random
	 * seeds to prevent desyncs. */
	SavedRandomSeeds saved_seeds;
	SaveRandomSeeds(&saved_seeds);

	Vehicle *v = nullptr;
	switch (type) {
		case VehicleType::Train:    value.AddCost(CmdBuildRailVehicle(subflags, tile, e, &v)); break;
		case VehicleType::Road:     value.AddCost(CmdBuildRoadVehicle(subflags, tile, e, &v)); break;
		case VehicleType::Ship:     value.AddCost(CmdBuildShip       (subflags, tile, e, &v)); break;
		case VehicleType::Aircraft: value.AddCost(CmdBuildAircraft   (subflags, tile, e, &v)); break;
		default: NOT_REACHED(); // Safe due to IsDepotTile()
	}

	VehicleID veh_id = VehicleID::Invalid();
	uint refitted_capacity = 0;
	uint16_t refitted_mail_capacity = 0;
	CargoArray cargo_capacities{};
	if (value.Succeeded()) {
		if (subflags.Test(DoCommandFlag::Execute)) {
			v->unitnumber = unit_num;
			v->value      = value.GetCost();
			veh_id        = v->index;
		}

		if (refitting) {
			/* Refit only one vehicle. If we purchased an engine, it may have gained free wagons. */
			CommandCost cc;
			std::tie(cc, refitted_capacity, refitted_mail_capacity, cargo_capacities) = CmdRefitVehicle(flags, v->index, cargo, 0, false, false, 1);
			value.AddCost(std::move(cc));
		} else {
			/* Fill in non-refitted capacities */
			if (e->type == VehicleType::Train || e->type == VehicleType::Road) {
				cargo_capacities = GetCapacityOfArticulatedParts(eid);
				refitted_capacity = cargo_capacities[default_cargo];
				refitted_mail_capacity = 0;
			} else {
				refitted_capacity = e->GetDisplayDefaultCapacity(&refitted_mail_capacity);
				cargo_capacities[default_cargo] = refitted_capacity;
				CargoType mail = GetCargoTypeByLabel(CT_MAIL);
				if (IsValidCargoType(mail)) cargo_capacities[mail] = refitted_mail_capacity;
			}
		}

		if (flags.Test(DoCommandFlag::Execute)) {
			if (type == VehicleType::Train && use_free_vehicles && !flags.Test(DoCommandFlag::AutoReplace) && Train::From(v)->IsEngine()) {
				/* Move any free wagons to the new vehicle. */
				NormalizeTrainVehInDepot(Train::From(v));
			}

			InvalidateWindowData(WindowClass::VehicleDepot, v->tile);
			InvalidateWindowClassesData(GetWindowClassForVehicleType(type), 0);
			SetWindowDirty(WindowClass::Company, _current_company);
			if (IsLocalCompany()) {
				InvalidateAutoreplaceWindow(v->engine_type, v->group_id); // updates the auto replace window (must be called before incrementing num_engines)
			}
		}

		if (subflags.Test(DoCommandFlag::Execute)) {
			GroupStatistics::CountEngine(v, 1);
			GroupStatistics::UpdateAutoreplace(_current_company);

			if (v->IsPrimaryVehicle()) {
				GroupStatistics::CountVehicle(v, 1);
				if (!subflags.Test(DoCommandFlag::AutoReplace)) OrderBackup::Restore(v, client_id);
			}

			Company::Get(v->owner)->freeunits[v->type].UseID(v->unitnumber);
		}


		/* If we are not in DoCommandFlag::Execute undo everything */
		if (flags != subflags) {
			Command<Commands::SellVehicle>::Do(DoCommandFlag::Execute, v->index, false, false, ClientID::Invalid);
		}
	}

	/* Only restore if we actually did some refitting */
	if (flags != subflags) RestoreRandomSeeds(saved_seeds);

	return { value, veh_id, refitted_capacity, refitted_mail_capacity, cargo_capacities };
}

/**
 * Sell a vehicle.
 * @param flags for command.
 * @param v_id vehicle ID being sold.
 * @param sell_chain sell the vehicle and all vehicles following it in the chain.
 * @param backup_order make a backup of the vehicle's order (if an engine).
 * @param client_id User.
 * @return the cost of this operation or an error.
 */
CommandCost CmdSellVehicle(DoCommandFlags flags, VehicleID v_id, bool sell_chain, bool backup_order, ClientID client_id)
{
	Vehicle *v = Vehicle::GetIfValid(v_id);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v)) return CMD_ERROR;

	Vehicle *front = v->First();

	CommandCost ret = CheckOwnership(front->owner);
	if (ret.Failed()) return ret;

	if (front->vehstatus.Test(VehState::Crashed)) return CommandCost(STR_ERROR_VEHICLE_IS_DESTROYED);

	if (!front->IsStoppedInDepot()) return CommandCost(STR_ERROR_TRAIN_MUST_BE_STOPPED_INSIDE_DEPOT + to_underlying(front->type));

	if (v->type == VehicleType::Train) {
		ret = CmdSellRailWagon(flags, v, sell_chain, backup_order, client_id);
	} else {
		ret = CommandCost(ExpensesType::NewVehicles, -front->value);

		if (flags.Test(DoCommandFlag::Execute)) {
			if (front->IsPrimaryVehicle() && backup_order) OrderBackup::Backup(front, client_id);
			delete front;
		}
	}

	return ret;
}

/**
 * Helper to run the refit cost callback.
 * @param v The vehicle we are refitting, can be nullptr.
 * @param engine_type Which engine to refit
 * @param new_cargo_type Cargo type we are refitting to.
 * @param new_subtype New cargo subtype.
 * @param[out] auto_refit_allowed The refit is allowed as an auto-refit.
 * @return Price for refitting
 */
static int GetRefitCostFactor(const Vehicle *v, EngineID engine_type, CargoType new_cargo_type, uint8_t new_subtype, bool *auto_refit_allowed)
{
	/* Prepare callback param with info about the new cargo type. */
	const Engine *e = Engine::Get(engine_type);

	/* Is this vehicle a NewGRF vehicle? */
	if (e->GetGRF() != nullptr) {
		const CargoSpec *cs = CargoSpec::Get(new_cargo_type);
		uint32_t param1 = (cs->classes.base() << 16) | (new_subtype << 8) | e->GetGRF()->cargo_map[new_cargo_type];

		uint16_t cb_res = GetVehicleCallback(CBID_VEHICLE_REFIT_COST, param1, 0, engine_type, v);
		if (cb_res != CALLBACK_FAILED) {
			*auto_refit_allowed = HasBit(cb_res, 14);
			int factor = GB(cb_res, 0, 14);
			if (factor >= 0x2000) factor -= 0x4000; // Treat as signed integer.
			return factor;
		}
	}

	*auto_refit_allowed = e->info.refit_cost == 0;
	return (v == nullptr || v->cargo_type != new_cargo_type) ? e->info.refit_cost : 0;
}

/**
 * Learn the price of refitting a certain engine
 * @param v The vehicle we are refitting, can be nullptr.
 * @param engine_type Which engine to refit
 * @param new_cargo_type Cargo type we are refitting to.
 * @param new_subtype New cargo subtype.
 * @param[out] auto_refit_allowed The refit is allowed as an auto-refit.
 * @return Price for refitting
 */
static CommandCost GetRefitCost(const Vehicle *v, EngineID engine_type, CargoType new_cargo_type, uint8_t new_subtype, bool *auto_refit_allowed)
{
	ExpensesType expense_type;
	const Engine *e = Engine::Get(engine_type);
	Price base_price;
	int cost_factor = GetRefitCostFactor(v, engine_type, new_cargo_type, new_subtype, auto_refit_allowed);
	switch (e->type) {
		case VehicleType::Ship:
			base_price = Price::BuildVehicleShip;
			expense_type = ExpensesType::ShipRun;
			break;

		case VehicleType::Road:
			base_price = Price::BuildVehicleRoad;
			expense_type = ExpensesType::RoadVehRun;
			break;

		case VehicleType::Aircraft:
			base_price = Price::BuildVehicleAircraft;
			expense_type = ExpensesType::AircraftRun;
			break;

		case VehicleType::Train:
			base_price = (e->VehInfo<RailVehicleInfo>().railveh_type == RailVehicleType::Wagon) ? Price::BuildVehicleWagon : Price::BuildVehicleTrain;
			cost_factor <<= 1;
			expense_type = ExpensesType::TrainRun;
			break;

		default: NOT_REACHED();
	}
	if (cost_factor < 0) {
		return CommandCost(expense_type, -GetPrice(base_price, -cost_factor, e->GetGRF(), -10));
	} else {
		return CommandCost(expense_type, GetPrice(base_price, cost_factor, e->GetGRF(), -10));
	}
}

/**
 * Choose one of the details a vehicle's set offers on it (vehicle_config.h):
 * who pulls the hand cart, pushed or pulled, a stripe on a tanker, a colour,
 * the graffiti on a wagon. The player's configurator. The cargo is the
 * refit's business and stays; like a refit this is for a vehicle stopped in
 * a depot, and like a refit it takes the vehicles selected in the refit
 * window: the choice goes to every one of them that carries choices of its
 * own (VehicleConfigHead()) and whose set has the detail and the option.
 * @param flags type of operation
 * @param veh_id the first vehicle of the selection
 * @param num_vehicles how many vehicles of the consist from it, as the refit counts them; UINT8_MAX for all
 * @param aspect which detail (0..)
 * @param option which of its options (0..)
 * @return the cost of this operation or an error
 */
CommandCost CmdConfigureVehicle(DoCommandFlags flags, VehicleID veh_id, uint8_t num_vehicles, uint8_t aspect, uint8_t option)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v)) return CMD_ERROR;
	Vehicle *front = v->First();

	CommandCost ret = CheckOwnership(front->owner);
	if (ret.Failed()) return ret;

	if (front->vehstatus.Test(VehState::Crashed)) return CommandCost(STR_ERROR_VEHICLE_IS_DESTROYED);
	if (!front->IsStoppedInDepot()) return CommandCost(STR_ERROR_TRAIN_MUST_BE_STOPPED_INSIDE_DEPOT + to_underlying(front->type));

	/* The vehicles the choice is for: of a train the selection, of anything
	 * else the whole, which is configured as one. */
	std::vector<Vehicle *> heads;
	if (front->type == VehicleType::Train) {
		VehicleSet set;
		GetVehicleSet(set, v, num_vehicles);
		for (VehicleID id : set) {
			Vehicle *u = Vehicle::Get(id);
			if (VehicleConfigHead(u) == u) heads.push_back(u);
		}
	} else {
		heads.push_back(front);
	}

	/* Only where the set has the detail and the option, and hides neither on
	 * the vehicle as it is now. */
	std::vector<Vehicle *> chosen;
	for (Vehicle *u : heads) {
		std::vector<VehicleConfigAspect> aspects = GetVehicleConfigAspects(u->engine_type, u);
		if (aspect < aspects.size() && !aspects[aspect].hidden && aspects[aspect].Offers(option)) chosen.push_back(u);
	}
	if (chosen.empty()) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		for (Vehicle *u : chosen) u->config_options[aspect] = option;
		ApplyVehicleConfig(front);
	}
	return CommandCost();
}

/** Helper structure for RefitVehicle() */
struct RefitResult {
	Vehicle *v;         ///< Vehicle to refit
	uint capacity;      ///< New capacity of vehicle
	uint mail_capacity; ///< New mail capacity of aircraft
	uint8_t subtype;       ///< cargo subtype to refit to
};

/**
 * Refits a vehicle (chain).
 * This is the vehicle-type independent part of the CmdRefitXXX functions.
 * @param v            The vehicle to refit.
 * @param only_this    Whether to only refit this vehicle, or to check the rest of them.
 * @param num_vehicles Number of vehicles to refit (not counting articulated parts). Zero means the whole chain.
 * @param new_cargo_type      Cargotype to refit to
 * @param new_subtype  Cargo subtype to refit to. 0xFF means to try keeping the same subtype according to GetBestFittingSubType().
 * @param flags        Command flags
 * @param auto_refit   Refitting is done as automatic refitting outside a depot.
 * @return Refit cost + refitted capacity + mail capacity (aircraft).
 */
static std::tuple<CommandCost, uint, uint16_t, CargoArray> RefitVehicle(Vehicle *v, bool only_this, uint8_t num_vehicles, CargoType new_cargo_type, uint8_t new_subtype, DoCommandFlags flags, bool auto_refit)
{
	CommandCost cost(v->GetExpenseType(false));
	uint total_capacity = 0;
	uint total_mail_capacity = 0;
	num_vehicles = num_vehicles == 0 ? UINT8_MAX : num_vehicles;
	CargoArray cargo_capacities{};

	VehicleSet vehicles_to_refit;
	if (!only_this) {
		GetVehicleSet(vehicles_to_refit, v, num_vehicles);
		/* In this case, we need to check the whole chain. */
		v = v->First();
	}

	std::vector<RefitResult> refit_result;

	v->InvalidateNewGRFCacheOfChain();
	uint8_t actual_subtype = new_subtype;
	for (; v != nullptr; v = (only_this ? nullptr : v->Next())) {
		/* Reset actual_subtype for every new vehicle */
		if (!v->IsArticulatedPart()) actual_subtype = new_subtype;

		if (v->type == VehicleType::Train && std::ranges::find(vehicles_to_refit, v->index) == vehicles_to_refit.end() && !only_this) continue;

		const Engine *e = v->GetEngine();

		/* Is this a rail wagon, and is anything riding on it? Asked of the
		 * wagon's head, as Train::ConsistChanged() does, so that a wagon's
		 * articulated parts go the way their head goes. */
		const Train *wagon_head = nullptr;
		if (v->type == VehicleType::Train) {
			const Train *head = Train::From(v)->GetFirstEnginePart();
			if (RailVehInfo(head->engine_type)->railveh_type == RailVehicleType::Wagon) wagon_head = head;
		}
		/* Road vehicles (CT_ROLA) are in no set's refit mask, the cargo being
		 * ours and not theirs: any rail wagon takes the refit, in a depot only.
		 * Which wagons should is the player's to find out, and a rule for it
		 * comes after that. A wagon with a road vehicle on its back is left as
		 * it is -- the vehicle is the cargo, and there is nothing to refit it
		 * into. See road_on_rail.h. */
		bool fit_for_road_vehicles = wagon_head != nullptr && new_cargo_type == _road_vehicle_cargo &&
				!auto_refit && wagon_head->carrying == VehicleID::Invalid();

		/* A vehicle that carries nothing is passed over -- but a wagon declaring
		 * no capacity at all is the very wagon one wants under a lorry, so the
		 * fitting for road vehicles is decided before that test rather than
		 * after it. */
		if (!fit_for_road_vehicles && !e->CanCarryCargo()) continue;

		/* If the vehicle is not refittable, or does not allow automatic refitting,
		 * count its capacity nevertheless if the cargo matches */
		bool refittable = e->info.refit_mask.Test(new_cargo_type) && (!auto_refit || e->info.misc_flags.Test(EngineMiscFlag::AutoRefit));
		if (fit_for_road_vehicles) refittable = true;
		if (wagon_head != nullptr && wagon_head->carrying != VehicleID::Invalid()) refittable = false;
		/* A ship or an aircraft with cars inside is left as it is, the same way:
		 * the cars are the cargo, and there is nothing to refit them into. */
		if ((v->type == VehicleType::Ship || v->type == VehicleType::Aircraft) && v->IsPrimaryVehicle() && CarriesRoadVehicles(v)) refittable = false;
		/* The bit is in every wagon's mask (OfferRoadVehiclesToCarriers()), but
		 * a lorry is put on in a depot, never by auto-refit at a station. */
		if (new_cargo_type == _road_vehicle_cargo && auto_refit) refittable = false;

		if (!refittable && v->cargo_type != new_cargo_type) {
			uint amount = e->DetermineCapacity(v, nullptr);
			if (amount > 0) cargo_capacities[v->cargo_type] += amount;
			continue;
		}

		/* Determine best fitting subtype if requested */
		if (actual_subtype == 0xFF) {
			actual_subtype = GetBestFittingSubType(v, v, new_cargo_type);
		}

		/* Back up the vehicle's cargo type */
		CargoType temp_cargo_type = v->cargo_type;
		uint8_t temp_subtype = v->cargo_subtype;
		if (refittable) {
			v->cargo_type = new_cargo_type;
			v->cargo_subtype = actual_subtype;
		}

		uint16_t mail_capacity = 0;
		uint amount = e->DetermineCapacity(v, &mail_capacity);
		total_capacity += amount;
		/* mail_capacity will always be zero if the vehicle is not an aircraft. */
		total_mail_capacity += mail_capacity;

		cargo_capacities[new_cargo_type] += amount;
		CargoType mail = GetCargoTypeByLabel(CT_MAIL);
		if (IsValidCargoType(mail)) cargo_capacities[mail] += mail_capacity;

		if (!refittable) continue;

		/* Restore the original cargo type */
		v->cargo_type = temp_cargo_type;
		v->cargo_subtype = temp_subtype;

		bool auto_refit_allowed;
		CommandCost refit_cost = GetRefitCost(v, v->engine_type, new_cargo_type, actual_subtype, &auto_refit_allowed);
		if (auto_refit && !flags.Test(DoCommandFlag::QueryCost) && !auto_refit_allowed) {
			/* Sorry, auto-refitting not allowed, subtract the cargo amount again from the total.
			 * When querying cost/capacity (for example in order refit GUI), we always assume 'allowed'.
			 * It is not predictable. */
			total_capacity -= amount;
			total_mail_capacity -= mail_capacity;

			if (v->cargo_type == new_cargo_type) {
				/* Add the old capacity nevertheless, if the cargo matches */
				total_capacity += v->cargo_cap;
				if (v->type == VehicleType::Aircraft) total_mail_capacity += v->Next()->cargo_cap;
			}
			continue;
		}
		cost.AddCost(std::move(refit_cost));

		/* Record the refitting.
		 * Do not execute the refitting immediately, so DetermineCapacity and GetRefitCost do the same in test and exec run.
		 * (weird NewGRFs)
		 * Note:
		 *  - If the capacity of vehicles depends on other vehicles in the chain, the actual capacity is
		 *    set after RefitVehicle() via ConsistChanged() and friends. The estimation via _returned_refit_capacity will be wrong.
		 *  - We have to call the refit cost callback with the pre-refit configuration of the chain because we want refit and
		 *    autorefit to behave the same, and we need its result for auto_refit_allowed.
		 */
		refit_result.emplace_back(v, amount, mail_capacity, actual_subtype);
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		/* Store the result */
		for (RefitResult &result : refit_result) {
			Vehicle *u = result.v;
			u->refit_cap = (u->cargo_type == new_cargo_type) ? std::min<uint16_t>(result.capacity, u->refit_cap) : 0;
			if (u->cargo.TotalCount() > u->refit_cap) u->cargo.Truncate(u->cargo.TotalCount() - u->refit_cap);
			u->cargo_type = new_cargo_type;
			u->cargo_cap = result.capacity;
			u->cargo_subtype = result.subtype;
			if (u->type == VehicleType::Aircraft) {
				Vehicle *w = u->Next();
				assert(w != nullptr);
				w->refit_cap = std::min<uint16_t>(w->refit_cap, result.mail_capacity);
				w->cargo_cap = result.mail_capacity;
				if (w->cargo.TotalCount() > w->refit_cap) w->cargo.Truncate(w->cargo.TotalCount() - w->refit_cap);
			}
		}
	}

	refit_result.clear();
	return { cost, total_capacity, total_mail_capacity, cargo_capacities };
}

/**
 * Refits a vehicle to the specified cargo type.
 * @param flags type of operation
 * @param veh_id vehicle ID to refit
 * @param new_cargo_type New cargo type to refit to.
 * @param new_subtype New cargo subtype to refit to. 0xFF means to try keeping the same subtype according to GetBestFittingSubType().
 * @param auto_refit Automatic refitting.
 * @param only_this Refit only this vehicle. Used only for cloning vehicles.
 * @param num_vehicles Number of vehicles to refit (not counting articulated parts). Zero means all vehicles.
 *                     Only used if "refit only this vehicle" is false.
 * @return the cost of this operation or an error
 */
std::tuple<CommandCost, uint, uint16_t, CargoArray> CmdRefitVehicle(DoCommandFlags flags, VehicleID veh_id, CargoType new_cargo_type, uint8_t new_subtype, bool auto_refit, bool only_this, uint8_t num_vehicles)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v)) return { CMD_ERROR, 0, 0, {} };

	Vehicle *front = v->First();

	CommandCost ret = CheckOwnership(front->owner);
	if (ret.Failed()) return { ret, 0, 0, {} };

	bool free_wagon = v->type == VehicleType::Train && Train::From(front)->IsFreeWagon(); // used by autoreplace/renew

	/* Don't allow shadows and such to be refitted. */
	if (v != front && (v->type == VehicleType::Ship || v->type == VehicleType::Aircraft)) return { CMD_ERROR, 0, 0, {} };

	/* Allow auto-refitting only during loading and normal refitting only in a depot. */
	if (!flags.Test(DoCommandFlag::QueryCost) && // used by the refit GUI, including the order refit GUI.
			!free_wagon && // used by autoreplace/renew
			(!auto_refit || !front->current_order.IsType(OT_LOADING)) && // refit inside stations
			!front->IsStoppedInDepot()) { // refit inside depots
		return { CommandCost(STR_ERROR_TRAIN_MUST_BE_STOPPED_INSIDE_DEPOT + to_underlying(front->type)), 0, 0, {} };
	}

	if (front->vehstatus.Test(VehState::Crashed)) return { CommandCost(STR_ERROR_VEHICLE_IS_DESTROYED), 0, 0, {} };

	/* Check cargo */
	if (new_cargo_type >= NUM_CARGO) return { CMD_ERROR, 0, 0, {} };
	/* Road vehicles ride on rail wagons, in ships and in aircraft, and on
	 * nothing else. A train is asked wagon by wagon further down
	 * (RefitVehicle()), because its front is the engine and an engine never
	 * carries one -- asked here of the front it would refuse every train. A
	 * ship or an aircraft is one vehicle, so it is asked here
	 * (CanCarryRoadVehicles()). */
	if (new_cargo_type == _road_vehicle_cargo && front->type != VehicleType::Train && !CanCarryRoadVehicles(front->GetEngine())) return { CommandCost(STR_ERROR_ROAD_VEHICLES_WAGONS_ONLY), 0, 0, {} };

	/* For ships and aircraft there is always only one. */
	only_this |= front->type == VehicleType::Ship || front->type == VehicleType::Aircraft;

	auto [cost, refit_capacity, mail_capacity, cargo_capacities] = RefitVehicle(v, only_this, num_vehicles, new_cargo_type, new_subtype, flags, auto_refit);
	if (cost.Failed()) return { cost, 0, 0, {} };

	if (flags.Test(DoCommandFlag::Execute)) {
		/* Update the cached variables */
		switch (v->type) {
			case VehicleType::Train:
				Train::From(front)->ConsistChanged(auto_refit ? CCF_AUTOREFIT : CCF_REFIT);
				break;
			case VehicleType::Road:
				RoadVehUpdateCache(RoadVehicle::From(front), auto_refit);
				if (_settings_game.vehicle.roadveh_acceleration_model != AccelerationModel::Original) RoadVehicle::From(front)->CargoChanged();
				break;

			case VehicleType::Ship:
				v->InvalidateNewGRFCacheOfChain();
				Ship::From(v)->UpdateCache();
				break;

			case VehicleType::Aircraft:
				v->InvalidateNewGRFCacheOfChain();
				UpdateAircraftCache(Aircraft::From(v), true);
				break;

			default: NOT_REACHED();
		}
		/* A colour the set picks by the cargo (vehicle_config.h): the picture
		 * asked for anew, since a standing vehicle is not asked until it turns. */
		for (Vehicle *u = front; u != nullptr; u = u->Next()) u->sprite_cache.last_direction = Direction::Invalid;
		front->MarkDirty();

		if (!free_wagon) {
			InvalidateWindowData(WindowClass::VehicleDetails, front->index);
			InvalidateWindowClassesData(GetWindowClassForVehicleType(v->type), 0);
		}
		SetWindowDirty(WindowClass::VehicleDepot, front->tile);
	} else {
		/* Always invalidate the cache; querycost might have filled it. */
		v->InvalidateNewGRFCacheOfChain();
	}

	return { cost, refit_capacity, mail_capacity, cargo_capacities };
}

/**
 * Start/Stop a vehicle
 * @param flags type of operation
 * @param veh_id vehicle to start/stop, don't forget to change CcStartStopVehicle if you modify this!
 * @param evaluate_startstop_cb Shall the start/stop newgrf callback be evaluated (only valid with DoCommandFlag::AutoReplace for network safety)
 * @return the cost of this operation or an error
 */
CommandCost CmdStartStopVehicle(DoCommandFlags flags, VehicleID veh_id, bool evaluate_startstop_cb)
{
	/* Disable the effect of evaluate_startstop_cb, when DoCommandFlag::AutoReplace is not set */
	if (!flags.Test(DoCommandFlag::AutoReplace)) evaluate_startstop_cb = true;

	Vehicle *v = Vehicle::GetIfValid(veh_id);
	/* Wagons left standing on a platform waiting to be collected are the one
	 * engineless thing the player can stop and start: they load cargo where
	 * they stand, and stopping them is how that is called off. See
	 * IsWaitingWagonChain(). */
	if (v == nullptr || !IsCompanyBuildableVehicleType(v)) return CMD_ERROR;
	bool waiting_wagons = IsWaitingWagonChain(v);
	if (!v->IsPrimaryVehicle() && !waiting_wagons) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	if (v->vehstatus.Test(VehState::Crashed)) return CommandCost(STR_ERROR_VEHICLE_IS_DESTROYED);

	/* A train that has crashed is an ordinary train in every way but this one:
	 * it is not going anywhere under its own steam. It can be looked at, its
	 * orders can be read and copied out of it, and an engine can be sent to
	 * fetch it -- but the player does not simply start it up and drive off in a
	 * wreck. See Train::Crash(). */
	if (v->IsWrecked()) return CommandCost(STR_ERROR_TRAIN_HAS_CRASHED);

	/* Sold to the scrapyard, and so not the player's to drive any more. It
	 * stands where it stands until an engine comes for it, exactly as a wreck
	 * does. See CmdSellTrainForScrap(). */
	if (v->IsSoldForScrap()) return CommandCost(STR_ERROR_TRAIN_IS_SOLD);

	switch (v->type) {
		case VehicleType::Train:
			/* Wagons have no engine and never will have; refusing to release
			 * their brake for want of power would mean they could be stopped
			 * once and never started again. */
			if (!waiting_wagons && v->vehstatus.Test(VehState::Stopped) && Train::From(v)->gcache.cached_power == 0) return CommandCost(STR_ERROR_TRAIN_START_NO_POWER);
			break;

		case VehicleType::Ship:
		case VehicleType::Road:
			break;

		case VehicleType::Aircraft: {
			Aircraft *a = Aircraft::From(v);
			/* cannot stop airplane when in flight, or when taking off / landing */
			if (a->state >= STARTTAKEOFF && a->state < TERM7) return CommandCost(STR_ERROR_AIRCRAFT_IS_IN_FLIGHT);
			if (a->flags.Test(VehicleAirFlag::HelicopterDirectDescent)) return CommandCost(STR_ERROR_AIRCRAFT_IS_IN_FLIGHT);
			break;
		}

		default: return CMD_ERROR;
	}

	if (evaluate_startstop_cb) {
		/* Check if this vehicle can be started/stopped. Failure means 'allow'. */
		std::array<int32_t, 1> regs100;
		uint16_t callback = GetVehicleCallback(CBID_VEHICLE_START_STOP_CHECK, 0, 0, v->engine_type, v, regs100);
		StringID error = STR_NULL;
		if (callback != CALLBACK_FAILED) {
			if (v->GetGRF()->grf_version < 8) {
				/* 8 bit result 0xFF means 'allow' */
				if (callback < 0x400 && GB(callback, 0, 8) != 0xFF) error = GetGRFStringID(v->GetGRFID(), GRFSTR_MISC_GRF_TEXT + callback);
			} else {
				if (callback < 0x400) {
					error = GetGRFStringID(v->GetGRFID(), GRFSTR_MISC_GRF_TEXT + callback);
				} else {
					switch (callback) {
						case 0x400: // allow
							break;

						case 0x40F:
							error = GetGRFStringID(v->GetGRFID(), static_cast<GRFStringID>(regs100[0]));
							break;

						default: // unknown reason -> disallow
							error = STR_ERROR_INCOMPATIBLE_RAIL_TYPES;
							break;
					}
				}
			}
		}
		if (error != STR_NULL) return CommandCost(error);
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		if (v->IsStoppedInDepot() && !flags.Test(DoCommandFlag::AutoReplace)) DeleteVehicleNews(veh_id, AdviceType::VehicleWaiting);

		{
			extern bool _show_train_orientation;
			if (_show_train_orientation && v->type == VehicleType::Train) {
				IConsolePrint(CC_INFO, "Vlak {}: prepnuta brzda -> {}", v->unitnumber,
						v->vehstatus.Test(VehState::Stopped) ? "jede" : "STOP");
			}
		}
		v->vehstatus.Flip(VehState::Stopped);
		if (v->type != VehicleType::Train) v->cur_speed = 0; // trains can stop 'slowly'

		/* Unbunching data is no longer valid. */
		v->ResetDepotUnbunching();

		v->MarkDirty();
		SetWindowWidgetDirty(WindowClass::VehicleView, v->index, WID_VV_START_STOP);
		SetWindowDirty(WindowClass::VehicleDepot, v->GetMovingFront()->tile);
		SetWindowClassesDirty(GetWindowClassForVehicleType(v->type));
		InvalidateWindowData(WindowClass::VehicleView, v->index);
	}
	return CommandCost();
}

/**
 * Starts or stops a lot of vehicles
 * @param flags type of operation
 * @param tile Tile of the depot where the vehicles are started/stopped (only used for depots)
 * @param do_start set = start vehicles, unset = stop vehicles
 * @param vehicle_list_window if set, then it's a vehicle list window, not a depot and Tile is ignored in this case
 * @param vli VehicleListIdentifier
 * @return the cost of this operation or an error
 */
CommandCost CmdMassStartStopVehicle(DoCommandFlags flags, TileIndex tile, bool do_start, bool vehicle_list_window, const VehicleListIdentifier &vli)
{
	VehicleList list;

	if (!vli.Valid()) return CMD_ERROR;
	if (!IsCompanyBuildableVehicleType(vli.vtype)) return CMD_ERROR;

	if (vehicle_list_window) {
		if (!GenerateVehicleSortList(&list, vli)) return CMD_ERROR;
	} else {
		if (!IsDepotTile(tile) || !IsTileOwner(tile, _current_company)) return CMD_ERROR;
		/* Get the list of vehicles in the depot */
		BuildDepotVehicleList(vli.vtype, tile, &list, nullptr);
	}

	for (const Vehicle *v : list) {
		if (v->vehstatus.Test(VehState::Stopped) != do_start) continue;

		if (!vehicle_list_window && !v->IsChainInDepot()) continue;

		/* Just try and don't care if some vehicle's can't be stopped. */
		Command<Commands::StartStopVehicle>::Do(flags, v->index, false);
	}

	return CommandCost();
}

/**
 * Sells all vehicles in a depot
 * @param flags type of operation
 * @param tile Tile of the depot where the depot is
 * @param vehicle_type Vehicle type
 * @return the cost of this operation or an error
 */
CommandCost CmdDepotSellAllVehicles(DoCommandFlags flags, TileIndex tile, VehicleType vehicle_type)
{
	VehicleList list;

	CommandCost cost(ExpensesType::NewVehicles);

	if (!IsCompanyBuildableVehicleType(vehicle_type)) return CMD_ERROR;
	if (!IsDepotTile(tile) || !IsTileOwner(tile, _current_company)) return CMD_ERROR;

	/* Get the list of vehicles in the depot */
	BuildDepotVehicleList(vehicle_type, tile, &list, &list);

	CommandCost last_error = CMD_ERROR;
	bool had_success = false;
	for (const Vehicle *v : list) {
		CommandCost ret = Command<Commands::SellVehicle>::Do(flags, v->index, true, false, ClientID::Invalid);
		if (ret.Succeeded()) {
			cost.AddCost(ret.GetCost());
			had_success = true;
		} else {
			last_error = std::move(ret);
		}
	}

	return had_success ? cost : last_error;
}

/**
 * Autoreplace all vehicles in the depot
 * @param flags type of operation
 * @param tile Tile of the depot where the vehicles are
 * @param vehicle_type Type of vehicle
 * @return the cost of this operation or an error
 */
CommandCost CmdDepotMassAutoReplace(DoCommandFlags flags, TileIndex tile, VehicleType vehicle_type)
{
	VehicleList list;
	CommandCost cost = CommandCost(ExpensesType::NewVehicles);

	if (!IsCompanyBuildableVehicleType(vehicle_type)) return CMD_ERROR;
	if (!IsDepotTile(tile) || !IsTileOwner(tile, _current_company)) return CMD_ERROR;

	/* Get the list of vehicles in the depot */
	BuildDepotVehicleList(vehicle_type, tile, &list, &list, true);

	for (const Vehicle *v : list) {
		/* Ensure that the vehicle completely in the depot */
		if (!v->IsChainInDepot()) continue;

		CommandCost ret = Command<Commands::AutoreplaceVehicle>::Do(flags, v->index);

		if (ret.Succeeded()) cost.AddCost(ret.GetCost());
	}
	return cost;
}

/**
 * Test if a name is unique among vehicle names.
 * @param name Name to test.
 * @return True ifffffff the name is unique.
 */
bool IsUniqueVehicleName(const std::string &name)
{
	for (const Vehicle *v : Vehicle::Iterate()) {
		if (!v->name.empty() && v->name == name) return false;
	}

	return true;
}

/**
 * Clone the custom name of a vehicle, adding or incrementing a number.
 * @param src Source vehicle, with a custom name.
 * @param dst Destination vehicle.
 */
static void CloneVehicleName(const Vehicle *src, Vehicle *dst)
{
	std::string buf;

	/* Find the position of the first digit in the last group of digits. */
	size_t number_position;
	for (number_position = src->name.length(); number_position > 0; number_position--) {
		/* The design of UTF-8 lets this work simply without having to check
		 * for UTF-8 sequences. */
		if (src->name[number_position - 1] < '0' || src->name[number_position - 1] > '9') break;
	}

	/* Format buffer and determine starting number. */
	long num;
	uint8_t padding = 0;
	if (number_position == src->name.length()) {
		/* No digit at the end, so start at number 2. */
		buf = src->name;
		buf += " ";
		number_position = buf.length();
		num = 2;
	} else {
		/* Found digits, parse them and start at the next number. */
		buf = src->name.substr(0, number_position);

		auto num_str = std::string_view(src->name).substr(number_position);
		padding = (uint8_t)num_str.length();

		[[maybe_unused]] auto err = std::from_chars(num_str.data(), num_str.data() + num_str.size(), num, 10).ec;
		assert(err == std::errc());
		num++;
	}

	/* Check if this name is already taken. */
	for (int max_iterations = 1000; max_iterations > 0; max_iterations--, num++) {
		std::string new_name = fmt::format("{}{:0{}}", buf, num, padding);

		/* Check the name is unique. */
		if (IsUniqueVehicleName(new_name)) {
			dst->name = std::move(new_name);
			break;
		}
	}

	/* All done. If we didn't find a name, it'll just use its default. */
}

/**
 * Clone a vehicle. If it is a train, it will clone all the cars too
 * @param flags type of operation
 * @param tile tile of the depot where the cloned vehicle is build
 * @param veh_id the original vehicle's index
 * @param share_orders shared orders, else copied orders
 * @return the cost of this operation + the new vehicle ID or an error
 */
std::tuple<CommandCost, VehicleID> CmdCloneVehicle(DoCommandFlags flags, TileIndex tile, VehicleID veh_id, bool share_orders)
{
	CommandCost total_cost(ExpensesType::NewVehicles);

	Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return { CMD_ERROR, VehicleID::Invalid() };
	Vehicle *v_front = v;
	Vehicle *w = nullptr;
	Vehicle *w_front = nullptr;
	Vehicle *w_rear = nullptr;

	/*
	 * v_front is the front engine in the original vehicle
	 * v is the car/vehicle of the original vehicle that is currently being copied
	 * w_front is the front engine of the cloned vehicle
	 * w is the car/vehicle currently being cloned
	 * w_rear is the rear end of the cloned train. It's used to add more cars and is only used by trains
	 */

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return { ret, VehicleID::Invalid() };

	/* Crashed trains can only be cloned before cleanup begins. */
	if (v->type == VehicleType::Train && (!v->IsFrontEngine() || Train::From(v)->crash_anim_pos >= 4400)) return { CommandCost(STR_ERROR_VEHICLE_IS_DESTROYED), VehicleID::Invalid() };

	/* check that we can allocate enough vehicles */
	if (!flags.Test(DoCommandFlag::Execute)) {
		int veh_counter = 0;
		do {
			veh_counter++;
		} while ((v = v->Next()) != nullptr);

		if (!Vehicle::CanAllocateItem(veh_counter)) {
			return { CommandCost(STR_ERROR_TOO_MANY_VEHICLES_IN_GAME), VehicleID::Invalid() };
		}
	}

	v = v_front;

	VehicleID new_veh_id = VehicleID::Invalid();
	do {
		if (v->type == VehicleType::Train && Train::From(v)->IsRearDualheaded()) {
			/* we build the rear ends of multiheaded trains with the front ones */
			continue;
		}

		/* In case we're building a multi headed vehicle and the maximum number of
		 * vehicles is almost reached (e.g. max trains - 1) not all vehicles would
		 * be cloned. When the non-primary engines were build they were seen as
		 * 'new' vehicles whereas they would immediately be joined with a primary
		 * engine. This caused the vehicle to be not build as 'the limit' had been
		 * reached, resulting in partially build vehicles and such. */
		DoCommandFlags build_flags = flags;
		if (flags.Test(DoCommandFlag::Execute) && !v->IsPrimaryVehicle()) build_flags.Set(DoCommandFlag::AutoReplace);

		CommandCost cost;
		std::tie(cost, new_veh_id, std::ignore, std::ignore, std::ignore) = Command<Commands::BuildVehicle>::Do(build_flags, tile, v->engine_type, false, INVALID_CARGO, ClientID::Invalid);

		if (cost.Failed()) {
			/* Can't build a part, then sell the stuff we already made; clear up the mess */
			if (w_front != nullptr) Command<Commands::SellVehicle>::Do(flags, w_front->index, true, false, ClientID::Invalid);
			return { cost, VehicleID::Invalid() };
		}

		total_cost.AddCost(cost.GetCost());

		if (flags.Test(DoCommandFlag::Execute)) {
			w = Vehicle::Get(new_veh_id);

			if (v->type == VehicleType::Train && Train::From(v)->flags.Test(VehicleRailFlag::Flipped)) {
				/* Only copy the reverse state if neither old or new vehicle implements reverse-on-build probability callback. */
				if (!TestVehicleBuildProbability(v, BuildProbabilityType::Reversed).has_value() &&
					!TestVehicleBuildProbability(w, BuildProbabilityType::Reversed).has_value()) {
					Train::From(w)->flags.Set(VehicleRailFlag::Flipped);
				}
			}

			if (v->type == VehicleType::Train && !v->IsFrontEngine()) {
				/* this s a train car
				 * add this unit to the end of the train */
				CommandCost result = Command<Commands::MoveRailVehicle>::Do(flags, w->index, w_rear->index, true);
				if (result.Failed()) {
					/* The train can't be joined to make the same consist as the original.
					 * Sell what we already made (clean up) and return an error.           */
					Command<Commands::SellVehicle>::Do(flags, w_front->index, true, false, ClientID::Invalid);
					Command<Commands::SellVehicle>::Do(flags, w->index, true, false, ClientID::Invalid);
					return { result, VehicleID::Invalid() }; // return error and the message returned from Commands::MoveRailVehicle
				}
			} else {
				/* this is a front engine or not a train. */
				w_front = w;
				w->service_interval = v->service_interval;
				w->SetServiceIntervalIsCustom(v->ServiceIntervalIsCustom());
				w->SetServiceIntervalIsPercent(v->ServiceIntervalIsPercent());
				/* The driver goes with the clone: he is the player's setting
				 * for this engine, the same as its service interval. */
				if (v->type == VehicleType::Train) Train::From(w)->CopyDriverFrom(Train::From(v), false);
			}
			w_rear = w; // trains needs to know the last car in the train, so they can add more in next loop
		}
	} while (v->type == VehicleType::Train && (v = v->GetNextVehicle()) != nullptr);

	if (flags.Test(DoCommandFlag::Execute) && v_front->type == VehicleType::Train) {
		/* for trains this needs to be the front engine due to the callback function */
		new_veh_id = w_front->index;
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		/* Cloned vehicles belong to the same group */
		Command<Commands::AddVehicleToGroup>::Do(flags, v_front->group_id, w_front->index, false, VehicleListIdentifier{});
	}


	/* The details the player chose on the original -- who pulls the hand
	 * cart, pushed or pulled, the graffiti on each wagon -- go with the copy
	 * (vehicle_config.h). */
	if (flags.Test(DoCommandFlag::Execute)) CopyVehicleConfig(v_front, w_front);

	/* Take care of refitting. */
	w = w_front;
	v = v_front;

	/* Both building and refitting are influenced by newgrf callbacks, which
	 * makes it impossible to accurately estimate the cloning costs. In
	 * particular, it is possible for engines of the same type to be built with
	 * different numbers of articulated parts, so when refitting we have to
	 * loop over real vehicles first, and then the articulated parts of those
	 * vehicles in a different loop. */
	do {
		do {
			if (flags.Test(DoCommandFlag::Execute)) {
				assert(w != nullptr);

				/* Find out what's the best sub type */
				uint8_t subtype = GetBestFittingSubType(v, w, v->cargo_type);
				if (w->cargo_type != v->cargo_type || w->cargo_subtype != subtype) {
					CommandCost cost = ExtractCommandCost(Command<Commands::RefitVehicle>::Do(flags, w->index, v->cargo_type, subtype, false, true, 0));
					if (cost.Succeeded()) total_cost.AddCost(cost.GetCost());
				}

				if (w->IsGroundVehicle() && w->HasArticulatedPart()) {
					w = w->GetNextArticulatedPart();
				} else {
					break;
				}
			} else {
				const Engine *e = v->GetEngine();
				CargoType initial_cargo = (e->CanCarryCargo() ? e->GetDefaultCargoType() : INVALID_CARGO);

				if (v->cargo_type != initial_cargo && IsValidCargoType(initial_cargo)) {
					bool dummy;
					total_cost.AddCost(GetRefitCost(nullptr, v->engine_type, v->cargo_type, v->cargo_subtype, &dummy));
				}
			}

			if (v->IsGroundVehicle() && v->HasArticulatedPart()) {
				v = v->GetNextArticulatedPart();
			} else {
				break;
			}
		} while (v != nullptr);

		if (flags.Test(DoCommandFlag::Execute) && v->type == VehicleType::Train) w = w->GetNextVehicle();
	} while (v->type == VehicleType::Train && (v = v->GetNextVehicle()) != nullptr);

	if (flags.Test(DoCommandFlag::Execute)) {
		/*
		 * Set the orders of the vehicle. Cannot do it earlier as we need
		 * the vehicle refitted before doing this, otherwise the moved
		 * cargo types might not match (passenger vs non-passenger)
		 */
		CommandCost result = Command<Commands::CloneOrder>::Do(flags, (share_orders ? CO_SHARE : CO_COPY), w_front->index, v_front->index);
		if (result.Failed()) {
			/* The vehicle has already been bought, so now it must be sold again. */
			Command<Commands::SellVehicle>::Do(flags, w_front->index, true, false, ClientID::Invalid);
			return { result, VehicleID::Invalid() };
		}

		/* Now clone the vehicle's name, if it has one. */
		if (!v_front->name.empty()) CloneVehicleName(v_front, w_front);

		/* Since we can't estimate the cost of cloning a vehicle accurately we must
		 * check whether the company has enough money manually. */
		if (!CheckCompanyHasMoney(total_cost)) {
			/* The vehicle has already been bought, so now it must be sold again. */
			Command<Commands::SellVehicle>::Do(flags, w_front->index, true, false, ClientID::Invalid);
			return { total_cost, VehicleID::Invalid() };
		}
	}

	return { total_cost, new_veh_id };
}

/**
 * Send all vehicles of type to depots
 * @param flags   the flags used for DoCommand()
 * @param service should the vehicles only get service in the depots
 * @param vli     identifier of the vehicle list
 * @return 0 for success and CMD_ERROR if no vehicle is able to go to depot
 */
static CommandCost SendAllVehiclesToDepot(DoCommandFlags flags, bool service, const VehicleListIdentifier &vli)
{
	VehicleList list;

	if (!GenerateVehicleSortList(&list, vli)) return CMD_ERROR;

	/* Send all the vehicles to a depot */
	bool had_success = false;
	for (uint i = 0; i < list.size(); i++) {
		const Vehicle *v = list[i];
		CommandCost ret = Command<Commands::SendVehicleToDepot>::Do(flags, v->index, (service ? DepotCommandFlag::Service : DepotCommandFlags{}) | DepotCommandFlag::DontCancel, {});

		if (ret.Succeeded()) {
			had_success = true;

			/* Return 0 if DoCommandFlag::Execute is not set this is a valid goto depot command)
			 * In this case we know that at least one vehicle can be sent to a depot
			 * and we will issue the command. We can now safely quit the loop, knowing
			 * it will succeed at least once. With DoCommandFlag::Execute we really need to send them to the depot */
			if (!flags.Test(DoCommandFlag::Execute)) break;
		}
	}

	return had_success ? CommandCost() : CMD_ERROR;
}

/**
 * Send a vehicle to the depot.
 * @param flags for command type
 * @param veh_id vehicle ID to send to the depot
 * @param depot_cmd DEPOT_ flags (see vehicle_type.h)
 * @param vli VehicleListIdentifier.
 * @return the cost of this operation or an error
 */
CommandCost CmdSendVehicleToDepot(DoCommandFlags flags, VehicleID veh_id, DepotCommandFlags depot_cmd, const VehicleListIdentifier &vli)
{
	if (depot_cmd.Test(DepotCommandFlag::MassSend)) {
		/* Mass goto depot requested */
		if (!vli.Valid()) return CMD_ERROR;
		return SendAllVehiclesToDepot(flags, depot_cmd.Test(DepotCommandFlag::Service), vli);
	}

	Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v)) return CMD_ERROR;
	if (!v->IsPrimaryVehicle()) return CMD_ERROR;

	return v->SendToDepot(flags, depot_cmd);
}

/**
 * Give a custom name to your vehicle
 * @param flags type of operation
 * @param veh_id vehicle ID to name
 * @param text the new name or an empty string when resetting to the default
 * @return the cost of this operation or an error
 */
CommandCost CmdRenameVehicle(DoCommandFlags flags, VehicleID veh_id, const std::string &text)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	bool reset = text.empty();

	if (!reset) {
		if (Utf8StringLength(text) >= MAX_LENGTH_VEHICLE_NAME_CHARS) return CMD_ERROR;
		if (!flags.Test(DoCommandFlag::AutoReplace) && !IsUniqueVehicleName(text)) return CommandCost(STR_ERROR_NAME_MUST_BE_UNIQUE);
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		if (reset) {
			v->name.clear();
		} else {
			v->name = text;
		}
		InvalidateWindowClassesData(GetWindowClassForVehicleType(v->type), 1);
		MarkWholeScreenDirty();
	}

	return CommandCost();
}


/**
 * Change the service interval of a vehicle
 * @param flags type of operation
 * @param veh_id vehicle ID that is being service-interval-changed
 * @param serv_int new service interval
 * @param is_custom service interval is custom flag
 * @param is_percent service interval is percentage flag
 * @return the cost of this operation or an error
 */
CommandCost CmdChangeServiceInt(DoCommandFlags flags, VehicleID veh_id, uint16_t serv_int, bool is_custom, bool is_percent)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	const Company *company = Company::Get(v->owner);
	is_percent = is_custom ? is_percent : company->settings.vehicle.servint_ispercent;

	if (is_custom) {
		if (serv_int != GetServiceIntervalClamped(serv_int, is_percent)) return CMD_ERROR;
	} else {
		serv_int = CompanyServiceInterval(company, v->type);
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		v->SetServiceInterval(serv_int);
		v->SetServiceIntervalIsCustom(is_custom);
		v->SetServiceIntervalIsPercent(is_percent);
		SetWindowDirty(WindowClass::VehicleDetails, v->index);
	}

	return CommandCost();
}

/**
 * Hold a vehicle to a speed from its cab (cab_view.h): the brake and the throttle of the cab view.
 * @param flags type of operation
 * @param veh_id the vehicle
 * @param limit the speed, in the units the vehicle shows (GetDisplaySpeed()); 0 lets it go as its orders say
 */
CommandCost CmdSetCabSpeedLimit(DoCommandFlags flags, VehicleID veh_id, uint16_t limit)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !v->IsPrimaryVehicle()) return CMD_ERROR;
	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	if (flags.Test(DoCommandFlag::Execute)) {
		v->cab_speed_limit = limit;
		SetWindowDirty(WindowClass::FirstPerson, 0);
		SetWindowDirty(WindowClass::VehicleView, v->index);
	}
	return CommandCost();
}

/**
 * Steer a vehicle from its cab (cab_view.h). A ship takes a heading: it leaves its shed for it and takes the track
 * nearest to it on every tile. Until the steering is taken off again: then the vehicle finds its way to its orders
 * anew. A road vehicle only that: it is driven freely instead (CmdCabDrive()).
 * @param flags type of operation
 * @param veh_id the vehicle
 * @param heading a ship: the Direction; or 0xFF for none, the vehicle goes as its orders say
 */
CommandCost CmdSetCabHeading(DoCommandFlags flags, VehicleID veh_id, uint8_t heading)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !v->IsPrimaryVehicle()) return CMD_ERROR;
	if (heading != 0xFF) {
		switch (v->type) {
			case VehicleType::Ship:
				if (heading >= 8) return CMD_ERROR;
				break;
			default:
				return CMD_ERROR;
		}
	}
	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	if (flags.Test(DoCommandFlag::Execute)) {
		if (v->type == VehicleType::Road) {
			v->cab_turn = Vehicle::CAB_TURN_NONE;
			RoadVehicle::From(v)->path.clear();
		} else {
			v->cab_heading = heading == 0xFF ? Direction::Invalid : static_cast<Direction>(heading);
		}
		if (v->type == VehicleType::Ship) Ship::From(v)->path.clear();
		SetWindowDirty(WindowClass::FirstPerson, 0);
		SetWindowDirty(WindowClass::VehicleView, v->index);
	}
	return CommandCost();
}

/**
 * Load or unload a road vehicle driven from its cab (cab_view.h) at a drive-through stop of its company, a step at a
 * time (CabCargoTick()); or stop doing so.
 * @param flags type of operation
 * @param veh_id the vehicle
 * @param op Vehicle::CAB_CARGO_LOAD, Vehicle::CAB_CARGO_UNLOAD, or Vehicle::CAB_CARGO_NONE to stop
 */
CommandCost CmdCabCargo(DoCommandFlags flags, VehicleID veh_id, uint8_t op)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !v->IsPrimaryVehicle() || v->type != VehicleType::Road || v->vehstatus.Test(VehState::Crashed)) return CMD_ERROR;
	if (op > Vehicle::CAB_CARGO_UNLOAD) return CMD_ERROR;
	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	if (op == Vehicle::CAB_CARGO_NONE) {
		/* Stopped, its money paid for what it delivered. */
		if (flags.Test(DoCommandFlag::Execute) && v->cab_cargo != Vehicle::CAB_CARGO_NONE) CabCargoStop(v);
		return CommandCost();
	}
	/* The player drives it: on its route it loads as its orders say. */
	if (!v->cab_free || v->cab_rejoin) return CommandCost(STR_ERROR_CAB_NOT_DRIVEN);
	if (v->current_order.IsType(OT_LOADING)) return CommandCost(STR_ERROR_CAB_NOT_DRIVEN);
	Station *st = CabCargoStation(v);
	if (st == nullptr) return CommandCost(STR_ERROR_CAB_NOT_AT_STOP);

	const bool unload = op == Vehicle::CAB_CARGO_UNLOAD;
	bool any = false, room = false, waiting = false, accepted = false;
	for (const Vehicle *u = v; u != nullptr; u = u->Next()) {
		if (u->cargo_cap == 0 || u->cargo_type == _road_vehicle_cargo) continue;
		const GoodsEntry &ge = st->goods[u->cargo_type];
		if (u->cargo.StoredCount() > 0) {
			any = true;
			if (ge.status.Test(GoodsEntry::State::Acceptance)) accepted = true;
		}
		if (u->cargo.StoredCount() < u->cargo_cap) {
			room = true;
			if (ge.TotalCount() > 0) waiting = true;
		}
	}
	if (unload) {
		if (!any) return CommandCost(STR_ERROR_CAB_EMPTY);
		/* Not where the station does not take it (the player, 27. 10.: "it won't unload at a stop that does not take it"). */
		if (!accepted) return CommandCost(STR_ERROR_CAB_NOT_ACCEPTED);
	} else {
		if (!room) return CommandCost(STR_ERROR_CAB_FULL);
		if (!waiting) return CommandCost(STR_ERROR_CAB_NOTHING_WAITING);
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		CabCargoStart(v, st, unload);
		SetWindowDirty(WindowClass::FirstPerson, 0);
	}
	return CommandCost();
}

/**
 * A control of the desk of a train driven from its cab (Train::cab_driven; the player, 31. 10.: "the realistic controls
 * and the simulation of the driving"): the player takes it over or lets go, moves the throttle, a brake, the reverser.
 * Let go, the controls go back to rest and the game drives the train again by its orders and the signals.
 * @param flags type of operation
 * @param veh_id the train
 * @param control which (TrainCabControl)
 * @param value its new value
 */
CommandCost CmdTrainCabControl(DoCommandFlags flags, VehicleID veh_id, uint8_t control, uint8_t value)
{
	Train *t = Train::GetIfValid(veh_id);
	if (t == nullptr || !t->IsFrontEngine()) return CMD_ERROR;
	if (control >= to_underlying(TrainCabControl::End)) return CMD_ERROR;
	CommandCost ret = CheckOwnership(t->owner);
	if (ret.Failed()) return ret;

	if (flags.Test(DoCommandFlag::Execute)) {
		switch (static_cast<TrainCabControl>(control)) {
			case TrainCabControl::Driven:
				t->cab_driven = value != 0;
				if (!t->cab_driven) {
					t->cab_power = t->cab_dynamic = t->cab_brake = t->cab_engine_brake = 0;
					t->cab_emergency = false;
					t->cab_reverser = 1;
					t->cab_pantograph_down = false;
					if (t->force_proceed == TFP_SIGNAL) t->force_proceed = TFP_NONE;
				}
				break;
			case TrainCabControl::Power: t->cab_power = value; break;
			case TrainCabControl::Dynamic: t->cab_dynamic = value; break;
			case TrainCabControl::Brake: t->cab_brake = value; break;
			case TrainCabControl::EngineBrake: t->cab_engine_brake = value; break;
			case TrainCabControl::Emergency: t->cab_emergency = value != 0; break;
			case TrainCabControl::Reverser: t->cab_reverser = std::min<uint8_t>(value, 1); break;
			case TrainCabControl::Pantograph: t->cab_pantograph_down = value != 0; break;
			default: NOT_REACHED();
		}
		SetWindowDirty(WindowClass::FirstPerson, 0);
		SetWindowDirty(WindowClass::VehicleView, t->index);
	}
	return CommandCost();
}

/**
 * Drive a vehicle freely from its cab (cab_drive.h): a road vehicle off the road, a ship anywhere on the water and an
 * aircraft anywhere in the air, at any angle, a step left or right at a time (an aircraft a step higher or lower too);
 * asked back to its orders it goes on as usual from the next tile it can (an aircraft at once, to its airport).
 * @param flags type of operation
 * @param veh_id the vehicle
 * @param op what to do, a CabDriveOp
 */
CommandCost CmdCabDrive(DoCommandFlags flags, VehicleID veh_id, uint8_t op)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !v->IsPrimaryVehicle() || v->vehstatus.Test(VehState::Crashed)) return CMD_ERROR;
	if (op > to_underlying(CabDriveOp::Depart)) return CMD_ERROR;
	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;
	const CabDriveOp what = static_cast<CabDriveOp>(op);
	/* From the driver's stand of a train (the player, test5: "the button couples and decouples only at the side of the
	 * engine where the driver's stand is now; at the stand on the side where no wagons are coupled the button does
	 * nothing"): standing only. At the front, coupled to what stands before it; at the back, the wagons behind the
	 * engine decoupled, or, the engine alone, coupled to what stands behind it. Else nothing. */
	if (what == CabDriveOp::Drop) {
		/* The cargo let go by hand (the player, 21. 11.: "we will bomb; a button 'dump the cargo'; ships no"): only an
		 * aircraft, and only one in the air -- flown from its cab or on its way, not taking off, landing or already on
		 * a raid of the crosshair. What goes is what a raid drops, by the raid's own rule (CmdRaid()): a bomb for each
		 * car of explosives aboard, whatever else it carries; with none, it has to be empty, and it is the smoke. */
		if (v->type != VehicleType::Aircraft) return CMD_ERROR;
		Aircraft *a = Aircraft::From(v);
		if (!a->IsNormalAircraft()) return CMD_ERROR;
		if (a->state != FLYING || a->raid_target != INVALID_TILE) return CommandCost(STR_ERROR_AIRCRAFT_MUST_BE_IN_THE_AIR);
		if (!CarriesExplosiveCar(a)) {
			for (const Vehicle *u = v; u != nullptr; u = u->Next()) {
				if (u->cargo.TotalCount() != 0) return CommandCost(STR_ERROR_AIRCRAFT_MUST_BE_EMPTY);
			}
		}
		if (flags.Test(DoCommandFlag::Execute)) {
			/* Where it is: an aircraft on its way has no tile of its own in the air (only one flown freely is given
			 * one, AircraftFreeController()), so the tile under its place. */
			const TileIndex under = TileVirtXY(a->x_pos, a->y_pos);
			if (_show_train_orientation) {
				IConsolePrint(CC_INFO, "vysypat: letadlo {} nad ({},{}) vyska {} smer {} - {}", a->unitnumber, TileX(under), TileY(under), a->z_pos,
						to_underlying(a->direction), CarriesExplosiveCar(a) ? "bomby" : "dym");
			}
			DropRaidPayload(a, under, a->direction);
			SetWindowDirty(WindowClass::FirstPerson, 0);
			SetWindowDirty(WindowClass::VehicleView, a->index);
		}
		return CommandCost();
	}
	if (what == CabDriveOp::Fire) {
		/* A shot straight ahead (the player, 21. 11.: "we will shoot rockets straight before the helicopter, and with no
		 * explosives aboard it shoots the machine gun ahead of itself; the damage the same as the bombing with or without
		 * explosives"): an aircraft in the air, as the dumping above. A car of explosives aboard makes it a rocket, and
		 * that car's explosives go with it, one car a shot (the ship's rule, ShipRaidFire()); without, the machine gun,
		 * whatever else is aboard -- the smoke of a raid where it hits. */
		if (v->type != VehicleType::Aircraft) return CMD_ERROR;
		Aircraft *a = Aircraft::From(v);
		if (!a->IsNormalAircraft()) return CMD_ERROR;
		if (a->state != FLYING || a->raid_target != INVALID_TILE) return CommandCost(STR_ERROR_AIRCRAFT_MUST_BE_IN_THE_AIR);
		if (flags.Test(DoCommandFlag::Execute)) {
			/* Ahead: the heading it is flown on from its cab, else the way it points. */
			const int yaw = a->cab_free ? a->cab_yaw : DirectionToCabYaw(a->direction);
			const int reach = CAB_SHOT_REACH * TILE_SIZE;
			const int tx = std::clamp<int>(a->x_pos + CabCos(yaw) * reach / 256, TILE_SIZE, static_cast<int>(Map::MaxX() - 1) * TILE_SIZE);
			const int ty = std::clamp<int>(a->y_pos + CabSin(yaw) * reach / 256, TILE_SIZE, static_cast<int>(Map::MaxY() - 1) * TILE_SIZE);
			const TileIndex target = TileVirtXY(tx, ty);
			std::vector<RoadVehicle *> cars = ExplosiveCarsAboard(a);
			const bool armed = !cars.empty();
			if (armed) SpendExplosives(cars.front());
			if (_show_train_orientation) {
				IConsolePrint(CC_INFO, "strelba: letadlo {} z ({},{}) vyska {} na ({},{}) - {}", a->unitnumber, TileX(TileVirtXY(a->x_pos, a->y_pos)),
						TileY(TileVirtXY(a->x_pos, a->y_pos)), a->z_pos, TileX(target), TileY(target), armed ? "raketa" : "kulomet");
			}
			if (!FireRaidRocket(a->x_pos, a->y_pos, a->z_pos, target, a->owner, armed)) {
				if (armed) {
					DropRaidBomb(target, a->owner);
				} else {
					DropRaidSmoke(target, CabYawToDirection(yaw), a->owner);
				}
			}
			SetWindowDirty(WindowClass::FirstPerson, 0);
			SetWindowDirty(WindowClass::VehicleView, a->index);
		}
		return CommandCost();
	}
	if (what == CabDriveOp::Depart) {
		/* Up in the cab of a vehicle loading at a station (the player's jizda.log, 20. 12.: a train standing at a
		 * platform, "nakladka", Up pressed and nothing -- Up only raised the limit of its speed, the loading held it):
		 * its loading of this stop ends as it would by its order -- what it brings unloaded, nothing more loaded, no
		 * time waited -- and it leaves the usual way, on to its next order. Only the copy of the order it works on. */
		if (!v->current_order.IsType(OT_LOADING)) return CMD_ERROR;
		if (flags.Test(DoCommandFlag::Execute)) {
			v->current_order.SetLoadType(OrderLoadType::NoLoad);
			v->current_order.SetWaitTime(0);
			v->current_order.SetWaitTimetabled(false);
			SetWindowDirty(WindowClass::FirstPerson, 0);
			SetWindowDirty(WindowClass::VehicleView, v->index);
		}
		return CommandCost();
	}
	if (what == CabDriveOp::Stand) {
		/* The driver to the stand at the other end of a standing train (ChangeTrainStand()). */
		if (v->type != VehicleType::Train) return CMD_ERROR;
		Train *t = Train::From(v);
		if (t->cur_speed != 0 || !t->IsFrontEngine() || t->breakdown_ctr != 0) return CMD_ERROR;
		if (flags.Test(DoCommandFlag::Execute)) ChangeTrainStand(t);
		return CommandCost();
	}
	if (what == CabDriveOp::CoupleFront || what == CabDriveOp::CoupleRear) {
		if (v->type != VehicleType::Train) return CMD_ERROR;
		Train *t = Train::From(v);
		if (t->cur_speed != 0 || !t->IsFrontEngine()) return CommandCost();
		const bool rear = what == CabDriveOp::CoupleRear;
		if (rear && t->GetNextUnit() != nullptr) {
			if (flags.Test(DoCommandFlag::Execute)) {
				/* The driver stays at the stand he decoupled from: the engine left alone goes the way it went (pushing,
				 * backwards) -- else it went forwards again, the driver was at its other end looking away from the wagons
				 * he had just left, and the button there coupled nothing. */
				const bool backwards = t->IsDrivingBackwards();
				const VehicleID id = t->index;
				TryDecoupleAtStation(t, 0, false, OrderLoadType::LoadIfPossible, OrderUnloadType::UnloadIfPossible, 0, StationID::Invalid(), false);
				Train *left = Train::GetIfValid(id);
				if (left != nullptr && left->IsFrontEngine() && left->IsDrivingBackwards() != backwards) ChangeTrainStand(left);
			}
			return CommandCost();
		}
		return CoupleTrainByHand(flags, t, rear);
	}
	if (v->type == VehicleType::Aircraft && (what == CabDriveOp::Hover || what == CabDriveOp::Forward)) {
		/* A helicopter stops in the air and hangs there, and goes on again (the player, 22. 11., in the Mi-24: "the
		 * arrows up and down as in the submarine, forwards and backwards; I cannot stop in place"): its cab_reverse,
		 * which an aircraft has no other use for, is its hanging (AircraftFreeController()). */
		const Aircraft *a = Aircraft::From(v);
		if (a->subtype != AIR_HELICOPTER || a->state != FLYING || !v->cab_free || v->cab_rejoin) return CMD_ERROR;
		if (flags.Test(DoCommandFlag::Execute)) {
			v->cab_reverse = what == CabDriveOp::Hover;
			v->cab_speed_limit = CAB_SLOWEST;
			SetWindowDirty(WindowClass::FirstPerson, 0);
			SetWindowDirty(WindowClass::VehicleView, v->index);
		}
		return CommandCost();
	}
	const bool height = what == CabDriveOp::Up || what == CabDriveOp::Down;
	/* Backwards only a road vehicle or a ship driven freely already (a ship: the player, 16. 11., in the submarine,
	 * "I cannot stop it, let alone back up"). */
	const bool backwards = what == CabDriveOp::Reverse || what == CabDriveOp::Forward;
	if (backwards && ((v->type != VehicleType::Road && v->type != VehicleType::Ship) || !v->cab_free)) return CMD_ERROR;

	if (v->type == VehicleType::Road) {
		const RoadVehicle *rv = RoadVehicle::From(v);
		if (height) return CMD_ERROR;
		if (what == CabDriveOp::Free) {
			/* On the road: not a tram, not in its depot, a tunnel (nor at its mouth, the game drives it through) or a bay; its
			 * trailers come after it (RoadVehPullChain()). */
			if (RoadTypeIsTram(rv->roadtype)) return CMD_ERROR;
			if (!v->cab_free && (rv->IsInDepot() || rv->state == RVSB_WORMHOLE || IsBayRoadStopTile(rv->tile) || rv->IsCarried() || IsTunnelTile(rv->tile))) return CMD_ERROR;
		} else if (!v->cab_free) {
			return CMD_ERROR; // on the road, driven freely first
		}
	} else if (v->type == VehicleType::Ship) {
		const Ship *s = Ship::From(v);
		if (height) return CMD_ERROR;
		/* Anywhere on the water, not in its shed or a tunnel; with its first turn too. */
		if (what == CabDriveOp::Free && !v->cab_free && (s->IsInDepot() || s->state == Track::Wormhole)) return CMD_ERROR;
		if (what == CabDriveOp::Rejoin && !v->cab_free) return CMD_ERROR;
	} else if (v->type == VehicleType::Train) {
		/* A train: left or right is its way at its next switch (Vehicle::cab_turn, CabWishedTracks() of train_cmd.cpp);
		 * the road it booked through it given back, to be booked again that way. */
		if (what != CabDriveOp::Left && what != CabDriveOp::Right) return CMD_ERROR;
		if (!Train::From(v)->IsFrontEngine()) return CMD_ERROR;
		if (flags.Test(DoCommandFlag::Execute)) {
			v->cab_turn = what == CabDriveOp::Left ? 0 : 1;
			FreeTrainTrackReservation(Train::From(v));
			SetWindowDirty(WindowClass::FirstPerson, 0);
		}
		return CommandCost();
	} else if (v->type == VehicleType::Aircraft) {
		/* In the air, on its way or circling its airport; not taking off or landing. */
		if (what == CabDriveOp::Rejoin) {
			if (!v->cab_free) return CMD_ERROR;
		} else if (!v->cab_free && Aircraft::From(v)->state != FLYING) {
			return CMD_ERROR;
		}
	} else {
		return CMD_ERROR;
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		auto start = [v]() {
			/* Every piece: the trailers of a lorry go after it, off the road themselves (RoadVehPullChain()). */
			for (Vehicle *u = v; u != nullptr; u = u->Next()) {
				u->cab_free = true;
				u->cab_rejoin = false;
				u->cab_turn = Vehicle::CAB_TURN_NONE;
				u->cab_heading = Direction::Invalid;
				u->cab_yaw = static_cast<uint8_t>(DirectionToCabYaw(u->direction));
				u->cab_px = u->x_pos * CAB_SUBUNIT + CAB_SUBUNIT / 2;
				u->cab_py = u->y_pos * CAB_SUBUNIT + CAB_SUBUNIT / 2;
				u->cab_altitude = static_cast<uint16_t>(std::clamp(u->z_pos, 0, static_cast<int>(UINT16_MAX)));
			}
			if (v->type == VehicleType::Road) RoadVehicle::From(v)->path.clear();
			if (v->type == VehicleType::Ship) Ship::From(v)->path.clear();
		};
		switch (what) {
			case CabDriveOp::Free:
				/* Driven freely already and on the way back to the orders: driven again. */
				if (v->cab_free) {
					for (Vehicle *u = v; u != nullptr; u = u->Next()) u->cab_rejoin = false;
				} else {
					start();
				}
				break;
			case CabDriveOp::Up:
			case CabDriveOp::Down: {
				/* As high as its flight levels go, as low as half the lowest (as a raid comes down). */
				if (!v->cab_free) start();
				int low, high;
				GetAircraftFlightLevelBounds(v, &low, &high);
				low -= AIRCRAFT_MIN_FLYING_ALTITUDE / 2;
				int want = std::clamp(static_cast<int>(v->cab_altitude) + (what == CabDriveOp::Up ? CAB_ALTITUDE_STEP : -CAB_ALTITUDE_STEP), low, high);
				/* Up once more at the highest flight level: as high as the rocket takes the Buran, into space (the player
				 * 2. 1. 2027: "když vystoupam uplně nahoru měl by se otevřít interier vesmir", flying the Buran by hand);
				 * down from there: back to the highest level. */
				extern int CabFreeCeiling(const Vehicle *v, int high);
				const int ceiling = CabFreeCeiling(v, high);
				if (what == CabDriveOp::Up && ceiling > high && static_cast<int>(v->cab_altitude) >= high) want = ceiling;
				if (what == CabDriveOp::Down && static_cast<int>(v->cab_altitude) > high) want = high;
				v->cab_altitude = static_cast<uint16_t>(want);
				break;
			}
			case CabDriveOp::Left:
			case CabDriveOp::Right:
				if (!v->cab_free) start();
				/* A road vehicle turns only as it goes, forwards or backwards: standing, its wheels turn it nowhere (the
				 * player, test5: "the car will not turn if it does not go, if it does not move"). */
				if (v->type == VehicleType::Road && v->cur_speed == 0) break;
				v->cab_yaw = static_cast<uint8_t>((v->cab_yaw + (what == CabDriveOp::Left ? CAB_YAW_STEP : -CAB_YAW_STEP)) & (CAB_YAW_TURN - 1));
				break;
			case CabDriveOp::Rejoin:
				/* To the road forwards. */
				v->cab_rejoin = true;
				v->cab_reverse = false;
				break;
			case CabDriveOp::Reverse:
				v->cab_reverse = true;
				v->cab_speed_limit = Vehicle::CAB_REVERSE_SPEED;
				break;
			case CabDriveOp::Forward:
				v->cab_reverse = false;
				v->cab_speed_limit = CAB_SLOWEST;
				break;
		}
		SetWindowDirty(WindowClass::FirstPerson, 0);
		SetWindowDirty(WindowClass::VehicleView, v->index);
	}
	return CommandCost();
}
