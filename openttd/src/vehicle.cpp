/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file vehicle.cpp Base implementations of all vehicles. */

#include "stdafx.h"
#include "error.h"
#include "roadveh.h"
#include "ship.h"
#include "spritecache.h"
#include "timetable.h"
#include "viewport_func.h"
#include "three_d.h"
#include "three_d_vehicle_object.h"
#include "three_d_ufo.h"
#include "three_d_objects.h"
#include "blitter/factory.hpp"
#include "news_func.h"
#include "command_func.h"
#include "company_func.h"
#include "train.h"
#include "aircraft.h"
#include "newgrf_debug.h"
#include "newgrf_sound.h"
#include "newgrf_station.h"
#include "group_gui.h"
#include "strings_func.h"
#include "zoom_func.h"
#include "vehicle_func.h"
#include "console_func.h"
#include "autoreplace_func.h"
#include "autoreplace_gui.h"
#include "station_base.h"
#include "depot_base.h"
#include "ai/ai.hpp"
#include "depot_func.h"
#include "network/network.h"
#include "core/pool_func.hpp"
#include "economy_base.h"
#include "articulated_vehicles.h"
#include "roadstop_base.h"
#include "core/random_func.hpp"
#include "core/backup_type.hpp"
#include "core/container_func.hpp"
#include "order_backup.h"
#include "sound_func.h"
#include "effectvehicle_func.h"
#include "effectvehicle_base.h"
#include "vehiclelist.h"
#include "bridge_map.h"
#include "tunnel_map.h"
#include "depot_map.h"
#include "gamelog.h"
#include "linkgraph/linkgraph.h"
#include "linkgraph/refresh.h"
#include "framerate_type.h"
#include "autoreplace_cmd.h"
#include "misc_cmd.h"
#include "train_cmd.h"
#include "vehicle_cmd.h"
#include "newgrf_roadstop.h"
#include "timer/timer.h"
#include "timer/timer_game_calendar.h"
#include "timer/timer_game_economy.h"
#include "timer/timer_game_tick.h"

#include "table/strings.h"

#include "road_on_rail.h"

#include "round_track.h"

#include <unordered_map>

#include "rail_sharing.h"

#include "planets.h"

#include "safeguards.h"

/** @{
 * Number of bits in the hash to use from each vehicle coord. */
static const uint GEN_HASHX_BITS = 6;
static const uint GEN_HASHY_BITS = 6;
/** @} */

/** @{
 * Size of each hash bucket. */
static const uint GEN_HASHX_BUCKET_BITS = 7;
static const uint GEN_HASHY_BUCKET_BITS = 6;
/** @} */

/* Compute hash for vehicle coord */
static inline uint GetViewportHashX(int x)
{
	return GB(x, GEN_HASHX_BUCKET_BITS + ZOOM_BASE_SHIFT, GEN_HASHX_BITS);
}

static inline uint GetViewportHashY(int y)
{
	return GB(y, GEN_HASHY_BUCKET_BITS + ZOOM_BASE_SHIFT, GEN_HASHY_BITS) << GEN_HASHX_BITS;
}

static inline uint GetViewportHash(int x, int y)
{
	return GetViewportHashX(x) + GetViewportHashY(y);
}

/** @{
 * Maximum size until hash repeats. */
static const uint GEN_HASHX_SIZE = 1 << (GEN_HASHX_BUCKET_BITS + GEN_HASHX_BITS + ZOOM_BASE_SHIFT);
static const uint GEN_HASHY_SIZE = 1 << (GEN_HASHY_BUCKET_BITS + GEN_HASHY_BITS + ZOOM_BASE_SHIFT);
/** @} */

/** @{
 * Increments to reach next bucket in hash table. */
static const uint GEN_HASHX_INC = 1;
static const uint GEN_HASHY_INC = 1 << GEN_HASHX_BITS;
/** @} */

/** @{
 * Mask to wrap-around buckets. */
static const uint GEN_HASHX_MASK =  (1 << GEN_HASHX_BITS) - 1;
static const uint GEN_HASHY_MASK = ((1 << GEN_HASHY_BITS) - 1) << GEN_HASHX_BITS;
/** @} */

/** The pool with all our precious vehicles. */
VehiclePool _vehicle_pool("Vehicle");
INSTANTIATE_POOL_METHODS(Vehicle)


/**
 * Determine shared bounds of all sprites.
 * @param[out] bounds Shared bounds.
 */
void VehicleSpriteSeq::GetBounds(Rect *bounds) const
{
	bounds->left = bounds->top = bounds->right = bounds->bottom = 0;
	for (uint i = 0; i < this->count; ++i) {
		/* A vehicle drawn from its 3D object: not its sprite made for this, but where it will be from the object's
		 * size (asked in the game's tick, wherever the player looks from). */
		Rect r;
		if (!GetThreeDObjectSpriteBounds(this->seq[i].sprite, r)) {
			const Sprite *spr = GetSprite(this->seq[i].sprite, SpriteType::Normal);
			r.left = spr->x_offs;
			r.top = spr->y_offs;
			r.right = spr->width + spr->x_offs - 1;
			r.bottom = spr->height + spr->y_offs - 1;
		}
		if (i == 0) {
			*bounds = r;
		} else {
			if (r.left < bounds->left) bounds->left = r.left;
			if (r.top < bounds->top) bounds->top = r.top;
			if (r.right > bounds->right) bounds->right = r.right;
			if (r.bottom > bounds->bottom) bounds->bottom = r.bottom;
		}
	}
}

/**
 * Draw the sprite sequence.
 * @param x X position
 * @param y Y position
 * @param default_pal Vehicle palette
 * @param force_pal Whether to ignore individual palettes, and draw everything with \a default_pal.
 */
void VehicleSpriteSeq::Draw(int x, int y, PaletteID default_pal, bool force_pal) const
{
	for (uint i = 0; i < this->count; ++i) {
		PaletteID pal = force_pal || !this->seq[i].pal ? default_pal : this->seq[i].pal;
		DrawSprite(this->seq[i].sprite, pal, x, y);
	}
}

/**
 * Function to tell if a vehicle needs to be autorenewed
 * @param *c The vehicle owner
 * @param use_renew_setting Should the company renew setting be considered?
 * @return true if the vehicle is old enough for replacement
 */
bool Vehicle::NeedsAutorenewing(const Company *c, bool use_renew_setting) const
{
	/* We can always generate the Company pointer when we have the vehicle.
	 * However this takes time and since the Company pointer is often present
	 * when this function is called then it's faster to pass the pointer as an
	 * argument rather than finding it again. */
	assert(c == Company::Get(this->owner));

	if (use_renew_setting && !c->settings.engine_renew) return false;
	if (this->age - this->max_age < (c->settings.engine_renew_months * 30)) return false;

	/* Only engines need renewing */
	if (this->type == VehicleType::Train && !Train::From(this)->IsEngine()) return false;

	return true;
}

/**
 * Service a vehicle and all subsequent vehicles in the consist
 *
 * @param *v The vehicle or vehicle chain being serviced
 */
void VehicleServiceInDepot(Vehicle *v)
{
	assert(v != nullptr);
	SetWindowDirty(WindowClass::VehicleDetails, v->index); // ensure that last service date and reliability are updated

	do {
		v->date_of_last_service = TimerGameEconomy::date;
		v->date_of_last_service_newgrf = TimerGameCalendar::date;
		v->breakdowns_since_last_service = 0;
		/* Looked after, a vehicle never comes out of a shed in worse shape than
		 * it went in. Ordinarily a service sets it to whatever the engine model
		 * is worth now, and a model past its prime is worth less every year, so
		 * a service is how an old engine's reliability actually falls. With the
		 * player's upkeep paid for, the best it has ever been is what it keeps.
		 * See _settings_game.vehicle.engine_care. */
		if (_settings_game.vehicle.engine_care) {
			v->reliability = std::max<uint16_t>(v->reliability, v->GetEngine()->reliability);
		} else {
			v->reliability = v->GetEngine()->reliability;
		}
		/* Prevent vehicles from breaking down directly after exiting the depot. */
		v->breakdown_chance /= 4;
		if (_settings_game.difficulty.vehicle_breakdowns == VehicleBreakdowns::Reduced) v->breakdown_chance = 0; // on reduced breakdown
		v = v->Next();
	} while (v != nullptr && v->HasEngineType());
}

/**
 * Check if the vehicle needs to go to a depot in near future (if a opportunity presents itself) for service or replacement.
 *
 * @see NeedsAutomaticServicing()
 * @return true if the vehicle should go to a depot if a opportunity presents itself.
 */
bool Vehicle::NeedsServicing() const
{
	/* Stopped or crashed vehicles will not move, as such making unmovable
	 * vehicles to go for service is lame. */
	if (this->vehstatus.Any({VehState::Stopped, VehState::Crashed})) return false;

	/* Are we ready for the next service cycle? */
	const Company *c = Company::Get(this->owner);

	/* Service intervals can be measured in different units, which we handle individually. */
	if (this->ServiceIntervalIsPercent()) {
		/* Service interval is in percents. */
		if (this->reliability >= this->GetEngine()->reliability * (100 - this->GetServiceInterval()) / 100) return false;
	} else if (TimerGameEconomy::UsingWallclockUnits()) {
		/* Service interval is in minutes. */
		if (this->date_of_last_service + (this->GetServiceInterval() * EconomyTime::DAYS_IN_ECONOMY_MONTH) >= TimerGameEconomy::date) return false;
	} else {
		/* Service interval is in days. */
		if (this->date_of_last_service + this->GetServiceInterval() >= TimerGameEconomy::date) return false;
	}

	/* If we're servicing anyway, because we have not disabled servicing when
	 * there are no breakdowns or we are playing with breakdowns, bail out. */
	if (!_settings_game.order.no_servicing_if_no_breakdowns ||
			_settings_game.difficulty.vehicle_breakdowns != VehicleBreakdowns::None) {
		return true;
	}

	/* Test whether there is some pending autoreplace.
	 * Note: We do this after the service-interval test.
	 * There are a lot more reasons for autoreplace to fail than we can test here reasonably. */
	bool pending_replace = false;
	Money needed_money = c->settings.engine_renew_money;
	if (needed_money > GetAvailableMoney(c->index)) return false;

	for (const Vehicle *v = this; v != nullptr; v = (v->type == VehicleType::Train) ? Train::From(v)->GetNextUnit() : nullptr) {
		bool replace_when_old = false;
		EngineID new_engine = EngineReplacementForCompany(c, v->engine_type, v->group_id, &replace_when_old);

		/* Check engine availability */
		if (new_engine == EngineID::Invalid() || !Engine::Get(new_engine)->company_avail.Test(v->owner)) continue;
		/* Is the vehicle old if we are not always replacing? */
		if (replace_when_old && !v->NeedsAutorenewing(c, false)) continue;

		/* Check refittability */
		CargoTypes available_cargo_types, union_mask;
		GetArticulatedRefitMasks(new_engine, true, &union_mask, &available_cargo_types);
		/* Is there anything to refit? */
		if (union_mask.Any()) {
			CargoType cargo_type;
			CargoTypes cargo_mask = GetCargoTypesOfArticulatedVehicle(v, &cargo_type);
			if (cargo_mask.Count() > 1) {
				CargoTypes new_engine_default_cargoes = GetCargoTypesOfArticulatedParts(new_engine);
				if ((cargo_mask & new_engine_default_cargoes) != cargo_mask) {
					/* We cannot refit to mixed cargoes in an automated way */
					continue;
				}
				/* engine_type is already a mixed cargo type which matches the incoming vehicle by default, no refit required */
			} else {
				/* Did the old vehicle carry anything? */
				if (IsValidCargoType(cargo_type)) {
					/* We can't refit the vehicle to carry the cargo we want */
					if (!available_cargo_types.Test(cargo_type)) continue;
				}
			}
		}

		/* Check money.
		 * We want 2*(the price of the new vehicle) without looking at the value of the vehicle we are going to sell. */
		pending_replace = true;
		needed_money += 2 * Engine::Get(new_engine)->GetCost();
		if (needed_money > GetAvailableMoney(c->index)) return false;
	}

	return pending_replace;
}

/**
 * Checks if the current order should be interrupted for a service-in-depot order.
 * @see NeedsServicing()
 * @return true if the current order should be interrupted.
 */
bool Vehicle::NeedsAutomaticServicing() const
{
	if (this->HasDepotOrder()) return false;
	if (this->current_order.IsType(OT_LOADING)) return false;
	if (this->current_order.IsType(OT_GOTO_DEPOT) && !this->current_order.GetDepotOrderType().Test(OrderDepotTypeFlag::Service)) return false;
	return NeedsServicing();
}

uint Vehicle::Crash(bool)
{
	assert(!this->vehstatus.Test(VehState::Crashed));
	assert(this->Previous() == nullptr); // IsPrimaryVehicle fails for free-wagon-chains

	uint pass = 0;
	/* Stop the vehicle. */
	if (this->IsPrimaryVehicle()) this->vehstatus.Set(VehState::Stopped);
	/* crash all wagons, and count passengers */
	for (Vehicle *v = this; v != nullptr; v = v->Next()) {
		/* We do not transfer reserver cargo back, so TotalCount() instead of StoredCount() */
		if (IsCargoInClass(v->cargo_type, CargoClass::Passengers)) pass += v->cargo.TotalCount();
		v->vehstatus.Set(VehState::Crashed);
		v->MarkAllViewportsDirty();
	}

	/* Dirty some windows */
	InvalidateWindowClassesData(GetWindowClassForVehicleType(this->type), 0);
	SetWindowWidgetDirty(WindowClass::VehicleView, this->index, WID_VV_START_STOP);
	SetWindowDirty(WindowClass::VehicleDetails, this->index);
	SetWindowDirty(WindowClass::VehicleDepot, this->GetMovingFront()->tile);

	delete this->cargo_payment;
	assert(this->cargo_payment == nullptr); // cleared by ~CargoPayment

	return RandomRange(pass + 1); // Randomise deceased passengers.
}


/**
 * Displays a "NewGrf Bug" error message for a engine, and pauses the game if not networking.
 * @param engine The engine that caused the problem
 * @param part1  Part 1 of the error message, taking the grfname as parameter 1
 * @param part2  Part 2 of the error message, taking the engine as parameter 2
 * @param bug_type Flag to check and set in grfconfig
 * @param critical Shall the "OpenTTD might crash"-message be shown when the player tries to unpause?
 */
void ShowNewGrfVehicleError(EngineID engine, StringID part1, StringID part2, GRFBug bug_type, bool critical)
{
	const Engine *e = Engine::Get(engine);
	GRFConfig *grfconfig = GetGRFConfig(e->GetGRFID());

	/* Missing GRF. Nothing useful can be done in this situation. */
	if (grfconfig == nullptr) return;

	if (!grfconfig->grf_bugs.Test(bug_type)) {
		grfconfig->grf_bugs.Set(bug_type);
		ShowErrorMessage(GetEncodedString(part1, grfconfig->GetName()),
			GetEncodedString(part2, std::monostate{}, engine), WarningLevel::Critical);
		if (!_networking) Command<Commands::Pause>::Do(DoCommandFlag::Execute, critical ? PauseMode::Error : PauseMode::Normal, true);
	}

	/* debug output */
	Debug(grf, 0, "{}", StrMakeValid(GetString(part1, grfconfig->GetName())));

	Debug(grf, 0, "{}", StrMakeValid(GetString(part2, std::monostate{}, engine)));
}

/**
 * Logs a bug in GRF and shows a warning message if this
 * is for the first time this happened.
 * @param u first vehicle of chain
 */
void VehicleLengthChanged(const Vehicle *u)
{
	/* A piece drawn from its 3D object is as long as the object makes it, which the pieces around it decide
	 * (ThreeDVehicleObjectPieceLengthOf()): coupled, split or turned round on the line it can come out other than
	 * it was -- the game's own spacing, not a fault of the NewGRF (the player, 20. 12.: "to je naše zatáčky a
	 * podobně, naše rozestupy"; a save of 0.10.4 brought a screenful of these red messages). Not reported. */
	if (ThreeDVehicleObjectOf(u) != nullptr) return;
	/* show a warning once for each engine in whole game and once for each GRF after each game load */
	const Engine *engine = u->GetEngine();
	GrfID grfid = engine->grf_prop.grfid;
	GRFConfig *grfconfig = GetGRFConfig(grfid);
	if (_gamelog.GRFBugReverse(grfid, engine->grf_prop.local_id) || !grfconfig->grf_bugs.Test(GRFBug::VehLength)) {
		ShowNewGrfVehicleError(u->engine_type, STR_NEWGRF_BROKEN, STR_NEWGRF_BROKEN_VEHICLE_LENGTH, GRFBug::VehLength, true);
	}
}

/**
 * Vehicle constructor.
 * @param index The index within the vehicle pool.
 * @param type Type of the new vehicle.
 */
Vehicle::Vehicle(VehicleID index, VehicleType type) : VehiclePool::PoolItem<&_vehicle_pool>(index)
{
	this->type               = type;
	this->coord.left         = INVALID_COORD;
	this->sprite_cache.old_coord.left = INVALID_COORD;
	this->group_id           = DEFAULT_GROUP;
	this->fill_percent_te_id = INVALID_TE_ID;
	this->first              = this;
	this->last               = this;
	this->colourmap          = PAL_NONE;
	this->cargo_age_counter  = 1;
	this->last_station_visited = StationID::Invalid();
	this->last_loading_station = StationID::Invalid();
}

/** @{
 * Size of the hash, 6 = 64 x 64, 7 = 128 x 128.
 * Larger sizes will (in theory) reduce hash lookup times at the expense of memory usage.
 */
constexpr uint TILE_HASH_BITS = 7;
constexpr uint TILE_HASH_SIZE = 1 << TILE_HASH_BITS;
constexpr uint TILE_HASH_MASK = TILE_HASH_SIZE - 1;
constexpr uint TOTAL_TILE_HASH_SIZE = 1 << (TILE_HASH_BITS * 2);
/** @} */

/**
 * Resolution of the hash, 0 = 1*1 tile, 1 = 2*2 tiles, 2 = 4*4 tiles, etc.
 * Profiling results show that 0 is fastest.
 */
constexpr uint TILE_HASH_RES = 0;

/**
 * Compute hash for 1D tile coordinate.
 * @param p The value to 'hash'.
 * @return The computed hash.
 */
static inline uint GetTileHash1D(uint p)
{
	return GB(p, TILE_HASH_RES, TILE_HASH_BITS);
}

/**
 * Increment 1D hash to next bucket.
 * @param h The value to increment the hash for.
 * @return The incremented value.
 */
static inline uint IncTileHash1D(uint h)
{
	return (h + 1) & TILE_HASH_MASK;
}

/**
 * Compose two 1D hashes into 2D hash.
 * @param hx The hash for the X-axis.
 * @param hy The hash for the Y-axis.
 * @return The composed hash.
 */
static inline uint ComposeTileHash(uint hx, uint hy)
{
	return hx | hy << TILE_HASH_BITS;
}

/**
 * Compute hash for tile coordinate.
 * @param x The X-coordinate.
 * @param y The Y-coordinate.
 * @return The hash of the tile coordinates.
 */
static inline uint GetTileHash(uint x, uint y)
{
	return ComposeTileHash(GetTileHash1D(x), GetTileHash1D(y));
}

static std::array<Vehicle *, TOTAL_TILE_HASH_SIZE> _vehicle_tile_hash{};

/**
 * Iterator constructor.
 * Find first vehicle near (x, y).
 * @param x The center X-coordinate.
 * @param y The center Y-coordinate.
 * @param max_dist The distance around the center to consider.
 */
VehiclesNearTileXY::Iterator::Iterator(int32_t x, int32_t y, uint max_dist)
{
	/* There are no negative tile coordinates */
	this->pos_rect.left = std::max<int>(0, x - max_dist);
	this->pos_rect.right = std::max<int>(0, x + max_dist);
	this->pos_rect.top = std::max<int>(0, y - max_dist);
	this->pos_rect.bottom = std::max<int>(0, y + max_dist);

	if (2 * max_dist < TILE_HASH_MASK * TILE_SIZE) {
		/* Hash area to scan */
		this->hxmin = this->hx = GetTileHash1D(this->pos_rect.left / TILE_SIZE);
		this->hxmax = GetTileHash1D(this->pos_rect.right / TILE_SIZE);
		this->hymin = this->hy = GetTileHash1D(this->pos_rect.top / TILE_SIZE);
		this->hymax = GetTileHash1D(this->pos_rect.bottom / TILE_SIZE);
	} else {
		/* Scan all */
		this->hxmin = this->hx = 0;
		this->hxmax = TILE_HASH_MASK;
		this->hymin = this->hy = 0;
		this->hymax = TILE_HASH_MASK;
	}

	this->current_veh = _vehicle_tile_hash[ComposeTileHash(this->hx, this->hy)];
	this->SkipEmptyBuckets();
	this->SkipFalseMatches();
}

/**
 * Advance the internal state to the next potential vehicle.
 */
void VehiclesNearTileXY::Iterator::Increment()
{
	assert(this->current_veh != nullptr);
	this->current_veh = this->current_veh->hash_tile_next;
	this->SkipEmptyBuckets();
}

/**
 * Advance the internal state until we reach a non-empty bucket, or the end.
 */
void VehiclesNearTileXY::Iterator::SkipEmptyBuckets()
{
	while (this->current_veh == nullptr) {
		if (this->hx != this->hxmax) {
			this->hx = IncTileHash1D(this->hx);
		} else if (this->hy != this->hymax) {
			this->hx = this->hxmin;
			this->hy = IncTileHash1D(this->hy);
		} else {
			return;
		}
		this->current_veh = _vehicle_tile_hash[ComposeTileHash(this->hx, this->hy)];
	}
}

/**
 * Advance the internal state until it reaches a vehicle within the search area.
 */
void VehiclesNearTileXY::Iterator::SkipFalseMatches()
{
	while (this->current_veh != nullptr && !this->pos_rect.Contains({this->current_veh->x_pos, this->current_veh->y_pos})) this->Increment();
}

/**
 * Iterator constructor.
 * Find first vehicle on tile.
 * @param tile The tile to find the vehicles on.
 */
VehiclesOnTile::Iterator::Iterator(TileIndex tile) : tile(tile)
{
	this->current = _vehicle_tile_hash[GetTileHash(TileX(tile), TileY(tile))];
	this->SkipFalseMatches();
}

/**
 * Advance the internal state to the next potential vehicle.
 * The vehicle may not be on the correct tile though.
 */
void VehiclesOnTile::Iterator::Increment()
{
	this->current = this->current->hash_tile_next;
}

/**
 * Advance the internal state until it reaches a vehicle on the correct tile or the end.
 */
void VehiclesOnTile::Iterator::SkipFalseMatches()
{
	while (this->current != nullptr && this->current->tile != this->tile) this->Increment();
}

/**
 * Ensure there is no vehicle at the ground at the given position.
 * @param tile Position to examine.
 * @return Succeeded command (ground is free) or failed command (a vehicle is found).
 */
CommandCost EnsureNoVehicleOnGround(TileIndex tile)
{
	int z = GetTileMaxPixelZ(tile);

	/* Value v is not safe in MP games, however, it is used to generate a local
	 * error message only (which may be different for different machines).
	 * Such a message does not affect MP synchronisation.
	 */
	for (const Vehicle *v : VehiclesOnTile(tile)) {
		if (v->type == VehicleType::Disaster || (v->type == VehicleType::Aircraft && v->subtype == AIR_SHADOW)) continue;
		if (v->z_pos > z) continue;

		return CommandCost(STR_ERROR_TRAIN_IN_THE_WAY + to_underlying(v->type));
	}
	return CommandCost();
}

/**
 * Finds vehicle in tunnel / bridge
 * @param tile first end
 * @param endtile second end
 * @param ignore Ignore this vehicle when searching
 * @return Succeeded command (if tunnel/bridge is free) or failed command (if a vehicle is using the tunnel/bridge).
 */
