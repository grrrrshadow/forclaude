/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file rail_sharing.h Tracks shared between companies (the player, 26. 12.: "hrači to musí jeden druhymu povolit. v
 * seznamu společností daj zelenou firmam kterym povoli vjezd na svoje koleje", "sdílení by muselo být v nastavení
 * vypnutelné", "mašinka se nesmi v žadnem připadě připojit k cizim vagonum jineho hrače", "jestli mašinka muže odpojit
 * vagony na cizim nadraži"). The idea after the infrastructure sharing of IS2 as JGR's patch pack carries it, freely:
 * here each company says whom it lets on its tracks, and whether they may detach wagons at its stations.
 *
 * Leave taken back: a train of that company on the tracks drives out and is not let back on (RailSharingMayEnter());
 * one standing still there the owner of the tracks may have towed away; one still there three months later is sold, the
 * money to its owner (rail_sharing.cpp).
 */

#ifndef RAIL_SHARING_H
#define RAIL_SHARING_H

#include "company_base.h"
#include "settings_type.h"
#include "tile_map.h"
#include "command_type.h"
#include "vehicle_type.h"

/** May the trains of veh_owner on the tracks of infra_owner? */
inline bool RailSharingAllows(Owner veh_owner, Owner infra_owner)
{
	if (infra_owner == veh_owner || infra_owner == OWNER_NONE) return true;
	if (!_settings_game.economy.rail_sharing || !Company::IsValidID(veh_owner)) return false;
	const Company *c = Company::GetIfValid(infra_owner);
	return c != nullptr && c->rail_sharing_allowed.Test(veh_owner);
}

/**
 * May a train of veh_owner from old_tile on to new_tile? Where it is let, and on along the tracks of the same owner it is
 * already on without leave: that is its way out ("odjede ven"), and in from anywhere else it is not let.
 */
struct Vehicle;
struct Train;
bool RailSharingTowIgnoresLeave(const Vehicle *v);
bool RailSharingTowPair(const Train *a, const Train *b);
bool RailSharingForeignTowPossible(const Train *head, Owner by);

/** While a foreign tow is being put down in a depot search: whose depots count (INVALID_OWNER any). */
extern Owner _rail_sharing_depot_owner;

inline bool RailSharingMayEnter(const Vehicle *v, Owner veh_owner, TileIndex old_tile, TileIndex new_tile)
{
	const Owner owner = GetTileOwner(new_tile);
	if (RailSharingAllows(veh_owner, owner)) return true;
	/* The tow of the track owner with a foreign train it was called for: anywhere ("protože tahne cizí vlak muže na
	 * cizí koleje i kdyby to měla zakázany"). */
	if (v != nullptr && RailSharingTowIgnoresLeave(v)) return true;
	return IsValidTile(old_tile) && old_tile != new_tile && !IsTileType(old_tile, TileType::Void) && GetTileOwner(old_tile) == owner;
}

/** Are tracks of the two owners one signal block? With the sharing on all are: a train of another may be on them. */
inline bool RailSharingOneSignalBlock(Owner o1, Owner o2)
{
	return o1 == o2 || _settings_game.economy.rail_sharing;
}

/** May veh_owner detach wagons at a station of station_owner? */
inline bool RailSharingMayDetach(Owner veh_owner, Owner station_owner)
{
	if (station_owner == veh_owner || station_owner == OWNER_NONE) return true;
	if (!RailSharingAllows(veh_owner, station_owner)) return false;
	const Company *c = Company::GetIfValid(station_owner);
	return c != nullptr && c->rail_sharing_detach.Test(veh_owner);
}

bool RailSharingMayDetachHere(const Train *v);
bool RailSharingSettingChange(int32_t &new_value);
void RailSharingSettingChanged(int32_t new_value);
void RailSharingCompanyGone(Owner old_owner, Owner new_owner);

CommandCost CmdSetRailSharing(DoCommandFlags flags, CompanyID other, bool allowed, bool detach);
CommandCost CmdSetForeignTow(DoCommandFlags flags, VehicleID veh_id, bool call);
void RailSharingPutDownTowed(Train *casualty, TileIndex depot);

DEF_CMD_TRAIT(Commands::SetRailSharing, CmdSetRailSharing, {}, CommandType::CompanySetting)
DEF_CMD_TRAIT(Commands::SetForeignTow, CmdSetForeignTow, CommandFlag::Location, CommandType::VehicleManagement)

#endif /* RAIL_SHARING_H */