CommandCost TunnelBridgeIsFree(TileIndex tile, TileIndex endtile, const Vehicle *ignore)
{
	for (TileIndex t : {tile, endtile}) {
		/* Value v is not safe in MP games, however, it is used to generate a local
		 * error message only (which may be different for different machines).
		 * Such a message does not affect MP synchronisation.
		 */
		for (const Vehicle *v : VehiclesOnTile(t)) {
			if (v->type != VehicleType::Train && v->type != VehicleType::Road && v->type != VehicleType::Ship) continue;
			if (v == ignore) continue;
			return CommandCost(STR_ERROR_TRAIN_IN_THE_WAY + to_underlying(v->type));
		}
	}
	return CommandCost();
}

/**
 * Tests if a vehicle interacts with the specified track bits.
 * All track bits interact except parallel #TRACK_BIT_HORZ or #TRACK_BIT_VERT.
 *
 * @param tile The tile.
 * @param track_bits The track bits.
 * @return \c true if no train that interacts, is found. \c false if a train is found.
 */
CommandCost EnsureNoTrainOnTrackBits(TileIndex tile, TrackBits track_bits)
{
	/* Value v is not safe in MP games, however, it is used to generate a local
	 * error message only (which may be different for different machines).
	 * Such a message does not affect MP synchronisation.
	 */
	for (const Vehicle *v : VehiclesOnTile(tile)) {
		if (v->type != VehicleType::Train) continue;

		const Train *t = Train::From(v);
		if ((t->track != track_bits) && !TracksOverlap(t->track | track_bits)) continue;

		return CommandCost(STR_ERROR_TRAIN_IN_THE_WAY + to_underlying(v->type));
	}
	return CommandCost();
}

static void UpdateVehicleTileHash(Vehicle *v, bool remove)
{
	Vehicle **old_hash = v->hash_tile_current;
	Vehicle **new_hash;

	if (remove) {
		new_hash = nullptr;
	} else {
		new_hash = &_vehicle_tile_hash[GetTileHash(TileX(v->tile), TileY(v->tile))];
	}

	if (old_hash == new_hash) return;

	/* Remove from the old position in the hash table */
	if (old_hash != nullptr) {
		if (v->hash_tile_next != nullptr) v->hash_tile_next->hash_tile_prev = v->hash_tile_prev;
		*v->hash_tile_prev = v->hash_tile_next;
	}

	/* Insert vehicle at beginning of the new position in the hash table */
	if (new_hash != nullptr) {
		v->hash_tile_next = *new_hash;
		if (v->hash_tile_next != nullptr) v->hash_tile_next->hash_tile_prev = &v->hash_tile_next;
		v->hash_tile_prev = new_hash;
		*new_hash = v;
	}

	/* Remember current hash position */
	v->hash_tile_current = new_hash;
}

static std::array<Vehicle *, 1 << (GEN_HASHX_BITS + GEN_HASHY_BITS)> _vehicle_viewport_hash{};

static void UpdateVehicleViewportHash(Vehicle *v, int x, int y, int old_x, int old_y)
{
	Vehicle **old_hash, **new_hash;

	new_hash = (x == INVALID_COORD) ? nullptr : &_vehicle_viewport_hash[GetViewportHash(x, y)];
	old_hash = (old_x == INVALID_COORD) ? nullptr : &_vehicle_viewport_hash[GetViewportHash(old_x, old_y)];

	if (old_hash == new_hash) return;

	/* remove from hash table? */
	if (old_hash != nullptr) {
		if (v->hash_viewport_next != nullptr) v->hash_viewport_next->hash_viewport_prev = v->hash_viewport_prev;
		*v->hash_viewport_prev = v->hash_viewport_next;
	}

	/* insert into hash table? */
	if (new_hash != nullptr) {
		v->hash_viewport_next = *new_hash;
		if (v->hash_viewport_next != nullptr) v->hash_viewport_next->hash_viewport_prev = &v->hash_viewport_next;
		v->hash_viewport_prev = new_hash;
		*new_hash = v;
	}
}

void ResetVehicleHash()
{
	for (Vehicle *v : Vehicle::Iterate()) { v->hash_tile_current = nullptr; }
	_vehicle_viewport_hash.fill(nullptr);
	_vehicle_tile_hash.fill(nullptr);
}

void ResetVehicleColourMap()
{
	for (Vehicle *v : Vehicle::Iterate()) { v->colourmap = PAL_NONE; }
}

/**
 * List of vehicles that should check for autoreplace this tick.
 * Mapping of vehicle -> leave depot immediately after autoreplace.
 */
using AutoreplaceMap = std::map<VehicleID, bool>;
static AutoreplaceMap _vehicles_to_autoreplace;

void InitializeVehicles()
{
	_vehicles_to_autoreplace.clear();
	ResetVehicleHash();
}

uint CountVehiclesInChain(const Vehicle *v)
{
	uint count = 0;
	do count++; while ((v = v->Next()) != nullptr);
	return count;
}

/**
 * Check if a vehicle is counted in num_engines in each company struct
 * @return true if the vehicle is counted in num_engines
 */
bool Vehicle::IsEngineCountable() const
{
	switch (this->type) {
		case VehicleType::Aircraft: return Aircraft::From(this)->IsNormalAircraft(); // don't count plane shadows and helicopter rotors
		case VehicleType::Train:
			return !this->IsArticulatedPart() && // tenders and other articulated parts
					!Train::From(this)->IsRearDualheaded(); // rear parts of multiheaded engines
		case VehicleType::Road: return RoadVehicle::From(this)->IsFrontEngine();
		case VehicleType::Ship: return true;
		default: return false; // Only count company buildable vehicles
	}
}

/**
 * Check whether Vehicle::engine_type has any meaning.
 * @return true if the vehicle has a usable engine type.
 */
bool Vehicle::HasEngineType() const
{
	switch (this->type) {
		case VehicleType::Aircraft: return Aircraft::From(this)->IsNormalAircraft();
		case VehicleType::Train:
		case VehicleType::Road:
		case VehicleType::Ship: return true;
		default: return false;
	}
}

/**
 * Retrieves the engine of the vehicle.
 * @return Engine of the vehicle.
 * @pre HasEngineType() == true
 */
const Engine *Vehicle::GetEngine() const
{
	return Engine::Get(this->engine_type);
}

/**
 * Retrieve the NewGRF the vehicle is tied to.
 * This is the GRF providing the Action 3 for the engine type.
 * @return NewGRF associated to the vehicle.
 */
const GRFFile *Vehicle::GetGRF() const
{
	return this->GetEngine()->GetGRF();
}

/**
 * Retrieve the GRF ID of the NewGRF the vehicle is tied to.
 * This is the GRF providing the Action 3 for the engine type.
 * @return GRF ID of the associated NewGRF.
 */
GrfID Vehicle::GetGRFID() const
{
	return this->GetEngine()->GetGRFID();
}

/**
 * Shift all dates by given interval.
 * This is useful if the date has been modified with the cheat menu.
 * @param interval Number of days to be added or subtracted.
 */
void Vehicle::ShiftDates(TimerGameEconomy::Date interval)
{
	this->date_of_last_service = std::max(this->date_of_last_service + interval, TimerGameEconomy::Date(0));
	/* date_of_last_service_newgrf is not updated here as it must stay stable
	 * for vehicles outside of a depot. */
}

/**
 * Handle the pathfinding result, especially the lost status.
 * If the vehicle is now lost and wasn't previously fire an
 * event to the AIs and a news message to the user. If the
 * vehicle is not lost anymore remove the news message.
 * @param path_found Whether the vehicle has a path to its destination.
 */
void Vehicle::HandlePathfindingResult(bool path_found)
{
	/* A train sent to couple is sent at wagons standing on the rails -- often
	 * on the very track it would have to use, and sometimes not standing there
	 * yet at all -- and it waits where it is until there are wagons for it to
	 * collect. "No path" is then what waiting looks like, not a fault. So a
	 * train on a couple order is never read as lost: neither the word in its
	 * window, which has a better one ("waiting for wagons", see
	 * GetVehicleStatusString()), nor the news item.
	 *
	 * The trade this makes is that a couple order written to a station the
	 * train really cannot reach says nothing about it. That is the cheaper
	 * mistake: the other way round, every collector that waits for its rake
	 * tells the player it is lost, over and over, and the message stops being
	 * worth reading. */
	if (!path_found && this->type == VehicleType::Train && this->current_order.ShouldGoToCouple()) path_found = true;

	/* The same for a rescue engine, and for the same reason. It stands in its
	 * shed with nowhere to be until something breaks down, and "nowhere to be"
	 * is what having no path looks like to this function. The player's words:
	 * "jen stoji v depu a ceka co by odtahl". A train he has sold is in the
	 * same position: it is not going anywhere by itself and never will. */
	if (!path_found && this->type == VehicleType::Train) {
		const Train *t = Train::From(this);
		if (t->vehicle_flags.Test(VehicleFlag::RescueEngine) || t->IsSoldForScrap()) path_found = true;
	}

	if (path_found) {
		/* Route found, is the vehicle marked with "lost" flag? */
		if (!this->vehicle_flags.Test(VehicleFlag::PathfinderLost)) return;

		/* Clear the flag as the PF's problem was solved. */
		this->vehicle_flags.Reset(VehicleFlag::PathfinderLost);
		SetWindowWidgetDirty(WindowClass::VehicleView, this->index, WID_VV_START_STOP);
		InvalidateWindowClassesData(GetWindowClassForVehicleType(this->type));
		/* Delete the news item. */
		DeleteVehicleNews(this->index, AdviceType::VehicleLost);
		return;
	}

	/* Were we already lost? */
	if (this->vehicle_flags.Test(VehicleFlag::PathfinderLost)) return;

	/* It is first time the problem occurred, set the "lost" flag. */
	this->vehicle_flags.Set(VehicleFlag::PathfinderLost);
	SetWindowWidgetDirty(WindowClass::VehicleView, this->index, WID_VV_START_STOP);
	InvalidateWindowClassesData(GetWindowClassForVehicleType(this->type));

	/* Unbunching data is no longer valid. */
	this->ResetDepotUnbunching();

	/* Notify user about the event. */
	AI::NewEvent(this->owner, new ScriptEventVehicleLost(this->index));
	if (_settings_client.gui.lost_vehicle_warn && this->owner == _local_company) {
		AddVehicleAdviceNewsItem(AdviceType::VehicleLost, GetEncodedString(STR_NEWS_VEHICLE_IS_LOST, this->index), this->index);
	}
}

/** Destroy all stuff that (still) needs the virtual functions to work properly */
void Vehicle::PreDestructor()
{
	if (CleaningPool()) return;

	if (Station::IsValidID(this->last_station_visited)) {
		Station *st = Station::Get(this->last_station_visited);
		st->loading_vehicles.remove(this);

		HideFillingPercent(&this->fill_percent_te_id);
		this->CancelReservation(StationID::Invalid(), st);
		delete this->cargo_payment;
		assert(this->cargo_payment == nullptr); // cleared by ~CargoPayment
	}

	if (this->IsEngineCountable()) {
		GroupStatistics::CountEngine(this, -1);
		if (this->IsPrimaryVehicle()) GroupStatistics::CountVehicle(this, -1);
		GroupStatistics::UpdateAutoreplace(this->owner);

		if (this->owner == _local_company) InvalidateAutoreplaceWindow(this->engine_type, this->group_id);
		DeleteGroupHighlightOfVehicle(this);
	}

	Company::Get(this->owner)->freeunits[this->type].ReleaseID(this->unitnumber);

	if (this->type == VehicleType::Aircraft && this->IsPrimaryVehicle()) {
		Aircraft *a = Aircraft::From(this);
		Station *st = GetTargetAirportIfValid(a);
		if (st != nullptr) {
			const auto &layout = st->airport.GetFTA()->layout;
			st->airport.blocks.Reset(layout[a->previous_pos].blocks | layout[a->pos].blocks);
		}
	}


	if (this->type == VehicleType::Road && this->IsPrimaryVehicle()) {
		RoadVehicle *v = RoadVehicle::From(this);
		if (!v->vehstatus.Test(VehState::Crashed) && IsInsideMM(v->state, RVSB_IN_DT_ROAD_STOP, RVSB_IN_DT_ROAD_STOP_END)) {
			/* Leave the drive through roadstop, when you have not already left it. */
			RoadStop::GetByTile(v->tile, GetRoadStopType(v->tile))->Leave(v);
		}

		if (v->disaster_vehicle != VehicleID::Invalid()) ReleaseDisasterVehicle(v->disaster_vehicle);

		/* Riding on a wagon or inside a vessel: it has that much room again. */
		if (v->carried_by != VehicleID::Invalid()) UnlinkFromCarrier(v);
	}

	/* A wagon with a road vehicle on it: the vehicle is left with nothing to
	 * ride, which its own tick deals with. See road_on_rail.h. */
	if (this->type == VehicleType::Train && Train::From(this)->carrying != VehicleID::Invalid()) {
		UnlinkCarriedRoadVehicle(Train::From(this));
	}

	/* A ship or an aircraft with road vehicles inside: they are inside it and
	 * nowhere else, so they go with it. See road_on_rail.h. */
	if ((this->type == VehicleType::Ship || this->type == VehicleType::Aircraft) && this->IsPrimaryVehicle()) {
		DestroyRoadVehiclesAboard(this);
	}

	if (this->Previous() == nullptr) {
		InvalidateWindowData(WindowClass::VehicleDepot, this->tile);
	}

	if (this->IsPrimaryVehicle()) {
		CloseWindowById(WindowClass::VehicleView, this->index);
		CloseWindowById(WindowClass::VehicleOrders, this->index);
		CloseWindowById(WindowClass::VehicleRefit, this->index);
		CloseWindowById(WindowClass::VehicleDetails, this->index);
		CloseWindowById(WindowClass::TrainDriver, this->index);
		CloseWindowById(WindowClass::VehicleTimetable, this->index);
		SetWindowDirty(WindowClass::Company, this->owner);
		OrderBackup::ClearVehicle(this);
	}
	InvalidateWindowClassesData(GetWindowClassForVehicleType(this->type), 0);

	this->cargo.Truncate();
	DeleteVehicleOrders(this);
	DeleteDepotHighlightOfVehicle(this);

	StopGlobalFollowVehicle(this);
}

Vehicle::~Vehicle()
{
	if (CleaningPool()) {
		this->cargo.OnCleanPool();
		return;
	}

	/* sometimes, eg. for disaster vehicles, when company bankrupts, when removing crashed/flooded vehicles,
	 * it may happen that vehicle chain is deleted when visible */
	if (!this->vehstatus.Test(VehState::Hidden)) this->MarkAllViewportsDirty();

	Vehicle *v = this->Next();
	this->SetNext(nullptr);

	delete v;

	UpdateVehicleTileHash(this, true);
	UpdateVehicleViewportHash(this, INVALID_COORD, 0, this->sprite_cache.old_coord.left, this->sprite_cache.old_coord.top);
	if (this->type != VehicleType::Effect) {
		DeleteVehicleNews(this->index);
		DeleteNewGRFInspectWindow(GetGrfSpecFeature(this->type), this->index);
	}
}

/**
 * Adds a vehicle to the list of vehicles that visited a depot this tick
 * @param *v vehicle to add
 */
static void VehicleEnteredDepotThisTick(Vehicle *v)
{
	/* Vehicle should stop in the depot if it was in 'stopping' state */
	_vehicles_to_autoreplace[v->index] = !v->vehstatus.Test(VehState::Stopped);

	/* We ALWAYS set the stopped state. Even when the vehicle does not plan on
	 * stopping in the depot, so we stop it to ensure that it will not reserve
	 * the path out of the depot before we might autoreplace it to a different
	 * engine. The new engine would not own the reserved path we store that we
	 * stopped the vehicle, so autoreplace can start it again */
	v->vehstatus.Set(VehState::Stopped);
}

/**
 * Offer a vehicle for autoreplace at the end of this tick as if it had just
 * driven into the depot it is standing in. For a train that got there
 * carried by another one and has just been put down; see
 * HandleRescueEngineInDepot().
 * @param v the vehicle, standing in a depot
 */
void QueueVehicleForAutoreplace(Vehicle *v)
{
	VehicleEnteredDepotThisTick(v);
}

/**
 * Age all vehicles, spreading out the action using the current TimerGameCalendar::date_fract.
 */
void RunVehicleCalendarDayProc()
{
	if (_game_mode != GameMode::Normal) return;

	/* Run the calendar day proc for every DAY_TICKS vehicle starting at TimerGameCalendar::date_fract. */
	for (size_t i = TimerGameCalendar::date_fract; i < Vehicle::GetPoolSize(); i += Ticks::DAY_TICKS) {
		Vehicle *v = Vehicle::Get(i);
		if (v == nullptr) continue;
		v->OnNewCalendarDay();
	}
}

/**
 * Increases the day counter for all vehicles and calls 1-day and 32-day handlers.
 * Each tick, it processes vehicles with "index % DAY_TICKS == TimerGameEconomy::date_fract",
 * so each day, all vehicles are processes in DAY_TICKS steps.
 */
static void RunEconomyVehicleDayProc()
{
	if (_game_mode != GameMode::Normal) return;

	/* Run the economy day proc for every DAY_TICKS vehicle starting at TimerGameEconomy::date_fract. */
	for (size_t i = TimerGameEconomy::date_fract; i < Vehicle::GetPoolSize(); i += Ticks::DAY_TICKS) {
		Vehicle *v = Vehicle::Get(i);
		if (v == nullptr) continue;

		/* Call the 32-day callback if needed */
		if ((v->day_counter & 0x1F) == 0 && v->HasEngineType()) {
			uint16_t callback = GetVehicleCallback(CBID_VEHICLE_32DAY_CALLBACK, 0, 0, v->engine_type, v);
			if (callback != CALLBACK_FAILED) {
				if (HasBit(callback, 0)) {
					TriggerVehicleRandomisation(v, VehicleRandomTrigger::Callback32); // Trigger vehicle trigger 10
				}

				/* After a vehicle trigger, the graphics and properties of the vehicle could change.
				 * Note: MarkDirty also invalidates the palette, which is the meaning of bit 1. So, nothing special there. */
				if (callback != 0) v->First()->MarkDirty();

				if (callback & ~3) {
					/* Which vehicle (as GetRoadVehLength() says of its length). */
					Debug(grf, 0, "vehicle {} type {} (engine {} '{}', cargo {} subtype {}): its 32-day callback returned 0x{:X}", v->First()->unitnumber, to_underlying(v->type),
							v->engine_type.base(), StrMakeValid(GetString(STR_ENGINE_NAME, v->engine_type)), v->cargo_type, v->cargo_subtype, callback);
					ErrorUnknownCallbackResult(v->GetGRFID(), CBID_VEHICLE_32DAY_CALLBACK, callback);
				}
			}
		}

		/* This is called once per day for each vehicle, but not in the first tick of the day */
		v->OnNewEconomyDay();
	}
}

void CallVehicleTicks()
{
	_vehicles_to_autoreplace.clear();

	RunEconomyVehicleDayProc();

	{
		PerformanceMeasurer framerate(PerformanceElement::GameLoopEconomy);
		for (Station *st : Station::Iterate()) LoadUnloadStation(st);
	}
	PerformanceAccumulator::Reset(PerformanceElement::GameLoopTrains);
	PerformanceAccumulator::Reset(PerformanceElement::GameLoopRoadVehicles);
	PerformanceAccumulator::Reset(PerformanceElement::GameLoopShips);
	PerformanceAccumulator::Reset(PerformanceElement::GameLoopAircraft);

	for (Vehicle *v : Vehicle::Iterate()) {
		[[maybe_unused]] VehicleID vehicle_index = v->index;

		/* Vehicle could be deleted in this tick */
		if (!v->Tick()) {
			assert(Vehicle::Get(vehicle_index) == nullptr);
			continue;
		}

		assert(Vehicle::Get(vehicle_index) == v);

		switch (v->type) {
			default: break;

			case VehicleType::Train:
			case VehicleType::Road:
			case VehicleType::Aircraft:
			case VehicleType::Ship: {
				Vehicle *front = v->First();

				if (v->vcache.cached_cargo_age_period != 0) {
					v->cargo_age_counter = std::min(v->cargo_age_counter, v->vcache.cached_cargo_age_period);
					if (--v->cargo_age_counter == 0) {
						v->cargo.AgeCargo();
						v->cargo_age_counter = v->vcache.cached_cargo_age_period;
					}
				}

				/* Do not play any sound when crashed */
				if (front->vehstatus.Test(VehState::Crashed)) continue;

				/* Do not play any sound when in depot or tunnel */
				if (v->vehstatus.Test(VehState::Hidden)) continue;

				/* Do not play any sound when stopped */
				if (front->vehstatus.Test(VehState::Stopped) && (front->type != VehicleType::Train || front->cur_speed == 0)) continue;

				/* Update motion counter for animation purposes. */
				v->motion_counter += front->cur_speed;

				/* Check vehicle type specifics */
				switch (v->type) {
					case VehicleType::Train:
						if (!Train::From(v)->IsEngine()) continue;
						break;

					case VehicleType::Road:
						if (!RoadVehicle::From(v)->IsFrontEngine()) continue;
						break;

					case VehicleType::Aircraft:
						if (!Aircraft::From(v)->IsNormalAircraft()) continue;
						break;

					default:
						break;
				}

				/* Play a running sound if the motion counter passes 256 (Do we not skip sounds?) */
				if (GB(v->motion_counter, 0, 8) < front->cur_speed) PlayVehicleSound(v, VSE_RUNNING);

				/* Play an alternating running sound every 16 ticks */
				if (GB(v->tick_counter, 0, 4) == 0) {
					/* Play running sound when speed > 0 and not braking */
					bool running = (front->cur_speed > 0) && !front->vehstatus.Any({VehState::Stopped, VehState::TrainSlowing});
					PlayVehicleSound(v, running ? VSE_RUNNING_16 : VSE_STOPPED_16);
				}

				break;
			}
		}
	}

	/* The gates of the 3D depots open as a vehicle comes in or goes out: drawn again as they do. */
	ThreeDDepotGatesTick();

	for (auto &it : _vehicles_to_autoreplace) {
		Vehicle *v = Vehicle::Get(it.first);
		/* Autoreplace needs the current company set as the vehicle owner */
		AutoRestoreBackup cur_company(_current_company, v->owner);

		/* Start vehicle if we stopped them in VehicleEnteredDepotThisTick()
		 * We need to stop them between VehicleEnteredDepotThisTick() and here or we risk that
		 * they are already leaving the depot again before being replaced. */
		if (it.second) v->vehstatus.Reset(VehState::Stopped);

		/* Store the position of the effect as the vehicle pointer will become invalid later */
		int x = v->x_pos;
		int y = v->y_pos;
		int z = v->z_pos;

		const Company *c = Company::Get(_current_company);
		SubtractMoneyFromCompany(_current_company, CommandCost(ExpensesType::NewVehicles, (Money)c->settings.engine_renew_money));
		CommandCost res = Command<Commands::AutoreplaceVehicle>::Do(DoCommandFlag::Execute, v->index);
		SubtractMoneyFromCompany(_current_company, CommandCost(ExpensesType::NewVehicles, -(Money)c->settings.engine_renew_money));

		if (!IsLocalCompany()) continue;

		if (res.Succeeded()) {
			ShowCostOrIncomeAnimation(x, y, z, res.GetCost());
			continue;
		}

		StringID error_message = res.GetErrorMessage();
		if (error_message == STR_ERROR_AUTOREPLACE_NOTHING_TO_DO || error_message == INVALID_STRING_ID) continue;

		if (error_message == STR_ERROR_NOT_ENOUGH_CASH_REQUIRES_CURRENCY) error_message = STR_ERROR_AUTOREPLACE_MONEY_LIMIT;

		EncodedString headline;
		if (error_message == STR_ERROR_TRAIN_TOO_LONG_AFTER_REPLACEMENT) {
			headline = GetEncodedString(error_message, v->index);
		} else {
			headline = GetEncodedString(STR_NEWS_VEHICLE_AUTORENEW_FAILED, v->index, error_message, std::monostate{});
		}

		AddVehicleAdviceNewsItem(AdviceType::AutorenewFailed, std::move(headline), v->index);
	}
}

/**
 * Add vehicle sprite for drawing to the screen.
 * @param v Vehicle to draw.
 */
/**
 * Whether to put a bright dot on the point the game holds each vehicle's
 * picture by -- 'testkotva'.
 *
 * For aligning a set's own sprites. A sprite is drawn from an offset the set
 * writes into it, and where that offset puts the picture is the one thing that
 * cannot be seen: the picture is all there is to look at. The player is
 * matching his cars against another set's on a wagon and cannot get them to
 * agree both there and on a road, which is exactly the kind of thing one dot
 * settles and a hundred guesses do not. Off by default and turned on from the
 * console, so that it cannot be left in by accident.
 */
bool _show_sprite_anchor = false;

/** A vehicle's sprite brought up to date before it is drawn, when a change was noted (ViewportAddVehicles()). */
static void RevalidateVehicleSprite(const Vehicle *v)
{
	if (!v->sprite_cache.revalidate_before_draw) return;
	VehicleSpriteSeq seq;
	v->GetImage(v->direction, EngineImageType::OnMap, &seq);
	if (seq.IsValid() && v->sprite_cache.sprite_seq != seq) {
		v->sprite_cache.sprite_seq = seq;
		/* A sprite change may also result in a bounding box change, so the box is updated too; the viewport hash
		 * is left as it is, since it cannot be changed from here. */
		v->UpdateBoundingBoxCoordinates(false);
	}
	v->sprite_cache.revalidate_before_draw = false;
}

/** The articulated road vehicles drawn whole in the block being drawn (DrawRoadVehicleWhole()): their first parts. */
static std::vector<VehicleID> _road_consists_drawn;
/** Whether articulated road vehicles are drawn whole (the rig turns it off to compare: test3d obal 0). */
bool _draw_road_consists_whole = true;

/**
 * Whether a vehicle drawn in one entry with others (an articulated road vehicle whole, a semi-trailer with its tractor,
 * AddThreeDVehicleObjectToViewport()) comes the first time in the block being drawn: it is drawn once, from whichever
 * of its pieces the block holds.
 * @param id the piece the entry is known by
 */
bool VehicleDrawnFirstInBlock(VehicleID id)
{
	if (std::find(_road_consists_drawn.begin(), _road_consists_drawn.end(), id) != _road_consists_drawn.end()) return false;
	_road_consists_drawn.push_back(id);
	return true;
}

/**
 * Draw an articulated road vehicle whole: one entry to sort, the hull of the boxes of all its parts, with the parts'
 * pictures as its children from the farthest to the nearest. The colleague's request (grrrrf
 * hra/razeni-dlouhych-aut, 12. 10.): the sets' lorries are long -- a Tatra with its trailer, a tractor with its
 * semi-trailer, the Terrno -- and the picture of a part reaches past the part's own box, so a neighbouring part or
 * another vehicle whose box is nearer the viewer was drawn over it though it is behind: the back of a lorry over its
 * front. Sorted as one hull, nothing of another vehicle lands between the parts, and within the consist the parts
 * come in a fixed order. The player: "the vehicles are long, we will not shrink them, we must find a solution".
 * @param first the first part; every part is drawn, the hidden ones (in a tunnel, a depot) left out
 */
static void DrawRoadVehicleWhole(const Vehicle *first)
{
	struct Part {
		const Vehicle *v;
		Point pt;   ///< where its picture hangs on the screen
		int near;   ///< the sum of its coordinates: the bigger the nearer the viewer
	};
	std::vector<Part> parts;
	int xmin = INT32_MAX, ymin = INT32_MAX, zmin = INT32_MAX, xmax = INT32_MIN, ymax = INT32_MIN, zmax = INT32_MIN;
	Rect screen{INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN};
	for (const Vehicle *u = first; u != nullptr; u = u->Next()) {
		if (u->vehstatus.Test(VehState::Hidden)) continue;
		RevalidateVehicleSprite(u);
		if (u->sprite_cache.sprite_seq.count == 0) continue;
		/* A part with no picture to speak of (a set's dummy of a nose, a bumper, a trailer not shown: a pixel) adds
		 * nothing to the hull. Turning round at a road's end, a lorry has such parts still in the other lane, and
		 * they would stretch the hull into the lane of the lorry behind it, which was then drawn under it. */
		const Sprite *spr = GetSprite(u->sprite_cache.sprite_seq.seq[0].sprite & SPRITE_MASK, SpriteType::Normal);
		bool picture = spr->width > static_cast<int>(ZOOM_BASE) || spr->height > static_cast<int>(ZOOM_BASE);
		int x = u->x_pos + u->bounds.origin.x, y = u->y_pos + u->bounds.origin.y, z = u->z_pos + u->bounds.origin.z;
		if (picture) {
			if (IsDiagonalDirection(u->direction)) {
				/* Along the road the picture reaches past the box (the sets' lorries are longer than a part): the
				 * box is stretched that much, so two lorries nose to nose in neighbouring lanes overlap along the
				 * road and the lane decides which is in front, as it does when they pass side by side. */
				const int reach = VEHICLE_LENGTH / 4;
				bool along_x = DiagDirToAxis(DirToDiagDir(u->direction)) == Axis::X;
				xmin = std::min(xmin, x - (along_x ? reach : 0));
				ymin = std::min(ymin, y - (along_x ? 0 : reach));
				xmax = std::max(xmax, x + u->bounds.extent.x - 1 + (along_x ? reach : 0));
				ymax = std::max(ymax, y + u->bounds.extent.y - 1 + (along_x ? 0 : reach));
			} else {
				/* Turning (one of the four directions between the roads' own), the part's box is only three units
				 * square (RoadVehicle::UpdateDeltaXY()), far less than its picture: the box of a whole vehicle about it. */
				xmin = std::min(xmin, u->x_pos - static_cast<int>(VEHICLE_LENGTH) / 2);
				ymin = std::min(ymin, u->y_pos - static_cast<int>(VEHICLE_LENGTH) / 2);
				xmax = std::max(xmax, u->x_pos + static_cast<int>(VEHICLE_LENGTH) / 2 - 1);
				ymax = std::max(ymax, u->y_pos + static_cast<int>(VEHICLE_LENGTH) / 2 - 1);
			}
			zmin = std::min(zmin, z);
			zmax = std::max(zmax, z + u->bounds.extent.z - 1);
		}
		Point pt = RemapCoords(x + u->bounds.offset.x, y + u->bounds.offset.y, z + u->bounds.offset.z);
		pt.x += u->draw_offs.x;
		pt.y += u->draw_offs.y;
		Rect r;
		u->sprite_cache.sprite_seq.GetBounds(&r);
		screen.left = std::min(screen.left, pt.x + r.left);
		screen.top = std::min(screen.top, pt.y + r.top);
		screen.right = std::max(screen.right, pt.x + r.right + 1);
		screen.bottom = std::max(screen.bottom, pt.y + r.bottom + 1);
		parts.push_back({u, pt, x + u->bounds.offset.x + y + u->bounds.offset.y});
	}
	if (parts.empty()) return;
	if (xmin > xmax) {
		/* Nothing with a picture: the hull of the first part's own box. */
		const Vehicle *u = parts.front().v;
		xmin = u->x_pos + u->bounds.origin.x;
		ymin = u->y_pos + u->bounds.origin.y;
		zmin = u->z_pos + u->bounds.origin.z;
		xmax = xmin + u->bounds.extent.x - 1;
		ymax = ymin + u->bounds.extent.y - 1;
		zmax = zmin + u->bounds.extent.z - 1;
	}
	std::stable_sort(parts.begin(), parts.end(), [](const Part &a, const Part &b) { return a.near < b.near; });
	/* An article drawn over the one it is coupled behind (a semi-trailer reaching over its tractor's fifth wheel) comes
	 * after that one, however near the viewer its tractor is (the colleague's hra/3d/TAHAC-NAVES-PORADI-PRO-HRU.md). */
	extern const Vehicle *ThreeDVehicleDrawnOver(const Vehicle *v);
	for (size_t i = 0; i < parts.size(); i++) {
		const Vehicle *over = ThreeDVehicleDrawnOver(parts[i].v);
		if (over == nullptr) continue;
		auto later = std::find_if(parts.begin() + i + 1, parts.end(), [over](const Part &p) { return p.v == over; });
		if (later == parts.end()) continue;
		const Part moved = parts[i];
		const size_t to = static_cast<size_t>(later - parts.begin());
		parts.erase(parts.begin() + i);
		parts.insert(parts.begin() + to, moved);
		i--;
	}
	const Part &anchor = parts.front();
	int ax = anchor.v->x_pos + anchor.v->bounds.origin.x + anchor.v->bounds.offset.x;
	int ay = anchor.v->y_pos + anchor.v->bounds.origin.y + anchor.v->bounds.offset.y;
	int az = anchor.v->z_pos + anchor.v->bounds.origin.z + anchor.v->bounds.offset.z;
	if (_debug_misc_level >= 6) {
		std::string list;
		for (const Part &p : parts) {
			Rect r;
			p.v->sprite_cache.sprite_seq.GetBounds(&r);
			list += fmt::format(" [{} at {},{} dir {} near {} sprite {} rect {},{}..{},{}]", p.v->index, p.v->x_pos, p.v->y_pos, to_underlying(p.v->direction), p.near, p.v->sprite_cache.sprite_seq.count > 0 ? p.v->sprite_cache.sprite_seq.seq[0].sprite & SPRITE_MASK : 0, p.pt.x + r.left, p.pt.y + r.top, p.pt.x + r.right + 1, p.pt.y + r.bottom + 1);
		}
		Debug(misc, 6, "road consist {} hull x {}..{} y {}..{} z {}..{} screen {},{}..{},{}:{}", first->unitnumber, xmin, xmax, ymin, ymax, zmin, zmax, screen.left, screen.top, screen.right, screen.bottom, list);
	}
	if (!AddVehicleHullToDraw(xmin, ymin, zmin, xmax, ymax, zmax, ax, ay, az, anchor.pt, screen)) return;
	for (const Part &p : parts) {
		PaletteID pal = PAL_NONE;
		if (p.v->vehstatus.Test(VehState::DefaultPalette)) pal = GetVehiclePalette(p.v);
		const VehicleSpriteSeq &seq = p.v->sprite_cache.sprite_seq;
		for (uint i = 0; i < seq.count; ++i) {
			PaletteID pal2 = seq.seq[i].pal;
			if (!pal2) pal2 = pal;
			AddChildSpriteScreen(seq.seq[i].sprite, pal2, p.pt.x - anchor.pt.x, p.pt.y - anchor.pt.y, false, nullptr, false, false);
		}
	}
}

static void DoDrawVehicle(const Vehicle *v)
{
	PaletteID pal = PAL_NONE;

	if (v->vehstatus.Test(VehState::DefaultPalette)) pal = (v->vehstatus.Test(VehState::Crashed) || v->IsWrecked()) ? PALETTE_CRASH : GetVehiclePalette(v);

	/* Check whether the vehicle shall be transparent due to the game state */
	bool shadowed = v->vehstatus.Test(VehState::Shadow);

	/* The shadow of an aircraft drawn from its 3D object (and a helicopter's rotor of one): its sprite is the set's
	 * stand-in, and the shadow the processor draws from it -- the ground under it darkened -- is laid over the card's
	 * picture of the aircraft, the ground and all (the player, 19. 11., of the An-225's hull cut through: "check the
	 * shadows, that they are not drawn over the aircraft with the background of the map"). Not drawn; a shadow of the
	 * object itself, under it, is to be the card's. */
	if (v->type == VehicleType::Aircraft && !Aircraft::From(v)->IsNormalAircraft() && ThreeDEnabled() &&
			BlitterFactory::GetCurrentBlitter()->GetScreenDepth() == 32 && GetThreeDVehicleObject(v->engine_type) != nullptr) return;

	/* No aircraft's shadow at all in the 3D game, a sprite aircraft's neither (the player, 20. 11., after his aircraft
	 * of the game stood on the airport hidden under its own shadow: "the shadows of aircraft need not be at all, the
	 * shadows do not matter, there is only trouble with them"). A helicopter's rotor stays; without 3D (the game as it
	 * was) the shadow is drawn as ever. */
	if (shadowed && v->type == VehicleType::Aircraft && v->subtype == AIR_SHADOW && ThreeDEnabled() && BlitterFactory::GetCurrentBlitter()->GetScreenDepth() == 32) return;

	if (v->type == VehicleType::Effect) {
		/* Check whether the vehicle shall be transparent/invisible due to GUI settings.
		 * However, transparent smoke and bubbles look weird, so always hide them. */
		TransparencyOption to = EffectVehicle::From(v)->GetTransparencyOption();
		if (to != TransparencyOption::Invalid && (IsTransparencySet(to) || IsInvisibilitySet(to))) return;
	}

	/* A disaster's UFO in the 3D views: the flying saucer (three_d_ufo.h), not its sprite nor its shadow's. */
	if ((ViewportDrawingTurned() || ViewportDrawingNorthObjects()) && ThreeDEnabled() && BlitterFactory::GetCurrentBlitter()->GetScreenDepth() == 32 && ThreeDUfoDrawsDisaster(v)) return;

	/* A vehicle drawn from its 3D object is drawn so facing north too, as on the turned map: its sprite is made only for
	 * the depot and the purchase list (a view the card does not draw showed none of them, the player's #329: "the car
	 * not seen in the vehicle window"); by night its picture keeps the glass of its lights lit (ThreeDModelPicture::lit). */
	if (!ViewportDrawingTurned() && ThreeDEnabled() && BlitterFactory::GetCurrentBlitter()->GetScreenDepth() == 32 && !shadowed && v->direction != Direction::Invalid &&
			!v->vehstatus.Test(VehState::Crashed) && !v->IsWrecked() && v->type != VehicleType::Effect && v->type != VehicleType::Disaster) {
		if (AddThreeDVehicleObjectToViewport(v, _cur_dpi->zoom, nullptr)) return;
	}

	/* An articulated road vehicle facing north is drawn whole, its parts in a fixed order within one hull
	 * (DrawRoadVehicleWhole()), once however many of its parts the block holds. Turned, each part is its own
	 * cut of the likeness below; crashed, the parts lie as they fell. */
	if (_draw_road_consists_whole && v->type == VehicleType::Road && !ViewportDrawingTurned() && !v->vehstatus.Test(VehState::Crashed) && !v->IsWrecked()) {
		const Vehicle *first = v->First();
		if (first->HasArticulatedPart()) {
			if (std::find(_road_consists_drawn.begin(), _road_consists_drawn.end(), first->index) != _road_consists_drawn.end()) return;
			_road_consists_drawn.push_back(first->index);
			DrawRoadVehicleWhole(first);
			return;
		}
	}

	/* In the turned view (three_d.h) the vehicle is its 3D likeness made from its eight sprites, drawn at the
	 * angle of the view (three_d_vehicle.cpp); a piece of an articulated vehicle, or a head of a double-headed
	 * engine, is its own cut of the likeness at its own place and direction. Without a likeness (a set whose
	 * chain gives no picture for some direction) it shows the sprite of the direction it faces as seen from
	 * there: so many of the eight directions back as the view is turned forward. */
	const VehicleSpriteSeq *seq = &v->sprite_cache.sprite_seq;
	VehicleSpriteSeq turned;
	int step = ViewportDrawingTurned() ? TurnedDirectionStep() : 0;
	bool turnable = v->direction != Direction::Invalid && (v->type == VehicleType::Train || v->type == VehicleType::Road || v->type == VehicleType::Ship ||
			(v->type == VehicleType::Aircraft && Aircraft::From(v)->IsNormalAircraft()));
	if (ViewportDrawingTurned() && turnable && ThreeDEnabled() && BlitterFactory::GetCurrentBlitter()->GetScreenDepth() == 32 && !v->vehstatus.Test(VehState::Crashed) && !shadowed) {
		/* A train's piece on a round curve (round_track.h): on the arc, turned along it. */
		RoundTrackPose round_pose;
		bool on_round = GetRoundTrackPose(v, round_pose);
		if (AddThreeDVehicleToViewport(v, pal, _cur_dpi->zoom, on_round ? &round_pose : nullptr)) return;
	}
	/* Drawn from its sprite after all (ViewportAddVehicles() left it as it was). */
	if (ViewportDrawingTurned()) RevalidateVehicleSprite(v);
	if (step != 0 && turnable) {
		if (v->type == VehicleType::Ship) {
			/* A ship shows the way it is turned (its rotation), its GetImage() on the map nothing else. */
			GetShipImageFacing(Ship::From(v), static_cast<Direction>((to_underlying(Ship::From(v)->rotation) - step) & 7), &turned);
		} else {
			v->GetImage(static_cast<Direction>((to_underlying(v->direction) - step) & 7), EngineImageType::OnMap, &turned);
		}
		if (turned.IsValid()) seq = &turned;
	}

	/* The smoke of an industry's chimney in the 3D views: out of the top of the chimney of its parts (ThreeDIndustrySmokeAt()). */
	int x = v->x_pos, y = v->y_pos, z = v->z_pos;
	if ((ViewportDrawingTurned() || ViewportDrawingNorthObjects()) && ThreeDEnabled() && BlitterFactory::GetCurrentBlitter()->GetScreenDepth() == 32) ThreeDIndustrySmokeAt(v, x, y, z);

	StartSpriteCombine();
	for (uint i = 0; i < seq->count; ++i) {
		PaletteID pal2 = seq->seq[i].pal;
		if (!pal2 || v->vehstatus.Test(VehState::Crashed)) pal2 = pal;
		AddSortableSpriteToDraw(seq->seq[i].sprite, pal2, x, y, z, v->bounds, shadowed, nullptr, v->draw_offs);
	}
	EndSpriteCombine();

	/* The point the picture hangs from. A child sprite is placed against the
	 * parent's top left corner, and the parent's top left corner is that point
	 * plus the offset the set wrote into the sprite -- so taking that offset
	 * off again lands on the point itself. The dot's own offset comes off as
	 * well, because a dot drawn a pixel beside the thing it marks is worse than
	 * no dot at all. */
	if (_show_sprite_anchor && v->sprite_cache.sprite_seq.count != 0) {
		const Sprite *spr = GetSprite(v->sprite_cache.sprite_seq.seq[0].sprite & SPRITE_MASK, SpriteType::Normal);
		const Sprite *dot = GetSprite(SPR_WHITE_POINT & SPRITE_MASK, SpriteType::Normal);
		AddChildSpriteScreen(SPR_WHITE_POINT, PALETTE_TO_ORANGE,
				-spr->x_offs - dot->x_offs, -spr->y_offs - dot->y_offs, false, nullptr, false);
	}
}

/**
 * Add the vehicle sprites that should be drawn at a part of the screen.
 * @param dpi Rectangle being drawn.
 */
void ViewportAddVehicles(DrawPixelInfo *dpi)
{
	_road_consists_drawn.clear();

	/* The bounding rectangle */
	const int l = dpi->left;
	const int r = dpi->left + dpi->width;
	const int t = dpi->top;
	const int b = dpi->top + dpi->height;

	/* Border size of MAX_VEHICLE_PIXEL_xy */
	const int xb = MAX_VEHICLE_PIXEL_X * ZOOM_BASE;
	const int yb = MAX_VEHICLE_PIXEL_Y * ZOOM_BASE;

	/* The hash area to scan */
	uint xl, xu, yl, yu;

	if (static_cast<uint>(dpi->width + xb) < GEN_HASHX_SIZE) {
		xl = GetViewportHashX(l - xb);
		xu = GetViewportHashX(r);
	} else {
		/* scan whole hash row */
		xl = 0;
		xu = GEN_HASHX_MASK;
	}

	if (static_cast<uint>(dpi->height + yb) < GEN_HASHY_SIZE) {
		yl = GetViewportHashY(t - yb);
		yu = GetViewportHashY(b);
	} else {
		/* scan whole column */
		yl = 0;
		yu = GEN_HASHY_MASK;
	}

	for (uint y = yl;; y = (y + GEN_HASHY_INC) & GEN_HASHY_MASK) {
		for (uint x = xl;; x = (x + GEN_HASHX_INC) & GEN_HASHX_MASK) {
			const Vehicle *v = _vehicle_viewport_hash[x + y]; // already masked & 0xFFF

			while (v != nullptr) {

				if (!v->vehstatus.Test(VehState::Hidden) && (!HasPlanetStrip() || IsTileShown(TileVirtXYClampedToMap(v->x_pos, v->y_pos))) &&
					l <= v->coord.right + xb &&
					t <= v->coord.bottom + yb &&
					r >= v->coord.left - xb &&
					b >= v->coord.top - yb)
				{
					/*
					 * This vehicle can potentially be drawn as part of this viewport and
					 * needs to be revalidated, as the sprite may not be correct.
					 */
					/* Turned, a vehicle drawn from its 3D object or its likeness shows no sprite: its sprite is brought up
					 * to date only when it is drawn from it (DoDrawVehicle()) -- every vehicle in sight that moved had
					 * its sprite asked of its set each frame for nothing (the player's #371: the gathering of the moving
					 * layer 30 ms a frame on the phone). */
					if (!ViewportDrawingTurned()) RevalidateVehicleSprite(v);

					/* Turned, the box gathered against is many times the piece drawn: one far beside it is not placed. */
					extern bool TurnedVehicleBesideFrame(const Vehicle *v);
					if (l <= v->coord.right &&
						t <= v->coord.bottom &&
						r >= v->coord.left &&
						b >= v->coord.top &&
						!(ViewportDrawingTurned() && TurnedVehicleBesideFrame(v))) DoDrawVehicle(v);
				}

				v = v->hash_viewport_next;
			}

			if (x == xu) break;
		}

		if (y == yu) break;
	}
}

/**
 * Find the vehicle close to the clicked coordinates.
 * @param vp Viewport clicked in.
 * @param x  X coordinate in the viewport.
 * @param y  Y coordinate in the viewport.
 * @return Closest vehicle, or \c nullptr if none found.
 */
Vehicle *CheckClickOnVehicle(const Viewport &vp, int x, int y)
{
	Vehicle *found = nullptr;
	uint dist, best_dist = UINT_MAX;

	x -= vp.left;
	y -= vp.top;
	if (!IsInsideMM(x, 0, vp.width) || !IsInsideMM(y, 0, vp.height)) return nullptr;

	x = ScaleByZoom(x, vp.zoom) + vp.virtual_left;
	y = ScaleByZoom(y, vp.zoom) + vp.virtual_top;

	/* Border size of MAX_VEHICLE_PIXEL_xy */
	const int xb = MAX_VEHICLE_PIXEL_X * ZOOM_BASE;
	const int yb = MAX_VEHICLE_PIXEL_Y * ZOOM_BASE;

	/* The hash area to scan */
	uint xl = GetViewportHashX(x - xb);
	uint xu = GetViewportHashX(x);
	uint yl = GetViewportHashY(y - yb);
	uint yu = GetViewportHashY(y);

	for (uint hy = yl;; hy = (hy + GEN_HASHY_INC) & GEN_HASHY_MASK) {
		for (uint hx = xl;; hx = (hx + GEN_HASHX_INC) & GEN_HASHX_MASK) {
			Vehicle *v = _vehicle_viewport_hash[hx + hy]; // already masked & 0xFFF

			while (v != nullptr) {
				if (!v->vehstatus.Any({VehState::Hidden, VehState::Unclickable}) &&
					x >= v->coord.left && x <= v->coord.right &&
					y >= v->coord.top && y <= v->coord.bottom) {

					dist = std::max(
						abs(((v->coord.left + v->coord.right) >> 1) - x),
						abs(((v->coord.top + v->coord.bottom) >> 1) - y)
					);

					if (dist < best_dist) {
						found = v;
						best_dist = dist;
					}
				}
				v = v->hash_viewport_next;
			}
			if (hx == xu) break;
		}
		if (hy == yu) break;
	}

	return found;
}

/**
 * Decrease the value of a vehicle.
 * @param v %Vehicle to devaluate.
 */
void DecreaseVehicleValue(Vehicle *v)
{
	v->value -= v->value >> 8;
	SetWindowDirty(WindowClass::VehicleDetails, v->index);
}

static const uint8_t _breakdown_chance[64] = {
	  3,   3,   3,   3,   3,   3,   3,   3,
	  4,   4,   5,   5,   6,   6,   7,   7,
	  8,   8,   9,   9,  10,  10,  11,  11,
	 12,  13,  13,  13,  13,  14,  15,  16,
	 17,  19,  21,  25,  28,  31,  34,  37,
	 40,  44,  48,  52,  56,  60,  64,  68,
	 72,  80,  90, 100, 110, 120, 130, 140,
	150, 170, 190, 210, 230, 250, 250, 250,
};

/**
 * Is this train on a railway station or within ten tiles of one?
 *
 * The player's rule for where breakdowns belong: at a station and around
 * it, where the tow, the platforms and the other trains make a breakdown
 * something to deal with, rather than out on the open line. Measured to
 * the nearest tile of the station's rail part, the larger of the two
 * distances across the map, so the ring round a station is a square.
 * Any company's station counts; a waypoint is not a station.
 */
static bool IsTrainNearRailStation(const Vehicle *v)
{
	static constexpr int RADIUS = 10;
	int x = TileX(v->tile);
	int y = TileY(v->tile);
	for (const Station *st : Station::Iterate()) {
		const TileArea &a = st->train_station;
		if (a.tile == INVALID_TILE) continue;
		int ax = TileX(a.tile);
		int ay = TileY(a.tile);
		int dx = std::max({0, ax - x, x - (ax + a.w - 1)});
		int dy = std::max({0, ay - y, y - (ay + a.h - 1)});
		if (std::max(dx, dy) <= RADIUS) return true;
	}
	return false;
}

/**
 * Periodic check for a vehicle to maybe break down.
 * @param v The vehicle to consider breaking.
 */
void CheckVehicleBreakdown(Vehicle *v)
{
	/* Vehicles in the menu don't break down. */
	if (_game_mode == GameMode::Menu) return;

	/* If both breakdowns and automatic servicing are disabled, we don't decrease reliability or break down. */
	if (_settings_game.difficulty.vehicle_breakdowns == VehicleBreakdowns::None && _settings_game.order.no_servicing_if_no_breakdowns) return;

	/* With Reduced breakdowns, vehicles (un)loading at stations don't lose reliability. */
	if (_settings_game.difficulty.vehicle_breakdowns == VehicleBreakdowns::Reduced && v->current_order.IsType(OT_LOADING)) return;

	/* A train with a part inside a shed -- on its way in or out -- does not
	 * break down: the player's rule, the same one that greys the reverse
	 * button in that doorway. A breakdown there has no end to be fetched by
	 * and no road to be fetched along; the tow's job starts once the train
	 * is wholly on the line. */
	if (v->type == VehicleType::Train && IsAnyPartInsideDepot(Train::From(v))) return;

	/* Decrease reliability. Not for a player who pays to have his engines
	 * looked after: this is the whole of how a vehicle gets more prone to
	 * breaking down as it runs, so leaving it out is what keeps one as good as
	 * it was new. It still breaks down -- at the rate a new one does, which is
	 * what was paid for, and not never. */
	if (!_settings_game.vehicle.engine_care) {
		/* Never better than the model is worth now (upstream #15879): a model past its prime pulls its vehicles down
		 * with it. Not with the upkeep paid for, where the best a vehicle has ever been is what it keeps. */
		int rel_old = v->reliability;
		v->reliability = Clamp(rel_old - v->reliability_spd_dec, 0, Engine::Get(v->engine_type)->reliability);
		if ((rel_old >> 8) != (v->reliability >> 8)) SetWindowDirty(WindowClass::VehicleDetails, v->index);
	}

	/* Some vehicles lose reliability but won't break down. */
	/* Breakdowns are disabled. */
	if (_settings_game.difficulty.vehicle_breakdowns == VehicleBreakdowns::None) return;
	/* The vehicle is already broken down. */
	if (v->breakdown_ctr != 0) return;
	/* The vehicle is stopped or going very slow. */
	if (v->cur_speed < 5) return;
	/* The vehicle has been manually stopped. */
	if (v->vehstatus.Test(VehState::Stopped)) return;

	/* Time to consider breaking down. */

	uint32_t r = Random();

	/* Increase chance of failure. */
	int grow = 1;
	if (Chance16I(1, 25, r)) grow += 25;

	/* Trains break down where the player wants them to: at a station and
	 * within ten tiles of it (IsTrainNearRailStation()). There the chance
	 * grows twice as fast; out on the open line it grows on one day in four
	 * only. A breakdown that is due out there anyway happens one day in
	 * sixteen, and on the other days it is put off with the chance kept, so
	 * it is likely to come at the next station instead. What makes a train
	 * prone to breaking down -- its reliability and the setting -- is the
	 * same everywhere; the place is what changes. */
	bool train_near_station = false;
	if (v->type == VehicleType::Train) {
		train_near_station = IsTrainNearRailStation(v);
		if (train_near_station) {
			grow *= 2;
		} else if (!Chance16(1, 4)) {
			grow = 0;
		}
	}
	v->breakdown_chance = ClampTo<uint8_t>(v->breakdown_chance + grow);

	/* Calculate reliability value to use in comparison. */
	int rel = v->reliability;
	if (v->type == VehicleType::Ship) rel += 0x6666;

	/* Reduce the chance if the player has chosen the Reduced setting. */
	if (_settings_game.difficulty.vehicle_breakdowns == VehicleBreakdowns::Reduced) rel += 0x6666;

	/* Check the random chance and inform the vehicle of the result. */
	if (_breakdown_chance[ClampTo<uint16_t>(rel) >> 10] <= v->breakdown_chance) {
		if (v->type == VehicleType::Train && !train_near_station && !Chance16(1, 16)) return;
		extern bool _show_train_orientation;
		if (_show_train_orientation && v->type == VehicleType::Train) {
			IConsolePrint(CC_INFO, "Vlak {}: porucha {} ({},{})", v->unitnumber,
					train_near_station ? "u nadrazi" : "na trati", TileX(v->tile), TileY(v->tile));
		}
		v->breakdown_ctr    = GB(r, 16, 6) + 0x3F;
		v->breakdown_delay  = GB(r, 24, 7) + 0x80;
		v->breakdown_chance = 0;
	}
}

/**
 * Handle all of the aspects of a vehicle breakdown
 * This includes adding smoke and sounds, and ending the breakdown when appropriate.
 * @return true iff the vehicle is stopped because of a breakdown
 * @note This function always returns false for aircraft, since these never stop for breakdowns
 */
bool Vehicle::HandleBreakdown()
{
	/* Possible states for Vehicle::breakdown_ctr
	 * 0  - vehicle is running normally
	 * 1  - vehicle is currently broken down
	 * 2  - vehicle is going to break down now
	 * >2 - vehicle is counting down to the actual breakdown event */
	switch (this->breakdown_ctr) {
		case 0:
			return false;

		case 2:
			/* Due, but not in a shed doorway: it waits until the train is
			 * wholly on the line (see CheckVehicleBreakdown()). */
			if (this->type == VehicleType::Train && IsAnyPartInsideDepot(Train::From(this))) return false;
			this->breakdown_ctr = 1;

			if (this->breakdowns_since_last_service != 255) {
				this->breakdowns_since_last_service++;
			}

			if (this->type == VehicleType::Aircraft) {
				/* Aircraft just need this flag, the rest is handled elsewhere */
				this->vehstatus.Set(VehState::AircraftBroken);
			} else {
				this->cur_speed = 0;

				if (!PlayVehicleSound(this, VSE_BREAKDOWN)) {
					bool train_or_ship = this->type == VehicleType::Train || this->type == VehicleType::Ship;
					SndPlayVehicleFx((_settings_game.game_creation.landscape != LandscapeType::Toyland) ?
						(train_or_ship ? SND_10_BREAKDOWN_TRAIN_SHIP : SND_0F_BREAKDOWN_ROADVEHICLE) :
						(train_or_ship ? SND_3A_BREAKDOWN_TRAIN_SHIP_TOYLAND : SND_35_BREAKDOWN_ROADVEHICLE_TOYLAND), this);
				}

				if (!this->vehstatus.Test(VehState::Hidden) && !EngInfo(this->engine_type)->misc_flags.Test(EngineMiscFlag::NoBreakdownSmoke)) {
					EffectVehicle *u = CreateEffectVehicleRel(this, 4, 4, 5, EV_BREAKDOWN_SMOKE);
					if (u != nullptr) u->animation_state = this->breakdown_delay * 2;
				}
			}

			this->MarkDirty(); // Update graphics after speed is zeroed
			SetWindowDirty(WindowClass::VehicleView, this->index);
			SetWindowDirty(WindowClass::VehicleDetails, this->index);

			[[fallthrough]];
		case 1:
			/* Aircraft breakdowns end only when arriving at the airport */
			if (this->type == VehicleType::Aircraft) return false;

			/* A vanilla breakdown fixes itself after a short delay, which
			 * leaves nothing for a rescue engine to be sent to. A train that
			 * is waiting to be fetched therefore stays broken down until it
			 * is - or until it gives up waiting. See
			 * FEATURE_DESIGN_COUPLING_TOW.md. */
			if (this->type == VehicleType::Train && TrainAwaitsRescue(Train::From(this))) return true;

			/* The smoke of a raid holds a vehicle down for a month, which is
			 * a week longer than the smoke itself hangs about. After the wait
			 * to be fetched rather than before it, so the two run together
			 * and a raided train is held for the month rather than for the
			 * month and then the wait. Checked before the countdown so
			 * breakdown_delay stands still meanwhile, and then set to end at
			 * the next step, so the ending is the ordinary one with
			 * everything it tidies up. */
			if (this->raid_broken_until != 0) {
				if (TimerGameTick::counter < this->raid_broken_until) return true;
				this->raid_broken_until = 0;
				this->breakdown_delay = 1;
			}

			/* For trains this function is called twice per tick, so decrease v->breakdown_delay at half the rate */
			if ((this->tick_counter & (this->type == VehicleType::Train ? 3 : 1)) == 0) {
				if (--this->breakdown_delay == 0) {
					this->breakdown_ctr = 0;
					this->raid_broken_until = 0;
					/* The trouble is over, so the wait to be fetched is over
					 * with it and the next breakdown starts its own. */
					if (this->type == VehicleType::Train) {
						Train *head = Train::From(this)->First();
						/* Unless it is waiting for a reason a mended engine does
						 * not touch: a train the player has sold is waiting to be
						 * taken away and broken up, and that call stands whatever
						 * else stops being wrong with it. */
						if (!head->IsSoldForScrap()) {
							/* Waiting to be fetched, it gave up the road it had
							 * booked ahead of itself and kept only the ground
							 * under it (TrainAwaitsRescue()). */
							bool gave_up_road = head->rescue_deadline != TimerGameEconomy::Date{};
							head->rescue_deadline = TimerGameEconomy::Date{};
							head->flags.Reset(VehicleRailFlag::RescueGivenUp);
							/* Going again under its own steam, so it is not waiting
							 * for anybody to come and fetch it any more -- and it
							 * goes back to what its order says, coupling
							 * included. See RestoreCoupleErrandAfterBreakdown(). */
							RestoreCoupleErrandAfterBreakdown(head);
							/* And it books a road again before it moves, for the
							 * order it has just gone back to. Without one it set
							 * off with nothing booked ahead, asked its way at the
							 * next points as if between block signals, and drove
							 * onto a junction whose other branch another train
							 * held: the rig saw the two collide (scene rigD1). A
							 * road that cannot be booked leaves it stuck and
							 * standing, and it asks again the way every stuck
							 * train does. */
							/* Unless it is touching what it came to couple to: it couples there on its next
							 * step and books its road after that, as every coupling does. Asked from where it
							 * stands, the search began on the partner's own ground and booked on through the
							 * partner and beyond; the coupling turned the train round and it left the other
							 * way, and that road stayed booked by nobody for good (the player's polygon, depot
							 * B with the tows on: collector 81 broke down against 80 at platform 17, and the
							 * platform throat with all of platform 19 was held for the rest of the game). */
							if (gave_up_road && head->IsFrontEngine() && GetTrainCouplePartner(head) == nullptr) TryPathReserve(head, true);
						}
					}
					this->MarkDirty();
					SetWindowDirty(WindowClass::VehicleView, this->index);
				}
			}
			return true;

		default:
			if (!this->current_order.IsType(OT_LOADING)) this->breakdown_ctr--;
			return false;
	}
}

/**
 * Update economy age of a vehicle.
 * @param v Vehicle to update.
 */
void EconomyAgeVehicle(Vehicle *v)
{
	if (v->economy_age < EconomyTime::MAX_DATE) {
		v->economy_age++;
		if (v->IsPrimaryVehicle() && v->economy_age == VEHICLE_PROFIT_MIN_AGE + 1) GroupStatistics::VehicleReachedMinAge(v);
	}
}

/**
 * Update age of a vehicle.
 * @param v Vehicle to update.
 */
void AgeVehicle(Vehicle *v)
{
	if (v->age < CalendarTime::MAX_DATE) v->age++;

	/* A paint that fades with age moves on by whole years (true_colour.h); a
	 * vehicle standing still is not asked for its picture again until it
	 * turns, so once a year it is made to look anew. */
	if (v->age.base() % CalendarTime::DAYS_IN_YEAR == 0) v->sprite_cache.last_direction = Direction::Invalid;

	if (!v->IsPrimaryVehicle() && (v->type != VehicleType::Train || !Train::From(v)->IsEngine())) return;

	/* Past its years a vehicle loses reliability twice as fast for each year it
	 * goes on, and again the year after. Not one that is looked after: the
	 * point of the upkeep is that age stops telling. */
	auto age = v->age - v->max_age;
	if (!_settings_game.vehicle.engine_care) {
		for (int32_t i = 0; i <= 4; i++) {
			if (age == TimerGameCalendar::DateAtStartOfYear(TimerGameCalendar::Year{i})) {
				v->reliability_spd_dec <<= 1;
				break;
			}
		}
	}

	SetWindowDirty(WindowClass::VehicleDetails, v->index);

	/* Don't warn if warnings are disabled */
	if (!_settings_client.gui.old_vehicle_warn) return;

	/* Don't warn about vehicles which are non-primary (e.g., part of an articulated vehicle), don't belong to us, are crashed, or are stopped */
	if (v->Previous() != nullptr || v->owner != _local_company || v->vehstatus.Any({VehState::Crashed, VehState::Stopped})) return;

	const Company *c = Company::Get(v->owner);
	/* Don't warn if a renew is active */
	if (c->settings.engine_renew && v->GetEngine()->company_avail.Any()) return;
	/* Don't warn if a replacement is active */
	if (EngineHasReplacementForCompany(c, v->engine_type, v->group_id)) return;

	StringID str;
	if (age == TimerGameCalendar::DateAtStartOfYear(TimerGameCalendar::Year{-1})) {
		str = STR_NEWS_VEHICLE_IS_GETTING_OLD;
	} else if (age == TimerGameCalendar::DateAtStartOfYear(TimerGameCalendar::Year{0})) {
		str = STR_NEWS_VEHICLE_IS_GETTING_VERY_OLD;
	} else if (age > TimerGameCalendar::DateAtStartOfYear(TimerGameCalendar::Year{0}) && (age.base() % CalendarTime::DAYS_IN_LEAP_YEAR) == 0) {
		str = STR_NEWS_VEHICLE_IS_GETTING_VERY_OLD_AND;
	} else {
		return;
	}

	AddVehicleAdviceNewsItem(AdviceType::VehicleOld, GetEncodedString(str, v->index), v->index);
}

/**
 * Calculates how full a vehicle is.
 * @param front The front vehicle of the consist to check.
 * @param colour The string to show depending on if we are unloading or loading
 * @return A percentage of how full the Vehicle is.
 *         Percentages are rounded towards 50%, so that 0% and 100% are only returned
 *         if the vehicle is completely empty or full.
 *         This is useful for both display and conditional orders.
 */
uint8_t CalcPercentVehicleFilled(const Vehicle *front, StringID *colour)
{
	int count = 0;
	int max = 0;
	int cars = 0;
	int unloading = 0;
	bool loading = false;

	bool is_loading = front->current_order.IsType(OT_LOADING);

	/* The station may be nullptr when the (colour) string does not need to be set. */
	const Station *st = Station::GetIfValid(front->last_station_visited);
	assert(colour == nullptr || (st != nullptr && is_loading));

	bool order_no_load = is_loading && front->current_order.GetLoadType() == OrderLoadType::NoLoad;
	bool order_full_load = is_loading && front->current_order.IsFullLoadOrder();

	/* Count up max and used */
	for (const Vehicle *v = front; v != nullptr; v = v->Next()) {
		count += v->cargo.StoredCount();
		max += v->cargo_cap;
		if (v->cargo_cap != 0 && colour != nullptr) {
			unloading += v->vehicle_flags.Test(VehicleFlag::CargoUnloading) ? 1 : 0;
			loading |= !order_no_load &&
					(order_full_load || st->goods[v->cargo_type].HasRating()) &&
					!front->vehicle_flags.Test(VehicleFlag::LoadingFinished) && !front->vehicle_flags.Test(VehicleFlag::StopLoading);
			cars++;
		}
	}

	if (colour != nullptr) {
		if (unloading == 0 && loading) {
			*colour = STR_PERCENT_UP;
		} else if (unloading == 0 && !loading) {
			*colour = STR_PERCENT_NONE;
		} else if (cars == unloading || !loading) {
			*colour = STR_PERCENT_DOWN;
		} else {
			*colour = STR_PERCENT_UP_DOWN;
		}
	}

	/* Train without capacity */
	if (max == 0) return 100;

	/* Return the percentage */
	if (count * 2 < max) {
		/* Less than 50%; round up, so that 0% means really empty. */
		return CeilDiv(count * 100, max);
	} else {
		/* More than 50%; round down, so that 100% means really full. */
		return (count * 100) / max;
	}
}

/**
 * Vehicle entirely entered the depot, update its status, orders, vehicle windows, service it, etc.
 * @param v Vehicle that entered a depot.
 */
void VehicleEnterDepot(Vehicle *v)
{
	/* Always work with the front of the vehicle */
	assert(v == v->First());

	extern bool _show_train_orientation;
	if (_show_train_orientation && v->type == VehicleType::Train) {
		IConsolePrint(CC_INFO, "Vlak {}: vjel do depa ({},{})", v->unitnumber, TileX(v->tile), TileY(v->tile));
	}

	switch (v->type) {
		case VehicleType::Train: {
			Train *t = Train::From(v);
			SetWindowClassesDirty(WindowClass::TrainList);
			/* Clear path reservation */
			SetDepotReservation(t->tile, false);
			if (_settings_client.gui.show_track_reservation) MarkTileDirtyByTile(t->tile);

			UpdateSignalsOnSegment(t->tile, DiagDirection::Invalid, t->owner);
			t->wait_counter = 0;
			t->force_proceed = TFP_NONE;
			t->flags.Reset(VehicleRailFlag::Reversed);
			/* A rescue engine driving in through its own door with nothing in
			 * tow is home from a job put down elsewhere, and it comes back the
			 * way the job left it. Straightened out here, once, on arrival --
			 * the on-call code used to do it every tick it stood at home, and
			 * that undid the player's reverse button; see
			 * StraightenTowInDepot(). One with a casualty behind it is
			 * straightened when the casualty is put down. */
			if (t->vehicle_flags.Test(VehicleFlag::RescueEngine) && t->rescue_target == VehicleID::Invalid() && t->tile == t->rescue_home_depot) {
				StraightenTowInDepot(t);
			}
			t->ConsistChanged(CCF_ARRANGE);
			break;
		}

		case VehicleType::Road:
			SetWindowClassesDirty(WindowClass::RoadVehicleList);
			break;

		case VehicleType::Ship: {
			SetWindowClassesDirty(WindowClass::ShipList);
			Ship *ship = Ship::From(v);
			ship->state = Track::Depot;
			ship->UpdateCache();
			ship->UpdateViewport(true, true);
			SetWindowDirty(WindowClass::VehicleDepot, v->tile);
			break;
		}

		case VehicleType::Aircraft:
			SetWindowClassesDirty(WindowClass::AircraftList);
			HandleAircraftEnterHangar(Aircraft::From(v));
			break;
		default: NOT_REACHED();
	}
	if (v->type != VehicleType::Train) {
		/* Trains update the vehicle list when the first unit enters the depot and calls VehicleEnterDepot() when the last unit enters.
		 * We only increase the number of vehicles when the first one enters, so we will not need to search for more vehicles in the depot */
		InvalidateWindowData(WindowClass::VehicleDepot, v->tile);
	}
	SetWindowDirty(WindowClass::VehicleDepot, v->tile);

	v->vehstatus.Set(VehState::Hidden);
	v->cur_speed = 0;

	VehicleServiceInDepot(v);

	/* Store that the vehicle entered a depot this tick */
	VehicleEnteredDepotThisTick(v);

	/* After a vehicle trigger, the graphics and properties of the vehicle could change. */
	TriggerVehicleRandomisation(v, VehicleRandomTrigger::Depot);
	v->MarkDirty();

	InvalidateWindowData(WindowClass::VehicleView, v->index);

	if (v->current_order.IsType(OT_GOTO_DEPOT)) {
		const Order *real_order = v->GetOrder(v->cur_real_order_index);

		/* Test whether we are heading for this depot. If not, do nothing.
		 * Note: The target depot for nearest-/manual-depot-orders is only updated on junctions, but we want to accept every depot. */
		if (v->current_order.GetDepotOrderType().Test(OrderDepotTypeFlag::PartOfOrders) &&
				real_order != nullptr && !real_order->GetDepotActionType().Test(OrderDepotActionFlag::NearestDepot) &&
				(v->type == VehicleType::Aircraft ? v->current_order.GetDestination() != GetStationIndex(v->tile) : v->dest_tile != v->tile)) {
			/* We are heading for another depot, keep driving. */
			return;
		}
		/* A tow with a foreign train it was called for, taken to a depot of the train's owner (rail_sharing.h): a depot on
		 * the way is where it turns round. */
		if (v->type == VehicleType::Train && RailSharingTowIgnoresLeave(v) && v->dest_tile != v->tile) return;

		if (v->current_order.IsRefit()) {
			AutoRestoreBackup cur_company(_current_company, v->owner);
			CommandCost cost = ExtractCommandCost(Command<Commands::RefitVehicle>::Do(DoCommandFlag::Execute, v->index, v->current_order.GetRefitCargo(), 0xFF, false, false, 0));

			if (cost.Failed()) {
				_vehicles_to_autoreplace[v->index] = false;
				if (v->owner == _local_company) {
					/* Notify the user that we stopped the vehicle */
					AddVehicleAdviceNewsItem(AdviceType::RefitFailed, GetEncodedString(STR_NEWS_ORDER_REFIT_FAILED, v->index), v->index);
				}
			} else if (cost.GetCost() != 0) {
				v->profit_this_year -= cost.GetCost() << 8;
				if (v->owner == _local_company) {
					ShowCostOrIncomeAnimation(v->x_pos, v->y_pos, v->z_pos, cost.GetCost());
				}
			}
		}

		/* An order to come here and collect wagons is not finished by
		 * arriving. It is finished by coupling, which happens a tick or two
		 * from now, at the point in the tick where taking consists apart and
		 * putting them together is safe -- TryCoupleAtDepot(), which sees the
		 * order through itself, exactly as it already does for an engine that
		 * was standing in the shed when the order came up.
		 *
		 * Finished here instead, the train steps to its next order and pulls
		 * straight back out of the shed empty on the rare occasion the wagons
		 * are not there yet -- and then everything downstream that is built
		 * round those wagons arriving is quietly short of them for that lap:
		 * a station working a cycle of its own ends up with wagons missing and
		 * nothing to say why. So it stays on this order and waits in the shed
		 * instead, which is also what lets it take a rake that only turns up
		 * afterwards. */
		bool collecting_here = v->type == VehicleType::Train && v->current_order.IsType(OT_GOTO_DEPOT) &&
				v->current_order.ShouldGoToCouple();

		/* An order that asked for decoupling here is concluded either on the
		 * spot a few lines down or, if it goes on to collect as well, by the
		 * coupling; but taking the train apart is consist surgery and may only
		 * happen at the point in the tick where nothing is walking along the
		 * consist. Write the count down for TrainLocoHandler() to honour
		 * there; see Train::depot_decouple_pending. Written whichever of those
		 * two endings applies -- a depot order is allowed to put wagons down
		 * and take wagons on, and it does them in that order. */
		if (v->type == VehicleType::Train && v->current_order.ShouldDecoupleOnDeparture()) {
			Train::From(v)->depot_decouple_pending = v->current_order.ShouldDecoupleWholeTrain() ?
					Train::DEPOT_DECOUPLE_WHOLE : std::min<uint>(v->current_order.GetDecoupleCount() + 1, Train::DEPOT_DECOUPLE_WHOLE - 1);
			Train::From(v)->depot_decouple_sell = v->current_order.ShouldSellDecoupled();
		}

		if (!collecting_here && v->current_order.GetDepotOrderType().Test(OrderDepotTypeFlag::PartOfOrders)) {
			/* Part of orders */
			v->DeleteUnreachedImplicitOrders();
			UpdateVehicleTimetable(v, true);
			v->IncrementImplicitOrderIndex();
		}
		if (v->current_order.GetDepotActionType().Test(OrderDepotActionFlag::Halt)) {
			/* Vehicles are always stopped on entering depots. Do not restart this one. */
			_vehicles_to_autoreplace[v->index] = false;
			/* Invalidate last_loading_station. As the link from the station
			 * before the stop to the station after the stop can't be predicted
			 * we shouldn't construct it when the vehicle visits the next stop. */
			v->last_loading_station = StationID::Invalid();

			/* Clear unbunching data. */
			v->ResetDepotUnbunching();

			/* Announce that the vehicle is waiting to players and AIs. */
			if (v->owner == _local_company) {
				AddVehicleAdviceNewsItem(AdviceType::VehicleWaiting, GetEncodedString(STR_NEWS_TRAIN_IS_WAITING + to_underlying(v->type), v->index), v->index);
			}
			AI::NewEvent(v->owner, new ScriptEventVehicleWaitingInDepot(v->index));
		}

		/* If we've entered our unbunching depot, record the round trip duration. */
		if (v->current_order.GetDepotActionType().Test(OrderDepotActionFlag::Unbunch) && v->depot_unbunching_last_departure > 0) {
			TimerGameTick::Ticks measured_round_trip = TimerGameTick::counter - v->depot_unbunching_last_departure;
			if (v->round_trip_time == 0) {
				/* This might be our first round trip. */
				v->round_trip_time = measured_round_trip;
			} else {
				/* If we have a previous trip, smooth the effects of outlier trip calculations caused by jams or other interference. */
				v->round_trip_time = Clamp(measured_round_trip, (v->round_trip_time / 2), ClampTo<TimerGameTick::Ticks>(v->round_trip_time * 2));
			}
		}

		if (!collecting_here) v->current_order.MakeDummy();
	}
}


/**
 * Update the position of the vehicle. This will update the hash that tells
 *  which vehicles are on a tile.
 */
void Vehicle::UpdatePosition()
{
	UpdateVehicleTileHash(this, false);
}

/**
 * Update the bounding box co-ordinates of the vehicle
 * @param update_cache Update the cached values for previous co-ordinate values
 */
void Vehicle::UpdateBoundingBoxCoordinates(bool update_cache) const
{
	Rect new_coord;
	this->sprite_cache.sprite_seq.GetBounds(&new_coord);

	/* z-bounds are not used. */
	Point pt = RemapCoords(this->x_pos + this->bounds.origin.x + this->bounds.offset.x, this->y_pos + this->bounds.origin.y + this->bounds.offset.y, this->z_pos);
	/* Where the picture really lands, shift across the screen and all
	 * (Vehicle::draw_offs) -- this box is what decides whether the vehicle is
	 * drawn at all and what gets repainted when it moves. */
	pt.x += this->draw_offs.x;
	pt.y += this->draw_offs.y;
	new_coord.left   += pt.x;
	new_coord.top    += pt.y;
	new_coord.right  += pt.x + 2 * ZOOM_BASE;
	new_coord.bottom += pt.y + 2 * ZOOM_BASE;

	/* Turned (three_d.h), the vehicle is drawn as its likeness, not as this sprite. */
	if (IsViewDrawnTurned()) {
		/* Where the card drew it from this piece last (CardReachOf()), however far past the sprite that was: the
		 * likeness of a GRF's lorry reached past this box, the card's picture of it left behind on the map as a line
		 * of old lorries (the player, 1. and 2. 11.). Known, that and a little for the way it turned since is all: the
		 * room of three times the sprite made each car about a town draw the buildings again over a square of 150 pixels
		 * every frame (the player's #326: 12 million triangles in 5 s); the card lays nothing past what is drawn again
		 * (TurnedCardLayChanged()), so nothing of it is left behind even if it reached further. */
		extern bool CardReachOf(VehicleID id, Rect &reach);
		Rect reach;
		if (CardReachOf(this->index, reach)) {
			const Point own = RemapCoords(this->x_pos, this->y_pos, this->z_pos);
			const int pad = 4 * ZOOM_BASE + std::max(reach.right - reach.left, reach.bottom - reach.top) / 8;
			new_coord.left = std::min(new_coord.left, own.x + reach.left - pad);
			new_coord.top = std::min(new_coord.top, own.y + reach.top - pad);
			new_coord.right = std::max(new_coord.right, own.x + reach.right + pad);
			new_coord.bottom = std::max(new_coord.bottom, own.y + reach.bottom + pad);
		} else {
			/* Not drawn by the card yet: room for the likeness, which may reach further than this sprite does (the
			 * whole articulated vehicle from its first part, at its true length). */
			int w = new_coord.right - new_coord.left, h = new_coord.bottom - new_coord.top;
			new_coord.left -= w + 8 * ZOOM_BASE;
			new_coord.right += w + 8 * ZOOM_BASE;
			new_coord.top -= h + 8 * ZOOM_BASE;
			new_coord.bottom += h + 8 * ZOOM_BASE;
		}
	}

	/* At night (gui.night) the glows of its lamps reach a little beyond it, only of the parts that have them: the front
	 * and the back (DrawNight()); an aircraft's landing light further ahead. The pool of the headlights on the way
	 * ahead is marked by itself where it is (MarkVehicleLightPoolDirty()): not a tile and a half round every part of
	 * every train, all drawn again at every step (the player: "make the night lights up close cheaper"). */
	if (IsNightNow() && VehicleLightsOn(this) && (this->Previous() == nullptr || this->Next() == nullptr)) {
		const int reach = (this->type == VehicleType::Aircraft ? 24 : 6) * ZOOM_BASE;
		new_coord.left -= reach;
		new_coord.right += reach;
		new_coord.top -= reach;
		new_coord.bottom += reach;
	}

	extern bool _draw_bounding_boxes;
	if (_draw_bounding_boxes) {
		int x = this->x_pos + this->bounds.origin.x;
		int y = this->y_pos + this->bounds.origin.y;
		int z = this->z_pos + this->bounds.origin.z;
		new_coord.left   = std::min(new_coord.left, RemapCoords(x + bounds.extent.x, y, z).x);
		new_coord.right  = std::max(new_coord.right, RemapCoords(x, y + bounds.extent.y, z).x + 1);
		new_coord.top    = std::min(new_coord.top, RemapCoords(x, y, z + bounds.extent.z).y);
		new_coord.bottom = std::max(new_coord.bottom, RemapCoords(x + bounds.extent.x, y + bounds.extent.y, z).y + 1);
	}

	if (update_cache) {
		/*
		 * If the old coordinates are invalid, set the cache to the new coordinates for correct
		 * behaviour the next time the coordinate cache is checked.
		 */
		this->sprite_cache.old_coord = this->coord.left == INVALID_COORD ? new_coord : this->coord;
	}
	else {
		/* Extend the bounds of the existing cached bounding box so the next dirty window is correct */
		this->sprite_cache.old_coord.left   = std::min(this->sprite_cache.old_coord.left,   this->coord.left);
		this->sprite_cache.old_coord.top    = std::min(this->sprite_cache.old_coord.top,    this->coord.top);
		this->sprite_cache.old_coord.right  = std::max(this->sprite_cache.old_coord.right,  this->coord.right);
		this->sprite_cache.old_coord.bottom = std::max(this->sprite_cache.old_coord.bottom, this->coord.bottom);
	}

	this->coord = new_coord;
}

/** Where a vehicle is drawn round, for the turned view to repaint only there (three_d.h). */
static DirtyPlace VehicleDirtyPlace(const Vehicle *v)
{
	DirtyPlace place;
	place.kind = DirtyPlace::Kind::Anchored;
	place.ax = v->x_pos;
	place.ay = v->y_pos;
	place.az = v->z_pos;
	place.mover = true;
	place.lights_told = true;
	return place;
}

/** The pools of light of the headlights last marked (MarkVehicleLightPoolDirty()): world units, by the vehicle. */
static std::unordered_map<uint32_t, std::array<int, 4>> _light_pools;

/**
 * At night the pool of a vehicle's headlights on the way ahead (DrawNight()), drawn again as it moves: the box of
 * the ground it lights, where it was and where it is now -- as it turns, the old one is another way.
 */
static void MarkVehicleLightPoolDirty(const Vehicle *v)
{
	const bool lit = IsNightNow() && VehicleLightsOn(v) && v->Previous() == nullptr && v->direction != Direction::Invalid &&
			(v->type == VehicleType::Road || v->type == VehicleType::Ship || (v->type == VehicleType::Train && (Train::From(v)->IsEngine() || Train::From(v)->IsFrontEngine())));
	auto it = _light_pools.find(v->index.base());
	if (!lit) {
		if (it != _light_pools.end()) {
			MarkWorldBoxDirty(it->second[0], it->second[1], it->second[2], it->second[3], v->z_pos - 8, v->z_pos + 8, true, true);
			_light_pools.erase(it);
		}
		return;
	}
	/* Its middle about a tile ahead, as wide: the pool of the lamps of its box, or of its model's (three_d_vehicle_object.h). */
	static const int8_t dir_dx[8] = {-1, -1, -1, 0, 1, 1, 1, 0};
	static const int8_t dir_dy[8] = {-1, 0, 1, 1, 1, 0, -1, -1};
	const int d = to_underlying(v->direction) & 7;
	const int ahead = v->type == VehicleType::Ship ? 20 : 15, half = 12;
	const int cx = v->x_pos + dir_dx[d] * ahead, cy = v->y_pos + dir_dy[d] * ahead;
	const std::array<int, 4> box{cx - half, cy - half, cx + half, cy + half};
	/* Where it was marked last: nothing of it to draw again (a vehicle standing with its lights on). Moved: where it was
	 * and where it is as one box when the two meet -- a step of a unit or two, the two boxes nearly the same (the
	 * player's #381: at night on z1, z2 and z5 11 to 25 thousand marks of the lights in 5 s, each move two). */
	if (it != _light_pools.end() && it->second == box) return;
	if (it != _light_pools.end() && it->second[0] <= box[2] && box[0] <= it->second[2] && it->second[1] <= box[3] && box[1] <= it->second[3]) {
		MarkWorldBoxDirty(std::min(box[0], it->second[0]), std::min(box[1], it->second[1]), std::max(box[2], it->second[2]), std::max(box[3], it->second[3]),
				v->z_pos - 8, v->z_pos + 8, true, true);
	} else {
		if (it != _light_pools.end()) MarkWorldBoxDirty(it->second[0], it->second[1], it->second[2], it->second[3], v->z_pos - 8, v->z_pos + 8, true, true);
		MarkWorldBoxDirty(box[0], box[1], box[2], box[3], v->z_pos - 8, v->z_pos + 8, true, true);
	}
	_light_pools[v->index.base()] = box;
}

/**
 * Update the vehicle on the viewport, updating the right hash and setting the new coordinates.
 * @param dirty Mark the (new and old) coordinates of the vehicle as dirty.
 */
void Vehicle::UpdateViewport(bool dirty)
{
	/* If the existing cache is invalid we should ignore it, as it will be set to the current coords by UpdateBoundingBoxCoordinates */
	bool ignore_cached_coords = this->sprite_cache.old_coord.left == INVALID_COORD;

	this->UpdateBoundingBoxCoordinates(true);

	if (ignore_cached_coords) {
		UpdateVehicleViewportHash(this, this->coord.left, this->coord.top, INVALID_COORD, INVALID_COORD);
	} else {
		UpdateVehicleViewportHash(this, this->coord.left, this->coord.top, this->sprite_cache.old_coord.left, this->sprite_cache.old_coord.top);
	}

	if (dirty) {
		if (ignore_cached_coords) {
			this->sprite_cache.is_viewport_candidate = this->MarkAllViewportsDirty();
		} else {
			/* Turned (three_d.h): drawn round its position, then and now -- unless it jumped (a tunnel, a depot):
			 * then where it was is not known any more. */
			const int jump = 32 * ZOOM_BASE;
			const bool near = std::abs(this->sprite_cache.old_coord.left - this->coord.left) <= jump && std::abs(this->sprite_cache.old_coord.top - this->coord.top) <= jump &&
					std::abs(this->sprite_cache.old_coord.right - this->coord.right) <= jump && std::abs(this->sprite_cache.old_coord.bottom - this->coord.bottom) <= jump;
			DirtyPlace jumped;
			jumped.mover = true;
			jumped.lights_told = true;
			DirtyPlaceScope place(near ? VehicleDirtyPlace(this) : jumped);
			this->sprite_cache.is_viewport_candidate = ::MarkAllViewportsDirty(
				std::min(this->sprite_cache.old_coord.left, this->coord.left),
				std::min(this->sprite_cache.old_coord.top, this->coord.top),
				std::max(this->sprite_cache.old_coord.right, this->coord.right),
				std::max(this->sprite_cache.old_coord.bottom, this->coord.bottom));
		}
		/* Drawn elsewhere in the 3D views (the smoke of an industry's chimney out of the top of the chimney of its parts,
		 * ThreeDIndustrySmokeAt()): drawn again there too, the step it rose and the sprite it had about it. */
		if (this->type == VehicleType::Effect && ThreeDEnabled()) {
			int x = this->x_pos, y = this->y_pos, z = this->z_pos;
			if (ThreeDIndustrySmokeAt(this, x, y, z)) {
				Rect b;
				this->sprite_cache.sprite_seq.GetBounds(&b);
				Point pt = RemapCoords(x + this->bounds.origin.x + this->bounds.offset.x, y + this->bounds.origin.y + this->bounds.offset.y, z);
				pt.x += this->draw_offs.x;
				pt.y += this->draw_offs.y;
				const int m = 8 * ZOOM_BASE;
				DirtyPlace smoke;
				smoke.mover = true;
				smoke.lights_told = true; // smoke has no light of its own
				DirtyPlaceScope smoke_place(smoke);
				::MarkAllViewportsDirty(pt.x + b.left - m, pt.y + b.top - m, pt.x + b.right + m, pt.y + b.bottom + m);
			}
		}
		MarkVehicleLightPoolDirty(this);
	}
}

/**
 * Update the position of the vehicle, and update the viewport.
 */
void Vehicle::UpdatePositionAndViewport()
{
	if (this->type != VehicleType::Effect) this->UpdatePosition();
	this->UpdateViewport(true);
}

/**
 * Marks viewports dirty where the vehicle's image is.
 * @return true if at least one viewport has a dirty block
 */
bool Vehicle::MarkAllViewportsDirty() const
{
	DirtyPlaceScope place(VehicleDirtyPlace(this));
	return ::MarkAllViewportsDirty(this->coord.left, this->coord.top, this->coord.right, this->coord.bottom);
}

/**
 * Get position information of a vehicle when moving one pixel in the direction it is facing
 * @param v Vehicle to move
 * @return Position information after the move
 */
GetNewVehiclePosResult GetNewVehiclePos(const Vehicle *v)
{
	static constexpr DirectionIndexArray<Coord2D<int8_t>> delta_coord{{{
		{-1, -1}, // N
		{-1, 0}, // NE
		{-1, 1}, // E
		{0, 1}, // SE
		{1, 1}, // S
		{1, 0}, // SW
		{1, -1}, // W
		{0, -1}, // NW
	}}};

	const Coord2D<int8_t> &coord = delta_coord[v->GetMovingDirection()];
	int x = v->x_pos + coord.x;
	int y = v->y_pos + coord.y;

	GetNewVehiclePosResult gp;
	gp.x = x;
	gp.y = y;
	gp.old_tile = v->tile;
	gp.new_tile = TileVirtXY(x, y);
	return gp;
}

static const Direction _new_direction_table[] = {
	Direction::N,  Direction::NW, Direction::W,
	Direction::NE, Direction::SE, Direction::SW,
	Direction::E,  Direction::SE, Direction::S
};

Direction GetDirectionTowards(const Vehicle *v, int x, int y)
{
	int i = 0;

	if (y >= v->y_pos) {
		if (y != v->y_pos) i += 3;
		i += 3;
	}

	if (x >= v->x_pos) {
		if (x != v->x_pos) i++;
		i++;
	}

	Direction dir = v->GetMovingDirection();

	DirDiff dirdiff = DirDifference(_new_direction_table[i], dir);
	if (dirdiff == DirDiff::Same) return dir;
	return ChangeDir(dir, LimitDirDiff(dirdiff));
}

/**
 * Call the tile callback function for a vehicle entering a tile
 * @param v    Vehicle entering the tile
 * @param tile Tile entered
 * @param x    X position
 * @param y    Y position
 * @return Some meta-data over the to be entered tile.
 * @see VehicleEnterTileStates to see what the bits in the return value mean.
 */
VehicleEnterTileStates VehicleEnterTile(Vehicle *v, TileIndex tile, int x, int y)
{
	return _tile_type_procs[GetTileType(tile)]->vehicle_enter_tile_proc(v, tile, x, y);
}

/**
 * Find first unused unit number.
 * This does not mark the unit number as used.
 * @returns First unused unit number.
 */
UnitID FreeUnitIDGenerator::NextID() const
{
	for (auto it = std::begin(this->used_bitmap); it != std::end(this->used_bitmap); ++it) {
		BitmapStorage available = ~(*it);
		if (available == 0) continue;
		return static_cast<UnitID>(std::distance(std::begin(this->used_bitmap), it) * BITMAP_SIZE + FindFirstBit(available) + 1);
	}
	return static_cast<UnitID>(this->used_bitmap.size() * BITMAP_SIZE + 1);
}

/**
 * Use a unit number. If the unit number is not valid it is ignored.
 * @param index Unit number to use.
 * @returns Unit number used.
 */
UnitID FreeUnitIDGenerator::UseID(UnitID index)
{
	if (index == 0 || index == UINT16_MAX) return index;

	index--;

	size_t slot = index / BITMAP_SIZE;
	if (slot >= this->used_bitmap.size()) this->used_bitmap.resize(slot + 1);
	SetBit(this->used_bitmap[index / BITMAP_SIZE], index % BITMAP_SIZE);

	return index + 1;
}

/**
 * Release a unit number. If the unit number is not valid it is ignored.
 * @param index Unit number to release.
 */
void FreeUnitIDGenerator::ReleaseID(UnitID index)
{
	if (index == 0 || index == UINT16_MAX) return;

	index--;

	assert(index / BITMAP_SIZE < this->used_bitmap.size());
	ClrBit(this->used_bitmap[index / BITMAP_SIZE], index % BITMAP_SIZE);
}

/**
 * Get an unused unit number for a vehicle (if allowed).
 * @param type Type of vehicle
 * @return A unused unit number for the given type of vehicle if it is allowed to build one, else \c UINT16_MAX.
 */
UnitID GetFreeUnitNumber(VehicleType type)
{
	/* Check whether it is allowed to build another vehicle. */
	uint max_veh;
	switch (type) {
		case VehicleType::Train:    max_veh = _settings_game.vehicle.max_trains;   break;
		case VehicleType::Road:     max_veh = _settings_game.vehicle.max_roadveh;  break;
		case VehicleType::Ship:     max_veh = _settings_game.vehicle.max_ships;    break;
		case VehicleType::Aircraft: max_veh = _settings_game.vehicle.max_aircraft; break;
		default: NOT_REACHED();
	}

	const Company *c = Company::Get(_current_company);
	if (c->group_all[type].num_vehicle >= max_veh) return UINT16_MAX; // Currently already at the limit, no room to make a new one.

	return c->freeunits[type].NextID();
}


/**
 * Check whether we can build infrastructure for the given
 * vehicle type. This to disable building stations etc. when
 * you are not allowed/able to have the vehicle type yet.
 * @param type the vehicle type to check this for
 * @param subtype The vehicle's sub to to check this for.
 * @return true if there is any reason why you may build
 *         the infrastructure for the given vehicle type
 */
bool CanBuildVehicleInfrastructure(VehicleType type, RoadTramType subtype)
{
	assert(IsCompanyBuildableVehicleType(type));

	if (!Company::IsValidID(_local_company)) return false;

	UnitID max;
	switch (type) {
		case VehicleType::Train:
			if (!HasAnyRailTypesAvail(_local_company)) return false;
			max = _settings_game.vehicle.max_trains;
			break;
		case VehicleType::Road:
			if (!HasAnyRoadTypesAvail(_local_company, subtype)) return false;
			max = _settings_game.vehicle.max_roadveh;
			break;
		case VehicleType::Ship:     max = _settings_game.vehicle.max_ships; break;
		case VehicleType::Aircraft: max = _settings_game.vehicle.max_aircraft; break;
		default: NOT_REACHED();
	}

	/* We can build vehicle infrastructure when we may build the vehicle type */
	if (max > 0) {
		/* Can we actually build the vehicle type? */
		for (const Engine *e : Engine::IterateType(type)) {
			if (type == VehicleType::Road && GetRoadTramType(e->VehInfo<RoadVehicleInfo>().roadtype) != subtype) continue;
			if (e->company_avail.Test(_local_company)) return true;
		}
		return false;
	}

	/* We should be able to build infrastructure when we have the actual vehicle type */
	for (const Vehicle *v : Vehicle::Iterate()) {
		if (v->type == VehicleType::Road && GetRoadTramType(RoadVehicle::From(v)->roadtype) != subtype) continue;
		if (v->owner == _local_company && v->type == type) return true;
	}

	return false;
}


/**
 * Determines the #LiveryScheme for a vehicle.
 * @param engine_type Engine of the vehicle.
 * @param parent_engine_type Engine of the front vehicle, #EngineID::Invalid() if vehicle is at front itself.
 * @param v the vehicle, \c nullptr if in purchase list etc.
 * @return livery scheme to use.
 */
LiveryScheme GetEngineLiveryScheme(EngineID engine_type, EngineID parent_engine_type, const Vehicle *v)
{
	CargoType cargo_type = v == nullptr ? INVALID_CARGO : v->cargo_type;
	const Engine *e = Engine::Get(engine_type);
	switch (e->type) {
		default: NOT_REACHED();
		case VehicleType::Train:
			if (v != nullptr && parent_engine_type != EngineID::Invalid() && (UsesWagonOverride(v) || (v->IsArticulatedPart() && e->VehInfo<RailVehicleInfo>().railveh_type != RailVehicleType::Wagon))) {
				/* Wagonoverrides use the colour scheme of the front engine.
				 * Articulated parts use the colour scheme of the first part. (Not supported for articulated wagons) */
				engine_type = parent_engine_type;
				e = Engine::Get(engine_type);
				/* Note: Luckily cargo_type is not needed for engines */
			}

			if (!IsValidCargoType(cargo_type)) cargo_type = e->GetDefaultCargoType();
			if (!IsValidCargoType(cargo_type)) cargo_type = GetCargoTypeByLabel(CT_GOODS); // The vehicle does not carry anything, let's pick some freight cargo
			assert(IsValidCargoType(cargo_type));
			if (e->VehInfo<RailVehicleInfo>().railveh_type == RailVehicleType::Wagon) {
				if (!CargoSpec::Get(cargo_type)->is_freight) {
					if (parent_engine_type == EngineID::Invalid()) {
						return LiveryScheme::PassengerWagonSteam;
					} else {
						bool is_mu = EngInfo(parent_engine_type)->misc_flags.Test(EngineMiscFlag::RailIsMU);
						switch (RailVehInfo(parent_engine_type)->engclass) {
							default: NOT_REACHED();
							case EngineClass::Steam: return LiveryScheme::PassengerWagonSteam;
							case EngineClass::Diesel: return is_mu ? LiveryScheme::DMU : LiveryScheme::PassengerWagonDiesel;
							case EngineClass::Electric: return is_mu ? LiveryScheme::EMU : LiveryScheme::PassengerWagonElectric;
							case EngineClass::Monorail: return LiveryScheme::PassengerWagonMonorail;
							case EngineClass::Maglev: return LiveryScheme::PassengerWagonMaglev;
						}
					}
				} else {
					return LiveryScheme::FreightWagon;
				}
			} else {
				bool is_mu = e->info.misc_flags.Test(EngineMiscFlag::RailIsMU);

				switch (e->VehInfo<RailVehicleInfo>().engclass) {
					default: NOT_REACHED();
					case EngineClass::Steam: return LiveryScheme::Steam;
					case EngineClass::Diesel: return is_mu ? LiveryScheme::DMU : LiveryScheme::Diesel;
					case EngineClass::Electric: return is_mu ? LiveryScheme::EMU : LiveryScheme::Electric;
					case EngineClass::Monorail: return LiveryScheme::Monorail;
					case EngineClass::Maglev: return LiveryScheme::Maglev;
				}
			}

		case VehicleType::Road:
			/* Always use the livery of the front */
			if (v != nullptr && parent_engine_type != EngineID::Invalid()) {
				engine_type = parent_engine_type;
				e = Engine::Get(engine_type);
				cargo_type = v->First()->cargo_type;
			}
			if (!IsValidCargoType(cargo_type)) cargo_type = e->GetDefaultCargoType();
			if (!IsValidCargoType(cargo_type)) cargo_type = GetCargoTypeByLabel(CT_GOODS); // The vehicle does not carry anything, let's pick some freight cargo
			assert(IsValidCargoType(cargo_type));

			/* Important: Use Tram Flag of front part. Luckily engine_type refers to the front part here. */
			if (e->info.misc_flags.Test(EngineMiscFlag::RoadIsTram)) {
				/* Tram */
				return IsCargoInClass(cargo_type, CargoClass::Passengers) ? LiveryScheme::PassengerTram : LiveryScheme::FreightTram;
			} else {
				/* Bus or truck */
				return IsCargoInClass(cargo_type, CargoClass::Passengers) ? LiveryScheme::Bus : LiveryScheme::Truck;
			}

		case VehicleType::Ship:
			if (!IsValidCargoType(cargo_type)) cargo_type = e->GetDefaultCargoType();
			if (!IsValidCargoType(cargo_type)) cargo_type = GetCargoTypeByLabel(CT_GOODS); // The vehicle does not carry anything, let's pick some freight cargo
			assert(IsValidCargoType(cargo_type));
			return IsCargoInClass(cargo_type, CargoClass::Passengers) ? LiveryScheme::PassengerShip : LiveryScheme::FreightShip;

		case VehicleType::Aircraft:
			switch (e->VehInfo<AircraftVehicleInfo>().subtype) {
				case AIR_HELI: return LiveryScheme::Helicopter;
				case AIR_CTOL: return LiveryScheme::SmallPlane;
				case AIR_CTOL | AIR_FAST: return LiveryScheme::LargePlane;
				default: NOT_REACHED();
			}
	}
}

/**
 * Determines the livery for a vehicle.
 * @param engine_type EngineID of the vehicle
 * @param company Owner of the vehicle
 * @param parent_engine_type EngineID of the front vehicle. VehicleID::Invalid() if vehicle is at front itself.
 * @param v the vehicle. nullptr if in purchase list etc.
 * @param livery_setting The livery settings to use for acquiring the livery information.
 * @return livery to use
 */
const Livery *GetEngineLivery(EngineID engine_type, CompanyID company, EngineID parent_engine_type, const Vehicle *v, uint8_t livery_setting)
{
	const Company *c = Company::Get(company);
	LiveryScheme scheme = LiveryScheme::Default;

	if (livery_setting == LIT_ALL || (livery_setting == LIT_COMPANY && company == _local_company)) {
		if (v != nullptr) {
			const Group *g = Group::GetIfValid(v->First()->group_id);
			if (g != nullptr) {
				/* Traverse parents until we find a livery or reach the top */
				while (!g->livery.in_use.Any({Livery::Flag::Primary, Livery::Flag::Secondary}) && g->parent != GroupID::Invalid()) {
					g = Group::Get(g->parent);
				}
				if (g->livery.in_use.Any({Livery::Flag::Primary, Livery::Flag::Secondary})) return &g->livery;
			}
		}

		/* The default livery is always available for use, but its in_use flag determines
		 * whether any _other_ liveries are in use. */
		if (c->livery[LiveryScheme::Default].in_use.Any({Livery::Flag::Primary, Livery::Flag::Secondary})) {
			/* Determine the livery scheme to use */
			scheme = GetEngineLiveryScheme(engine_type, parent_engine_type, v);
		}
	}

	return &c->livery[scheme];
}


static PaletteID GetEngineColourMap(EngineID engine_type, CompanyID company, EngineID parent_engine_type, const Vehicle *v)
{
	PaletteID map = (v != nullptr) ? v->colourmap : PAL_NONE;

	/* Return cached value if any */
	if (map != PAL_NONE) return map;

	const Engine *e = Engine::Get(engine_type);

	/* Check if we should use the colour map callback */
	if (e->info.callback_mask.Test(VehicleCallbackMask::ColourRemap)) {
		uint16_t callback = GetVehicleCallback(CBID_VEHICLE_COLOUR_MAPPING, 0, 0, engine_type, v);
		/* Failure means "use the default two-colour" */
		if (callback != CALLBACK_FAILED) {
			static_assert(PAL_NONE == 0); // Returning 0x4000 (resp. 0xC000) coincidences with default value (PAL_NONE)
			map = GB(callback, 0, 14);
			/* If bit 14 is set, then the company colours are applied to the
			 * map else it's returned as-is. */
			if (!HasBit(callback, 14)) {
				/* Update cache */
				if (v != nullptr) const_cast<Vehicle *>(v)->colourmap = map;
				return map;
			}
		}
	}

	bool twocc = e->info.misc_flags.Test(EngineMiscFlag::Uses2CC);

	if (map == PAL_NONE) map = twocc ? (PaletteID)SPR_2CCMAP_BASE : (PaletteID)PALETTE_RECOLOUR_START;

	/* Spectator has news shown too, but has invalid company ID - as well as dedicated server */
	if (!Company::IsValidID(company)) return map;

	const Livery *livery = GetEngineLivery(engine_type, company, parent_engine_type, v, _settings_client.gui.liveries);

	map += livery->GetRecolourOffset(twocc);

	/* Update cache */
	if (v != nullptr) const_cast<Vehicle *>(v)->colourmap = map;
	return map;
}

/**
 * Get the colour map for an engine. This used for unbuilt engines in the user interface.
 * @param engine_type ID of engine
 * @param company ID of company
 * @return A ready-to-use palette modifier
 */
PaletteID GetEnginePalette(EngineID engine_type, CompanyID company)
{
	return GetEngineColourMap(engine_type, company, EngineID::Invalid(), nullptr);
}

/**
 * Get the colour map for a vehicle.
 * @param v Vehicle to get colour map for
 * @return A ready-to-use palette modifier
 */
PaletteID GetVehiclePalette(const Vehicle *v)
{
	if (v->IsGroundVehicle()) {
		return GetEngineColourMap(v->engine_type, v->owner, v->GetGroundVehicleCache()->first_engine, v);
	}

	return GetEngineColourMap(v->engine_type, v->owner, EngineID::Invalid(), v);
}

/**
 * Delete all implicit orders which were not reached.
 */
void Vehicle::DeleteUnreachedImplicitOrders()
{
	if (this->IsGroundVehicle()) {
		GroundVehicleFlags &gv_flags = this->GetGroundVehicleFlags();
		if (gv_flags.Test(GroundVehicleFlag::SuppressImplicitOrders)) {
			/* Do not delete orders, only skip them */
			gv_flags.Reset(GroundVehicleFlag::SuppressImplicitOrders);
			this->cur_implicit_order_index = this->cur_real_order_index;
			InvalidateVehicleOrder(this, 0);
			return;
		}
	}

	auto orders = this->Orders();
	VehicleOrderID cur = this->cur_implicit_order_index;
	while (cur != INVALID_VEH_ORDER_ID) {
		if (this->cur_implicit_order_index == this->cur_real_order_index) break;

		if (orders[cur].IsType(OT_IMPLICIT)) {
			DeleteOrder(this, this->cur_implicit_order_index);
			/* DeleteOrder does various magic with order_indices, so resync 'order' with 'cur_implicit_order_index' */
		} else {
			/* Skip non-implicit orders, e.g. service-orders */
			if (cur < this->orders->GetNext(cur)) {
				this->cur_implicit_order_index++;
			} else {
				/* Wrapped around. */
				this->cur_implicit_order_index = 0;
			}
			cur = this->orders->GetNext(cur);
		}
	}
}

/**
 * Prepare everything to begin the loading when arriving at a station.
 * @pre IsTileType(this->tile, TileType::Station) || this->type == VehicleType::Ship.
 */
void Vehicle::BeginLoading()
{
	assert(IsTileType(this->GetMovingFront()->tile, TileType::Station) || this->type == VehicleType::Ship);

	TimerGameTick::Ticks travel_time = TimerGameTick::counter - this->last_loading_tick;
	if (this->current_order.IsType(OT_GOTO_STATION) &&
			this->current_order.GetDestination() == this->last_station_visited) {
		this->DeleteUnreachedImplicitOrders();

		/* Now both order indices point to the destination station, and we can start loading */
		this->current_order.MakeLoading(true);
		UpdateVehicleTimetable(this, true);

		/* Furthermore add the Non Stop flag to mark that this station
		 * is the actual destination of the vehicle, which is (for example)
		 * necessary to be known for HandleTrainLoading to determine
		 * whether the train is lost or not; not marking a train lost
		 * that arrives at random stations is bad. */
		this->current_order.SetNonStopType({OrderNonStopFlag::NonStop, OrderNonStopFlag::GoVia});

	} else {
		/* We weren't scheduled to stop here. Insert an implicit order
		 * to show that we are stopping here.
		 * While only groundvehicles have implicit orders, e.g. aircraft might still enter
		 * the 'wrong' terminal when skipping orders etc. */
		Order *in_list = this->GetOrder(this->cur_implicit_order_index);
		if (this->IsGroundVehicle() &&
				(in_list == nullptr || !in_list->IsType(OT_IMPLICIT) ||
				in_list->GetDestination() != this->last_station_visited)) {
			bool suppress_implicit_orders = this->GetGroundVehicleFlags().Test(GroundVehicleFlag::SuppressImplicitOrders);
			/* Do not create consecutive duplicates of implicit orders */
			const Order *prev_order = this->cur_implicit_order_index > 0 ? this->GetOrder(this->cur_implicit_order_index - 1) : (this->GetNumOrders() > 1 ? this->GetLastOrder() : nullptr);
			if (prev_order == nullptr ||
					(!prev_order->IsType(OT_IMPLICIT) && !prev_order->IsType(OT_GOTO_STATION)) ||
					prev_order->GetDestination() != this->last_station_visited) {

				/* Prefer deleting implicit orders instead of inserting new ones,
				 * so test whether the right order follows later. In case of only
				 * implicit orders treat the last order in the list like an
				 * explicit one, except if the overall number of orders surpasses
				 * IMPLICIT_ORDER_ONLY_CAP. */
				int target_index = this->cur_implicit_order_index;
				bool found = false;
				while (target_index != this->cur_real_order_index || this->GetNumManualOrders() == 0) {
					const Order *order = this->GetOrder(target_index);
					if (order == nullptr) break; // No orders.
					if (order->IsType(OT_IMPLICIT) && order->GetDestination() == this->last_station_visited) {
						found = true;
						break;
					}
					target_index++;
					if (target_index >= this->orders->GetNumOrders()) {
						if (this->GetNumManualOrders() == 0 &&
								this->GetNumOrders() < IMPLICIT_ORDER_ONLY_CAP) {
							break;
						}
						target_index = 0;
					}
					if (target_index == this->cur_implicit_order_index) break; // Avoid infinite loop.
				}

				if (found) {
					if (suppress_implicit_orders) {
						/* Skip to the found order */
						this->cur_implicit_order_index = target_index;
						InvalidateVehicleOrder(this, 0);
					} else {
						/* Delete all implicit orders up to the station we just reached */
						const Order *order = this->GetOrder(this->cur_implicit_order_index);
						while (!order->IsType(OT_IMPLICIT) || order->GetDestination() != this->last_station_visited) {
							if (order->IsType(OT_IMPLICIT)) {
								DeleteOrder(this, this->cur_implicit_order_index);
							} else {
								/* Skip non-implicit orders, e.g. service-orders */
								++this->cur_implicit_order_index;
							}
							order = this->GetOrder(this->cur_implicit_order_index);

							/* Wrapped around. */
							if (order == nullptr) {
								this->cur_implicit_order_index = 0;
								order = this->GetOrder(this->cur_implicit_order_index);
							}
							assert(order != nullptr);
						}
					}
				} else if (!suppress_implicit_orders &&
						(this->orders == nullptr ? OrderList::CanAllocateItem() : this->orders->GetNumOrders() < MAX_VEH_ORDER_ID)) {
					/* Insert new implicit order */
					Order implicit_order{};
					implicit_order.MakeImplicit(this->last_station_visited);
					InsertOrder(this, std::move(implicit_order), this->cur_implicit_order_index);
					if (this->cur_implicit_order_index > 0) --this->cur_implicit_order_index;

					/* InsertOrder disabled creation of implicit orders for all vehicles with the same implicit order.
					 * Reenable it for this vehicle */
					this->GetGroundVehicleFlags().Reset(GroundVehicleFlag::SuppressImplicitOrders);
				}
			}
		}
		this->current_order.MakeLoading(false);
	}

	if (this->last_loading_station != StationID::Invalid() &&
			this->last_loading_station != this->last_station_visited &&
			(this->current_order.GetLoadType() != OrderLoadType::NoLoad ||
			this->current_order.GetUnloadType() != OrderUnloadType::NoUnload)) {
		IncreaseStats(Station::Get(this->last_loading_station), this, this->last_station_visited, travel_time);
	}

	PrepareUnload(this);

	SetWindowDirty(GetWindowClassForVehicleType(this->type), this->owner);
	SetWindowWidgetDirty(WindowClass::VehicleView, this->index, WID_VV_START_STOP);
	SetWindowDirty(WindowClass::VehicleDetails, this->index);
	SetWindowDirty(WindowClass::StationView, this->last_station_visited);

	Station::Get(this->last_station_visited)->MarkTilesDirty(true);
	this->cur_speed = 0;
	this->MarkDirty();
}

/**
 * Return all reserved cargo packets to the station and reset all packets
 * staged for transfer.
 * @param next ID of the next station the cargo wants to go to.
 * @param st the station where the reserved packets should go.
 */
void Vehicle::CancelReservation(StationID next, Station *st)
{
	for (Vehicle *v = this; v != nullptr; v = v->next) {
		VehicleCargoList &cargo = v->cargo;
		if (cargo.ActionCount(VehicleCargoList::MoveToAction::Load) > 0) {
			Debug(misc, 1, "cancelling cargo reservation");
			cargo.Return(UINT_MAX, &st->goods[v->cargo_type].GetOrCreateData().cargo, next, v->tile);
		}
		cargo.KeepAll();
	}
}

/**
 * Perform all actions when leaving a station.
 * @pre this->current_order.IsType(OT_LOADING)
 */
void Vehicle::LeaveStation()
{
	assert(this->current_order.IsType(OT_LOADING));

	delete this->cargo_payment;
	assert(this->cargo_payment == nullptr); // cleared by ~CargoPayment

	/* Only update the timetable if the vehicle was supposed to stop here. */
	if (this->current_order.GetNonStopType().Any()) UpdateVehicleTimetable(this, false);

	if (this->current_order.GetLoadType() != OrderLoadType::NoLoad ||
			this->current_order.GetUnloadType() != OrderUnloadType::NoUnload) {
		if (this->current_order.CanLeaveWithCargo(this->last_loading_station != StationID::Invalid())) {
			/* Refresh next hop stats to make sure we've done that at least once
			 * during the stop and that refit_cap == cargo_cap for each vehicle in
			 * the consist. */
			this->ResetRefitCaps();
			LinkRefresher::Run(this);

			/* if the vehicle could load here or could stop with cargo loaded set the last loading station */
			this->last_loading_station = this->last_station_visited;
			this->last_loading_tick = TimerGameTick::counter;
		} else {
			/* if the vehicle couldn't load and had to unload or transfer everything
			 * set the last loading station to invalid as it will leave empty. */
			this->last_loading_station = StationID::Invalid();
		}
	}

	this->current_order.MakeLeaveStation();
	Station *st = Station::Get(this->last_station_visited);
	this->CancelReservation(StationID::Invalid(), st);
	st->loading_vehicles.remove(this);

	HideFillingPercent(&this->fill_percent_te_id);
	trip_occupancy = CalcPercentVehicleFilled(this, nullptr);

	if (this->type == VehicleType::Train && !this->vehstatus.Test(VehState::Crashed)) {
		/* Trigger station animation (trains only) */
		TileIndex tile = this->GetMovingFront()->tile;
		if (IsTileType(tile, TileType::Station)) {
			TriggerStationRandomisation(st, tile, StationRandomTrigger::VehicleDeparts);
			TriggerStationAnimation(st, tile, StationAnimationTrigger::VehicleDeparts);
		}

		/* A decouple asked for by this order happened on arrival, in
		 * TrainLocoHandler(), the moment the train stood loading here --
		 * the engine does not sit through a load that belongs to the wagons
		 * it is leaving. Nothing about it is left for departure. */

		Train::From(this)->flags.Set(VehicleRailFlag::LeavingStation);
	}
	if (this->type == VehicleType::Road && !this->vehstatus.Test(VehState::Crashed)) {
		/* Trigger road stop animation */
		if (IsStationRoadStopTile(this->tile)) {
			TriggerRoadStopRandomisation(st, this->tile, StationRandomTrigger::VehicleDeparts);
			TriggerRoadStopAnimation(st, this->tile, StationAnimationTrigger::VehicleDeparts);
		}
	}


	this->MarkDirty();
}

/**
 * Reset all refit_cap in the consist to cargo_cap.
 */
void Vehicle::ResetRefitCaps()
{
	for (Vehicle *v = this; v != nullptr; v = v->Next()) v->refit_cap = v->cargo_cap;
}

/**
 * Release the vehicle's unit number.
 */
void Vehicle::ReleaseUnitNumber()
{
	Company::Get(this->owner)->freeunits[this->type].ReleaseID(this->unitnumber);
	this->unitnumber = 0;
}

/**
 * Handle the loading of the vehicle; when not it skips through dummy
 * orders and does nothing in all other cases.
 * @param mode is the non-first call for this vehicle in this tick?
 */
void Vehicle::HandleLoading(bool mode)
{
	switch (this->current_order.GetType()) {
		case OT_LOADING: {
			TimerGameTick::Ticks wait_time = std::max(this->current_order.GetTimetabledWait() - this->lateness_counter, 0);

			/* Not the first call for this tick, or still loading */
			if (mode || !this->vehicle_flags.Test(VehicleFlag::LoadingFinished) || this->current_order_time < wait_time) return;

			/* If this order wants to couple with a partner train before
			 * leaving, keep waiting (loaded and ready, but not departing)
			 * until one shows up right next to us. When it does, couple
			 * with it now, while both are still stopped here, then
			 * continue departing as a single (longer) consist. Applies
			 * both to a train sitting still on a "wait to couple" order
			 * and to one that actively travelled here on a "go to
			 * couple" order (see CheckReverseTrain() in train_cmd.cpp for
			 * the reversal-permission half of that). See
			 * FEATURE_DESIGN_COUPLING_TOW.md. */
			if (this->type == VehicleType::Train && (IsWaitingToBeCoupled(Train::From(this)) || this->current_order.ShouldGoToCouple())) {
				Train *t = Train::From(this);

				/* The flag on the loading state is only as good as the order
				 * it leaked out of. A collector that stops everywhere on the
				 * way -- non-stop off -- enters loading at stations its order
				 * never named, and standing there "waiting to couple" holds
				 * it for a partner that is never coming. The coupling half of
				 * loading applies only at the station the real order names;
				 * everywhere else this is an ordinary stop and the train
				 * simply moves on. (The rig caught a collector bound for a
				 * depot rake parked for good at the first station en route.) */
				bool couple_here = IsWaitingToBeCoupled(t);
				if (!couple_here) {
					const Order *real_order = this->GetOrder(this->cur_real_order_index);
					couple_here = real_order != nullptr && real_order->IsType(OT_GOTO_STATION) &&
							real_order->GetDestination().ToStationID() == this->last_station_visited;
				}

				if (couple_here) {
					if (GetTrainCouplePartner(t) == nullptr) return;
					/* Commands check ownership against whichever company is current,
					 * which during a vehicle tick is whatever ran last rather than
					 * this train's owner -- back it up as the tick loop does
					 * elsewhere, or the coupling fails its first check and silently
					 * does nothing. */
					AutoRestoreBackup cur_company(_current_company, t->owner);
					if (CmdCoupleTrains(DoCommandFlag::Execute, t->index).Failed()) return;
				}
			}

			/* A road vehicle whose order here is to board a train does not
			 * leave by road at all. Loaded and ready, it stands at its stop
			 * until a train it can ride is standing at the platform, and then
			 * it goes onto the wagon instead of onto the road (TryBoardTrain(),
			 * which settles this stop itself). Only at the station the real
			 * order names -- the same guard as the coupling above, for the same
			 * reason: with non-stop off the flag rides along into every stop on
			 * the way. See road_on_rail.h. */
			/* A ship or an aircraft stays while road vehicles are getting off
			 * and on: unload, a pause, load (VesselHoldsForRoadVehicles()). */
			if ((this->type == VehicleType::Ship || this->type == VehicleType::Aircraft) && VesselHoldsForRoadVehicles(this)) return;

			if (this->type == VehicleType::Road && this->current_order.ShouldBoardAtStation()) {
				const Order *real_order = this->GetOrder(this->cur_real_order_index);
				if (real_order != nullptr && real_order->IsType(OT_GOTO_STATION) &&
						real_order->GetDestination().ToStationID() == this->last_station_visited) {
					/* Asked every tick, not now and then: a train with nothing to
					 * load stands at a platform for a couple of ticks and is gone,
					 * and a look every sixteen ticks missed it every time. */
					TryBoardTrain(RoadVehicle::From(this));
					return;
				}
			}

			/* Reverse out of this station rather than carrying on the way we
			 * are facing, if the order asks for it. Setting the flag rather
			 * than turning the train here lets the ordinary reversal path do
			 * it on the next tick, exactly as it does for the reverse button
			 * and for reaching a dead end -- and that path is the one that
			 * keeps the consist self-consistent.
			 *
			 * This combines with coupling on purpose: a train that has just
			 * collected wagons here very often wants to go back the way it
			 * came. Decoupling is the exception -- there the train already
			 * leaves the right way by itself, so the choice is not offered.
			 * See FEATURE_DESIGN_COUPLING_TOW.md. */
			if (this->type == VehicleType::Train && this->current_order.ShouldReverseOutOfStation() &&
					!this->current_order.ShouldDecoupleOnDeparture()) {
				Train::From(this)->flags.Set(VehicleRailFlag::Reversing);
			}

			/* Engine first, then the shortest way. The first half is settled
			 * here: if what is about to lead out cannot lead -- the train
			 * came in pushing -- it is turned round the same way reversing out
			 * is, by the flag, so the ordinary reversal path does the work
			 * next tick. The second half is a question for the pathfinder at
			 * the order advance that follows; the flag on the train is the
			 * permission to answer it with "the other way", which is only ever
			 * taken up by a train that can lead from both ends. */
			if (this->type == VehicleType::Train && this->current_order.ShouldDepartAutomatically() &&
					!this->current_order.ShouldDecoupleOnDeparture()) {
				Train *t = Train::From(this);
				t->flags.Set(VehicleRailFlag::AutomaticDeparture);
				if (!t->GetMovingFront()->CanLeadTrain()) t->flags.Set(VehicleRailFlag::Reversing);
				extern bool _show_train_orientation;
				if (_show_train_orientation) {
					IConsolePrint(CC_INFO, "Vlak {}: odjezd automaticky - masinka {} v cele, oba konce vedou {}", t->unitnumber,
							t->GetMovingFront()->CanLeadTrain() ? "uz je" : "nebyla, otacim", t->Last()->CanLeadTrain() ? "ano" : "ne");
				}
			}

			extern bool _show_train_orientation;
			if (_show_train_orientation && this->type == VehicleType::Train &&
					(this->current_order.ShouldGoToCouple() || Train::From(this)->couple_target != VehicleID::Invalid())) {
				IConsolePrint(CC_WARNING, "Vlak {}: odjizdi z nakladky bez spojeni - spojit {}, cil {}",
						this->unitnumber, this->current_order.ShouldGoToCouple() ? "ano" : "ne",
						Train::From(this)->couple_target == VehicleID::Invalid() ? -1 : (int)Train::From(this)->couple_target.base());
			}

			this->PlayLeaveStationSound();

			this->LeaveStation();

			/* Only advance to next order if we just loaded at the current one */
			const Order *order = this->GetOrder(this->cur_implicit_order_index);
			if (order == nullptr ||
					(!order->IsType(OT_IMPLICIT) && !order->IsType(OT_GOTO_STATION)) ||
					order->GetDestination() != this->last_station_visited) {
				return;
			}
			break;
		}

		case OT_DUMMY: break;

		default: return;
	}

	this->IncrementImplicitOrderIndex();
}

/**
 * Check if the current vehicle has a full load order.
 * @return true Iff this vehicle has a full load order.
 */
bool Vehicle::HasFullLoadOrder() const
{
	return std::ranges::any_of(this->Orders(), [](const Order &o) {
		return o.IsType(OT_GOTO_STATION) && o.IsFullLoadOrder();
	});
}

/**
 * Check if the current vehicle has a conditional order.
 * @return true Iff this vehicle has a conditional order.
 */
bool Vehicle::HasConditionalOrder() const
{
	return std::ranges::any_of(this->Orders(), [](const Order &o) { return o.IsType(OT_CONDITIONAL); });
}

/**
 * Check if the current vehicle has an unbunching order.
 * @return true Iff this vehicle has an unbunching order.
 */
bool Vehicle::HasUnbunchingOrder() const
{
	return std::ranges::any_of(this->Orders(), [](const Order &o) {
		return o.IsType(OT_GOTO_DEPOT) && o.GetDepotActionType().Test(OrderDepotActionFlag::Unbunch);
	});
}

/**
 * Check if the previous order is a depot unbunching order.
 * @param v The vehicle to consider.
 * @return \c true iff the previous order is a depot order with the unbunch flag.
 */
static bool PreviousOrderIsUnbunching(const Vehicle *v)
{
	/* If we are headed for the first order, we must wrap around back to the last order. */
	bool is_first_order = (v->GetOrder(v->cur_implicit_order_index) == v->GetFirstOrder());
	const Order *previous_order = (is_first_order) ? v->GetLastOrder() : v->GetOrder(v->cur_implicit_order_index - 1);

	if (previous_order == nullptr || !previous_order->IsType(OT_GOTO_DEPOT)) return false;
	return previous_order->GetDepotActionType().Test(OrderDepotActionFlag::Unbunch);
}

/**
 * Leave an unbunching depot and calculate the next departure time for shared order vehicles.
 */
void Vehicle::LeaveUnbunchingDepot()
{
	/* Don't do anything if this is not our unbunching order. */
	if (!PreviousOrderIsUnbunching(this)) return;

	/* Set the start point for this round trip time. */
	this->depot_unbunching_last_departure = TimerGameTick::counter;

	/* Tell the timetable we are now "on time." */
	this->lateness_counter = 0;
	SetWindowDirty(WindowClass::VehicleTimetable, this->index);

	/* Find the average travel time of vehicles that we share orders with. */
	int num_vehicles = 0;
	TimerGameTick::Ticks total_travel_time = 0;

	Vehicle *u = this->FirstShared();
	for (; u != nullptr; u = u->NextShared()) {
		/* Ignore vehicles that are manually stopped or crashed. */
		if (u->vehstatus.Any({VehState::Stopped, VehState::Crashed})) continue;

		num_vehicles++;
		total_travel_time += u->round_trip_time;
	}

	/* Make sure we cannot divide by 0. */
	num_vehicles = std::max(num_vehicles, 1);

	/* Calculate the separation by finding the average travel time, then calculating equal separation (minimum 1 tick) between vehicles. */
	TimerGameTick::Ticks separation = std::max((total_travel_time / num_vehicles / num_vehicles), 1);
	TimerGameTick::TickCounter next_departure = TimerGameTick::counter + separation;

	/* Set the departure time of all vehicles that we share orders with. */
	u = this->FirstShared();
	for (; u != nullptr; u = u->NextShared()) {
		/* Ignore vehicles that are manually stopped or crashed. */
		if (u->vehstatus.Any({VehState::Stopped, VehState::Crashed})) continue;

		u->depot_unbunching_next_departure = next_departure;
		InvalidateWindowData(WindowClass::VehicleView, u->index);
	}
}

/**
 * Check whether a vehicle inside a depot is waiting for unbunching.
 * @return True if the vehicle must continue waiting, or false if it may try to leave the depot.
 */
bool Vehicle::IsWaitingForUnbunching() const
{
	assert(this->IsInDepot());

	/* Don't bother if there are no vehicles sharing orders. */
	if (!this->IsOrderListShared()) return false;

	/* Don't do anything if there aren't enough orders. */
	if (this->GetNumOrders() <= 1) return false;

	/* Don't do anything if this is not our unbunching order. */
	if (!PreviousOrderIsUnbunching(this)) return false;

	return (this->depot_unbunching_next_departure > TimerGameTick::counter);
};

/**
 * Send this vehicle to the depot using the given command(s).
 * @param flags   the command flags (like execute and such).
 * @param command the command to execute.
 * @return the cost of the depot action.
 */
CommandCost Vehicle::SendToDepot(DoCommandFlags flags, DepotCommandFlags command)
{
	CommandCost ret = CheckOwnership(this->owner);
	if (ret.Failed()) return ret;

	if (this->vehstatus.Test(VehState::Crashed)) return CMD_ERROR;
	if (this->IsStoppedInDepot()) return CMD_ERROR;

	/* No matter why we're headed to the depot, unbunching data is no longer valid. */
	if (flags.Test(DoCommandFlag::Execute)) this->ResetDepotUnbunching();

	if (this->current_order.IsType(OT_GOTO_DEPOT)) {
		bool halt_in_depot = this->current_order.GetDepotActionType().Test(OrderDepotActionFlag::Halt);
		if (command.Test(DepotCommandFlag::Service) == halt_in_depot) {
			/* We called with a different DEPOT_SERVICE setting.
			 * Now we change the setting to apply the new one and let the vehicle head for the same depot.
			 * Note: the if is (true for requesting service == true for ordered to stop in depot)          */
			if (flags.Test(DoCommandFlag::Execute)) {
				this->current_order.SetDepotOrderType({});
				this->current_order.SetDepotActionType(halt_in_depot ? OrderDepotActionFlags{} : OrderDepotActionFlag::Halt);
				InvalidateWindowData(WindowClass::VehicleView, this->index);
			}
			return CommandCost();
		}

		if (command.Test(DepotCommandFlag::DontCancel)) return CMD_ERROR; // Requested no cancellation of depot orders
		if (flags.Test(DoCommandFlag::Execute)) {
			/* If the orders to 'goto depot' are in the orders list (forced servicing),
			 * then skip to the next order; effectively cancelling this forced service */
			if (this->current_order.GetDepotOrderType().Test(OrderDepotTypeFlag::PartOfOrders)) this->IncrementRealOrderIndex();

			if (this->IsGroundVehicle()) {
				this->GetGroundVehicleFlags().Set(GroundVehicleFlag::SuppressImplicitOrders);
			}

			this->current_order.MakeDummy();
			/* The other way the button is pressed: calling the trip off
			 * again. MakeDummy() clears the order's flag word, but the
			 * coupling switches are fields of their own and survive it --
			 * a dummy order that says "go and couple" then reads as a live
			 * coupling errand and can hold the train where it stands. */
			if (this->type == VehicleType::Train) ReleaseCoupleErrand(Train::From(this));
			InvalidateWindowData(WindowClass::VehicleView, this->index);
		}
		return CommandCost();
	}

	ClosestDepot closest_depot = this->FindClosestDepot();
	static constexpr VehicleTypeIndexArray<const StringID> no_depot = {STR_ERROR_UNABLE_TO_FIND_ROUTE_TO, STR_ERROR_UNABLE_TO_FIND_LOCAL_DEPOT, STR_ERROR_UNABLE_TO_FIND_LOCAL_DEPOT, STR_ERROR_UNABLE_TO_FIND_LOCAL_HANGAR};
	if (!closest_depot.found) return CommandCost(no_depot[this->type]);

	if (flags.Test(DoCommandFlag::Execute)) {
		if (this->current_order.IsType(OT_LOADING)) this->LeaveStation();

		if (this->IsGroundVehicle() && this->GetNumManualOrders() > 0) {
			this->GetGroundVehicleFlags().Set(GroundVehicleFlag::SuppressImplicitOrders);
		}

		this->SetDestTile(closest_depot.location);
		this->current_order.MakeGoToDepot(closest_depot.destination.ToDepotID(), {});
		/* Being sent to a depot by hand calls off a coupling errand, exactly as
		 * skipping past the coupling order does -- the player has said where
		 * the train is to go, and it is not to the wagons.
		 *
		 * After the order is written, not before, because writing it does not
		 * clean it: MakeGoToDepot() sets only its own fields, and the coupling
		 * switches are fields of their own, so they come through onto the new
		 * order. And a depot order that says "go and couple" is a real thing --
		 * collecting stored wagons out of a shed -- so the collecting hold
		 * honours it and the train stands waiting for wagons its new order
		 * never asked for. That, and the claim left behind, are two separate
		 * ways the same freeze happened. See ReleaseCoupleErrand(). */
		if (this->type == VehicleType::Train) ReleaseCoupleErrand(Train::From(this));
		if (!command.Test(DepotCommandFlag::Service)) this->current_order.SetDepotActionType(OrderDepotActionFlag::Halt);
		InvalidateWindowData(WindowClass::VehicleView, this->index);

		/* If there is no depot in front and the train is not already reversing, reverse automatically (trains only) */
		if (this->type == VehicleType::Train && (closest_depot.reverse ^ Train::From(this)->flags.Test(VehicleRailFlag::Reversing))) {
			Command<Commands::ReverseTrainDirection>::Do(DoCommandFlag::Execute, this->index, false);
		}

		if (this->type == VehicleType::Aircraft) {
			Aircraft *a = Aircraft::From(this);
			if (a->state == FLYING && a->targetairport != closest_depot.destination) {
				/* The aircraft is now heading for a different hangar than the next in the orders */
				AircraftNextAirportPos_and_Order(a);
			}
		}
	}

	return CommandCost();

}

/**
 * Update the cached visual effect.
 * @param allow_power_change true if the wagon-is-powered-state may change.
 */
void Vehicle::UpdateVisualEffect(bool allow_power_change)
{
	bool powered_before = HasBit(this->vcache.cached_vis_effect, VE_DISABLE_WAGON_POWER);
	const Engine *e = this->GetEngine();

	/* Evaluate properties */
	uint8_t visual_effect;
	switch (e->type) {
		case VehicleType::Train: visual_effect = e->VehInfo<RailVehicleInfo>().visual_effect; break;
		case VehicleType::Road:  visual_effect = e->VehInfo<RoadVehicleInfo>().visual_effect; break;
		case VehicleType::Ship:  visual_effect = e->VehInfo<ShipVehicleInfo>().visual_effect; break;
		default:        visual_effect = 1 << VE_DISABLE_EFFECT;  break;
	}

	/* Check powered wagon / visual effect callback */
	if (e->info.callback_mask.Test(VehicleCallbackMask::VisualEffect)) {
		uint16_t callback = GetVehicleCallback(CBID_VEHICLE_VISUAL_EFFECT, 0, 0, this->engine_type, this);

		if (callback != CALLBACK_FAILED) {
			if (callback >= 0x100 && e->GetGRF()->grf_version >= 8) ErrorUnknownCallbackResult(e->GetGRFID(), CBID_VEHICLE_VISUAL_EFFECT, callback);

			callback = GB(callback, 0, 8);
			/* Avoid accidentally setting 'visual_effect' to the default value
			 * Since bit 6 (disable effects) is set anyways, we can safely erase some bits. */
			if (callback == VE_DEFAULT) {
				assert(HasBit(callback, VE_DISABLE_EFFECT));
				SB(callback, VE_TYPE_START, VE_TYPE_COUNT, 0);
			}
			visual_effect = callback;
		}
	}

	/* Apply default values */
	if (visual_effect == VE_DEFAULT ||
			(!HasBit(visual_effect, VE_DISABLE_EFFECT) && GB(visual_effect, VE_TYPE_START, VE_TYPE_COUNT) == VE_TYPE_DEFAULT)) {
		/* Only train engines have default effects.
		 * Note: This is independent of whether the engine is a front engine or articulated part or whatever. */
		if (e->type != VehicleType::Train || e->VehInfo<RailVehicleInfo>().railveh_type == RailVehicleType::Wagon || !IsInsideMM(e->VehInfo<RailVehicleInfo>().engclass, EngineClass::Steam, EngineClass::Monorail)) {
			if (visual_effect == VE_DEFAULT) {
				visual_effect = 1 << VE_DISABLE_EFFECT;
			} else {
				SetBit(visual_effect, VE_DISABLE_EFFECT);
			}
		} else {
			if (visual_effect == VE_DEFAULT) {
				/* Also set the offset */
				visual_effect = (VE_OFFSET_CENTRE - (e->VehInfo<RailVehicleInfo>().engclass == EngineClass::Steam ? 4 : 0)) << VE_OFFSET_START;
			}
			SB(visual_effect, VE_TYPE_START, VE_TYPE_COUNT, to_underlying(e->VehInfo<RailVehicleInfo>().engclass) - to_underlying(EngineClass::Steam) + VE_TYPE_STEAM);
		}
	}

	this->vcache.cached_vis_effect = visual_effect;

	if (!allow_power_change && powered_before != HasBit(this->vcache.cached_vis_effect, VE_DISABLE_WAGON_POWER)) {
		ToggleBit(this->vcache.cached_vis_effect, VE_DISABLE_WAGON_POWER);
		ShowNewGrfVehicleError(this->engine_type, STR_NEWGRF_BROKEN, STR_NEWGRF_BROKEN_POWERED_WAGON, GRFBug::VehPoweredWagon, false);
	}
}

/** Vehicle smoke effect position offsets. */
static constexpr DirectionIndexArray<int8_t> _vehicle_smoke_pos{
	1, 1, 1, 0, -1, -1, -1, 0
};

/**
 * Call CBID_VEHICLE_SPAWN_VISUAL_EFFECT and spawn requested effects.
 * @param v Vehicle to create effects for.
 */
static void SpawnAdvancedVisualEffect(const Vehicle *v)
{
	std::array<int32_t, 4> regs100;
	uint16_t callback = GetVehicleCallback(CBID_VEHICLE_SPAWN_VISUAL_EFFECT, 0, Random(), v->engine_type, v, regs100);
	if (callback == CALLBACK_FAILED) return;

	uint count = GB(callback, 0, 2);
	assert(count <= std::size(regs100));
	bool auto_center = HasBit(callback, 13);
	bool auto_rotate = !HasBit(callback, 14);

	int8_t l_center = 0;
	if (auto_center) {
		/* For road vehicles: Compute offset from vehicle position to vehicle center */
		if (v->type == VehicleType::Road) l_center = -(int)(VEHICLE_LENGTH - RoadVehicle::From(v)->gcache.cached_veh_length) / 2;
	} else {
		/* For trains: Compute offset from vehicle position to sprite position */
		if (v->type == VehicleType::Train) l_center = (VEHICLE_LENGTH - Train::From(v)->gcache.cached_veh_length) / 2;
	}

	Direction l_dir = v->direction;
	if (v->type == VehicleType::Train && Train::From(v)->flags.Test(VehicleRailFlag::Flipped)) l_dir = ReverseDir(l_dir);
	Direction t_dir = ChangeDir(l_dir, DirDiff::Right90);

	int8_t x_center = _vehicle_smoke_pos[l_dir] * l_center;
	int8_t y_center = _vehicle_smoke_pos[t_dir] * l_center;

	for (uint i = 0; i < count; i++) {
		int32_t reg = regs100[i];
		uint type = GB(reg,  0, 8);
		int8_t x    = GB(reg,  8, 8);
		int8_t y    = GB(reg, 16, 8);
		int8_t z    = GB(reg, 24, 8);

		if (auto_rotate) {
			int8_t l = x;
			int8_t t = y;
			x = _vehicle_smoke_pos[l_dir] * l + _vehicle_smoke_pos[t_dir] * t;
			y = _vehicle_smoke_pos[t_dir] * l - _vehicle_smoke_pos[l_dir] * t;
		}

		if (type >= 0xF0) {
			switch (type) {
				case 0xF1: CreateEffectVehicleRel(v, x_center + x, y_center + y, z, EV_STEAM_SMOKE); break;
				case 0xF2: CreateEffectVehicleRel(v, x_center + x, y_center + y, z, EV_DIESEL_SMOKE); break;
				case 0xF3: CreateEffectVehicleRel(v, x_center + x, y_center + y, z, EV_ELECTRIC_SPARK); break;
				case 0xFA: CreateEffectVehicleRel(v, x_center + x, y_center + y, z, EV_BREAKDOWN_SMOKE_AIRCRAFT); break;
				default: break;
			}
		}
	}
}

/**
 * Test if a bridge is above a vehicle.
 * @param v Vehicle to test.
 * @return true iff a bridge is above the vehicle.
 */
static bool IsBridgeAboveVehicle(const Vehicle *v)
{
	if (IsBridgeTile(v->tile)) {
		/* If the vehicle is 'on' a bridge tile, check the real position of the vehicle. If it's different then the
		 * vehicle is on the middle of the bridge, which cannot have a bridge above. */
		TileIndex tile = TileVirtXY(v->x_pos, v->y_pos);
		if (tile != v->tile) return false;
	}
	return IsBridgeAbove(v->tile);
}


/** Models for spawning visual effects. */
enum class VisualEffectSpawnModel : uint8_t {
	None = 0, ///< No visual effect
	Steam, ///< Steam model
	Diesel, ///< Diesel model
	Electric, ///< Electric model

	End, ///< End marker.
};

/**
 * Draw visual effects (smoke and/or sparks) for a vehicle chain.
 * @pre this->IsPrimaryVehicle()
 */
void Vehicle::ShowVisualEffect() const
{
	assert(this->IsPrimaryVehicle());
	bool sound = false;

	/* Do not show any smoke when:
	 * - vehicle smoke is disabled by the player
	 * - the vehicle is slowing down or stopped (by the player)
	 * - the vehicle is moving very slowly
	 */
	if (_settings_game.vehicle.smoke_amount == 0 ||
			this->vehstatus.Any({VehState::TrainSlowing, VehState::Stopped}) ||
			this->cur_speed < 2) {
		return;
	}

	/* Use the speed as limited by underground and orders. */
	uint max_speed = this->GetCurrentMaxSpeed();

	if (this->type == VehicleType::Train) {
		const Train *t = Train::From(this);
		const Train *moving_front = t->GetMovingFront();
		/* For trains, do not show any smoke when:
		 * - the train is reversing
		 * - is entering a station with an order to stop there and its speed is equal to maximum station entering speed
		 */
		if (t->flags.Test(VehicleRailFlag::Reversing) ||
				(IsRailStationTile(moving_front->tile) && t->IsFrontEngine() && t->current_order.ShouldStopAtStation(t, GetStationIndex(moving_front->tile)) &&
				t->cur_speed >= max_speed)) {
			return;
		}
	}

	const Vehicle *v = this;

	do {
		bool advanced = HasBit(v->vcache.cached_vis_effect, VE_ADVANCED_EFFECT);
		int effect_offset = GB(v->vcache.cached_vis_effect, VE_OFFSET_START, VE_OFFSET_COUNT) - VE_OFFSET_CENTRE;
		VisualEffectSpawnModel effect_model = VisualEffectSpawnModel::None;
		if (advanced) {
			effect_offset = VE_OFFSET_CENTRE;
			effect_model = static_cast<VisualEffectSpawnModel>(GB(v->vcache.cached_vis_effect, 0, VE_ADVANCED_EFFECT));
			if (effect_model >= VisualEffectSpawnModel::End) effect_model = VisualEffectSpawnModel::None; // unknown spawning model
		} else {
			effect_model = static_cast<VisualEffectSpawnModel>(GB(v->vcache.cached_vis_effect, VE_TYPE_START, VE_TYPE_COUNT));
			assert(to_underlying(effect_model) != to_underlying(VE_TYPE_DEFAULT)); // should have been resolved by UpdateVisualEffect
			static_assert(to_underlying(VisualEffectSpawnModel::Steam) == to_underlying(VE_TYPE_STEAM));
			static_assert(to_underlying(VisualEffectSpawnModel::Diesel) == to_underlying(VE_TYPE_DIESEL));
			static_assert(to_underlying(VisualEffectSpawnModel::Electric) == to_underlying(VE_TYPE_ELECTRIC));
		}

		/* Show no smoke when:
		 * - Smoke has been disabled for this vehicle
		 * - The vehicle is not visible
		 * - The vehicle is under a bridge
		 * - The vehicle is on a depot tile
		 * - The vehicle is on a tunnel tile
		 * - The vehicle is a train engine that is currently unpowered */
		if (effect_model == VisualEffectSpawnModel::None ||
				v->vehstatus.Test(VehState::Hidden) ||
				IsBridgeAboveVehicle(v) ||
				IsDepotTile(v->tile) ||
				IsTunnelTile(v->tile) ||
				(v->type == VehicleType::Train &&
				!HasPowerOnRail(Train::From(v)->railtypes, GetTileRailType(v->tile)))) {
			continue;
		}

		EffectVehicleType evt = EV_END;
		switch (effect_model) {
			case VisualEffectSpawnModel::Steam:
				/* Steam smoke - amount is gradually falling until vehicle reaches its maximum speed, after that it's normal.
				 * Details: while vehicle's current speed is gradually increasing, steam plumes' density decreases by one third each
				 * third of its maximum speed spectrum. Steam emission finally normalises at very close to vehicle's maximum speed.
				 * REGULATION:
				 * - instead of 1, 4 / 2^smoke_amount (max. 2) is used to provide sufficient regulation to steam puffs' amount. */
				if (GB(v->tick_counter, 0, ((4 >> _settings_game.vehicle.smoke_amount) + ((this->cur_speed * 3) / max_speed))) == 0) {
					evt = EV_STEAM_SMOKE;
				}
				break;

			case VisualEffectSpawnModel::Diesel: {
				/* Diesel smoke - thicker when vehicle is starting, gradually subsiding till it reaches its maximum speed
				 * when smoke emission stops.
				 * Details: Vehicle's (max.) speed spectrum is divided into 32 parts. When max. speed is reached, chance for smoke
				 * emission erodes by 32 (1/4). For trains, power and weight come in handy too to either increase smoke emission in
				 * 6 steps (1000HP each) if the power is low or decrease smoke emission in 6 steps (512 tonnes each) if the train
				 * isn't overweight. Power and weight contributions are expressed in a way that neither extreme power, nor
				 * extreme weight can ruin the balance (e.g. FreightWagonMultiplier) in the formula. When the vehicle reaches
				 * maximum speed no diesel_smoke is emitted.
				 * REGULATION:
				 * - up to which speed a diesel vehicle is emitting smoke (with reduced/small setting only until 1/2 of max_speed),
				 * - in Chance16 - the last value is 512 / 2^smoke_amount (max. smoke when 128 = smoke_amount of 2). */
				int power_weight_effect = 0;
				if (v->type == VehicleType::Train) {
					power_weight_effect = (32 >> (Train::From(this)->gcache.cached_power >> 10)) - (32 >> (Train::From(this)->gcache.cached_weight >> 9));
				}
				if (this->cur_speed < (max_speed >> (2 >> _settings_game.vehicle.smoke_amount)) &&
						Chance16((64 - ((this->cur_speed << 5) / max_speed) + power_weight_effect), (512 >> _settings_game.vehicle.smoke_amount))) {
					evt = EV_DIESEL_SMOKE;
				}
				break;
			}

			case VisualEffectSpawnModel::Electric:
				/* Electric train's spark - more often occurs when train is departing (more load)
				 * Details: Electric locomotives are usually at least twice as powerful as their diesel counterparts, so spark
				 * emissions are kept simple. Only when starting, creating huge force are sparks more likely to happen, but when
				 * reaching its max. speed, quarter by quarter of it, chance decreases until the usual 2,22% at train's top speed.
				 * REGULATION:
				 * - in Chance16 the last value is 360 / 2^smoke_amount (max. sparks when 90 = smoke_amount of 2). */
				if (GB(v->tick_counter, 0, 2) == 0 &&
						Chance16((6 - ((this->cur_speed << 2) / max_speed)), (360 >> _settings_game.vehicle.smoke_amount))) {
					evt = EV_ELECTRIC_SPARK;
				}
				break;

			default:
				NOT_REACHED();
		}

		if (evt != EV_END && advanced) {
			sound = true;
			SpawnAdvancedVisualEffect(v);
		} else if (evt != EV_END) {
			sound = true;

			/* The effect offset is relative to a point 4 units behind the vehicle's
			 * front (which is the center of an 8/8 vehicle). Shorter vehicles need a
			 * correction factor. */
			if (v->type == VehicleType::Train) effect_offset += (VEHICLE_LENGTH - Train::From(v)->gcache.cached_veh_length) / 2;

			int x = _vehicle_smoke_pos[v->direction] * effect_offset;
			int y = _vehicle_smoke_pos[ChangeDir(v->direction, DirDiff::Right90)] * effect_offset;

			if (v->type == VehicleType::Train && Train::From(v)->flags.Test(VehicleRailFlag::Flipped)) {
				x = -x;
				y = -y;
			}

			CreateEffectVehicleRel(v, x, y, 10, evt);
		}
	} while ((v = v->Next()) != nullptr);

	if (sound) PlayVehicleSound(this, VSE_VISUAL_EFFECT);
}

/**
 * Set the next vehicle of this vehicle.
 * @param next the next vehicle. nullptr removes the next vehicle.
 */
void Vehicle::SetNext(Vehicle *next)
{
	assert(this != next);

	if (this->next != nullptr) {
		/* We had an old next vehicle. Update the first and previous pointers */
		for (Vehicle *v = this->next; v != nullptr; v = v->Next()) {
			v->first = this->next;
		}
		this->next->previous = nullptr;
	}

	this->next = next;

	if (this->next != nullptr) {
		/* A new next vehicle. Update the first and previous pointers */
		if (this->next->previous != nullptr) this->next->previous->next = nullptr;
		this->next->previous = this;
		for (Vehicle *v = this->next; v != nullptr; v = v->Next()) {
			v->first = this->first;
		}
	}

	/* Update last vehicle of the entire chain. */
	Vehicle *new_last = this;
	while (new_last->Next() != nullptr) new_last = new_last->Next();
	for (Vehicle *v = this->first; v!= nullptr; v = v->Next()) {
		v->last = new_last;
	}
}

/**
 * Adds this vehicle to a shared vehicle chain.
 * @param shared_chain a vehicle of the chain with shared vehicles.
 * @pre !this->IsOrderListShared()
 */
void Vehicle::AddToShared(Vehicle *shared_chain)
{
	assert(this->previous_shared == nullptr && this->next_shared == nullptr);

	if (shared_chain->orders == nullptr) {
		assert(shared_chain->previous_shared == nullptr);
		assert(shared_chain->next_shared == nullptr);
		this->orders = shared_chain->orders = OrderList::Create(shared_chain);
	}

	this->next_shared     = shared_chain->next_shared;
	this->previous_shared = shared_chain;

	shared_chain->next_shared = this;

	if (this->next_shared != nullptr) this->next_shared->previous_shared = this;

	shared_chain->orders->AddVehicle(this);
}

/**
 * Removes the vehicle from the shared order list.
 */
void Vehicle::RemoveFromShared()
{
	/* Remember if we were first and the old window number before RemoveVehicle()
	 * as this changes first if needed. */
	bool were_first = (this->FirstShared() == this);
	VehicleListIdentifier vli(VehicleListType::VehicleSharedOrders, this->type, this->owner, this->FirstShared()->index);

	this->orders->RemoveVehicle(this);

	if (!were_first) {
		/* We are not the first shared one, so only relink our previous one. */
		this->previous_shared->next_shared = this->NextShared();
	}

	if (this->next_shared != nullptr) this->next_shared->previous_shared = this->previous_shared;


	if (this->orders->GetNumVehicles() == 1) {
		/* When there is only one vehicle, remove the shared order list window. */
		CloseWindowById(GetWindowClassForVehicleType(this->type), vli.ToWindowNumber());
		InvalidateVehicleOrder(this->FirstShared(), VIWD_MODIFY_ORDERS);
	} else if (were_first) {
		/* If we were the first one, update to the new first one.
		 * Note: FirstShared() is already the new first */
		InvalidateWindowData(GetWindowClassForVehicleType(this->type), vli.ToWindowNumber(), this->FirstShared()->index.base() | (1U << 31));
	}

	this->next_shared     = nullptr;
	this->previous_shared = nullptr;
}

/**
 * Does this train work more than one town?
 *
 * A yard engine does not earn anything and is not meant to: it shunts wagons
 * about one place, back and forth, and its books are red for ever. The warning
 * that a vehicle is losing money is then not news, it is a standing complaint,
 * and it was answered by turning the warning off for the whole game -- which is
 * a plaster over everything else the player does want told about.
 *
 * This is the player's own line instead: warn only about a train whose orders
 * name two different towns. One that never leaves a single town is working a
 * yard and is expected to cost money; one that goes from town to town is a
 * carrier and is supposed to pay. "Coupling and decoupling will be in every
 * train's orders, I hope" -- so the orders themselves cannot be the test, and
 * where the train goes can.
 *
 * Only trains are asked. A bus going round one town is an ordinary line that
 * ought to pay for itself, and its warning is left as it was.
 *
 * @param v the vehicle
 * @return whether the warning should be shown for it
 */
bool WorthWarningAboutLosses(const Vehicle *v)
{
	if (v->type != VehicleType::Train) return true;

	const Town *first = nullptr;
	for (const Order &o : v->Orders()) {
		const Town *town = nullptr;
		switch (o.GetType()) {
			case OT_GOTO_STATION:
			case OT_GOTO_WAYPOINT: {
				const BaseStation *st = BaseStation::GetIfValid(o.GetDestination().ToStationID());
				if (st != nullptr) town = st->town;
				break;
			}

			case OT_GOTO_DEPOT: {
				/* "The nearest one" names no place, so it says nothing about
				 * where the train works. */
				if (o.GetDepotActionType().Test(OrderDepotActionFlag::NearestDepot)) break;
				const Depot *dep = Depot::GetIfValid(o.GetDestination().ToDepotID());
				if (dep != nullptr) town = dep->town;
				break;
			}

			default: break;
		}
		/* Two stations of one town point at the same town, so the towns
		 * themselves are the comparison and Town need not be a whole type here. */
		if (town == nullptr) continue;
		if (first == nullptr) {
			first = town;
		} else if (first != town) {
			return true;
		}
	}
	return false;
}

/** Yearly callback for vehicles. Updates statistics and shows advices about unprofitable vehicles. */
static const IntervalTimer<TimerGameEconomy> _economy_vehicles_yearly({TimerGameEconomy::Trigger::Year, TimerGameEconomy::Priority::Vehicle}, [](auto)
{
	for (Vehicle *v : Vehicle::Iterate()) {
		if (v->IsPrimaryVehicle()) {
			/* show warning if vehicle is not generating enough income last 2 years (corresponds to a red icon in the vehicle list) */
			Money profit = v->GetDisplayProfitThisYear();
			if (v->economy_age >= VEHICLE_PROFIT_MIN_AGE && profit < 0) {
				if (_settings_client.gui.vehicle_income_warn && v->owner == _local_company && WorthWarningAboutLosses(v)) {
					AddVehicleAdviceNewsItem(AdviceType::VehicleUnprofitable,
						GetEncodedString(TimerGameEconomy::UsingWallclockUnits() ? STR_NEWS_VEHICLE_UNPROFITABLE_PERIOD : STR_NEWS_VEHICLE_UNPROFITABLE_YEAR, v->index, profit),
						v->index);
				}
				AI::NewEvent(v->owner, new ScriptEventVehicleUnprofitable(v->index));
			}

			v->profit_last_year = v->profit_this_year;
			v->profit_this_year = 0;
			SetWindowDirty(WindowClass::VehicleDetails, v->index);
		}
	}
	GroupStatistics::UpdateProfits();
	SetWindowClassesDirty(WindowClass::TrainList);
	SetWindowClassesDirty(WindowClass::ShipList);
	SetWindowClassesDirty(WindowClass::RoadVehicleList);
	SetWindowClassesDirty(WindowClass::AircraftList);
});

/**
 * Can this station be used by the given engine type?
 * @param engine_type the type of vehicles to test
 * @param st the station to test for
 * @return true if and only if the vehicle of the type can use this station.
 * @note For road vehicles the Vehicle is needed to determine whether it can
 *       use the station. This function will return true for road vehicles
 *       when at least one of the facilities is available.
 */
bool CanVehicleUseStation(EngineID engine_type, const Station *st)
{
	const Engine *e = Engine::GetIfValid(engine_type);
	assert(e != nullptr);

	switch (e->type) {
		case VehicleType::Train:
			return st->facilities.Test(StationFacility::Train);

		case VehicleType::Road:
			/* For road vehicles we need the vehicle to know whether it can actually
			 * use the station, but if it doesn't have facilities for RVs it is
			 * certainly not possible that the station can be used. */
			return st->facilities.Any({StationFacility::BusStop, StationFacility::TruckStop});

		case VehicleType::Ship:
			return st->facilities.Test(StationFacility::Dock);

		case VehicleType::Aircraft:
			/* An airport built tile by tile: a runway long enough for a plane, a pad or a stand for a helicopter. */
			if (IsModularAirportStation(st)) return CanAircraftUseModularAirport(engine_type, st);
			/* A plane a rocket carries up from a pad (the Buran on the Energia) needs its hangar and its pad joined by a
			 * way: an airport built tile by tile only, no old one. */
			if (ThreeDEngineStartsVertically(engine_type) && (e->VehInfo<AircraftVehicleInfo>().subtype & AIR_CTOL) != 0) return false;
			return st->facilities.Test(StationFacility::Airport) &&
					st->airport.GetFTA()->flags.Test(e->VehInfo<AircraftVehicleInfo>().subtype & AIR_CTOL ? AirportFTAClass::Flag::Airplanes : AirportFTAClass::Flag::Helicopters);

		default:
			return false;
	}
}

/**
 * Can this station be used by the given vehicle?
 * @param v the vehicle to test
 * @param st the station to test for
 * @return true if and only if the vehicle can use this station.
 */
bool CanVehicleUseStation(const Vehicle *v, const Station *st)
{
	if (v->type == VehicleType::Road) return st->GetPrimaryRoadStop(RoadVehicle::From(v)) != nullptr;

	return CanVehicleUseStation(v->engine_type, st);
}

/**
 * Get reason string why this station can't be used by the given vehicle.
 * @param v The vehicle to test.
 * @param st The station to test for.
 * @return The string explaining why the vehicle cannot use the station.
 */
StringID GetVehicleCannotUseStationReason(const Vehicle *v, const Station *st)
{
	switch (v->type) {
		case VehicleType::Train:
			return STR_ERROR_NO_RAIL_STATION;

		case VehicleType::Road: {
			const RoadVehicle *rv = RoadVehicle::From(v);
			RoadStop *rs = st->GetPrimaryRoadStop(rv->IsBus() ? RoadStopType::Bus : RoadStopType::Truck);

			StringID err = rv->IsBus() ? STR_ERROR_NO_BUS_STATION : STR_ERROR_NO_TRUCK_STATION;

			for (; rs != nullptr; rs = rs->next) {
				/* Articulated vehicles cannot use bay road stops, only drive-through. Make sure the vehicle can actually use this bay stop */
				if (HasTileAnyRoadType(rs->xy, rv->compatible_roadtypes) && IsBayRoadStopTile(rs->xy) && rv->HasArticulatedPart()) {
					err = STR_ERROR_NO_STOP_ARTICULATED_VEHICLE;
					continue;
				}

				/* Bay stop errors take precedence, but otherwise the vehicle may not be compatible with the roadtype/tramtype of this station tile.
				 * We give bay stop errors precedence because they are usually a bus sent to a tram station or vice versa. */
				if (!HasTileAnyRoadType(rs->xy, rv->compatible_roadtypes) && err != STR_ERROR_NO_STOP_ARTICULATED_VEHICLE) {
					err = RoadTypeIsRoad(rv->roadtype) ? STR_ERROR_NO_STOP_COMPATIBLE_ROAD_TYPE : STR_ERROR_NO_STOP_COMPATIBLE_TRAM_TYPE;
					continue;
				}
			}

			return err;
		}

		case VehicleType::Ship:
			return STR_ERROR_NO_DOCK;

		case VehicleType::Aircraft:
			if (!st->facilities.Any({StationFacility::Airport, StationFacility::ModularAirport})) return STR_ERROR_NO_AIRPORT;
			/* A plane a rocket carries up: what the airport lacks for it. */
			if (AircraftStartsByRocket(v->engine_type)) {
				if (const StringID reason = GetRocketAircraftCannotUseReason(v->engine_type, st); reason != INVALID_STRING_ID) return reason;
			}
			if (v->GetEngine()->VehInfo<AircraftVehicleInfo>().subtype & AIR_CTOL) {
				return STR_ERROR_AIRPORT_NO_PLANES;
			} else {
				return STR_ERROR_AIRPORT_NO_HELICOPTERS;
			}

		default:
			return INVALID_STRING_ID;
	}
}

/**
 * Access the ground vehicle cache of the vehicle.
 * @pre The vehicle is a #GroundVehicle.
 * @return #GroundVehicleCache of the vehicle.
 */
GroundVehicleCache *Vehicle::GetGroundVehicleCache()
{
	assert(this->IsGroundVehicle());
	if (this->type == VehicleType::Train) {
		return &Train::From(this)->gcache;
	} else {
		return &RoadVehicle::From(this)->gcache;
	}
}

/**
 * Access the ground vehicle cache of the vehicle.
 * @pre The vehicle is a #GroundVehicle.
 * @return #GroundVehicleCache of the vehicle.
 */
const GroundVehicleCache *Vehicle::GetGroundVehicleCache() const
{
	assert(this->IsGroundVehicle());
	if (this->type == VehicleType::Train) {
		return &Train::From(this)->gcache;
	} else {
		return &RoadVehicle::From(this)->gcache;
	}
}

/**
 * Access the ground vehicle flags of the vehicle.
 * @pre The vehicle is a #GroundVehicle.
 * @return #GroundVehicleFlags of the vehicle.
 */
GroundVehicleFlags &Vehicle::GetGroundVehicleFlags()
{
	assert(this->IsGroundVehicle());
	if (this->type == VehicleType::Train) {
		return Train::From(this)->gv_flags;
	} else {
		return RoadVehicle::From(this)->gv_flags;
	}
}

/**
 * Access the ground vehicle flags of the vehicle.
 * @pre The vehicle is a #GroundVehicle.
 * @return #GroundVehicleFlags of the vehicle.
 */
const GroundVehicleFlags &Vehicle::GetGroundVehicleFlags() const
{
	assert(this->IsGroundVehicle());
	if (this->type == VehicleType::Train) {
		return Train::From(this)->gv_flags;
	} else {
		return RoadVehicle::From(this)->gv_flags;
	}
}

/**
 * Calculates the set of vehicles that will be affected by a given selection.
 * @param[in,out] set Set of affected vehicles.
 * @param v First vehicle of the selection.
 * @param num_vehicles Number of vehicles in the selection (not counting articulated parts).
 * @pre \a set must be empty.
 * @post \a set will contain the vehicles that will be refitted.
 */
void GetVehicleSet(VehicleSet &set, Vehicle *v, uint8_t num_vehicles)
{
	if (v->type == VehicleType::Train) {
		Train *u = Train::From(v);
		/* Only include whole vehicles, so start with the first articulated part */
		u = u->GetFirstEnginePart();

		/* Include num_vehicles vehicles, not counting articulated parts */
		for (; u != nullptr && num_vehicles > 0; num_vehicles--) {
			do {
				/* Include current vehicle in the selection. */
				include(set, u->index);

				/* If the vehicle is multiheaded, add the other part too. */
				if (u->IsMultiheaded()) include(set, u->other_multiheaded_part->index);

				u = u->Next();
			} while (u != nullptr && u->IsArticulatedPart());
		}
	}
}

/**
 * Calculates the maximum weight of the ground vehicle when loaded.
 * @return Weight in tonnes
 */
uint32_t Vehicle::GetDisplayMaxWeight() const
{
	uint32_t max_weight = 0;

	for (const Vehicle *u = this; u != nullptr; u = u->Next()) {
		max_weight += u->GetMaxWeight();
	}

	return max_weight;
}

/**
 * Calculates the minimum power-to-weight ratio using the maximum weight of the ground vehicle
 * @return power-to-weight ratio in 10ths of hp(I) per tonne
 */
uint32_t Vehicle::GetDisplayMinPowerToWeight() const
{
	uint32_t max_weight = GetDisplayMaxWeight();
	if (max_weight == 0) return 0;
	return GetGroundVehicleCache()->cached_power * 10u / max_weight;
}

/**
 * Checks if two vehicle chains have the same list of engines.
 * @param v1 First vehicle chain.
 * @param v2 Second vehicle chain.
 * @return True if same, false if different.
 */
bool VehiclesHaveSameEngineList(const Vehicle *v1, const Vehicle *v2)
{
	while (true) {
		if (v1 == nullptr && v2 == nullptr) return true;
		if (v1 == nullptr || v2 == nullptr) return false;
		if (v1->GetEngine() != v2->GetEngine()) return false;
		v1 = v1->GetNextVehicle();
		v2 = v2->GetNextVehicle();
	}
}

/**
 * Checks if two vehicles have the same list of orders.
 * @param v1 First vehicles.
 * @param v2 Second vehicles.
 * @return True if same, false if different.
 */
bool VehiclesHaveSameOrderList(const Vehicle *v1, const Vehicle *v2)
{
	return std::ranges::equal(v1->Orders(), v2->Orders(), [](const Order &o1, const Order &o2) { return o1.Equals(o2); });
}

/** Vehicle sub-coordinate data for moving into a new tile. */
struct VehicleSubcoordData : Coord2D<uint8_t> {
	Direction dir = Direction::Invalid; ///< new direction.
};

/**
 * Table of subtile coordinates and direction for each combination of chosen track and tile enter direction.
 * Combinations that are not possible result in Direction::Invalid.
 */
static constexpr DiagDirectionIndexArray<TrackIndexArray<VehicleSubcoordData>> _vehicle_subcoord{{{
	{{{ // NE
		{{15, 8}, Direction::NE}, // TRACK_X
		{}, // TRACK_Y
		{}, // TRACK_UPPER
		{{15, 8}, Direction::E}, // TRACK_LOWER
		{{15, 7}, Direction::N}, // TRACK_LEFT
		{}, // TRACK_RIGHT
	}}},
	{{{ // SE
		{}, // TRACK_X
		{{8, 0}, Direction::SE}, // TRACK_Y
		{{7, 0}, Direction::E}, // TRACK_UPPER
		{}, // TRACK_LOWER
		{{8, 0}, Direction::S}, // TRACK_LEFT
		{}, // TRACK_RIGHT
	}}},
	{{{ // SW
		{{0, 8}, Direction::SW}, // TRACK_X
		{}, // TRACK_Y
		{{0, 7}, Direction::W}, // TRACK_UPPER
		{}, // TRACK_LOWER
		{}, // TRACK_LEFT
		{{0, 8}, Direction::S}, // TRACK_RIGHT
	}}},
	{{{ // NW
		{}, // TRACK_X
		{{8, 15}, Direction::NW}, // TRACK_Y
		{}, // TRACK_UPPER
		{{8, 15}, Direction::W}, // TRACK_LOWER
		{}, // TRACK_LEFT
		{{7, 15}, Direction::N}, // TRACK_RIGHT
	}}},
}}};

/**
 * Lookup new subposition coordinates and direction to use when entering a new tile, applying the subcoordinates to the vehicle position result.
 * @param gp new vehicle position result to apply subcoordinates to.
 * @param enterdir the enter direction for the tile.
 * @param track The chosen track for the tile.
 * @return the new vehicle direction.
 */
Direction VehicleEnterTileCoordinates(GetNewVehiclePosResult &gp, DiagDirection enterdir, Track track)
{
	const VehicleSubcoordData &b = _vehicle_subcoord[enterdir][track];
	gp.x = (gp.x & ~TILE_UNIT_MASK) | b.x;
	gp.y = (gp.y & ~TILE_UNIT_MASK) | b.y;
	return b.dir;
}
