/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file train_cmd.cpp Handling of trains. */

#include "stdafx.h"
#include "error.h"
#include "articulated_vehicles.h"
#include "command_func.h"
#include "core/backup_type.hpp"
#include "economy_base.h"
#include "error_func.h"
#include "pathfinder/yapf/yapf.hpp"
#include "pathfinder/follow_track.hpp"
#include "news_func.h"
#include "disaster_vehicle.h"
#include "company_func.h"
#include "newgrf_sound.h"
#include "newgrf_text.h"
#include "strings_func.h"
#include "viewport_func.h"
#include "vehicle_func.h"
#include "sound_func.h"
#include "console_func.h"
#include "ai/ai.hpp"
#include "game/game.hpp"
#include "newgrf_station.h"
#include "effectvehicle_func.h"
#include "effectvehicle_base.h"
#include "network/network.h"
#include "core/random_func.hpp"
#include "company_base.h"
#include "depot_base.h"
#include "newgrf.h"
#include "order_backup.h"
#include "zoom_func.h"
#include "newgrf_debug.h"
#include "framerate_type.h"
#include "train_cmd.h"
#include "vehicle_cmd.h"
#include "misc_cmd.h"
#include "timer/timer_game_calendar.h"
#include "timer/timer_game_economy.h"
#include "timetable.h"
#include "economy_func.h"
#include "waypoint_base.h"
#include "tunnelbridge_map.h"
#include "tunnelbridge.h"

#include "table/strings.h"
#include "table/train_sprites.h"

#include "crashlog.h"
#include "anomaly_log.h"
#include "road_on_rail.h"
#include "signal_func.h"

#include "green_load.h"
#include "engine_func.h"

#include "three_d_vehicle_object.h"

#include "rail_sharing.h"

#include "safeguards.h"

static Track ChooseTrainTrack(Train *v, TileIndex tile, DiagDirection enterdir, TrackBits tracks, bool force_res, bool *got_reservation, bool mark_stuck);
static bool TrainCheckIfLineEnds(Train *v, bool reverse = true);
bool TrainController(Train *v, Vehicle *nomove, bool reverse = true); // Also used in vehicle_sl.cpp.
static TileIndex TrainApproachingCrossingTile(const Train *v);
static void CheckIfTrainNeedsService(Train *v);
static void CheckNextTrainTile(Train *v);

/** Initial x subtile coordinate of rail vehicles for each direction. */
static constexpr DiagDirectionIndexArray<uint8_t> _vehicle_initial_x_fract{10, 8, 4,  8};
/** Initial y subtile coordinate of rail vehicles for each direction. */
static constexpr DiagDirectionIndexArray<uint8_t> _vehicle_initial_y_fract{ 8, 4, 8, 10};

/** @copydoc IsValidImageIndex */
template <>
bool IsValidImageIndex<VehicleType::Train>(uint8_t image_index)
{
	return image_index < lengthof(_engine_sprite_base);
}


/**
 * Return the cargo weight multiplier to use for a rail vehicle
 * @param cargo Cargo type to get multiplier for
 * @return Cargo weight multiplier
 */
uint8_t FreightWagonMult(CargoType cargo)
{
	if (!CargoSpec::Get(cargo)->is_freight) return 1;
	return _settings_game.vehicle.freight_trains;
}

/** Checks if lengths of all rail vehicles are valid. If not, shows an error message. */
void CheckTrainsLengths()
{
	bool first = true;

	for (const Train *v : Train::Iterate()) {
		if (v->First() == v && !v->vehstatus.Test(VehState::Crashed)) {
			for (const Train *u = v->GetMovingFront(), *w = v->GetMovingNext(); w != nullptr; u = w, w = w->GetMovingNext()) {
				if (u->track != Track::Depot) {
					if ((w->track != Track::Depot &&
							std::max(abs(u->x_pos - w->x_pos), abs(u->y_pos - w->y_pos)) != u->CalcNextVehicleOffset()) ||
							(w->track == Track::Depot && TicksToLeaveDepot(u) <= 0)) {
						ShowErrorMessage(GetEncodedString(STR_BROKEN_VEHICLE_LENGTH, v->index, v->owner), {}, WarningLevel::Critical);

						if (!_networking && first) {
							first = false;
							Command<Commands::Pause>::Post(PauseMode::Error, true);
						}
						/* Break so we warn only once for each train. */
						break;
					}
				}
			}
		}
	}
}

/**
 * Recalculates the cached stuff of a train. Should be called each time a vehicle is added
 * to/removed from the chain, and when the game is loaded.
 * Note: this needs to be called too for 'wagon chains' (in the depot, without an engine)
 * @param allowed_changes Stuff that is allowed to change.
 */
void Train::ConsistChanged(ConsistChangeFlags allowed_changes)
{
	uint16_t max_speed = UINT16_MAX;

	assert(this->IsFrontEngine() || this->IsFreeWagon());

	const RailVehicleInfo *rvi_v = RailVehInfo(this->engine_type);
	EngineID first_engine = this->IsFrontEngine() ? this->engine_type : EngineID::Invalid();
	this->gcache.cached_total_length = 0;
	this->compatible_railtypes = {};

	bool train_can_tilt = true;
	int16_t min_curve_speed_mod = INT16_MAX;

	for (Train *u = this; u != nullptr; u = u->Next()) {
		const RailVehicleInfo *rvi_u = RailVehInfo(u->engine_type);

		/* Check the this->first cache. */
		assert(u->First() == this);

		/* update the 'first engine' */
		u->gcache.first_engine = this == u ? EngineID::Invalid() : first_engine;
		u->railtypes = rvi_u->railtypes;

		/* The engine of a tender pair running tender first is the engine
		 * behind the tender, not the tender at the head of the list. */
		if (u->IsEngine()) first_engine = u->GetPairEngine()->engine_type;

		/* Set user defined data to its default value */
		u->tcache.user_def_data = rvi_u->user_def_data;
		this->InvalidateNewGRFCache();
		u->InvalidateNewGRFCache();
	}

	for (Train *u = this; u != nullptr; u = u->Next()) {
		/* Update user defined data (must be done before other properties) */
		u->tcache.user_def_data = GetVehicleProperty(u, PROP_TRAIN_USER_DATA, u->tcache.user_def_data);
		this->InvalidateNewGRFCache();
		u->InvalidateNewGRFCache();
	}

	for (Train *u = this; u != nullptr; u = u->Next()) {
		const Engine *e_u = u->GetEngine();
		const RailVehicleInfo *rvi_u = &e_u->VehInfo<RailVehicleInfo>();

		if (!e_u->info.misc_flags.Test(EngineMiscFlag::RailTilts)) train_can_tilt = false;
		min_curve_speed_mod = std::min(min_curve_speed_mod, u->GetCurveSpeedModifier());

		/* Cache wagon override sprite group. nullptr is returned if there is none */
		u->tcache.cached_override = GetWagonOverrideSpriteSet(u->engine_type, u->cargo_type, u->gcache.first_engine);

		/* Reset colour map */
		u->colourmap = PAL_NONE;

		/* Update powered-wagon-status and visual effect */
		u->UpdateVisualEffect(true);

		if (rvi_v->pow_wag_power != 0 && rvi_u->railveh_type == RailVehicleType::Wagon &&
				UsesWagonOverride(u) && !HasBit(u->vcache.cached_vis_effect, VE_DISABLE_WAGON_POWER)) {
			/* wagon is powered */
			u->flags.Set(VehicleRailFlag::PoweredWagon); // cache 'powered' status
		} else {
			u->flags.Reset(VehicleRailFlag::PoweredWagon);
		}

		/* Nor a tender made into a rear head: the articulated part it was, in
		 * everything but the list. Its set never meant its speed limit or its
		 * railtypes to be read. */
		if (!u->IsArticulatedPart() && !u->IsTender()) {
			/* Do not count powered wagons for the compatible railtypes, as wagons always
			   have railtype normal */
			if (rvi_u->power > 0) {
				this->compatible_railtypes.Set(GetAllPoweredRailTypes(u->railtypes));
			}

			/* Some electric engines can be allowed to run on normal rail. It happens to all
			 * existing electric engines when elrails are disabled and then re-enabled */
			if (u->flags.Test(VehicleRailFlag::AllowedOnNormalRail)) {
				u->railtypes.Set(RAILTYPE_RAIL);
				u->compatible_railtypes.Set(RAILTYPE_RAIL);
			}

			/* max speed is the minimum of the speed limits of all vehicles in the consist */
			if ((rvi_u->railveh_type != RailVehicleType::Wagon || _settings_game.vehicle.wagon_speed_limits) && !UsesWagonOverride(u)) {
				uint16_t speed = GetVehicleProperty(u, PROP_TRAIN_SPEED, rvi_u->max_speed);
				if (speed != 0) max_speed = std::min(speed, max_speed);
			}
		}

		uint16_t new_cap = e_u->DetermineCapacity(u);
		/* An engine carries nothing. Whatever its set declares -- a steam
		 * engine's tender full of coal is fuel, not freight -- wagons haul and
		 * engines pull, globally and for good. Decided when a tender's
		 * declared capacity left a light engine standing at a platform on a
		 * full-load order, waiting to fill its own firebox with a cargo the
		 * station never had. Asked of the unit's head, not the part: sets
		 * regularly register tenders and other articulated pieces of an
		 * engine as wagon-typed, and those are still the engine. */
		if (_settings_game.vehicle.no_engine_cargo &&
				RailVehInfo((u->IsTender() ? u->other_multiheaded_part : u->GetFirstEnginePart())->engine_type)->railveh_type != RailVehicleType::Wagon) {
			new_cap = 0;
		}
		if (allowed_changes.Test(ConsistChangeFlag::Capacity)) {
			/* Update vehicle capacity. */
			if (u->cargo.TotalCount() > new_cap) u->cargo.Truncate(u->cargo.TotalCount() - new_cap);
			u->refit_cap = std::min(new_cap, u->refit_cap);
			u->cargo_cap = new_cap;
		} else {
			/* Verify capacity hasn't changed. */
			if (new_cap != u->cargo_cap) ShowNewGrfVehicleError(u->engine_type, STR_NEWGRF_BROKEN, STR_NEWGRF_BROKEN_CAPACITY, GRFBug::VehCapacity, true);
		}
		u->vcache.cached_cargo_age_period = GetVehicleProperty(u, PROP_TRAIN_CARGO_AGE_PERIOD, e_u->info.cargo_age_period);

		/* check the vehicle length (callback) */
		uint16_t veh_len = CALLBACK_FAILED;
		if (e_u->GetGRF() != nullptr && e_u->GetGRF()->grf_version >= 8) {
			/* Use callback 36 */
			veh_len = GetVehicleProperty(u, PROP_TRAIN_SHORTEN_FACTOR, CALLBACK_FAILED);

			if (veh_len != CALLBACK_FAILED && veh_len >= VEHICLE_LENGTH) {
				ErrorUnknownCallbackResult(e_u->GetGRFID(), CBID_VEHICLE_LENGTH, veh_len);
			}
		} else if (e_u->info.callback_mask.Test(VehicleCallbackMask::Length)) {
			/* Use callback 11 */
			veh_len = GetVehicleCallback(CBID_VEHICLE_LENGTH, 0, 0, u->engine_type, u);
		}
		if (veh_len == CALLBACK_FAILED) veh_len = rvi_u->shorten_factor;
		veh_len = VEHICLE_LENGTH - Clamp(veh_len, 0, VEHICLE_LENGTH - 1);
		/* A piece of a vehicle drawn from its 3D object is as long as the object (three_d_vehicle_object.h). */
		veh_len = ThreeDVehicleObjectPieceLengthOf(u, veh_len);

		if (allowed_changes.Test(ConsistChangeFlag::Length)) {
			/* Update vehicle length. */
			u->gcache.cached_veh_length = veh_len;
		} else {
			/* Verify length hasn't changed. */
			if (veh_len != u->gcache.cached_veh_length) VehicleLengthChanged(u);
		}

		this->gcache.cached_total_length += u->gcache.cached_veh_length;
		this->InvalidateNewGRFCache();
		u->InvalidateNewGRFCache();
	}

	/* store consist weight/max speed in cache */
	this->vcache.cached_max_speed = max_speed;
	this->tcache.cached_tilt = train_can_tilt;
	this->tcache.cached_curve_speed_mod = min_curve_speed_mod;
	this->tcache.cached_max_curve_speed = this->GetCurveSpeedLimit();

	/* recalculate cached weights and power too (we do this *after* the rest, so it is known which wagons are powered and need extra weight added) */
	this->CargoChanged();

	if (this->IsFrontEngine()) {
		this->UpdateAcceleration();
		SetWindowDirty(WindowClass::VehicleDetails, this->index);
		InvalidateWindowData(WindowClass::VehicleRefit, this->index, VIWD_CONSIST_CHANGED);
		InvalidateWindowData(WindowClass::VehicleOrders, this->index, VIWD_CONSIST_CHANGED);
		InvalidateNewGRFInspectWindow(GrfSpecFeature::Trains, this->index);

		/* If the consist is changed while in a depot, the vehicle view window must be invalidated to update the availability of refitting. */
		InvalidateWindowData(WindowClass::VehicleView, this->index, VIWD_CONSIST_CHANGED);
	}
}

/**
 * Whether the current order of @p consist is the drop that founds a rake: a
 * decouple order at a station that directly follows (implicit stops aside) a
 * founding couple order for the same station.
 *
 * @param consist the train, front of its consist
 * @return true when its current decouple order is a founding drop
 */
static bool IsFoundingDropOrder(const Train *consist)
{
	if (consist->orders == nullptr || consist->GetNumOrders() == 0) return false;
	if (!consist->current_order.IsType(OT_GOTO_STATION)) return false;
	VehicleOrderID idx = consist->cur_real_order_index;
	for (uint left = consist->GetNumOrders(); left > 0; left--) {
		idx = (idx == 0 ? consist->GetNumOrders() : idx) - 1;
		const Order *prev = consist->GetOrder(idx);
		if (prev == nullptr) return false;
		if (prev->IsType(OT_IMPLICIT)) continue;
		return prev->IsType(OT_GOTO_STATION) && prev->ShouldGoToCouple() && prev->ShouldFoundRake() &&
				prev->GetDestination() == consist->current_order.GetDestination();
	}
	return false;
}

/**
 * Get the stop location of (the center) of the front vehicle of a train at
 * a platform of a station.
 * @param station_id     the ID of the station where we're stopping
 * @param tile           the tile where the vehicle currently is
 * @param moving_front the moving front of the train to get the stop location of
 * @param station_ahead  'return' the amount of 1/16th tiles in front of the train
 * @param station_length 'return' the station length in 1/16th tiles
 * @return the location, calculated from the begin of the station to stop at.
 */
int GetTrainStopLocation(StationID station_id, TileIndex tile, const Train *moving_front, int *station_ahead, int *station_length)
{
	const Train *consist = moving_front->First();
	const Station *st = Station::Get(station_id);
	*station_ahead  = st->GetPlatformLength(tile, DirToDiagDir(moving_front->GetMovingDirection())) * TILE_SIZE;
	*station_length = st->GetPlatformLength(tile) * TILE_SIZE;

	/* Default to the middle of the station for stations stops that are not in
	 * the order list like intermediate stations when non-stop is disabled */
	OrderStopLocation osl = OrderStopLocation::Middle;
	if (consist->gcache.cached_total_length >= *station_length) {
		/* The train is longer than the station, make it stop at the far end of the platform */
		osl = OrderStopLocation::FarEnd;
	} else if (consist->current_order.IsType(OT_GOTO_STATION) && consist->current_order.GetDestination() == station_id) {
		osl = consist->current_order.GetStopLocation();

		/* A train that came to couple is not stopping at a place on the
		 * platform, it is stopping against the consist it came for, and that
		 * is as far along as it can get. Stopping where an ordinary arrival
		 * would - in the middle by default - leaves it standing most of a
		 * platform short of its partner, too far away to couple to, so it
		 * finishes loading and leaves again having done nothing. The wagons
		 * themselves are what stops it before the far end. See
		 * FEATURE_DESIGN_COUPLING_TOW.md. */
		if (consist->current_order.ShouldGoToCouple()) osl = OrderStopLocation::FarEnd;

		/* The drop that founds a rake goes to the far end as well. The rake
		 * grows from there back toward the side the feeder comes in from,
		 * pushing each pair onto it; put down at the near end instead, the
		 * first pair sat in the platform's mouth and every pair after it was
		 * joined on from outside the platform. */
		if (consist->current_order.ShouldDecoupleOnDeparture() && IsFoundingDropOrder(consist)) osl = OrderStopLocation::FarEnd;
	}

	/* The stop location of the FRONT! of the train */
	int stop;
	switch (osl) {
		default: NOT_REACHED();

		case OrderStopLocation::NearEnd:
			stop = consist->gcache.cached_total_length;
			break;

		case OrderStopLocation::Middle:
			stop = *station_length - (*station_length - consist->gcache.cached_total_length) / 2;
			break;

		case OrderStopLocation::FarEnd:
			stop = *station_length;
			break;
	}

	/* Subtract half the front vehicle length of the train so we get the real
	 * stop location of the train. */
	uint8_t rounding = consist->IsDrivingBackwards() ? 2 : 1;
	return stop - (consist->gcache.cached_veh_length + rounding) / 2;
}


/**
 * Computes train speed limit caused by curves
 * @return imposed speed limit
 */
uint16_t Train::GetCurveSpeedLimit() const
{
	assert(this->First() == this);

	static const int absolute_max_speed = UINT16_MAX;
	int max_speed = absolute_max_speed;

	if (_settings_game.vehicle.train_acceleration_model == AccelerationModel::Original) return max_speed;

	int curvecount[2] = {0, 0};

	/* first find the curve speed limit */
	int numcurve = 0;
	int sum = 0;
	int pos = 0;
	int lastpos = -1;
	for (const Train *u = this; u->Next() != nullptr; u = u->Next(), pos += u->gcache.cached_veh_length) {
		Direction this_dir = u->direction;
		Direction next_dir = u->Next()->direction;

		DirDiff dirdiff = DirDifference(this_dir, next_dir);
		if (dirdiff == DirDiff::Same) continue;

		if (dirdiff == DirDiff::Left45) curvecount[0]++;
		if (dirdiff == DirDiff::Right45) curvecount[1]++;
		if (dirdiff == DirDiff::Left45 || dirdiff == DirDiff::Right45) {
			if (lastpos != -1) {
				numcurve++;
				sum += pos - lastpos;
				if (pos - lastpos <= static_cast<int>(VEHICLE_LENGTH) && max_speed > 88) {
					max_speed = 88;
				}
			}
			lastpos = pos;
		}

		/* if we have a 90 degree turn, fix the speed limit to 60 */
		if (dirdiff == DirDiff::Left90 || dirdiff == DirDiff::Right90) {
			max_speed = 61;
		}
	}

	if (numcurve > 0 && max_speed > 88) {
		if (curvecount[0] == 1 && curvecount[1] == 1) {
			max_speed = absolute_max_speed;
		} else {
			sum = CeilDiv(sum, VEHICLE_LENGTH);
			sum /= numcurve;
			max_speed = 232 - (13 - Clamp(sum, 1, 12)) * (13 - Clamp(sum, 1, 12));
		}
	}

	if (max_speed != absolute_max_speed) {
		/* Apply the current railtype's curve speed advantage */
		const RailTypeInfo *rti = GetRailTypeInfo(GetRailType(this->tile));
		max_speed += (max_speed / 2) * rti->curve_speed;

		if (this->tcache.cached_tilt) {
			/* Apply max_speed bonus of 20% for a tilting train */
			max_speed += max_speed / 5;
		}

		/* Apply max_speed modifier (cached value is fixed-point binary with 8 fractional bits)
		 * and clamp the result to an acceptable range. */
		max_speed += (max_speed * this->tcache.cached_curve_speed_mod) / 256;
		max_speed = Clamp(max_speed, 2, absolute_max_speed);
	}

	return static_cast<uint16_t>(max_speed);
}

/**
 * Calculates the maximum speed of the vehicle under its current conditions.
 * @return Maximum speed of the vehicle.
 */
/**
 * How many tiles ahead of the train the next level crossing is, if one is close.
 *
 * Only the plain run of track is followed: at a junction, or anywhere the way
 * ahead is not a single obvious continuation, the search gives up rather than
 * guessing which way the train will go. Bounded to a handful of tiles, because
 * this is asked once a tick for every moving train.
 *
 * The tile the train's leading end is standing on is not counted -- a train that
 * has reached a crossing is on it, not approaching it, and has nothing left to
 * slow down for.
 *
 * @param moving_front the leading end of the train
 * @param max_tiles how far ahead to bother looking
 * @return tiles to the crossing, or -1 if there is none within reach
 */
static int DistanceToLevelCrossingAhead(const Train *moving_front, int max_tiles)
{
	if (moving_front->track == Track::Depot || moving_front->track == Track::Wormhole) return -1;

	CFollowTrackRail ft(moving_front);
	TileIndex tile = moving_front->tile;
	Trackdir td = moving_front->GetVehicleTrackdir();
	if (td == Trackdir::Invalid) return -1;

	for (int tiles = 1; tiles <= max_tiles; tiles++) {
		if (!ft.Follow(tile, td)) return -1;
		if (IsLevelCrossingTile(ft.new_tile)) return tiles;

		/* Only carry on where there is exactly one way onwards. */
		if (ft.new_td_bits.Count() != 1) return -1;
		tile = ft.new_tile;
		td = FindFirstTrackdir(ft.new_td_bits);
	}

	return -1;
}

/**
 * The gentle braking rate of this train: the deceleration that takes it
 * from its top speed to a stand in BRAKE_TILES tiles, as the number such
 * that speed^2 = target^2 + 2 * rate * pixels along a braking run.
 *
 * Fixed to the train, not read off the moment: a rate that changed with
 * speed had the ceiling and the train chasing each other down the line. And
 * not the game's own brake, which is the engine's pulling force turned round
 * -- it stops a train inside a tile or two and grows as the train slows, so
 * a slow goods train would brake harder than an express. Eight tiles from
 * top speed is the player's measure of a train that sees a red in time; a
 * train doing less needs less, by the square.
 */
static int64_t GentleBrakeRate(const Train *v);

/**
 * The braking table: the player's own curve, read off the settings. Twelve
 * speeds -- 300, 250, 200, 160, 130, 100, 80, 60, 40, 20, 10 and 0 -- and
 * between each pair a number: how many km/h a train sheds on one tile while
 * it is doing a speed in that band. The player's rule for reading it: a
 * band's number holds in the middle of the band, the line between two bands
 * brakes by the average of both numbers, and between those points it runs
 * straight; at 300 and above the first number holds. Every train the same,
 * whatever it weighs or pulls -- the physics the curve used to be worked out
 * from (power and pulling force against weight) is gone from braking, by the
 * player's word: real brakes do not care what the engine can pull.
 */
static constexpr int BRAKE_BANDS = 11;
static constexpr int BRAKE_BAND_TOP[BRAKE_BANDS + 1] = {300, 250, 200, 160, 130, 100, 80, 60, 40, 20, 10, 0};

/** The braking table as the settings hold it. */
BrakeDropTable GameBrakeDropTable()
{
	const VehicleSettings &vs = _settings_game.vehicle;
	return {vs.train_brake_drop_300, vs.train_brake_drop_250, vs.train_brake_drop_200, vs.train_brake_drop_160,
			vs.train_brake_drop_130, vs.train_brake_drop_100, vs.train_brake_drop_80, vs.train_brake_drop_60,
			vs.train_brake_drop_40, vs.train_brake_drop_20, vs.train_brake_drop_10};
}

/**
 * The head of the consist this train is part of: the one that carries the
 * driver's settings (Train::driver_sight and the rest). A train picked up and
 * carried as wagons is driven by whoever picked it up.
 */
static const Train *DriverOf(const Train *v)
{
	return v->First();
}

/**
 * The braking table as it applies to this train: the game's, with every band
 * the player set on this train's driver standing in for the game's number.
 */
static BrakeDropTable TrainBrakeDropTable(const Train *v)
{
	BrakeDropTable drop = GameBrakeDropTable();
	const Train *driver = DriverOf(v);
	for (int k = 0; k < BRAKE_BANDS; k++) {
		if (driver->driver_drop[k] != 0) drop[k] = driver->driver_drop[k];
	}
	return drop;
}

/**
 * How many km/h the table sheds on one tile at @p speed, in 1/256ths. A
 * train's speed unit is as near a km/h as makes no odds here.
 */
static int64_t BrakeDropAt(const BrakeDropTable &drop, int64_t speed)
{
	if (speed >= BRAKE_BAND_TOP[0]) return int64_t(drop[0]) * 256;
	if (speed <= 0) return int64_t(drop[BRAKE_BANDS - 1]) * 256;
	for (int k = 0; k < BRAKE_BANDS; k++) {
		const int64_t hi = BRAKE_BAND_TOP[k];
		const int64_t lo = BRAKE_BAND_TOP[k + 1];
		if (speed < lo) continue;
		/* The band's own number in its middle, the average with the
		 * neighbour on each edge (the outer edges have no neighbour and keep
		 * the band's own number), straight lines between. */
		const int64_t own = int64_t(drop[k]) * 256;
		const int64_t at_hi = k == 0 ? own : (int64_t(drop[k - 1]) + drop[k]) * 128;
		const int64_t at_lo = k == BRAKE_BANDS - 1 ? own : (int64_t(drop[k]) + drop[k + 1]) * 128;
		const int64_t mid2 = hi + lo; // twice the middle of the band
		if (2 * speed >= mid2) return own + (at_hi - own) * (2 * speed - mid2) / (hi - lo);
		return own + (at_lo - own) * (mid2 - 2 * speed) / (hi - lo);
	}
	NOT_REACHED();
}

/**
 * 1/256ths of a pixel a train covers shedding one unit of speed, the one
 * ending at @p speed: a tile is TILE_SIZE pixels and the table says how many
 * units go on one tile.
 */
static int64_t BrakeUnitSub(const BrakeDropTable &drop, int64_t speed)
{
	return std::max<int64_t>(256 * 256 * TILE_SIZE / BrakeDropAt(drop, speed), 1);
}

/**
 * How far, in 1/256ths of a pixel, a train needs to come to a stand from
 * @p speed by the braking table -- the run added up unit by unit.
 */
static int64_t BrakeTableStopSub(const BrakeDropTable &drop, int64_t speed)
{
	int64_t sub = 0;
	for (int64_t v = 1; v <= speed; v++) sub += BrakeUnitSub(drop, v);
	return sub;
}

/**
 * The braking curve of a train with "brake, fail to brake and crash" on: the
 * braking table above, laid out for this train as the distance it takes to
 * stop from each of STEPS speeds up to its top speed. The ceiling the driver
 * drives to and the braking itself both read the one table, so the train
 * slows exactly as fast as the ceiling comes down -- a rate read off the
 * moment and not off the whole curve had the ceiling and the train chasing
 * each other down the line once.
 *
 * Worked out when the train's top speed or the table changes and kept, not
 * every time it is asked: it is asked many times a tick.
 */
struct BrakeCurve {
	static constexpr int STEPS = 64;
	int64_t top = 1; ///< the speed the table reaches, the train's top speed
	std::array<int64_t, STEPS + 1> dist{}; ///< 1/256ths of a pixel to a stand from speed i * top / STEPS
};

static const BrakeCurve &GetBrakeCurve(const Train *v)
{
	struct Key {
		uint16_t top;
		BrakeDropTable drop;
		bool operator==(const Key &) const = default;
	};
	Key key{v->vcache.cached_max_speed, TrainBrakeDropTable(v)};
	static std::map<VehicleID, std::pair<Key, BrakeCurve>> cache;
	auto it = cache.find(v->index);
	if (it != cache.end() && it->second.first == key) return it->second.second;
	if (cache.size() > 4096) cache.clear();

	BrakeCurve c;
	c.top = std::max<int64_t>(v->vcache.cached_max_speed, 1);

	/* The run to a stand from every whole unit of speed up to the top, then
	 * the table's steps read off it -- a step's speed need not be a whole
	 * unit, so the unit it falls in is taken in proportion. */
	std::vector<int64_t> to_stand(static_cast<size_t>(c.top) + 2, 0);
	for (int64_t s = 1; s <= c.top + 1; s++) to_stand[s] = to_stand[s - 1] + BrakeUnitSub(key.drop, s);
	for (int i = 1; i <= BrakeCurve::STEPS; i++) {
		const int64_t num = int64_t(i) * c.top;
		const int64_t whole = num / BrakeCurve::STEPS;
		const int64_t rem = num % BrakeCurve::STEPS;
		c.dist[i] = to_stand[whole] + rem * BrakeUnitSub(key.drop, whole + 1) / BrakeCurve::STEPS;
		c.dist[i] = std::max(c.dist[i], c.dist[i - 1] + 1);
	}

	it = cache.insert_or_assign(v->index, std::pair<Key, BrakeCurve>{key, c}).first;
	if (_show_train_orientation && v->IsFrontEngine()) {
		IConsolePrint(CC_INFO, "Vlak {}: brzdna draha podle krivky {} policek z rychlosti {}, {} z poloviny ({} t)", v->unitnumber,
				(c.dist[BrakeCurve::STEPS] / 256 + TILE_SIZE / 2) / TILE_SIZE, c.top,
				(c.dist[BrakeCurve::STEPS / 2] / 256 + TILE_SIZE / 2) / TILE_SIZE, v->gcache.cached_weight);
	}
	return it->second.second;
}

/**
 * The braking table read out for the console (the rig's testbrzdy): the km/h
 * shed on one tile at @p speed, in 1/256ths, and the tiles it takes to stop
 * from there, in tenths.
 */
std::pair<int, int> BrakeTableAt(int speed)
{
	BrakeDropTable drop = GameBrakeDropTable();
	return {static_cast<int>(BrakeDropAt(drop, speed)), static_cast<int>(BrakeTableStopSub(drop, speed) * 10 / (256 * TILE_SIZE))};
}

/** The step of the curve @p speed falls in, and how far into it, in 1/top parts of a step. */
static std::pair<int, int64_t> BrakeCurveStep(const BrakeCurve &c, int64_t speed)
{
	int64_t scaled = speed * BrakeCurve::STEPS;
	int i = static_cast<int>(std::min<int64_t>(scaled / c.top, BrakeCurve::STEPS - 1));
	return {i, scaled - int64_t(i) * c.top};
}

/**
 * How hard the train brakes at @p speed, by its curve: in 1/256ths of a speed
 * unit a tick, what DoUpdateSpeed() takes. Above top speed (downhill) as at
 * top speed.
 */
static int64_t BrakeCurveDecel(const BrakeCurve &c, int64_t speed)
{
	speed = std::min(std::max<int64_t>(speed, 1), c.top);
	auto [i, part] = BrakeCurveStep(c, speed);
	int64_t step_px = std::max<int64_t>(c.dist[i + 1] - c.dist[i], 1);
	/* decel = speed * dv / dx over this step */
	return std::max<int64_t>(256 * speed * c.top / (BrakeCurve::STEPS * step_px), 1);
}

/**
 * Is "brake, fail to brake and crash" switched on? It is every choice of the
 * player's one setting (vehicle.train_braking) but the first: off is the
 * driver who sees everything and always stops in time, on is how far he sees.
 */
bool IsSignalOverrunOn()
{
	return _settings_game.vehicle.train_braking != 0;
}

/**
 * vehicle.train_braking as it applies to this train: the driver's own where
 * the player gave him one (Train::driver_sight), the game's otherwise. 0 is
 * off (watches ETCS), 1 to 4 sees 5, 10, 15, 20 tiles.
 */
static uint8_t TrainBrakingSetting(const Train *v)
{
	const Train *driver = DriverOf(v);
	/* A train on its way to couple drives as with the setting off, the
	 * player's exception: it does not go by the signals but nose to nose up
	 * to what it collects, and with a weak braking table it crept the whole
	 * way there. Braking for it is the game's own, and it does not run past. */
	if (driver->couple_target != VehicleID::Invalid() || driver->current_order.ShouldGoToCouple()) return 0;
	uint8_t own = driver->driver_sight;
	return own != 0 ? own - 1 : _settings_game.vehicle.train_braking;
}

/** Is "brake, fail to brake and crash" on for this train? Its driver's word, then the game's. */
bool IsSignalOverrunOn(const Train *v)
{
	return TrainBrakingSetting(v) != 0;
}

/**
 * Through how many signals this train's driver reads the line ahead: his own
 * number (Train::driver_signals) or the game's (vehicle.train_driver_signals),
 * 1 to 3. Split off how many signals show the warning aspect, by the player's
 * word: the picture on the mast is one for everybody, what a driver makes of
 * it is his.
 */
static int DriverSignalCount(const Train *v)
{
	uint8_t own = DriverOf(v)->driver_signals;
	return Clamp<int>(own != 0 ? own : _settings_game.vehicle.train_driver_signals, 1, 3);
}

/**
 * How much of the braking a train stopped by the player's button keeps, in
 * percent: the emergency brake is weaker by the driver's own setting
 * (Train::driver_stop_brake) or the game's (vehicle.train_stop_brake_weaker).
 */
static int DriverStopBrakeKeep(const Train *v)
{
	uint8_t own = DriverOf(v)->driver_stop_brake;
	uint8_t weaker = own != 0 ? own - 1 : _settings_game.vehicle.train_stop_brake_weaker;
	return weaker == 0 ? 70 : 90;
}

/**
 * Does this game brake trains by their curve (GetBrakeCurve())? With "brake,
 * fail to brake and crash" on and the realistic model; otherwise the gentle
 * rate, the driver's eight tiles from top speed that the game has always
 * used (GentleBrakeRate()).
 */
static bool BrakesByCurve(const Train *v)
{
	return IsSignalOverrunOn(v) && _settings_game.vehicle.train_acceleration_model == AccelerationModel::Realistic;
}

/**
 * How hard this train brakes now, in 1/256ths of a speed unit a tick (what
 * DoUpdateSpeed() takes): by its curve at the speed it is doing, or the
 * gentle rate.
 */
static int64_t BrakeDecelNow(const Train *v)
{
	if (BrakesByCurve(v)) return BrakeCurveDecel(GetBrakeCurve(v), v->cur_speed);
	return std::max<int64_t>(1, GentleBrakeRate(v));
}

static int64_t GentleBrakeRate(const Train *v)
{
	constexpr int64_t BRAKE_TILES = 8;
	int64_t top = std::max<int64_t>(v->vcache.cached_max_speed, 1);
	return std::max<int64_t>(top * top / (2 * BRAKE_TILES * TILE_SIZE), 1);
}

/**
 * The speed this train may be doing now so that it reaches @p target_speed
 * by the time it has covered @p pixels, braking gently the whole way. With v
 * the speed now, t the target and a the gentle rate, the distance covered
 * while braking is (v^2 - t^2) / 2a pixels, so the most v may be is
 * sqrt(t^2 + 2 a d). A pixel here is a pixel along the track. The full
 * brake is left for what it is good at, stopping a train that has run out of
 * road: the stop at the end of a reservation is untouched.
 */
static int SpeedAllowedFor(const Train *v, int target_speed, int pixels)
{
	if (pixels <= 0) return target_speed;
	/* Planned by the gentle rate whatever the braking table says, the setting
	 * on or off: the driver plans as he always has, and the table is only how
	 * hard the train then brakes (BrakeDecelNow()). Planned by the table, a
	 * weak table held every train that saw a stop ahead down to what that
	 * table could stop in the distance -- one leaving with a platform in
	 * sight crept out at 15 km/h with the table at 1, and the table was running
	 * the train's acceleration. The player's rule: the setting may not touch
	 * acceleration; a table too weak for the plan is a train that fails to
	 * brake and crashes, which is what the setting is for. */
	int64_t allowed_sq = int64_t(target_speed) * target_speed + 2 * GentleBrakeRate(v) * pixels;
	return static_cast<int>(IntSqrt(static_cast<uint32_t>(std::min<int64_t>(allowed_sq, UINT32_MAX))));
}

/**
 * How far ahead, in pixels along the track, anything can ask something of
 * this train at the speed it is doing now: the gentle stopping distance from
 * that speed plus two tiles of margin, however far the driver sees.
 */
static int GentleStoppingReach(const Train *v)
{
	/* The gentle plan, never the table: see SpeedAllowedFor(). */
	int64_t gentle = GentleBrakeRate(v);
	return static_cast<int>(std::min<int64_t>(int64_t(v->cur_speed) * v->cur_speed / (2 * gentle) + 2 * TILE_SIZE, INT32_MAX / 2));
}

/**
 * How far ahead, in pixels along the track, the speed this train is doing
 * now can ask anything of it: the gentle stopping distance from that speed,
 * plus two tiles of margin, and never more than the driver can see (the
 * player's setting; "best" reaches half a large map, as far as a heavy train
 * braking by the physics can need). Shared by
 * the ceiling that brakes for what is on the road and the look-ahead that
 * extends the road, so that the road is extended before the ceiling has
 * reason to brake for its end.
 */
static int GentleLookAhead(const Train *v)
{
	/* How far the driver can see from the cab, by the player's one setting
	 * (vehicle.train_braking): off sees as far as braking needs; on is a
	 * fixed number of tiles, and that distance is what makes a train fail
	 * to brake -- it sees the signal late and brakes longer. */
	static constexpr int SIGHT_TILES[] = {128, 5, 10, 15, 20};
	int sight = SIGHT_TILES[std::min<uint>(TrainBrakingSetting(v), std::size(SIGHT_TILES) - 1)];
	return std::min<int>(GentleStoppingReach(v), sight * TILE_SIZE);
}

/**
 * The speed ceiling that lets this train brake gently for whatever fixed
 * thing is next on its road, instead of hitting it at full speed and
 * shedding a tenth of its speed a tick.
 *
 * What counts as a fixed thing is what a driver reads off the line ahead:
 * the end of the train's own reservation (a red, a rake it is going to
 * couple to, the end of the platform it is booked into) is a stop; a red
 * block signal on its way is a stop at that signal; a level crossing asks
 * for the crossing speed by the tile before it (the same two thirds as the
 * flat ceiling in GetCurrentMaxSpeed(), which this replaces the run-up to).
 * Nothing else: the ceiling only ever moves for one of those, so a train on
 * clear line runs at line speed and a train that has to slow does it once,
 * from the right distance, and arrives at the thing at the speed the thing
 * asks for. Stops inside a station are the station code's own and are left
 * to it.
 *
 * The road is followed from the leading end as far as the reservation goes,
 * or, on line worked by block signals where nothing is reserved, as far as
 * the next red. Bounded by the distance the train would need from where it
 * is: past that nothing ahead can ask anything of it yet.
 *
 * @param v the train, front of its consist
 * @param moving_front its leading end
 * @return the ceiling, or INT32_MAX for nothing to slow for
 */
/**
 * The speed of another train standing or running on @p tile, if there is one
 * and it is not this train's own.
 *
 * A train ahead is the one thing on the line that a signal does not have to
 * say anything about: it may sit on booked line beyond a green signal, or be
 * the rake a collector was sent to fetch. Its own speed is what to come down
 * to -- nought for one standing still, which is a gentle stop behind it, and
 * its speed for one running, which is falling in behind.
 *
 * Only trains going the same way count. One coming the other way on the same
 * line is not something to match speed with; the signals and the end of the
 * booking are what stop this train, as they always did.
 *
 * And only trains that are in the way. A tile is not a place -- it holds up to
 * six pieces of track, and two of them can pass each other without touching:
 * the two halves of a bend (upper and lower, left and right) are two separate
 * lines that happen to share a square. A train on one of them is no more in
 * the way than a train on the next field. Asked of the whole tile, this braked
 * every train that passed another one on the parallel line, and only ever on
 * the four headings a train has on a half-tile bend -- which is exactly where
 * two trains can share a tile -- while the same pair passing on straight track
 * went by at speed. The player found that and said which four headings they
 * were, which is what named the cause.
 *
 * @param v the train asking
 * @param tile the tile to look at
 * @param exitdir the way this train is heading through it
 * @param ours the trackdirs this train may take through the tile
 * @return that train's speed, or -1 for nobody in the way
 */
static int SpeedOfTrainOn(const Train *v, TileIndex tile, DiagDirection exitdir, TrackdirBits ours)
{
	/* Whatever this train may run over on that tile, plus whatever crosses it:
	 * both are in its way, and nothing else on the tile is. */
	TrackBits mine = TrackdirBitsToTrackBits(ours);
	TrackBits in_the_way = mine;
	for (Track t : mine) in_the_way |= TrackCrossesTracks(t);

	for (const Vehicle *u : VehiclesOnTile(tile)) {
		if (u->type != VehicleType::Train) continue;
		const Train *other = Train::From(u);
		if (other->First() == v) continue;
		/* A vehicle in a shed or inside a bore stands on no track of this
		 * tile's; those two are read elsewhere and are left alone here. */
		if (other->track != Track::Depot && other->track != Track::Wormhole &&
				!other->track.Any(in_the_way)) {
			continue;
		}
		if (other->cur_speed > 0) {
			/* Going the same way, read off the vehicle standing on this very
			 * tile: the head of that train is tiles further on by now and may
			 * be round a curve, so its heading says nothing about the
			 * direction through here. */
			Trackdir other_td = other->GetVehicleTrackdir();
			if (other_td == Trackdir::Invalid) return 0;
			if (TrackdirToExitdir(other_td) != exitdir) return 0;
		}
		return other->cur_speed;
	}
	return -1;
}

/**
 * How far along a direction of travel a point lies, in pixels. The number
 * itself means nothing; the difference between two of them is the distance
 * from the first to the second, positive when the second is further on.
 *
 * @param dir the way the train is going
 * @param x,y the point
 */
static int AlongDir(DiagDirection dir, int x, int y)
{
	switch (dir) {
		case DiagDirection::NE: return -x;
		case DiagDirection::SW: return x;
		case DiagDirection::NW: return -y;
		default: return y;
	}
}

/** The same for the middle of a tile. */
static int AlongDirOfTile(DiagDirection dir, TileIndex tile)
{
	return AlongDir(dir, TileX(tile) * TILE_SIZE + TILE_SIZE / 2, TileY(tile) * TILE_SIZE + TILE_SIZE / 2);
}

/**
 * The nearest train inside a bore beyond a given point, and its speed.
 *
 * A train in a tunnel or on a bridge is not on either mouth to be found
 * there, and the tiles between them are not walked: a path follower crosses
 * the whole thing in one step. So the trains are asked instead, which is
 * cheap because it is only ever done for a signalled bore -- an unsignalled
 * one is booked end to end by whoever is in it, and nobody else can be
 * coming up behind to need the answer.
 *
 * @param v the train asking
 * @param mouth the mouth this train is heading in by
 * @param from the point to measure from, as AlongDir() gives it
 * @param[out] gap_px how far beyond @p from that train is
 * @return that train's speed, or -1 for nobody in there
 */
static int SpeedOfTrainInBore(const Train *v, TileIndex mouth, int from, int *gap_px)
{
	if (!IsTunnelBridgeSignalled(mouth)) return -1;
	DiagDirection dir = GetTunnelBridgeDirection(mouth);
	TileIndex other = GetOtherTunnelBridgeEnd(mouth);

	const Train *found = nullptr;
	int best = 0;
	for (const Train *t : Train::Iterate()) {
		if (t->track != Track::Wormhole) continue;
		if (t->tile != mouth && t->tile != other) continue;
		if (t->First() == v) continue;
		int at = AlongDir(dir, t->x_pos, t->y_pos) - from;
		if (at < 0) continue; // behind us, or behind the mouth we are coming to
		if (found == nullptr || at < best) { found = t; best = at; }
	}
	if (found == nullptr) return -1;

	*gap_px = best;
	/* One that went in by the same mouth is going our way and is fallen in
	 * behind at its own speed. One that went in by the other is coming at us,
	 * and the only thing to do about that is stand still. */
	return found->tile == mouth ? found->cur_speed : 0;
}

/**
 * How far into a signalled bore the train in front has to be before another
 * may follow it in, in pixels.
 *
 * Two tiles. Inside a bore there is no track to book and no signal to stand
 * at, so the whole of what keeps the one behind off the back of the one in
 * front is the distance it goes in with and the braking that holds it. Two
 * tiles is enough for the one coming in to see the one ahead and match its
 * speed before it has gone anywhere, and short enough that a bore of four
 * tiles can still hold two trains -- which is most of the bridges a player
 * builds.
 */
static constexpr int BORE_HEADWAY = TILE_SIZE * 2;

/** And how close one may ever get to the other in there before it stops dead. */
static constexpr int BORE_MIN_GAP = TILE_SIZE;

/**
 * Whether anybody is inside this bore.
 *
 * Not the same question as whether anything stands on its mouths: a train in
 * a tunnel or on a bridge is hidden between them and is not on either tile to
 * be found there. What it keeps is the mouth it went in by, so the trains are
 * asked.
 *
 * @param tile either mouth
 */
bool IsTunnelBridgeOccupied(TileIndex tile)
{
	if (!IsTileType(tile, TileType::TunnelBridge)) return false;
	TileIndex other = GetOtherTunnelBridgeEnd(tile);

	for (const Train *t : Train::Iterate()) {
		if (t->track != Track::Wormhole) continue;
		if (t->tile == tile || t->tile == other) return true;
	}
	return false;
}

/**
 * Whether a train may go into this bore behind the one already in it.
 *
 * A tunnel or a bridge used to be one block from end to end: whoever booked
 * it had the whole of it, and the next train waited outside however long the
 * thing was. A signal on the mouth makes it a stretch of line like any other,
 * and this says when the next train may have it.
 *
 * Three things have to hold. There has to be somebody in there already -- a
 * bore that is booked but still empty belongs to a train that is on its way to
 * it, and letting a second one in would mean two trains arriving at the same
 * mouth. Everybody in there has to have gone in by this mouth, because a train
 * coming the other way is a head-on collision and nothing else. And the
 * nearest of them has to be #BORE_HEADWAY in, with nothing of it left standing
 * on the mouth.
 *
 * @param entry the mouth the train would go in by
 * @return true if it may
 */
bool TunnelBridgeCanFollowIn(TileIndex entry)
{
	if (!IsTileType(entry, TileType::TunnelBridge)) return false;
	if (!HasTunnelBridgeSignal(entry, TunnelBridgeSignal::Entry)) return false;

	TileIndex other = GetOtherTunnelBridgeEnd(entry);

	/* Nobody has the bore, so there is nobody to follow -- and the ordinary
	 * booking has it anyway. Asked first because what follows walks every
	 * vehicle in the game, and this is asked while a path is being searched. */
	if (!HasTunnelBridgeReservation(entry) && !HasTunnelBridgeReservation(other)) return false;

	DiagDirection dir = GetTunnelBridgeDirection(entry);
	int mouth = AlongDirOfTile(dir, entry);

	int nearest = INT32_MAX;
	for (const Train *t : Train::Iterate()) {
		if (t->track != Track::Wormhole) continue;
		if (t->tile != entry && t->tile != other) continue;
		/* Somebody in there going the other way. */
		if (t->tile != entry) return false;
		nearest = std::min(nearest, AlongDir(dir, t->x_pos, t->y_pos) - mouth);
	}

	if (nearest == INT32_MAX) return false; // nobody in there: booked by one still coming
	if (nearest < BORE_HEADWAY) return false;

	/* A long train's head is in there while its tail is still on the ramp, and
	 * the ramp is one tile like any other. The hidden part of it is on this
	 * tile too as far as the map is concerned, so only what is still visible
	 * counts. */
	for (const Vehicle *u : VehiclesOnTile(entry)) {
		if (u->type != VehicleType::Train) continue;
		if (Train::From(u)->track != Track::Wormhole) return false;
	}
	return true;
}

/**
 * Whether a train inside a bore has to stand where it is, because what is in
 * front of it in there is within #BORE_MIN_GAP.
 *
 * This is the last thing between two trains in one tunnel and it has to be a
 * real stop, not a slower speed. Everywhere else on the railway a train is
 * brought to a stand by the ground: its booking ends, the tile boundary it
 * may not cross is the end of it, and TrainApproachingLineEnd() sees to the
 * run-up. A bore has none of that -- no tiles, no signal, nothing but the
 * pixels between the two -- so the braking ceiling was all there was, and a
 * ceiling cannot stop anything: it may not go below CEILING_FLOOR (a ceiling
 * of nought divides the smoke by zero), and anything above nought carries the
 * follower into the back of the leader a pixel a tick. Which is what happened
 * the moment the player stopped the first train inside a tunnel: seven pixels
 * apart is a collision, and the second train crept the last nine.
 *
 * So the hold is on the movement itself and not on the speed. Its answer is
 * read once a tick, before the train is moved (see TrainLocoHandler()); while
 * it holds, the train does not advance at all, whatever its speed works out
 * to be.
 *
 * "In front" is the bore and the mouth it is coming out of. A train standing
 * on the far mouth is not in the bore -- it is on an ordinary tile -- but to
 * a train inside there is nothing between them either, and the player's first
 * train came to a stand on exactly that tile.
 *
 * @param consist the train asking, its head
 * @param moving_front its leading end
 */
static bool TrainHeldInBore(const Train *consist, const Train *moving_front)
{
	if (moving_front->track != Track::Wormhole) return false;

	TileIndex entry = moving_front->tile;
	if (!IsTileType(entry, TileType::TunnelBridge)) return false;
	if (!IsTunnelBridgeSignalled(entry)) return false;

	DiagDirection dir = GetTunnelBridgeDirection(entry);
	TileIndex other = GetOtherTunnelBridgeEnd(entry);
	int here = AlongDir(dir, moving_front->x_pos, moving_front->y_pos);

	for (const Train *t : Train::Iterate()) {
		if (t->First() == consist) continue;
		bool in_bore = t->track == Track::Wormhole && (t->tile == entry || t->tile == other);
		bool on_far_mouth = t->track != Track::Wormhole && t->tile == other;
		if (!in_bore && !on_far_mouth) continue;

		int at = AlongDir(dir, t->x_pos, t->y_pos) - here;
		if (at >= 0 && at < BORE_MIN_GAP) return true;
	}
	return false;
}

/**
 * Is the block behind a path signal taken -- booked by somebody, or with a
 * train in it, on the way through or across it? A path signal is red until
 * somebody books a way through it, so its red alone says nothing; this is what
 * would keep it red when this train gets there.
 *
 * The block is read up to the next signal, the end of the line or a junction
 * with nothing booked (where the way on is not settled), and no further than
 * the warning looks (IsPathSignalWarning()).
 *
 * @param v the train asking, its head
 * @param tile the signal's tile
 * @param td the trackdir the signal faces along
 */
static bool PathBeyondSignalTaken(const Train *v, TileIndex tile, Trackdir td);

/**
 * Does the driver still have in mind what the last signal he passed told him?
 * The player's setting (vehicle.train_warning_memory): "never forgets, with
 * ETCS" always does; otherwise for so many tiles past the signal.
 *
 * @param v the train, front of its consist
 */
static bool DriverRemembersSignal(const Train *v)
{
	static constexpr uint MEMORY_TILES[] = {UINT8_MAX, 20, 15, 10, 5, 3};
	/* The driver's own memory (Train::driver_memory) or the game's. */
	uint8_t own = DriverOf(v)->driver_memory;
	uint memory = std::min<uint>(own != 0 ? own - 1 : _settings_game.vehicle.train_warning_memory, std::size(MEMORY_TILES) - 1);
	if (memory == 0) return true;
	return v->tiles_past_signal < MEMORY_TILES[memory];
}

static bool PathBeyondSignalTaken(const Train *v, TileIndex tile, Trackdir td)
{
	CFollowTrackRail ft(v, GetAllCompatibleRailTypes(v->railtypes));
	for (int i = 0; i < 24; i++) {
		if (!ft.Follow(tile, td)) return false;
		TrackBits in_the_way = TrackdirBitsToTrackBits(ft.new_td_bits);
		for (Track t : TrackdirBitsToTrackBits(ft.new_td_bits)) in_the_way |= TrackCrossesTracks(t);
		if (GetReservedTrackbits(ft.new_tile).Any(in_the_way)) return true;
		if (SpeedOfTrainOn(v, ft.new_tile, ft.exitdir, ft.new_td_bits) >= 0) return true;
		if (ft.new_td_bits.Count() != 1) return false;
		tile = ft.new_tile;
		td = FindFirstTrackdir(ft.new_td_bits);
		if (IsTileType(tile, TileType::Railway) && HasSignalOnTrackdir(tile, td)) return false;
	}
	return false;
}

/** The way a train goes along a piece of track, as a vehicle's direction. */
static Direction TrackdirTravelDirection(Trackdir td)
{
	switch (td) {
		case Trackdir::X_NE: return Direction::NE;
		case Trackdir::Y_SE: return Direction::SE;
		case Trackdir::Upper_E: case Trackdir::Lower_E: return Direction::E;
		case Trackdir::Left_S: case Trackdir::Right_S: return Direction::S;
		case Trackdir::X_SW: return Direction::SW;
		case Trackdir::Y_NW: return Direction::NW;
		case Trackdir::Upper_W: case Trackdir::Lower_W: return Direction::W;
		default: return Direction::N; // Left_N, Right_N
	}
}

/** A bend of the line: how far it is from the train's leading end, pixels (in the train below nought), and which way it turns. */
struct LineBend {
	int px;
	DirDiff turn;
};

/**
 * The game's own speed limit for a bend of the line (Train::GetCurveSpeedLimit()) from its figure: the rail type's
 * advantage in curves, a tilting train's, the train's own modifier -- the same steps as the game takes.
 * @param v the train, its head
 * @param raw the figure of the bend: 61, 88, or the one of the straight between two bends
 */
static int CurveLimitOf(const Train *v, int raw)
{
	int max_speed = raw;
	const RailTypeInfo *rti = GetRailTypeInfo(GetRailType(v->tile));
	max_speed += (max_speed / 2) * rti->curve_speed;
	if (v->tcache.cached_tilt) max_speed += max_speed / 5;
	max_speed += (max_speed * v->tcache.cached_curve_speed_mod) / 256;
	return Clamp(max_speed, 2, static_cast<int>(UINT16_MAX));
}

/**
 * Ask the braking ceiling for the curves the train is in and those ahead of it (vehicle.train_brake_for_curves):
 * the speed the game will hold it to there (Train::GetCurveSpeedLimit()), from where the curve begins. The game
 * reads a curve off the train's own parts, so it holds the train only once two bends are in it, and brakes it then
 * hard; the driver sees the bends coming and brakes for them by the braking table, to come in at that speed.
 *
 * As the game counts: two bends of 45 degrees the same way, the straight between them in lengths of a vehicle
 * (the shorter, the slower: 88 for the game's own curve, more for a gentle one); two within a vehicle's length
 * either way, 88; a bend of 90 degrees, 61; an S with more between its bends, nothing. Only bends the train is long
 * enough to have both of in it at once -- a short train the game never holds in a curve.
 * @param v the train, its head
 * @param bends the bends, in the train and ahead of it; sorted here
 * @param ask the braking ceiling's ask(target, pixels)
 */
template <typename Ask>
static void AskCurves(const Train *v, std::vector<LineBend> &bends, Ask ask)
{
	std::sort(bends.begin(), bends.end(), [](const LineBend &a, const LineBend &b) { return a.px < b.px; });
	const int length = v->gcache.cached_total_length;
	auto quarter = [](DirDiff d) { return d == DirDiff::Left45 || d == DirDiff::Right45; };
	for (size_t i = 0; i < bends.size(); i++) {
		const LineBend &b = bends[i];
		if (b.turn == DirDiff::Left90 || b.turn == DirDiff::Right90) {
			if (length > static_cast<int>(VEHICLE_LENGTH)) ask(CurveLimitOf(v, 61), std::max(b.px, 0));
			continue;
		}
		if (!quarter(b.turn) || i + 1 >= bends.size()) continue;
		const LineBend &n = bends[i + 1];
		if (!quarter(n.turn)) continue;
		const int between = n.px - b.px;
		/* Both in the train at once: a part before the first, one between, one past the second. */
		if (between >= length - static_cast<int>(VEHICLE_LENGTH)) continue;
		int raw;
		if (between <= static_cast<int>(VEHICLE_LENGTH)) {
			raw = 88;
		} else if (n.turn == b.turn) {
			const int lengths = Clamp(CeilDiv(between, VEHICLE_LENGTH), 1, 12);
			raw = 232 - (13 - lengths) * (13 - lengths);
		} else {
			continue;
		}
		ask(CurveLimitOf(v, raw), std::max(b.px, 0));
	}
}

static int BrakingCeiling(const Train *v, const Train *moving_front)
{
	if (moving_front->track == Track::Depot) return INT32_MAX;

	/* How far ahead is worth looking: see GentleLookAhead(). */
	int look_px = GentleLookAhead(v);

	TileIndex tile;
	Trackdir td;
	int px;
	/* Never below the slowest the game itself lets a train roll up to a line
	 * end (_breakdown_speeds' last entry): the stop is the road-end code's,
	 * not the ceiling's, and a ceiling of nought divides the smoke effect by
	 * zero (crash20260914151914, ShowVisualEffect(): cur_speed * 3 / max). */
	constexpr int CEILING_FLOOR = 15;
	int ceiling = INT32_MAX;
	auto ask = [&](int target, int at_px) {
		ceiling = std::min(ceiling, std::max(SpeedAllowedFor(v, target, at_px), CEILING_FLOOR));
	};

	if (moving_front->track == Track::Wormhole) {
		/* Inside a bore there are no tiles to read: the train is hidden
		 * somewhere between two mouths and v->tile is the one it went in by,
		 * which is behind it. The walk starts again at the far mouth and how
		 * far that is comes off the train's own position. Before that, what
		 * is in the bore with it -- which no tile can be asked about. */
		TileIndex entry = moving_front->tile;
		if (!IsTileType(entry, TileType::TunnelBridge)) return INT32_MAX;
		DiagDirection dir = GetTunnelBridgeDirection(entry);
		int here = AlongDir(dir, moving_front->x_pos, moving_front->y_pos);

		int gap = 0;
		int ahead = SpeedOfTrainInBore(v, entry, here, &gap);
		if (ahead >= 0) {
			ask(ahead, gap);
			return ceiling;
		}

		tile = GetOtherTunnelBridgeEnd(entry);
		td = DiagDirToDiagTrackdir(dir);
		px = AlongDirOfTile(dir, tile) + TILE_SIZE / 2 - here;
		if (px <= 0) return INT32_MAX; // already at the mouth; the tiles take over next tick
	} else {
		td = moving_front->GetVehicleTrackdir();
		if (td == Trackdir::Invalid) return INT32_MAX;
		tile = moving_front->tile;

		/* Pixels left on the tile the leading end is on, along its axis; a
		 * curved piece is half a tile, so half of it. */
		px = TILE_SIZE / 2;
		if (IsDiagonalTrackdir(td)) {
			switch (TrackdirToExitdir(td)) {
				case DiagDirection::NE: px = moving_front->x_pos & 0xF; break;
				case DiagDirection::SW: px = 0xF - (moving_front->x_pos & 0xF); break;
				case DiagDirection::NW: px = moving_front->y_pos & 0xF; break;
				case DiagDirection::SE: px = 0xF - (moving_front->y_pos & 0xF); break;
				default: break;
			}
		}
	}

	constexpr int CROSSING_SPEED_FLOOR = 34;
	int crossing_speed = std::max(v->vcache.cached_max_speed * 2 / 3, CROSSING_SPEED_FLOOR);
	/* The crossing is the player's to switch off (the setting the flat ceiling
	 * in GetCurrentMaxSpeed() answers to); the stops are not. */
	bool slow_for_crossing = _settings_game.vehicle.train_slow_for_level_crossing;

	/* The bends of the curves the train is in, from its parts, the way the game reads them; those ahead are added
	 * as the line is read. */
	const bool curves = _settings_game.vehicle.train_brake_for_curves;
	static std::vector<LineBend> bends;
	bends.clear();
	if (curves) {
		const bool backwards = moving_front != v;
		int pos = 0;
		for (const Train *u = moving_front;;) {
			const Train *w = backwards ? u->Previous() : u->Next();
			if (w == nullptr) break;
			pos += u->gcache.cached_veh_length;
			DirDiff turn = DirDifference(u->direction, w->direction);
			if (turn != DirDiff::Same) bends.push_back({-pos, turn});
			u = w;
		}
	}

	CFollowTrackRail ft(v, GetAllCompatibleRailTypes(v->railtypes));
	int entered_at = 0; // distance at which the tile the walk is on was entered
	int last_signal_px = -1; // distance at which the last signal facing this train was passed
	bool on_our_booking = true; // every tile so far is booked to this train
	/* Through how many signals the driver reads the line ahead: his own
	 * number or the player's setting (vehicle.train_driver_signals,
	 * DriverSignalCount()), counted from the train. It used to be the number
	 * of signals that show the warning before a red; the player split the two:
	 * how many masts light up is the line's, how many the driver reads is his.
	 * The player's rule: one yellow, he knows the next signal and no more;
	 * two, the one after it as well; three, far. Past those he knows nothing,
	 * however close together they stand and however far he sees -- a first
	 * go let every signal he could see tell him about the ones after it, and
	 * on closely spaced signals he braked for a red five signals off, with
	 * two greens and two yellows still in front of him (the player's
	 * screenshot).
	 *
	 * Those signals he knows even beyond his sight -- the last signal he
	 * passed told him -- for as long as he remembers it (vehicle.
	 * train_warning_memory, DriverRemembersSignal()); once he has forgotten,
	 * only those he sees. Never further than a stop could ask anything of the
	 * train at all.
	 *
	 * Only with "brake, fail to brake and crash" on -- off, the driver already
	 * sees as far as braking needs, and nothing there changes. */
	const bool read_warning = IsSignalOverrunOn(v);
	const int warning_signals = DriverSignalCount(v);
	const int reach_px = read_warning ? GentleStoppingReach(v) : look_px;
	const bool remembers = read_warning && DriverRemembersSignal(v);
	int signals_read = 0;
	for (int step = 0; (px < look_px || (remembers && px < reach_px)) && step < 160; step++) {
		if (!ft.Follow(tile, td)) {
			/* End of line: a stop at the edge. */
			ask(0, px);
			break;
		}

		/* A tunnel or bridge is crossed in one step; its far end is that
		 * much further. Read as a tile, a signal nineteen tiles off beyond a
		 * tunnel was braked for three tiles short of the portal (measured on
		 * the player's save). */
		if (ft.is_tunnel || ft.is_bridge) {
			/* What is in there cannot be read off the mouths, and the tiles
			 * between them are never walked, so the trains are asked. */
			int gap = 0;
			int inside = SpeedOfTrainInBore(v, ft.old_tile, AlongDirOfTile(ft.exitdir, ft.old_tile), &gap);
			if (inside >= 0) {
				ask(inside, px + gap);
				break;
			}
			px += ft.tiles_skipped * TILE_SIZE;
		}

		if (IsRailDepotTile(ft.new_tile)) {
			/* A shed: in at the shed speed (the depot limit in
			 * GetCurrentMaxSpeed()) and no further -- the follower would
			 * turn round in it and read the train's own road backwards. */
			ask(61, px);
			break;
		}

		/* Anybody standing or running on the tile ahead is a thing to ease
		 * down to, whether the line says so or not: a rake a collector was
		 * sent to fetch stands on line that is booked to it and shows nothing
		 * red, and a train just beyond a green signal is a train all the same.
		 * Its own speed is the target, so falling in behind a moving one is a
		 * roll, not a stop and a fresh start. */
		/* Which way this train would go on through that tile: what it has
		 * booked there, or else whatever the tile offers from this side. The
		 * answer is wanted here, before the trains on the tile are asked about,
		 * because "in the way" means in the way of this train's own road. */
		TrackdirBits ours_here = ft.new_td_bits & TrackBitsToTrackdirBits(GetReservedTrackbits(ft.new_tile));
		if (ours_here.None()) ours_here = ft.new_td_bits;

		int ahead = SpeedOfTrainOn(v, ft.new_tile, ft.exitdir, ours_here);
		if (ahead >= 0) {
			/* One that is moving is fallen in behind at its own speed. One
			 * standing still is stopped short of -- but where depends on
			 * whether this train may go up to it. On line booked to this
			 * train it may, and must: that is how a collector pulls up
			 * against the rake it was sent to fetch. Off its own booking it
			 * will be brought up at the signal that protects the other train,
			 * and braking to a stand on the train itself left it arriving
			 * there still doing a third of line speed (measured: 48 at the
			 * signal, then the game's own dead stop). */
			int at = (ahead > 0 || on_our_booking || last_signal_px < 0) ? px : last_signal_px;
			ask(ahead, at);
			break;
		}

		if (ft.is_station) {
			/* A platform is crossed in one step, and where this train is to
			 * stop on it is the station code's own business. A train standing
			 * on it is not: the step lands on the platform's far end, and only
			 * that tile was asked above. With "brake, fail to brake and crash"
			 * on, the driver reads every tile of it -- sent past a red with the
			 * button in the train's window, a light engine did not see the
			 * engine standing on the first tile of the platform four tiles
			 * ahead, pulled away to 60 and hit it (measured). Off, as it was. */
			if (read_warning && ft.tiles_skipped > 0) {
				TileIndexDiff step = TileOffsByDiagDir(ft.exitdir);
				TileIndex on = TileAdd(ft.new_tile, -step * ft.tiles_skipped);
				bool stood = false;
				for (int k = 0; k < ft.tiles_skipped; k++, on = TileAdd(on, step)) {
					int other = SpeedOfTrainOn(v, on, ft.exitdir, ft.new_td_bits);
					if (other < 0) continue;
					int at = px + k * TILE_SIZE;
					ask(other, (other > 0 || on_our_booking || last_signal_px < 0) ? at : last_signal_px);
					stood = true;
					break;
				}
				if (stood) break;
			}
			px += (ft.tiles_skipped + 1) * TILE_SIZE;
			if (ft.new_td_bits.Count() != 1) break;
			tile = ft.new_tile;
			td = FindFirstTrackdir(ft.new_td_bits);
			continue;
		}

		/* Which way on: what this train has booked, where it has booked
		 * anything, otherwise the only way there is. A junction with nothing
		 * booked ends the look: which way the train will go is not settled,
		 * and a signal down one of the ways says nothing about the other. */
		TrackdirBits reserved = ft.new_td_bits & TrackBitsToTrackdirBits(GetReservedTrackbits(ft.new_tile));
		if (reserved.None()) {
			on_our_booking = false;
		} else if (!on_our_booking) {
			/* Past the end of this train's own road and somebody has booked
			 * this ground: that is a stop, and the last place to stand is the
			 * tile before it. Every tile from here on is somebody else's, so
			 * there is nothing further to read. */
			ask(0, entered_at);
			break;
		}
		TrackdirBits onward = reserved.Any() ? reserved : ft.new_td_bits;
		if (onward.Count() != 1) break;
		Trackdir next_td = FindFirstTrackdir(onward);

		if (curves) {
			DirDiff turn = DirDifference(TrackdirTravelDirection(next_td), TrackdirTravelDirection(td));
			if (turn != DirDiff::Same) bends.push_back({px, turn});
		}

		if (slow_for_crossing && IsLevelCrossingTile(ft.new_tile)) {
			/* At the crossing speed by the tile before the crossing. */
			ask(crossing_speed, entered_at);
		}

		if (IsTileType(ft.new_tile, TileType::Railway) && HasSignalOnTrackdir(ft.new_tile, next_td) &&
				GetSignalStateByTrackdir(ft.new_tile, next_td) == SignalState::Red) {
			/* A red signal: the train stops short of its tile, at the end of
			 * the tile before (see TrainCheckIfLineEnds()).
			 *
			 * Read off the line, not off this train's booking. The booking
			 * only ever runs to the next signal, and reading its end as a stop
			 * had every train braking for every signal on its way; asking for
			 * the road far enough ahead to know cured that, but a train then
			 * held three blocks at once and nothing could follow it closely
			 * (measured on the player's save: seventeen tiles held, three
			 * signals). A driver reads the signals instead, and the booking is
			 * left as the game has always laid it.
			 *
			 * A path signal is the exception, and only past this train's own
			 * road. Such a signal is red until somebody books a way through
			 * it, so its red says nothing at all about whether this train may
			 * pass -- on an empty line every signal ahead is red until the
			 * train reaches the one before it. Braking for them had a train
			 * alone on a clear line slowing at every block: measured on the
			 * player's save, 98 down to 48 and back every four tiles, which is
			 * the spacing of his signals. What a train cannot pass is ground
			 * somebody else has booked or is standing on, and both are read
			 * above. A block signal keeps its meaning: its red is the block's
			 * own state and nobody has to book anything for it to clear. */
			if (on_our_booking || !IsPbsSignal(GetSignalType(ft.new_tile, TrackdirToTrack(next_td)))) {
				ask(0, px);
				break;
			}
			/* Read by him and a path signal: its red means something only if
			 * the ground behind it really is taken, and that the driver cannot
			 * see from here -- so what the signals told him is read as that.
			 * Nobody behind it: it clears when he gets to it. */
			if (read_warning && PathBeyondSignalTaken(v, ft.new_tile, next_td)) {
				ask(0, px);
				break;
			}
		}

		if (IsTileType(ft.new_tile, TileType::Railway) && HasSignalOnTrackdir(ft.new_tile, next_td)) {
			last_signal_px = px;
			/* That many signals read, and no further. */
			if (read_warning && ++signals_read >= warning_signals) break;
		}

		entered_at = px;
		px += IsDiagonalTrackdir(next_td) ? TILE_SIZE : TILE_SIZE / 2;
		tile = ft.new_tile;
		td = next_td;
	}
	if (curves) AskCurves(v, bends, ask);
	return ceiling;
}

/**
 * Is the player's stop button what is bringing this train to a stand, with
 * "brake, fail to brake and crash" switched on (vehicle.train_braking)?
 *
 * Then nobody is driving it any more: the driver who reads the signals and the
 * platform ahead and eases the train down for them (BrakingCeiling(), the
 * station approach) has been told to stop, and the train simply brakes with
 * what its brakes can do -- weaker than they can, by the player's setting.
 * Whether that is enough before the next red is the player's lookout. Without
 * the setting a stopped train is driven down exactly as before.
 *
 * Realistic acceleration only: the original model has no driver reading ahead
 * at all, and every train in it relies on being stopped dead at a red.
 *
 * @param v the train, front of its consist
 * @return true if the train is rolling to a stand on the player's stop
 */
static bool IsBrakingOnPlayersStop(const Train *v)
{
	return IsSignalOverrunOn(v) &&
			_settings_game.vehicle.train_acceleration_model == AccelerationModel::Realistic &&
			v->vehstatus.Test(VehState::Stopped) && v->cur_speed > 0;
}

/**
 * The speed at a red signal above which, with the setting on, a train is not
 * stopped dead there but runs past. Just above what the driver brings a train
 * down to for a stop (CEILING_FLOOR in BrakingCeiling(), 15): a train that
 * braked for the red arrives at that crawl and the last metre is the dead stop
 * as always; one still doing more has not braked for it. 25 is 40 km/h.
 */
static constexpr int OVERRUN_SPEED = 25;

/**
 * The speed a train held to a speed from its cab goes at on sight, up to wagons standing on its line (WagonsOnSight()):
 * what a driver brings a train down to for a stop (CEILING_FLOOR in BrakingCeiling()), so it comes to them at a crawl
 * and the last metre is the dead stop.
 */
static constexpr int ON_SIGHT_SPEED = 15;

static const Train *WagonsOnSight(const Train *consist);

/**
 * Does this train, arriving at a red signal, run past it?
 *
 * "Brake, fail to brake and crash": a red no longer stops a fast train on the
 * spot. What stays is which reds count. A block signal is the block's own
 * state and the driver brakes for it, so a train that reaches one still going
 * fast has failed to brake -- whoever is driving. A path signal is red until
 * somebody books a way through it, and the driver of a running train is
 * deliberately not told to brake for those (see BrakingCeiling()), so for a
 * running train its red is still the dead stop it always was -- unless the
 * driver had seen something ahead to stop for and was braking for it, and
 * braking at a train's own rate did not get him down in time: then he has
 * failed to brake like anybody else (the player's case: a branch taken
 * away under a loaded train at the last moment, an engine standing straight
 * ahead). A train the player has stopped, which is no longer booking
 * anything, runs past one as well.
 *
 * Marks the train (overran_red, overran_on_stop) so that a crash that follows
 * is known for what it is. The marks come off once the train stands.
 *
 * @param first the train, front of its consist
 * @param path_signal whether the red is a path signal
 * @param where the signal's tile, for the trace
 * @param speed the speed it arrives at -- asked for, because a failed booking
 *              has already stopped the train dead by the time this is asked
 *              (MarkTrainAsStuck()), and the caller kept what it was doing
 * @return true if the train runs on past the red
 */
static bool RunsPastRedSignal(Train *first, bool path_signal, TileIndex where, int speed)
{
	if (!IsSignalOverrunOn(first)) return false;
	if (_settings_game.vehicle.train_acceleration_model != AccelerationModel::Realistic) return false;
	if (speed <= OVERRUN_SPEED) return false;
	bool on_stop = first->vehstatus.Test(VehState::Stopped);
	bool was_braking = first->driver_ceiling < speed;
	if (path_signal && !on_stop && !was_braking) return false;

	first->overran_red = true;
	first->overran_on_stop = on_stop;
	if (_show_train_orientation) {
		IConsolePrint(CC_WARNING, "Vlak {}: NEDOBRZDIL - projel cervenou na ({},{}) rychlosti {}{}", first->unitnumber,
				TileX(where), TileY(where), speed, on_stop ? " (po stopce)" : "");
	}
	return true;
}

int Train::GetCurrentMaxSpeed() const
{
	const Train *moving_front = this->GetMovingFront();
	int max_speed = _settings_game.vehicle.train_acceleration_model == AccelerationModel::Original ?
			this->gcache.cached_max_track_speed :
			this->tcache.cached_max_curve_speed;

	/* Nobody drives a train the player has stopped, with the setting on: no
	 * easing down for the platform either. See IsBrakingOnPlayersStop(). */
	bool driven = !IsBrakingOnPlayersStop(this) && !this->cab_driven;
	this->driver_ceiling = INT32_MAX;

	if (driven && _settings_game.vehicle.train_acceleration_model == AccelerationModel::Realistic && IsRailStationTile(moving_front->tile)) {
		StationID sid = GetStationIndex(moving_front->tile);
		/* A train sent to couple stops on its partner's platform and nowhere
		 * else at that station; the other platforms are line to it (see the
		 * arrival check in VehicleEnterTile_Station()). */
		bool stops_here = this->current_order.ShouldStopAtStation(this, sid) &&
				(!this->current_order.ShouldGoToCouple() || IsCouplePartnerOnPlatform(this, moving_front->tile));
		if (stops_here) {
			int station_ahead;
			int station_length;
			int stop_at = GetTrainStopLocation(sid, moving_front->tile, moving_front, &station_ahead, &station_length);

			/* The distance to go is whatever is still ahead of the train minus the
			 * distance from the train's stop location to the end of the platform */
			int distance_to_go = station_ahead / TILE_SIZE - (station_length - stop_at) / TILE_SIZE;

			if (distance_to_go > 0) {
				int st_max_speed = 120;

				int delta_v = this->cur_speed / (distance_to_go + 1);
				if (max_speed > (this->cur_speed - delta_v)) {
					st_max_speed = this->cur_speed - (delta_v / 10);
				}

				st_max_speed = std::max(st_max_speed, 25 * distance_to_go);
				max_speed = std::min(max_speed, st_max_speed);
			}
		}
	}

	for (const Train *u = this; u != nullptr; u = u->Next()) {
		if (_settings_game.vehicle.train_acceleration_model == AccelerationModel::Realistic && u->track == Track::Depot) {
			constexpr int DEPOT_SPEED_LIMIT = 61;
			max_speed = std::min(max_speed, DEPOT_SPEED_LIMIT);
			break;
		}

		/* Vehicle is on the middle part of a bridge. */
		if (u->track == Track::Wormhole && !u->vehstatus.Test(VehState::Hidden)) {
			max_speed = std::min<int>(max_speed, GetBridgeSpec(GetBridgeType(u->tile))->speed);
		}
	}

	/* Ease down for a level crossing and take it at two thirds of what the train
	 * can do. A train crossing a road at full line speed is the one place where
	 * the game asks nothing of a driver who in life would be looking out for the
	 * barriers being down and for whatever is still on the crossing.
	 *
	 * Two tiles out the ceiling drops to two thirds and stays there, rather than
	 * easing down over a longer run: a train that shaves a little off over half a
	 * dozen tiles is a train that looks like it is doing nothing at all, and the
	 * point of slowing down for a crossing is that it can be seen. The braking
	 * itself is still the game's own -- a ceiling below the current speed is what
	 * makes a train brake. Once its leading end is on the crossing there is
	 * nothing ahead to slow for and it opens up again. */
	if (_settings_game.vehicle.train_slow_for_level_crossing && !this->cab_driven &&
			_settings_game.vehicle.train_acceleration_model == AccelerationModel::Realistic) {
		constexpr int CROSSING_LOOK_AHEAD = 2;
		/* Two thirds of what the train can do, but never below this: a slow
		 * train easing off to a crawl for every crossing would spend its life
		 * doing it, and a shunter that already cannot reach this has nothing to
		 * ease off from. The game counts speed in the imperial unit, so this is
		 * 55 km/h. */
		constexpr int CROSSING_SPEED_FLOOR = 34;
		int crossing_speed = std::max(this->vcache.cached_max_speed * 2 / 3, CROSSING_SPEED_FLOOR);
		if (max_speed > crossing_speed && DistanceToLevelCrossingAhead(moving_front, CROSSING_LOOK_AHEAD) >= 0) {
			max_speed = crossing_speed;
		}
	}

	/* Brake gently, from the right distance, for whatever fixed thing is next
	 * on the road: see BrakingCeiling(). Realistic model only, like the
	 * crossing ceiling above, which this is the run-up to. */
	if (driven && _settings_game.vehicle.train_acceleration_model == AccelerationModel::Realistic && this->cur_speed > 0) {
		this->driver_ceiling = BrakingCeiling(this, moving_front);
		max_speed = std::min(max_speed, this->driver_ceiling);
	}

	/* Driven from its cab, the player keeps to the speeds: no order, no limit of the arrows holds it. */
	if (!this->cab_driven) max_speed = std::min<int>(max_speed, this->current_order.GetMaxSpeed());

	/* Held to a speed from its cab and going on sight up to wagons on its line (WagonsOnSight()): at a crawl. The game
	 * drives it, and nothing else of the game's brings it down for wagons no road is booked to. */
	if (!this->cab_driven && this->cab_speed_limit != 0 && WagonsOnSight(this) != nullptr) max_speed = std::min<int>(max_speed, ON_SIGHT_SPEED);

	/* If the train is going backwards, without a leading cab, restrict its speed. */
	if (!moving_front->CanLeadTrain()) {
		constexpr int BACKWARDS_NO_CAB_SPEED_LIMIT = 42;
		max_speed = std::min<int>(max_speed, BACKWARDS_NO_CAB_SPEED_LIMIT);
	}

	return std::min<int>({max_speed, static_cast<int>(this->gcache.cached_max_track_speed), this->cab_driven ? INT32_MAX : this->CabSpeedLimitInternal()});
}

/** Update acceleration of the train from the cached power and weight. */
void Train::UpdateAcceleration()
{
	assert(this->IsFrontEngine() || this->IsFreeWagon());

	uint power = this->gcache.cached_power;
	uint weight = this->gcache.cached_weight;
	assert(weight != 0);
	this->acceleration = Clamp(power / weight * 4, 1, 255);
}

/**
 * Get the offset for train image when it is used as cursor.
 * @return The offset in horizontal direction.
 */
int Train::GetCursorImageOffset() const
{
	if (this->gcache.cached_veh_length != 8 && this->flags.Test(VehicleRailFlag::Flipped) && !EngInfo(this->engine_type)->misc_flags.Test(EngineMiscFlag::RailFlips)) {
		int reference_width = TRAININFO_DEFAULT_VEHICLE_WIDTH;

		const Engine *e = this->GetEngine();
		if (e->GetGRF() != nullptr && IsCustomVehicleSpriteNum(e->VehInfo<RailVehicleInfo>().image_index)) {
			reference_width = e->GetGRF()->traininfo_vehicle_width;
		}

		return ScaleSpriteTrad((this->gcache.cached_veh_length - (int)VEHICLE_LENGTH) * reference_width / (int)VEHICLE_LENGTH);
	}
	return 0;
}

/**
 * Get the width of a train vehicle image in the GUI.
 * @param offset Additional offset for positioning the sprite; set to nullptr if not needed
 * @return Width in pixels
 */
int Train::GetDisplayImageWidth(Point *offset) const
{
	int reference_width = TRAININFO_DEFAULT_VEHICLE_WIDTH;
	int vehicle_pitch = 0;

	const Engine *e = this->GetEngine();
	if (e->GetGRF() != nullptr && IsCustomVehicleSpriteNum(e->VehInfo<RailVehicleInfo>().image_index)) {
		reference_width = e->GetGRF()->traininfo_vehicle_width;
		vehicle_pitch = e->GetGRF()->traininfo_vehicle_pitch;
	}

	if (offset != nullptr) {
		if (this->flags.Test(VehicleRailFlag::Flipped) && !EngInfo(this->engine_type)->misc_flags.Test(EngineMiscFlag::RailFlips)) {
			offset->x = ScaleSpriteTrad(((int)this->gcache.cached_veh_length - (int)VEHICLE_LENGTH / 2) * reference_width / (int)VEHICLE_LENGTH);
		} else {
			offset->x = ScaleSpriteTrad(reference_width) / 2;
		}
		offset->y = ScaleSpriteTrad(vehicle_pitch);
	}
	return ScaleSpriteTrad(this->gcache.cached_veh_length * reference_width / VEHICLE_LENGTH);
}

static SpriteID GetDefaultTrainSprite(uint8_t spritenum, Direction direction)
{
	assert(IsValidImageIndex<VehicleType::Train>(spritenum));
	return ((to_underlying(direction) + _engine_sprite_add[spritenum]) & _engine_sprite_and[spritenum]) + _engine_sprite_base[spritenum];
}

/**
 * Which piece of an articulated unit a flipped piece draws itself as.
 *
 * A wagon drawn in several pieces is one picture cut up along the vehicle: the
 * set hangs the front of the wagon on its first piece, the middle on the next
 * and so on, each cut placed by where that piece stands in the unit. Flipping
 * a vehicle -- direction reversed, Flipped set, nothing moved on the ground --
 * is the ordinary bookkeeping for one that has been coupled up the other way
 * round, and for a one-piece vehicle GetImage() makes the picture come out
 * unchanged by drawing the sprite for the opposite direction. Piece by piece
 * that goes wrong: once the pieces have traded places on the ground
 * (ReverseConsistOrder()) the piece carrying the front of the wagon stands at
 * its back, and paints the front there, mirrored. The player saw two wagons
 * drawn over each other, one each way. Vanilla knows this much and refuses to
 * flip an articulated vehicle in the depot at all (CmdReverseTrainDirection()).
 *
 * The picture that belongs at a flipped piece's place is the mirrored picture
 * of the piece that stood there before it -- the one the same distance from
 * the other end. So that is whose sprite is drawn: piece i draws as piece
 * n-1-i, for the opposite direction, at its own spot. For a unit whose pieces
 * are the same length two by two from the ends -- the ordinary shape: a long
 * wagon between two invisible stubs, a body between two like cabs -- that is
 * to the pixel the picture it had before it was flipped, which is what
 * flipping promises. Only when the mirror piece is flipped the same way: a
 * unit whose pieces are flipped apart from each other is nothing this code
 * ever writes, and is left to draw itself.
 *
 * @param piece the piece about to be drawn
 * @return the piece whose sprite it draws -- itself, or its mirror in the unit
 */
/** Whether a flipped piece draws its mirror piece at all; off, it draws itself, as it used to. Console 'testzrcadlo', for measuring the difference. */
bool _mirror_flipped_pieces = true;

const Train *PieceDrawnAs(const Train *piece)
{
	if (!_mirror_flipped_pieces || !piece->flags.Test(VehicleRailFlag::Flipped)) return piece;
	const Train *head = piece->GetFirstEnginePart();
	if (!head->HasArticulatedPart()) return piece;

	uint n = 0;
	uint i = 0;
	for (const Train *p = head; ; p = p->GetNextArticulatedPart()) {
		if (p == piece) i = n;
		n++;
		if (!p->HasArticulatedPart()) break;
	}
	const Train *mirror = head;
	for (uint k = n - 1 - i; k > 0; k--) mirror = mirror->GetNextArticulatedPart();
	if (!mirror->flags.Test(VehicleRailFlag::Flipped)) return piece;
	return mirror;
}

/**
 * The picture of a St carrying marijuana (IsGreenLayerWagon()): the wagon as
 * its set draws it carrying coal, and every picture over the wagon itself --
 * the load, which the set draws as a picture of its own -- drawn green
 * (GreenLayerSprite()); or, where the set draws the load into the wagon's own
 * picture, what the loaded picture has and the empty one has not
 * (GreenLoadedSprite()). Coal because marijuana is a cargo the set never heard
 * of: a set picks its pictures by the cargo the wagon carries, so for the
 * length of the drawing the wagon is said to carry coal, the way the refit
 * window says a wagon carries what it is about to be fitted for. In a game
 * without coal the borrowed set is told the slot its translation table gives
 * coal instead (_wagon_exception_forced_slot), where it drew one, and any
 * other set draws whatever it draws an unknown cargo as.
 * @param drawn the piece drawn
 * @param direction the direction to draw it in
 * @param image_type where it is drawn
 * @param result the pictures
 */
static void GetGreenLayerWagonSprite(const Train *drawn, Direction direction, EngineImageType image_type, VehicleSpriteSeq *result)
{
	const Engine *e = drawn->GetEngine();
	CargoType coal = GetCargoTypeByLabel(CT_COAL);
	uint16_t coal_slot = UINT16_MAX;
	if (!IsValidCargoType(coal) && e->has_drawn_cargoes && e->GetGRF() != nullptr) {
		const std::vector<CargoLabel> &labels = e->GetGRF()->cargo_list;
		auto it = std::ranges::find(labels, CT_COAL);
		if (it != labels.end() && static_cast<size_t>(it - labels.begin()) < e->drawn_slots.size() && e->drawn_slots.test(it - labels.begin())) {
			coal_slot = static_cast<uint16_t>(it - labels.begin());
		}
	}
	{
		Train *as_coal = const_cast<Train *>(drawn);
		AutoRestoreBackup cargo(as_coal->cargo_type, IsValidCargoType(coal) ? coal : as_coal->cargo_type);
		AutoRestoreBackup forced(_wagon_exception_forced_slot, coal_slot != UINT16_MAX ? coal_slot : _wagon_exception_forced_slot);
		GetCustomVehicleSprite(drawn, direction, image_type, result);
	}
	if (result->count > 1) {
		/* Only a wagon with something in it has a load to turn green. A set
		 * may draw a layer over an empty wagon too -- GETS draws an empty
		 * picture there, but a picture of anything else would have come out
		 * green, the wagon itself included; the player's word was that the
		 * green must not run into the wagon. */
		if (drawn->cargo.StoredCount() == 0) return;
		for (uint i = 1; i < result->count; i++) result->seq[i].sprite = GreenLayerSprite(result->seq[i].sprite);
		return;
	}
	/* One picture: the set draws the load into the wagon itself (CZTR Wagons
	 * 1.0.0 does). The same wagon empty tells the load from the wagon, and
	 * what differs is drawn green. */
	if (result->count != 1 || drawn->cargo.StoredCount() == 0) return;
	VehicleSpriteSeq empty;
	{
		Train *as_coal = const_cast<Train *>(drawn);
		AutoRestoreBackup cargo(as_coal->cargo_type, IsValidCargoType(coal) ? coal : as_coal->cargo_type);
		AutoRestoreBackup forced(_wagon_exception_forced_slot, coal_slot != UINT16_MAX ? coal_slot : _wagon_exception_forced_slot);
		AutoRestoreBackup as_empty(_resolve_vehicle_as_empty, true);
		GetCustomVehicleSprite(drawn, direction, image_type, &empty);
	}
	if (empty.count == 1 && empty.seq[0].sprite != result->seq[0].sprite) {
		result->seq[0].sprite = GreenLoadedSprite(result->seq[0].sprite, empty.seq[0].sprite);
	}
}

/**
 * Get the sprite to display the train.
 * @param direction Direction of view/travel.
 * @param image_type Visualisation context.
 * @param result Sprite sequence to add the to be drawn sprites to.
 */
void Train::GetImage(Direction direction, EngineImageType image_type, VehicleSpriteSeq *result) const
{
	/* A flipped piece of an articulated unit is drawn as its mirror piece, see
	 * PieceDrawnAs(); everything below reads the picture off 'drawn'. */
	const Train *drawn = PieceDrawnAs(this);
	uint8_t spritenum = drawn->spritenum;

	if (this->flags.Test(VehicleRailFlag::Flipped)) direction = ReverseDir(direction);

	if (IsCustomVehicleSpriteNum(spritenum)) {
		if (spritenum == CUSTOM_VEHICLE_SPRITENUM_REVERSED) direction = ReverseDir(direction);
		/* A set's wagon carrying marijuana is one the player named -- the St
		 * and U of CZTR, the Eanos and Eaos of GETS; no other takes it
		 * (IsGreenLayerWagon(), asked when the sets were loaded) -- unless the
		 * set knows the cargo itself and draws it. */
		const GRFFile *grf = drawn->GetEngine()->GetGRF();
		if (grf != nullptr && IsValidCargoType(drawn->cargo_type) && CargoSpec::Get(drawn->cargo_type)->label == CT_MARIJUANA &&
				std::ranges::find(grf->cargo_list, CT_MARIJUANA) == grf->cargo_list.end()) {
			GetGreenLayerWagonSprite(drawn, direction, image_type, result);
			if (result->IsValid()) return;
		}
		GetCustomVehicleSprite(drawn, direction, image_type, result);
		if (result->IsValid()) return;

		/* A wagon of the borrowed set whose chains found no picture is drawn as itself
		 * carrying a cargo its author did draw, resolved through the wagon's own chains so
		 * that the picture turns with the track like any other. The set draws by the
		 * cargo's translation slot and by the year the wagon was built, and which slots
		 * have a picture differs from era to era, so no one substitute cargo can be picked
		 * at load; instead the cargoes whose slots were drawn at all are simply tried, and
		 * the first that resolves in this wagon's era is kept as the first to try next
		 * time.
		 *
		 * Failing every one of those, the wagon's purchase-list picture -- guaranteed to
		 * exist, the buy menu shows it, but drawn from a single viewpoint so it does not
		 * turn with the track. And a piece with no purchase picture either draws nothing
		 * at all: the set builds its long wagons from invisible articulated parts,
		 * deliberately a single transparent pixel, and the ordinary fallback would paint a
		 * whole extra vehicle where the set wants empty air. See
		 * ApplyWagonCargoException(). */
		if (drawn->GetEngine()->has_drawn_cargoes) {
			Engine *e = Engine::Get(drawn->engine_type);

			auto resolves_as = [&](uint16_t slot) {
				if (slot == UINT16_MAX) return false;
				AutoRestoreBackup forced(_wagon_exception_forced_slot, slot);
				GetCustomVehicleSprite(drawn, direction, image_type, result);
				return result->IsValid();
			};

			/* Slots, not cargoes: the drawn slot may belong to a cargo this game does not
			 * have at all, so there may be no cargo to impersonate -- but the switches
			 * only read the slot byte, and the slot itself is always there to present. */
			if (resolves_as(e->disguise_slot)) return;
			for (uint16_t slot = 0; slot < 256; slot++) {
				if (slot == e->disguise_slot || !e->drawn_slots.test(slot)) continue;
				if (resolves_as(slot)) {
					e->disguise_slot = slot;
					return;
				}
			}

			GetCustomVehicleIcon(drawn->engine_type, direction, image_type, result);
			if (result->IsValid()) return;

			result->Set(SPR_EMPTY);
			return;
		}

		spritenum = drawn->GetEngine()->original_image_index;
	}

	assert(IsValidImageIndex<VehicleType::Train>(spritenum));
	SpriteID sprite = GetDefaultTrainSprite(spritenum, direction);

	/* Drawn loaded once it is at least half full -- and only if it is carrying
	 * something at all. Half of a capacity of one is nought, and nought is what
	 * an empty wagon holds, so a wagon that takes a single unit was drawn with
	 * its load on its back from the day it was bought.
	 *
	 * A wagon carrying a road vehicle is never drawn loaded whatever it holds:
	 * what it is carrying is drawn on its back as the vehicle it is, and the
	 * load the original graphics would put there is a heap of steel under the
	 * lorry. (CT_ROLA, see road_on_rail.h.) */
	if (drawn->cargo_type != _road_vehicle_cargo && drawn->cargo.StoredCount() > 0 &&
			drawn->cargo.StoredCount() >= drawn->cargo_cap / 2U) {
		sprite += _wagon_full_adder[spritenum];
		/* Marijuana in a coal truck's picture is drawn green (green_load.h). */
		if (CargoSpec::Get(drawn->cargo_type)->label == CT_MARIJUANA) sprite = GreenLoadSprite(sprite);
	}

	result->Set(sprite);
}

/**
 * The pictures of an original wagon, empty and loaded, one pair per picture
 * of a direction, for the ones with a loaded picture at all (green_load.h).
 * @param image_index the wagon's picture
 * @return empty and loaded, pair by pair
 */
std::vector<std::pair<SpriteID, SpriteID>> WagonLoadPictures(uint8_t image_index)
{
	std::vector<std::pair<SpriteID, SpriteID>> pictures;
	if (!IsValidImageIndex<VehicleType::Train>(image_index) || _wagon_full_adder[image_index] == 0) return pictures;
	for (Direction dir : EnumRange(Direction::Begin, Direction::End)) {
		SpriteID empty = GetDefaultTrainSprite(image_index, dir);
		if (std::ranges::find(pictures, empty, &std::pair<SpriteID, SpriteID>::first) != std::end(pictures)) continue;
		pictures.emplace_back(empty, empty + _wagon_full_adder[image_index]);
	}
	return pictures;
}

/**
 * The icon of a rail engine facing a direction, for the 3D preview that turns
 * (three_d_preview_gui.cpp); GetRailIcon() is the one the purchase list uses,
 * facing west.
 * @param engine the engine
 * @param rear_head the rear head of a multiheaded engine
 * @param dir the direction it faces
 * @param[in,out] y the vertical position, moved by the set's pitch
 * @param image_type where the picture is shown
 * @param[out] result the sprites
 */
void GetTrainIcon(EngineID engine, bool rear_head, Direction dir, int &y, EngineImageType image_type, VehicleSpriteSeq *result)
{
	const Engine *e = Engine::Get(engine);
	uint8_t spritenum = e->VehInfo<RailVehicleInfo>().image_index;

	if (IsCustomVehicleSpriteNum(spritenum)) {
		GetCustomVehicleIcon(engine, dir, image_type, result);
		if (result->IsValid()) {
			if (e->GetGRF() != nullptr) {
				y += ScaleSpriteTrad(e->GetGRF()->traininfo_vehicle_pitch);
			}
			return;
		}

		spritenum = Engine::Get(engine)->original_image_index;
	}

	if (rear_head) spritenum++;

	result->Set(GetDefaultTrainSprite(spritenum, dir));
}

static void GetRailIcon(EngineID engine, bool rear_head, int &y, EngineImageType image_type, VehicleSpriteSeq *result)
{
	const Engine *e = Engine::Get(engine);
	Direction dir = rear_head ? Direction::E : Direction::W;
	uint8_t spritenum = e->VehInfo<RailVehicleInfo>().image_index;

	if (IsCustomVehicleSpriteNum(spritenum)) {
		GetCustomVehicleIcon(engine, dir, image_type, result);
		if (result->IsValid()) {
			if (e->GetGRF() != nullptr) {
				y += ScaleSpriteTrad(e->GetGRF()->traininfo_vehicle_pitch);
			}
			return;
		}

		spritenum = Engine::Get(engine)->original_image_index;
	}

	if (rear_head) spritenum++;

	result->Set(GetDefaultTrainSprite(spritenum, Direction::W));
}

void DrawTrainEngine(int left, int right, int preferred_x, int y, EngineID engine, PaletteID pal, EngineImageType image_type)
{
	const GRFFile *grf = Engine::Get(engine)->GetGRF();
	int vehicle_width = ScaleSpriteTrad(grf == nullptr ? TRAININFO_DEFAULT_VEHICLE_WIDTH : grf->traininfo_vehicle_width);

	if (RailVehInfo(engine)->railveh_type == RailVehicleType::Multihead) {
		int yf = y;
		int yr = y;

		VehicleSpriteSeq seqf, seqr;
		GetRailIcon(engine, false, yf, image_type, &seqf);
		GetRailIcon(engine, true, yr, image_type, &seqr);

		Rect rectf, rectr;
		seqf.GetBounds(&rectf);
		seqr.GetBounds(&rectr);

		preferred_x = Clamp(preferred_x,
				left - UnScaleGUI(rectf.left) + vehicle_width / 2,
				right - UnScaleGUI(rectr.right) - (vehicle_width - vehicle_width / 2));

		seqf.Draw(preferred_x - vehicle_width / 2, yf, pal, pal == PALETTE_CRASH);
		seqr.Draw(preferred_x + (vehicle_width - vehicle_width / 2), yr, pal, pal == PALETTE_CRASH);
	} else {
		VehicleSpriteSeq seq;
		GetRailIcon(engine, false, y, image_type, &seq);

		Rect rect;
		seq.GetBounds(&rect);
		preferred_x = Clamp(preferred_x,
				left - UnScaleGUI(rect.left),
				right - UnScaleGUI(rect.right));

		seq.Draw(preferred_x, y, pal, pal == PALETTE_CRASH);
	}
}

/**
 * Get the size of the sprite of a train sprite heading west, or both heads (used for lists).
 * @param engine The engine to get the sprite from.
 * @param[out] width The width of the sprite.
 * @param[out] height The height of the sprite.
 * @param[out] xoffs Number of pixels to shift the sprite to the right.
 * @param[out] yoffs Number of pixels to shift the sprite downwards.
 * @param image_type Context the sprite is used in.
 */
void GetTrainSpriteSize(EngineID engine, uint &width, uint &height, int &xoffs, int &yoffs, EngineImageType image_type)
{
	int y = 0;

	VehicleSpriteSeq seq;
	GetRailIcon(engine, false, y, image_type, &seq);

	Rect rect;
	seq.GetBounds(&rect);

	width  = UnScaleGUI(rect.Width());
	height = UnScaleGUI(rect.Height());
	xoffs  = UnScaleGUI(rect.left);
	yoffs  = UnScaleGUI(rect.top);

	if (RailVehInfo(engine)->railveh_type == RailVehicleType::Multihead) {
		const GRFFile *grf = Engine::Get(engine)->GetGRF();
		int vehicle_width = ScaleSpriteTrad(grf == nullptr ? TRAININFO_DEFAULT_VEHICLE_WIDTH : grf->traininfo_vehicle_width);

		GetRailIcon(engine, true, y, image_type, &seq);
		seq.GetBounds(&rect);

		/* Calculate values relative to an imaginary center between the two sprites. */
		width = vehicle_width + UnScaleGUI(rect.right) - xoffs;
		height = std::max<uint>(height, UnScaleGUI(rect.Height()));
		xoffs  = xoffs - vehicle_width / 2;
		yoffs  = std::min(yoffs, UnScaleGUI(rect.top));
	}
}

/**
 * Get a list of free wagons in a depot.
 * @param tile Tile of depot.
 * @return List of free wagons, sorted by vehicle index.
 */
static std::vector<VehicleID> GetFreeWagonsInDepot(TileIndex tile)
{
	std::vector<VehicleID> free_wagons;

	for (Vehicle *v : VehiclesOnTile(tile)) {
		if (v->type != VehicleType::Train) continue;
		if (v->vehstatus.Test(VehState::Crashed)) continue;
		if (!Train::From(v)->IsFreeWagon()) continue;

		free_wagons.push_back(v->index);
	}

	/* Sort by vehicle index for consistency across clients. */
	std::ranges::sort(free_wagons);
	return free_wagons;
}

/**
 * Build a railroad wagon.
 * @param flags    type of operation.
 * @param tile     tile of the depot where rail-vehicle is built.
 * @param e        the engine to build.
 * @param[out] ret the vehicle that has been built.
 * @return the cost of this operation or an error.
 */
static CommandCost CmdBuildRailWagon(DoCommandFlags flags, TileIndex tile, const Engine *e, Vehicle **ret)
{
	const RailVehicleInfo *rvi = &e->VehInfo<RailVehicleInfo>();

	/* Check that the wagon can drive on the track in question */
	if (!IsCompatibleRail(rvi->railtypes, GetRailType(tile))) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		Train *v = Train::Create();
		*ret = v;
		v->spritenum = rvi->image_index;

		v->engine_type = e->index;
		v->gcache.first_engine = EngineID::Invalid(); // needs to be set before first callback

		DiagDirection dir = GetRailDepotDirection(tile);

		v->direction = DiagDirToDir(dir);
		v->tile = tile;

		int x = TileX(tile) * TILE_SIZE | _vehicle_initial_x_fract[dir];
		int y = TileY(tile) * TILE_SIZE | _vehicle_initial_y_fract[dir];

		v->x_pos = x;
		v->y_pos = y;
		v->z_pos = GetSlopePixelZ(x, y, true);
		v->owner = _current_company;
		v->track = Track::Depot;
		v->vehstatus = {VehState::Hidden, VehState::DefaultPalette};

		v->SetWagon();

		v->SetFreeWagon();
		InvalidateWindowData(WindowClass::VehicleDepot, v->tile);

		v->cargo_type = e->GetDefaultCargoType();
		assert(IsValidCargoType(v->cargo_type));
		v->cargo_cap = rvi->capacity;
		v->refit_cap = 0;

		v->railtypes = rvi->railtypes;

		v->date_of_last_service = TimerGameEconomy::date;
		v->date_of_last_service_newgrf = TimerGameCalendar::date;
		v->build_year = TimerGameCalendar::year;
		v->sprite_cache.sprite_seq.Set(SPR_IMG_QUERY);
		v->random_bits = Random();

		v->group_id = DEFAULT_GROUP;

		auto prob = TestVehicleBuildProbability(v, BuildProbabilityType::Reversed);
		if (prob.has_value()) v->flags.Set(VehicleRailFlag::Flipped, prob.value());
		AddArticulatedParts(v);

		v->UpdatePosition();
		v->First()->ConsistChanged(CCF_ARRANGE);
		UpdateTrainGroupID(v->First());

		CheckConsistencyOfArticulatedVehicle(v);

		/* Try to connect the vehicle to one of free chains of wagons. */
		for (VehicleID vehicle : GetFreeWagonsInDepot(tile)) {
			if (vehicle == v->index) continue;

			const Train *w = Train::Get(vehicle);
			if (w->engine_type != v->engine_type) continue; ///< Must be same type
			if (w->First() == v) continue; ///< Don't connect to ourself

			if (Command<Commands::MoveRailVehicle>::Do(DoCommandFlag::Execute, v->index, w->Last()->index, true).Succeeded()) {
				break;
			}
		}
	}

	return CommandCost();
}

/**
 * Move all free vehicles in the depot to the train.
 * @param u The train to move the free vehicles to.
 */
void NormalizeTrainVehInDepot(const Train *u)
{
	assert(u->IsEngine());
	for (VehicleID vehicle : GetFreeWagonsInDepot(u->tile)) {
		/* The other way round from FindGoodVehiclePos(), and the same rule: a
		 * newly built engine gathers the loose wagons standing in the shed, and
		 * the ones another engine is already coming for are not loose. */
		if (IsRakeClaimedForCoupling(Train::Get(vehicle))) continue;
		/* Never another company's, in a shed of tracks shared (rail_sharing.h). */
		if (Train::Get(vehicle)->owner != u->owner) continue;
		if (Command<Commands::MoveRailVehicle>::Do(DoCommandFlag::Execute, vehicle, u->index, true).Failed()) {
			break;
		}
	}
}

static void AddRearEngineToMultiheadedTrain(Train *v)
{
	Train *u = Train::Create();
	v->value >>= 1;
	u->value = v->value;
	u->direction = v->direction;
	u->owner = v->owner;
	u->tile = v->tile;
	u->x_pos = v->x_pos;
	u->y_pos = v->y_pos;
	u->z_pos = v->z_pos;
	u->track = Track::Depot;
	u->vehstatus = v->vehstatus;
	u->vehstatus.Reset(VehState::Stopped);
	u->spritenum = v->spritenum + 1;
	u->cargo_type = v->cargo_type;
	u->cargo_subtype = v->cargo_subtype;
	u->cargo_cap = v->cargo_cap;
	u->refit_cap = v->refit_cap;
	u->railtypes = v->railtypes;
	u->engine_type = v->engine_type;
	u->date_of_last_service = v->date_of_last_service;
	u->date_of_last_service_newgrf = v->date_of_last_service_newgrf;
	u->build_year = v->build_year;
	u->sprite_cache.sprite_seq.Set(SPR_IMG_QUERY);
	u->random_bits = Random();
	v->SetMultiheaded();
	u->SetMultiheaded();
	v->SetNext(u);
	auto prob = TestVehicleBuildProbability(u, BuildProbabilityType::Reversed);
	if (prob.has_value()) u->flags.Set(VehicleRailFlag::Flipped, prob.value());
	u->UpdatePosition();

	/* Now we need to link the front and rear engines together */
	v->other_multiheaded_part = u;
	u->other_multiheaded_part = v;
}

/**
 * Make a steam engine's tender into that engine's rear head, so that the pair
 * can be turned round in the list the way a two-headed engine can.
 *
 * An engine and its tender come out of a set as one vehicle with one
 * articulated part, and a list is turned round unit by unit: an articulated
 * part follows its head whichever way the unit stands on the rails, so such a
 * list cannot be turned round at all. Meeting a rake nose first, the list
 * would then end at the tender while the engine is what physically stands
 * against the wagons, and the walk that closes the gap after a coupling
 * pulled the tender through the engine. That coupling had to be refused.
 *
 * A two-headed engine has no such trouble: its two heads are two vehicles,
 * and turning the list round swaps their roles and nothing on the ground
 * (SwapDualHeadRoles()). So the tender becomes a rear head. It keeps its own
 * engine type, and with it its own picture; it contributes nothing -- no
 * power, no weight, no running cost -- exactly as the articulated part it
 * was; and the engine is not halved the way a real dual head's is, since it
 * is the whole engine. Both carry VehicleRailFlag::TenderPair so that every
 * place which treats dual heads specially can tell this pair from a real
 * one, and so that the pair is found again on load
 * (ConnectMultiheadedTrains()); the tender alone carries
 * VehicleRailFlag::Tender, because which of the two is the tender is a fact
 * about the vehicle and not about its place in the list -- turned round, the
 * tender is the front head and the engine the rear one.
 *
 * Only an engine with exactly one articulated part. A longer articulated
 * engine keeps its parts and the refusal: turning such a unit round would
 * mean the parts trading places on the ground, and for an engine that is
 * visible.
 *
 * Nothing is asked of the set: the player wants this for every set, and no
 * set is going to be rewritten for it.
 *
 * @param engine the engine, just built with its parts, or freshly loaded
 * @return whether it was made into a pair
 */
bool MakeTenderRearHead(Train *engine)
{
	if (!engine->IsEngine() || engine->IsMultiheaded() || engine->IsArticulatedPart()) return false;
	if (!engine->HasArticulatedPart()) return false;
	Train *tender = engine->GetNextArticulatedPart();
	if (tender->HasArticulatedPart()) return false;

	tender->ClearArticulatedPart();
	tender->SetMultiheaded();
	engine->SetMultiheaded();
	tender->flags.Set(VehicleRailFlag::TenderPair);
	engine->flags.Set(VehicleRailFlag::TenderPair);
	tender->flags.Set(VehicleRailFlag::Tender);
	engine->other_multiheaded_part = tender;
	tender->other_multiheaded_part = engine;
	return true;
}

/**
 * Build a railroad vehicle.
 * @param flags    type of operation.
 * @param tile     tile of the depot where rail-vehicle is built.
 * @param e        the engine to build.
 * @param[out] ret the vehicle that has been built.
 * @return the cost of this operation or an error.
 */
CommandCost CmdBuildRailVehicle(DoCommandFlags flags, TileIndex tile, const Engine *e, Vehicle **ret)
{
	const RailVehicleInfo *rvi = &e->VehInfo<RailVehicleInfo>();

	if (rvi->railveh_type == RailVehicleType::Wagon) return CmdBuildRailWagon(flags, tile, e, ret);

	/* Check if depot and new engine uses the same kind of tracks *
	 * We need to see if the engine got power on the tile to avoid electric engines in non-electric depots */
	if (!HasPowerOnRail(rvi->railtypes, GetRailType(tile))) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		DiagDirection dir = GetRailDepotDirection(tile);
		int x = TileX(tile) * TILE_SIZE + _vehicle_initial_x_fract[dir];
		int y = TileY(tile) * TILE_SIZE + _vehicle_initial_y_fract[dir];

		Train *v = Train::Create();
		*ret = v;
		v->direction = DiagDirToDir(dir);
		v->tile = tile;
		v->owner = _current_company;
		v->x_pos = x;
		v->y_pos = y;
		v->z_pos = GetSlopePixelZ(x, y, true);
		v->track = Track::Depot;
		v->vehstatus = {VehState::Hidden, VehState::Stopped, VehState::DefaultPalette};
		v->spritenum = rvi->image_index;
		v->cargo_type = e->GetDefaultCargoType();
		assert(IsValidCargoType(v->cargo_type));
		v->cargo_cap = rvi->capacity;
		v->refit_cap = 0;
		v->last_station_visited = StationID::Invalid();
		v->last_loading_station = StationID::Invalid();

		v->engine_type = e->index;
		v->gcache.first_engine = EngineID::Invalid(); // needs to be set before first callback

		v->reliability = e->reliability;
		v->reliability_spd_dec = e->reliability_spd_dec;
		v->max_age = e->GetLifeLengthInDays();

		v->railtypes = rvi->railtypes;

		v->SetServiceInterval(Company::Get(_current_company)->settings.vehicle.servint_trains);
		v->date_of_last_service = TimerGameEconomy::date;
		v->date_of_last_service_newgrf = TimerGameCalendar::date;
		v->build_year = TimerGameCalendar::year;
		v->sprite_cache.sprite_seq.Set(SPR_IMG_QUERY);
		v->random_bits = Random();

		if (e->flags.Test(EngineFlag::ExclusivePreview)) v->vehicle_flags.Set(VehicleFlag::BuiltAsPrototype);
		v->SetServiceIntervalIsPercent(Company::Get(_current_company)->settings.vehicle.servint_ispercent);

		v->group_id = DEFAULT_GROUP;

		v->SetFrontEngine();
		v->SetEngine();

		auto prob = TestVehicleBuildProbability(v, BuildProbabilityType::Reversed);
		if (prob.has_value()) v->flags.Set(VehicleRailFlag::Flipped, prob.value());
		v->UpdatePosition();

		if (rvi->railveh_type == RailVehicleType::Multihead) {
			AddRearEngineToMultiheadedTrain(v);
		} else {
			AddArticulatedParts(v);
		}

		v->ConsistChanged(CCF_ARRANGE);
		UpdateTrainGroupID(v);

		/* Asked about the parts as the set made them and once the consist
		 * has settled its capacities -- before a tender is made into a rear
		 * head and stops counting as a part. Asked after the conversion, the
		 * walk stopped short of the tender, the refit masks no longer added
		 * up to the purchase list's, and the set was blamed for it: a warning
		 * on every steam engine bought, and with it vanilla's pause on a set
		 * error, which is what froze the rig. */
		CheckConsistencyOfArticulatedVehicle(v);
		if (MakeTenderRearHead(v)) v->ConsistChanged(CCF_ARRANGE);
	}

	return CommandCost();
}

static Train *FindGoodVehiclePos(const Train *src)
{
	EngineID eng = src->engine_type;

	for (VehicleID vehicle : GetFreeWagonsInDepot(src->tile)) {
		Train *dst = Train::Get(vehicle);

		/* Not onto a rake an engine is already on its way for. A wagon built
		 * in a shed looks for a chain of its own kind to join, and a reserved
		 * rake is exactly that -- so a player buying wagons while a collector
		 * was on the way had them jump into the reserved row, and the engine
		 * arrived and took the lot. What is spoken for is closed. */
		if (IsRakeClaimedForCoupling(dst)) continue;
		/* Nor onto another company's: in a shed of tracks shared both may stand (rail_sharing.h). */
		if (dst->owner != src->owner) continue;

		/* check so all vehicles in the line have the same engine. */
		Train *t = dst;
		while (t->engine_type == eng) {
			t = t->Next();
			if (t == nullptr) return dst;
		}
	}

	return nullptr;
}

/** Helper type for lists/vectors of trains */
typedef std::vector<Train *> TrainList;

/**
 * Make a backup of a train into a train list.
 * @param list to make the backup in
 * @param t    the train to make the backup of
 */
static void MakeTrainBackup(TrainList &list, Train *t)
{
	for (; t != nullptr; t = t->Next()) list.push_back(t);
}

/**
 * Restore the train from the backup list.
 * @param list the train to restore.
 */
static void RestoreTrainBackup(TrainList &list)
{
	/* No train, nothing to do. */
	if (list.empty()) return;

	Train *prev = nullptr;
	/* Iterate over the list and rebuild it. */
	for (Train *t : list) {
		if (prev != nullptr) {
			prev->SetNext(t);
		} else if (t->Previous() != nullptr) {
			/* Make sure the head of the train is always the first in the chain. */
			t->Previous()->SetNext(nullptr);
		}
		prev = t;
	}
}

/**
 * Remove the given wagon from its consist.
 * @param part the part of the train to remove.
 * @param chain whether to remove the whole chain.
 */
static void RemoveFromConsist(Train *part, bool chain = false)
{
	Train *tail;

	if (chain) {
		/* We're moving several vehicles, find the last one in the chain. */
		tail = part;
		while (tail->Next() != nullptr) tail = tail->Next();
	} else {
		/* We're just moving one vehicle, but make sure we get all the articulated parts. */
		tail = part->GetLastEnginePart();
	}

	/* Unlink at the front, but make it point to the next
	 * vehicle after the to be remove part. */
	if (part->Previous() != nullptr) part->Previous()->SetNext(tail->Next());

	/* Unlink at the back */
	tail->SetNext(nullptr);
}

/**
 * Inserts a chain into the train at dst.
 * @param dst   the place where to append after.
 * @param chain the chain to actually add.
 */
static void InsertInConsist(Train *dst, Train *chain)
{
	/* We do not want to add something in the middle of an articulated part. */
	assert(dst != nullptr && (dst->Next() == nullptr || !dst->Next()->IsArticulatedPart()));

	chain->Last()->SetNext(dst->Next());
	dst->SetNext(chain);
}

/**
 * Normalise the dual heads in the train, i.e. if one is
 * missing move that one to this train.
 * @param t the train to normalise.
 */
static void NormaliseDualHeads(Train *t)
{
	for (; t != nullptr; t = t->GetNextVehicle()) {
		if (!t->IsMultiheaded() || !t->IsEngine()) continue;

		/* A steam engine's tender made into its rear head (MakeTenderRearHead())
		 * is not a second cab for the far end of the train: it stays glued to
		 * the engine, and wagons hang off the tender. The rule below -- the
		 * rear head goes behind every wagon that follows -- is right for a
		 * two-cab set and put the tender at the tail of the train, wagons
		 * between engine and tender, the first time wagons were added in a
		 * shed. The player had asked whether exactly that would happen. */
		if (t->flags.Test(VehicleRailFlag::TenderPair)) {
			Train *tender = t->other_multiheaded_part;
			if (tender == nullptr || t->Next() == tender) continue;
			RemoveFromConsist(tender);
			InsertInConsist(t, tender);
			continue;
		}

		/* Make sure that there are no free cars before next engine */
		Train *u;
		for (u = t; u->Next() != nullptr && !u->Next()->IsEngine(); u = u->Next()) {}

		if (u == t->other_multiheaded_part) continue;

		/* Remove the part from the 'wrong' train */
		RemoveFromConsist(t->other_multiheaded_part);
		/* And add it to the 'right' train */
		InsertInConsist(u, t->other_multiheaded_part);
	}
}

/**
 * Normalise the sub types of the parts in this chain.
 * @param chain the chain to normalise.
 */
/**
 * Is there an engine anywhere in this chain, wherever it sits in the list?
 *
 * Not the same question as "is this a train", which only looks at the head.
 * A train that has been carried along as another one's wagons can come apart
 * lying the other way round in the list, engine last, and it is still a train.
 *
 * @param chain Any vehicle of the chain.
 * @return Whether any vehicle in it is an engine.
 */
static bool ChainHasEngine(const Train *chain)
{
	for (const Train *u = chain->First(); u != nullptr; u = u->Next()) {
		if (u->IsEngine()) return true;
	}
	return false;
}

static void NormaliseSubtypes(Train *chain)
{
	/* Nothing to do */
	if (chain == nullptr) return;

	/* We must be the first in the chain. */
	assert(chain->Previous() == nullptr);

	/* Set the appropriate bits for the first in the chain. */
	if (chain->IsWagon()) {
		chain->SetFreeWagon();
	} else {
		assert(chain->IsEngine());
		chain->SetFrontEngine();
	}

	/* Now clear the bits for the rest of the chain */
	for (Train *t = chain->Next(); t != nullptr; t = t->Next()) {
		t->ClearFreeWagon();
		t->ClearFrontEngine();
	}
}

/**
 * Check/validate whether we may actually build a new train.
 * @note All vehicles are/were 'heads' of their chains.
 * @param original_dst The original destination chain.
 * @param dst          The destination chain after constructing the train.
 * @param original_src The original source chain.
 * @param src          The source chain after constructing the train.
 * @return possible error of this command.
 */
static CommandCost CheckNewTrain(Train *original_dst, Train *dst, Train *original_src, Train *src)
{
	/* Just add 'new' engines and subtract the original ones.
	 * If that's less than or equal to 0 we can be sure we did
	 * not add any engines (read: trains) along the way. */
	if ((src          != nullptr && src->IsEngine()          ? 1 : 0) +
			(dst          != nullptr && dst->IsEngine()          ? 1 : 0) -
			(original_src != nullptr && original_src->IsEngine() ? 1 : 0) -
			(original_dst != nullptr && original_dst->IsEngine() ? 1 : 0) <= 0) {
		return CommandCost();
	}

	/* Get a free unit number and check whether it's within the bounds.
	 * There will always be a maximum of one new train. */
	if (GetFreeUnitNumber(VehicleType::Train) <= _settings_game.vehicle.max_trains) return CommandCost();

	return CommandCost(STR_ERROR_TOO_MANY_VEHICLES_IN_GAME);
}

/**
 * Check whether the train parts can be attached.
 * @param t the train to check
 * @return possible error of this command.
 */
static CommandCost CheckTrainAttachment(Train *t)
{
	/* No multi-part train, no need to check. */
	if (t == nullptr || t->Next() == nullptr) return CommandCost();

	/* The maximum length for a train. For each part we decrease this by one
	 * and if the result is negative the train is simply too long. */
	int allowed_len = _settings_game.vehicle.max_train_length * TILE_SIZE - t->gcache.cached_veh_length;

	/* For free-wagon chains, check if they are within the max_train_length limit. */
	if (!t->IsEngine()) {
		t = t->Next();
		while (t != nullptr) {
			allowed_len -= t->gcache.cached_veh_length;

			t = t->Next();
		}

		if (allowed_len < 0) return CommandCost(STR_ERROR_TRAIN_TOO_LONG);
		return CommandCost();
	}

	Train *head = t;
	Train *prev = t;

	/* Break the prev -> t link so it always holds within the loop. */
	t = t->Next();
	prev->SetNext(nullptr);

	/* Make sure the cache is cleared. */
	head->InvalidateNewGRFCache();

	while (t != nullptr) {
		allowed_len -= t->gcache.cached_veh_length;

		Train *next = t->Next();

		/* Unlink the to-be-added piece; it is already unlinked from the previous
		 * part due to the fact that the prev -> t link is broken. */
		t->SetNext(nullptr);

		/* Don't check callback for articulated or rear dual headed parts */
		if (!t->IsArticulatedPart() && !t->IsRearDualheaded()) {
			/* Back up and clear the first_engine data to avoid using wagon override group */
			EngineID first_engine = t->gcache.first_engine;
			t->gcache.first_engine = EngineID::Invalid();

			/* We don't want the cache to interfere. head's cache is cleared before
			 * the loop and after each callback does not need to be cleared here. */
			t->InvalidateNewGRFCache();

			std::array<int32_t, 1> regs100;
			uint16_t callback = GetVehicleCallbackParent(CBID_TRAIN_ALLOW_WAGON_ATTACH, 0, 0, head->engine_type, t, head, regs100);

			/* Restore original first_engine data */
			t->gcache.first_engine = first_engine;

			/* We do not want to remember any cached variables from the test run */
			t->InvalidateNewGRFCache();
			head->InvalidateNewGRFCache();

			if (callback != CALLBACK_FAILED) {
				/* A failing callback means everything is okay */
				StringID error = STR_NULL;

				if (head->GetGRF()->grf_version < 8) {
					if (callback == 0xFD) error = STR_ERROR_INCOMPATIBLE_RAIL_TYPES;
					if (callback  < 0xFD) error = GetGRFStringID(head->GetGRFID(), GRFSTR_MISC_GRF_TEXT + callback);
					if (callback >= 0x100) ErrorUnknownCallbackResult(head->GetGRFID(), CBID_TRAIN_ALLOW_WAGON_ATTACH, callback);
				} else {
					if (callback < 0x400) {
						error = GetGRFStringID(head->GetGRFID(), GRFSTR_MISC_GRF_TEXT + callback);
					} else {
						switch (callback) {
							case 0x400: // allow if railtypes match (always the case for OpenTTD)
							case 0x401: // allow
								break;

							case 0x40F:
								error = GetGRFStringID(head->GetGRFID(), static_cast<GRFStringID>(regs100[0]));
								break;

							default:    // unknown reason -> disallow
							case 0x402: // disallow attaching
								error = STR_ERROR_INCOMPATIBLE_RAIL_TYPES;
								break;
						}
					}
				}

				if (error != STR_NULL) return CommandCost(error);
			}
		}

		/* And link it to the new part. */
		prev->SetNext(t);
		prev = t;
		t = next;
	}

	if (allowed_len < 0) return CommandCost(STR_ERROR_TRAIN_TOO_LONG);
	return CommandCost();
}

/**
 * Validate whether we are going to create valid trains.
 * @note All vehicles are/were 'heads' of their chains.
 * @param original_dst The original destination chain.
 * @param dst          The destination chain after constructing the train.
 * @param original_src The original source chain.
 * @param src          The source chain after constructing the train.
 * @param check_limit  Whether to check the vehicle limit.
 * @return possible error of this command.
 */
static CommandCost ValidateTrains(Train *original_dst, Train *dst, Train *original_src, Train *src, bool check_limit)
{
	/* Check whether we may actually construct the trains. */
	CommandCost ret = CheckTrainAttachment(src);
	if (ret.Failed()) return ret;
	ret = CheckTrainAttachment(dst);
	if (ret.Failed()) return ret;

	/* Check whether we need to build a new train. */
	return check_limit ? CheckNewTrain(original_dst, dst, original_src, src) : CommandCost();
}

/**
 * Arrange the trains in the wanted way.
 * @param dst_head   The destination chain of the to be moved vehicle.
 * @param dst        The destination for the to be moved vehicle.
 * @param src_head   The source chain of the to be moved vehicle.
 * @param src        The to be moved vehicle.
 * @param move_chain Whether to move all vehicles after src or not.
 */
static void ArrangeTrains(Train **dst_head, Train *dst, Train **src_head, Train *src, bool move_chain)
{
	/* Read before anything is relinked; see the note on the dual heads below. */
	const bool in_depot = (src != nullptr && src->track == Track::Depot) ||
			(dst != nullptr && dst->track == Track::Depot);

	/* First determine the front of the two resulting trains */
	if (*src_head == *dst_head) {
		/* If we aren't moving part(s) to a new train, we are just moving the
		 * front back and there is not destination head. */
		*dst_head = nullptr;
	} else if (*dst_head == nullptr) {
		/* If we are moving to a new train the head of the move train would become
		 * the head of the new vehicle. */
		*dst_head = src;
	}

	if (src == *src_head) {
		/* If we are moving the front of a train then we are, in effect, creating
		 * a new head for the train. Point to that. Unless we are moving the whole
		 * train in which case there is not 'source' train anymore.
		 * In case we are a multiheaded part we want the complete thing to come
		 * with us, so src->GetNextUnit(), however... when we are e.g. a wagon
		 * that is followed by a rear multihead we do not want to include that. */
		*src_head = move_chain ? nullptr :
				(src->IsMultiheaded() ? src->GetNextUnit() : src->GetNextVehicle());
	}

	/* Now it's just simply removing the part that we are going to move from the
	 * source train and *if* the destination is a not a new train add the chain
	 * at the destination location. */
	RemoveFromConsist(src, move_chain);
	if (*dst_head != src) InsertInConsist(dst, src);

	/* Now normalise the dual heads, that is move the dual heads around in such
	 * a way that the head and rear of a dual head are in the same train */
	/* In a shed only. Moving a vehicle about in the list costs nothing there:
	 * a train in a shed has no position, and the whole of it is laid out
	 * again when it comes out. Out on the track the list has to run the way
	 * the vehicles physically lie, and this walk moves the rear head of a
	 * dual-headed engine to the back of whatever now stands behind it without
	 * moving it an inch on the ground.
	 *
	 * A multiple unit that coupled a rake of wagons came out of it with its
	 * rear head written last and standing in the middle, so the close-up
	 * (CloseUpCoupledConsist()) drove a wagon away from the train instead of
	 * up to it, and the game came down on the step assert. On the ground the
	 * ground decides where each vehicle is in the list; a rear head that ends
	 * up in the middle of a coupled train stays there, exactly as a whole
	 * engine riding inside a rake does. */
	if (in_depot) {
		NormaliseDualHeads(*src_head);
		NormaliseDualHeads(*dst_head);
	}
}

/**
 * Normalise the head of the train again, i.e. that is tell the world that
 * we have changed and update all kinds of variables.
 * @param head the train to update.
 */
static void NormaliseTrainHead(Train *head)
{
	/* Not much to do! */
	if (head == nullptr) return;

	/* Tell the 'world' the train changed. */
	head->ConsistChanged(CCF_ARRANGE);
	UpdateTrainGroupID(head);

	/* Not a front engine, i.e. a free wagon chain. No need to do more. */
	if (!head->IsFrontEngine()) return;

	/* Update the refit button and window */
	InvalidateWindowData(WindowClass::VehicleRefit, head->index, VIWD_CONSIST_CHANGED);
	SetWindowWidgetDirty(WindowClass::VehicleView, head->index, WID_VV_REFIT);

	/* If we don't have a unit number yet, set one. */
	if (head->unitnumber != 0) return;
	head->unitnumber = Company::Get(head->owner)->freeunits[head->type].UseID(GetFreeUnitNumber(VehicleType::Train));
}

static CommandCost TryConsistSplice(DoCommandFlags flags, Train *src, Train *dst, bool move_chain, bool keep_absorbed_identity = false);
static void TrainEnterStation(Train *consist, StationID station);
static StationID StationUnderChain(const Train *chain);
static bool RakeLiesOnPlatform(const Train *chain);
static void AdvanceWagonsBeforeSwap(Train *moving_front);
static void AdvanceWagonsAfterSwap(Train *moving_front);
void ReverseTrainSwapVehicles(Train *v);
static void ConcludeCoupleOrderInPlace(Train *new_head);
static bool CheckReverseTrain(const Train *consist);
static void ReverseTrainDirection(Train *consist, const char *why);
static bool IsConduitTrain(const Train *v);
static void ConduitReverse(Train *consist);
static bool ConduitLocoHandler(Train *consist, bool mode);
static bool HandleCrashedTrain(Train *v);
static void TurnTrainInsideDepot(Train *consist);
static void UpdateStatusAfterSwap(Train *v, bool reverse = true);
static uint FaceTrainOutOfDepot(Train *head);

/**
 * Move a rail vehicle around inside the depot.
 * @param flags type of operation
 *              Note: DoCommandFlag::AutoReplace is set when autoreplace tries to undo its modifications or moves vehicles to temporary locations inside the depot.
 * @param src_veh source vehicle index
 * @param dest_veh what wagon to put the source wagon AFTER, XXX - VehicleID::Invalid() to make a new line
 * @param move_chain move all vehicles following the source vehicle
 * @return the cost of this operation or an error
 */
CommandCost CmdMoveRailVehicle(DoCommandFlags flags, VehicleID src_veh, VehicleID dest_veh, bool move_chain)
{
	Train *src = Train::GetIfValid(src_veh);
	if (src == nullptr) return CMD_ERROR;

	CommandCost ret = CheckOwnership(src->owner);
	if (ret.Failed()) return ret;

	/* Do not allow moving crashed vehicles inside the depot, it is likely to cause asserts later */
	if (src->vehstatus.Test(VehState::Crashed)) return CMD_ERROR;

	/* Wagons taken off or put together in another company's shed only with its leave (rail_sharing.h). */
	if (!RailSharingMayDetachHere(src->First())) return CommandCost(STR_ERROR_RAIL_SHARING_NO_DETACH);

	/* if nothing is selected as destination, try and find a matching vehicle to drag to. */
	Train *dst;
	if (dest_veh == VehicleID::Invalid()) {
		dst = (src->IsEngine() || flags.Test(DoCommandFlag::AutoReplace)) ? nullptr : FindGoodVehiclePos(src);
	} else {
		dst = Train::GetIfValid(dest_veh);
		if (dst == nullptr) return CMD_ERROR;

		ret = CheckOwnership(dst->owner);
		if (ret.Failed()) return ret;

		/* Do not allow appending to crashed vehicles, too */
		if (dst->vehstatus.Test(VehState::Crashed)) return CMD_ERROR;
	}

	/* Neither end of this may be a rake an engine is already on its way for.
	 * The depot window offers nothing to do with such a row, but the window is
	 * not the only way in: a wagon built in the shed looks for a chain to join
	 * and a newly built engine gathers the loose wagons, and both of those come
	 * through here. The two callers filter it themselves so their own loops
	 * carry on past it rather than stopping; this is the backstop that makes
	 * "closed" true whatever asks. Coupling itself does not come this way --
	 * TryCoupleAtDepot() and AssembleDepotRake() splice directly. */
	if (IsRakeClaimedForCoupling(src->First()) || (dst != nullptr && IsRakeClaimedForCoupling(dst->First()))) {
		return CommandCost(STR_ERROR_WAGONS_ARE_RESERVED_FOR_COUPLING);
	}

	/* if an articulated part is being handled, deal with its parent vehicle */
	src = src->GetFirstEnginePart();
	if (dst != nullptr) {
		dst = dst->GetFirstEnginePart();
	}

	/* don't move the same vehicle.. */
	if (src == dst) return CommandCost();

	/* locate the head of the two chains, purely to run the depot-specific
	 * preconditions below; TryConsistSplice() will compute them again. */
	Train *src_head = src->First();
	Train *dst_head;
	if (dst != nullptr) {
		dst_head = dst->First();
		if (dst_head->tile != src_head->tile) return CMD_ERROR;
		/* Now deal with articulated part of destination wagon */
		dst = dst->GetLastEnginePart();
	} else {
		dst_head = nullptr;
	}

	if (src->IsRearDualheaded()) return CommandCost(STR_ERROR_REAR_ENGINE_FOLLOW_FRONT);

	/* When moving all wagons, we can't have the same src_head and dst_head */
	if (move_chain && src_head == dst_head) return CommandCost();

	/* When moving a multiheaded part to be place after itself, bail out. */
	if (!move_chain && dst != nullptr && dst->IsRearDualheaded() && src == dst->other_multiheaded_part) return CommandCost();

	/* Check if all vehicles in the source train are stopped inside a depot. */
	if (!src_head->IsStoppedInDepot()) return CommandCost(STR_ERROR_TRAINS_CAN_ONLY_BE_ALTERED_INSIDE_A_DEPOT);

	/* Check if all vehicles in the destination train are stopped inside a depot. */
	if (dst_head != nullptr && !dst_head->IsStoppedInDepot()) return CommandCost(STR_ERROR_TRAINS_CAN_ONLY_BE_ALTERED_INSIDE_A_DEPOT);

	/* A train the player takes apart by hand has no "what I came with" any
	 * more; see FindCoupledBoundary(). Not when the game itself is rebuilding
	 * it vehicle by vehicle for a replacement -- that train is meant to come
	 * out exactly as it went in, marks included. */
	if (flags.Test(DoCommandFlag::Execute) && !flags.Test(DoCommandFlag::AutoReplace)) {
		for (Train *u = src_head; u != nullptr; u = u->Next()) u->flags.Reset(VehicleRailFlag::CoupledHere);
		for (Train *u = dst_head; u != nullptr; u = u->Next()) u->flags.Reset(VehicleRailFlag::CoupledHere);
	}

	/* A plain drag hangs on what the player saw. A train turned round in the
	 * shed -- the turn-round button, which end leads -- is drawn the other
	 * way round in the list, every vehicle of it nose the other way. A
	 * vehicle taken out of it used to come out straight: the turn-round
	 * belongs to the train and means nothing for a vehicle that has left it,
	 * so the engine the player had just turned to hang on the far end of a
	 * train chimney out arrived chimney in. The player's rule: nothing turns
	 * by itself. Without Ctrl the look is kept, written as a flip of the
	 * vehicle -- the same thing Ctrl+click on it does; with Ctrl (the chain
	 * drag) it comes out straight, as it always has. Not within one train,
	 * which is drawn the same way round before and after; not for a unit that
	 * cannot be flipped (a multiple unit, an articulated engine), which comes
	 * out as before. The train it left keeps being drawn as it was: the
	 * turn-round moves to its new head when the old one is what was taken. */
	bool from_turned = !move_chain && !flags.Test(DoCommandFlag::AutoReplace) && dst_head != src_head &&
			src_head->vehicle_flags.Test(VehicleFlag::DrivingBackwards);
	bool keep_look = from_turned &&
			!src->IsMultiheaded() && !EngInfo(src->engine_type)->callback_mask.Test(VehicleCallbackMask::ArticEngine);
	/* The rest keeps its turn-round whatever the unit taken off it was: a unit
	 * that cannot be flipped only changes how that unit comes out, not how the
	 * train it left goes on. Left to the unit's kind, the rest of a train turned
	 * round with an MSTS unit at its front (articulated by its set) came out
	 * straight. */
	Train *rest = (from_turned && src == src_head) ? src->GetNextUnit() : nullptr;

	ret = TryConsistSplice(flags, src, dst, move_chain);
	if (ret.Failed() || !flags.Test(DoCommandFlag::Execute) || !from_turned) return ret;

	if (keep_look) {
		src->flags.Flip(VehicleRailFlag::Flipped);
		src->vehicle_flags.Reset(VehicleFlag::DrivingBackwards);
	}
	if (rest != nullptr && rest->IsFrontEngine()) rest->vehicle_flags.Set(VehicleFlag::DrivingBackwards);
	/* The splice faced every vehicle the way its head faces, which is right
	 * for a head that faces right itself, and neither does here: the unit
	 * taken off the front faced the wall with the turn-round gone, the rest
	 * had a head that was never turned. Started, either drove at the back
	 * wall and left the rest of itself in the shed. Both are faced by which
	 * end leads them; see FaceTrainOutOfDepot(). Only here: autoreplace moves
	 * vehicles through this command too, and hands the new head its
	 * turn-round only after the last move, so facing a train by its flag
	 * midway through that turns it the wrong way. */
	FaceTrainOutOfDepot(src);
	if (rest != nullptr) FaceTrainOutOfDepot(rest);
	if (_show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: clanek {} vzat z otoceneho vlaku - vzhled zachovan {} (otoceny {}, couva {}){}",
				src->First()->unitnumber, src->index.base(), keep_look ? "preklopenim" : "jak byl", src->flags.Test(VehicleRailFlag::Flipped) ? "ano" : "ne",
				src->IsDrivingBackwards() ? "ano" : "ne",
				rest != nullptr ? fmt::format(", zbytek couva {}", rest->IsDrivingBackwards() ? "ano" : "ne") : std::string{});
	}
	src->First()->ConsistChanged(CCF_ARRANGE);
	if (rest != nullptr) rest->ConsistChanged(CCF_ARRANGE);
	SetWindowDirty(WindowClass::VehicleDepot, src->tile);
	return ret;
}

/**
 * Split/splice two train consists into a new arrangement: move @p src
 * (and, if @p move_chain, everything following it) to right after
 * @p dst. Shared primitive behind every operation that mutates train
 * consists -- inside a depot (#CmdMoveRailVehicle) as well as coupling/
 * decoupling on the open track (#CmdCoupleTrains, decouple-on-departure
 * orders). Always backs up both sides, always validates before
 * committing, always restores both sides symmetrically on failure --
 * see FEATURE_DESIGN_COUPLING_TOW.md ("Bug B" in the reference patch
 * this design avoids: an asymmetric backup/rollback that only restored
 * one side of a failed split).
 *
 * @param flags      type of operation
 * @param src        the vehicle (and possibly its trailing chain) to move
 * @param dst        the vehicle after which @p src should be inserted,
 *                   or nullptr to make @p src (and chain) a new standalone train
 * @param move_chain if true, move @p src and everything following it;
 *                   otherwise just @p src (and any of its articulated parts)
 * @param keep_absorbed_identity if true, an engine that stops being the head of
 *                   its own train keeps its orders, its number and its name
 *                   instead of having them thrown away -- for a coupling that
 *                   is meant to come apart again, where the engine is still the
 *                   train it was and is only travelling as part of another one.
 *                   Rearranging a train in a depot passes false: there the
 *                   engine really has stopped being a train of its own.
 * @return the cost of this operation or an error
 */
static CommandCost TryConsistSplice(DoCommandFlags flags, Train *src, Train *dst, bool move_chain, bool keep_absorbed_identity)
{
	/* Never another company's wagons, in no case ("mašinka se nesmi v žadnem připadě připojit k cizim vagonum jineho
	 * hrače", 26. 12.): every joining of two consists comes through here, in a shed, on the line, a rescue. */
	if (dst != nullptr && dst->owner != src->owner && !RailSharingTowPair(src->First(), dst->First())) return CommandCost(STR_ERROR_RAIL_SHARING_FOREIGN_WAGONS);

	/* locate the head of the two chains */
	Train *src_head = src->First();
	Train *dst_head = (dst != nullptr) ? dst->First() : nullptr;

	/* First make a backup of the order of the trains. That way we can do
	 * whatever we want with the order and later on easily revert. */
	TrainList original_src;
	TrainList original_dst;

	MakeTrainBackup(original_src, src_head);
	MakeTrainBackup(original_dst, dst_head);

	/* Also make backup of the original heads as ArrangeTrains can change them.
	 * For the destination head we do not care if it is the same as the source
	 * head because in that case it's just a copy. */
	Train *original_src_head = src_head;
	Train *original_dst_head = (dst_head == src_head ? nullptr : dst_head);

	/* We want this information from before the rearrangement, but execute this after the validation.
	 * original_src_head can't be nullptr; src is by definition != nullptr, so src_head can't be nullptr as
	 * src->GetFirst() always yields non-nullptr, so eventually original_src_head != nullptr as well. */
	bool original_src_head_front_engine = original_src_head->IsFrontEngine();
	bool original_dst_head_front_engine = original_dst_head != nullptr && original_dst_head->IsFrontEngine();

	/* (Re)arrange the trains in the wanted arrangement. */
	ArrangeTrains(&dst_head, dst, &src_head, src, move_chain);

	if (!flags.Test(DoCommandFlag::AutoReplace)) {
		/* If the autoreplace flag is set we do not need to test for the validity
		 * because we are going to revert the train to its original state. As we
		 * assume the original state was correct autoreplace can skip this. */
		CommandCost ret = ValidateTrains(original_dst_head, dst_head, original_src_head, src_head, true);
		if (ret.Failed()) {
			/* Restore the train we had. */
			RestoreTrainBackup(original_src);
			RestoreTrainBackup(original_dst);
			return ret;
		}
	}

	/* do it? */
	if (flags.Test(DoCommandFlag::Execute)) {
		/* Remove old heads from the statistics */
		if (original_src_head_front_engine) GroupStatistics::CountVehicle(original_src_head, -1);
		if (original_dst_head_front_engine) GroupStatistics::CountVehicle(original_dst_head, -1);

		/* First normalise the sub types of the chains. */
		NormaliseSubtypes(src_head);
		NormaliseSubtypes(dst_head);

		/* There are 14 different cases:
		 *  1) front engine gets moved to a new train, it stays a front engine.
		 *     a) the 'next' part is a wagon that becomes a free wagon chain.
		 *     b) the 'next' part is an engine that becomes a front engine.
		 *     c) there is no 'next' part, nothing else happens
		 *  2) front engine gets moved to another train, it is not a front engine anymore
		 *     a) the 'next' part is a wagon that becomes a free wagon chain.
		 *     b) the 'next' part is an engine that becomes a front engine.
		 *     c) there is no 'next' part, nothing else happens
		 *  3) front engine gets moved to later in the current train, it is not a front engine anymore.
		 *     a) the 'next' part is a wagon that becomes a free wagon chain.
		 *     b) the 'next' part is an engine that becomes a front engine.
		 *  4) free wagon gets moved
		 *     a) the 'next' part is a wagon that becomes a free wagon chain.
		 *     b) the 'next' part is an engine that becomes a front engine.
		 *     c) there is no 'next' part, nothing else happens
		 *  5) non front engine gets moved and becomes a new train, nothing else happens
		 *  6) non front engine gets moved within a train / to another train, nothing happens
		 *  7) wagon gets moved, nothing happens
		 */
		if (src == original_src_head && src->IsEngine() && !src->IsFrontEngine()) {
			/* Cases #2 and #3: the front engine gets trashed. */
			CloseWindowById(WindowClass::VehicleView, src->index);
			CloseWindowById(WindowClass::VehicleOrders, src->index);
			CloseWindowById(WindowClass::VehicleRefit, src->index);
			CloseWindowById(WindowClass::VehicleDetails, src->index);
			CloseWindowById(WindowClass::VehicleTimetable, src->index);
			DeleteNewGRFInspectWindow(GrfSpecFeature::Trains, src->index);
			SetWindowDirty(WindowClass::Company, _current_company);

			if (src_head != nullptr && src_head->IsFrontEngine()) {
				/* Cases #?b: Transfer order, unit number and other stuff
				 * to the new front engine. */
				src_head->orders = src->orders;
				if (src_head->orders != nullptr) src_head->AddToShared(src);
				src_head->CopyVehicleConfigAndStatistics(src);
			} else if (keep_absorbed_identity) {
				/* Two trains joining to run as one for a while, and this is the
				 * one that is going to travel as somebody else's wagons. It is
				 * still the train it was: it keeps its orders, its number and
				 * its name, and simply does nothing about any of them until it
				 * is put down again. Nothing reads them in the meantime -- only
				 * the head of a train is asked what it is supposed to be doing.
				 *
				 * Throwing them away is what made this impossible before. A
				 * number thrown away is a number handed out again to something
				 * else, so the train could not even come back as itself. See
				 * FEATURE_DESIGN_COUPLING_TOW.md.
				 *
				 * One thing it does not keep: the brake off. Every vehicle is
				 * built braked and only ever the head of a train has the brake
				 * let off -- the rest of the game is written on that, and one
				 * place in particular takes it on trust: autoreplace, which
				 * takes a train apart in the depot vehicle by vehicle and puts
				 * it back, and can only put back an engine that reads as
				 * parked. An engine that was running when it was picked up
				 * came in with its brake still off, and the first depot with a
				 * replacement rule on the list took the game down putting it
				 * back. Braked while carried; whoever makes it a train again
				 * says whether it runs (see TryDecoupleAtStation() and
				 * HandleRescueEngineInDepot()). */
				src->vehstatus.Set(VehState::Stopped);
			} else {
				/* Remove stuff not valid anymore for non-front engines. */
				DeleteVehicleOrders(src);
				src->ReleaseUnitNumber();
				src->name.clear();
			}
		}

		/* We weren't a front engine but are becoming one. So
		 * we should be put in the default group. */
		if (original_src_head != src && dst_head == src) {
			SetTrainGroupID(src, DEFAULT_GROUP);
			SetWindowDirty(WindowClass::Company, _current_company);
		}

		/* Handle 'new engine' part of cases #1b, #2b, #3b, #4b and #5 in NormaliseTrainHead. */
		NormaliseTrainHead(src_head);
		NormaliseTrainHead(dst_head);

		/* Add new heads to statistics.
		 * This should be done after NormaliseTrainHead due to engine total limit checks in GetFreeUnitNumber. */
		if (src_head != nullptr && src_head->IsFrontEngine()) GroupStatistics::CountVehicle(src_head, 1);
		if (dst_head != nullptr && dst_head->IsFrontEngine()) GroupStatistics::CountVehicle(dst_head, 1);

		if (!flags.Test(DoCommandFlag::NoCargoCapacityCheck)) {
			CheckCargoCapacity(src_head);
			CheckCargoCapacity(dst_head);
		}

		if (src_head != nullptr) src_head->First()->MarkDirty();
		if (dst_head != nullptr) dst_head->First()->MarkDirty();

		/* Splitting a consist can leave a headless "free wagon" chain
		 * standing on ordinary reservable track (e.g. a station platform)
		 * instead of a depot -- something that never happens in vanilla,
		 * where free wagons only ever exist inside a depot (where track
		 * reservation is irrelevant, see the TRACK_BIT_DEPOT case in
		 * Train::ReserveTrackUnderConsist()). Nothing else in the engine
		 * actively maintains reservation under a stationary, engineless
		 * consist -- the only other caller of ReserveTrackUnderConsist()
		 * is crash handling, re-asserting it for exactly the same reason
		 * ("Crash() clears the reservation!"). Re-assert it here for both
		 * halves of the split so a PBS signal elsewhere can never read a
		 * decoupled train's tiles as free and route another train through
		 * it. See FEATURE_DESIGN_COUPLING_TOW.md. */
		if (src_head != nullptr) src_head->ReserveTrackUnderConsist();
		if (dst_head != nullptr) dst_head->ReserveTrackUnderConsist();

		/* Inside a depot a train has no extent -- every vehicle sits hidden on
		 * the one tile -- so which way its vehicles face is not a fact about
		 * where they are but a convention, and it is that convention, together
		 * with which end leads, that says which way the train will drive out.
		 * A vehicle put into a depot is faced the way the depot faces, which is
		 * the convention for a train that has not been turned round. Add one to
		 * a train that has, and the train ends up with vehicles facing both
		 * ways: the end that leads reads its own facing, gets the wrong answer,
		 * and drives at the back wall. Face every vehicle the way its head
		 * faces. */
		for (Train *head : {src_head, dst_head}) {
			if (head == nullptr || head->track != Track::Depot) continue;
			for (Train *u = head->Next(); u != nullptr; u = u->Next()) u->direction = head->direction;
		}

		/* A loading indicator belongs to the head of a consist and is taken
		 * down when that consist leaves the station. Splicing can retire a head
		 * without it ever leaving: coupling turns the other train's head into
		 * an ordinary vehicle in the middle of a load. Its indicator would then
		 * hang over the platform for the rest of the game, reading 0% at a
		 * train that has long since gone, with nothing left to update or remove
		 * it.
		 *
		 * Which vehicle is carrying that indicator cannot be worked out from
		 * the heads the splice was given. Joining two consists that lie
		 * opposite ways round relinks one of them back to front first, and that
		 * moves its head to the other end of the list -- so on a platform
		 * approached from one side the retired head is one of the heads named
		 * here, and on a platform approached from the other side it is a
		 * vehicle somewhere in the middle. Mirror-image platforms, and the
		 * indicator was only ever cleaned up on one of them. So walk the
		 * finished consists end to end and take down whatever is found;
		 * LoadUnloadVehicle() puts one back on the next tick for whichever
		 * consist is still loading.
		 *
		 * The same applies to the station's list of loading vehicles, which a
		 * consist comes off when it leaves. A retired head never leaves, and an
		 * ordinary vehicle left on that list is never given a new loading
		 * countdown, so the station trips over it on its next load cycle --
		 * assert(v->load_unload_ticks != 0) in LoadUnloadStation(), which is
		 * what crashed the game on coupling to a train that was still loading.
		 * Take it off the same way leaving does, cargo payment and reservation
		 * included. And a rake waiting to be collected has a window of its own
		 * (see IsWaitingWagonChain) which now has nothing left to show. */
		for (Train *head : {src_head, dst_head}) {
			if (head == nullptr) continue;
			for (Train *u = head->First(); u != nullptr; u = u->Next()) {
				HideFillingPercent(&u->fill_percent_te_id);

				/* A rake that has been collected is not waiting for anybody any
				 * more, so the engine written on it has to come off with
				 * everything else. Left there it is a claim on a vehicle that is
				 * no longer a rake at all -- harmless while it stays part of this
				 * train, but it comes back to life the day this vehicle is put
				 * down somewhere as a rake again, already spoken for by an engine
				 * that has long since finished with it. */
				u->couple_claim = VehicleID::Invalid();

				/* The one order a rake carried so the player could read and
				 * change it goes when the rake does. An engine keeps its own
				 * (see the note in TryConsistSplice); a rake has nothing to come
				 * back to.
				 *
				 * "A rake" has to mean a chain with no engine anywhere in it,
				 * not one that merely has a wagon at the head of its list. A
				 * train that was collected and carried along can come out of the
				 * splice lying the other way round in the list -- its engine at
				 * the tail -- and that reads as a rake to everything that only
				 * looks at the head. Throwing its orders away on that reading is
				 * how a whole train was turned into a nameless set of wagons
				 * standing at a platform.
				 *
				 * And "no engine anywhere in it" has to be asked of what the
				 * chain was, not of what it has just become: this runs on the
				 * joined train, which always has an engine in it -- the one
				 * that did the collecting -- so the question came back "not a
				 * rake" for every rake ever collected, and not one of them lost
				 * its orders. The list lived on, on a wagon that was no longer
				 * the head of anything, and the sweep that cargo distribution
				 * makes over every order list (DeleteStaleLinks()) took that
				 * wagon for the train and asked it what only a head may be
				 * asked. The rig's probe ('testokna') found the wagon still
				 * holding the list after every coupling; the player found the
				 * assert.
				 *
				 * So the question is asked of the vehicle: a wagon holding an
				 * order list is a rake head that has been collected, and the
				 * list goes. An engine holding one -- the head of a train, or a
				 * train riding along dormant, whichever way round it lies -- is
				 * left exactly as before. */
				if (u->IsWagon() && u->orders != nullptr) DeleteVehicleOrders(u);

				if (u->IsFrontEngine() || u->IsFreeWagon()) continue;
				/* An engine travelling as somebody else's wagons keeps its
				 * orders, so it also keeps a "waiting to be collected" order
				 * that is no longer true. It has been collected. */
				u->current_order.SetWaitForCouple(false);

				if (Station::IsValidID(u->last_station_visited)) {
					Station *st = Station::Get(u->last_station_visited);
					st->loading_vehicles.remove(u);
					u->CancelReservation(StationID::Invalid(), st);
					delete u->cargo_payment;
					u->last_station_visited = StationID::Invalid();
				}
				CloseWindowById(WindowClass::VehicleView, u->index);
			}
		}

		/* We are undoubtedly changing something in the depot and train list. */
		InvalidateWindowData(WindowClass::VehicleDepot, src->tile);
		InvalidateWindowClassesData(WindowClass::TrainList, 0);
	} else {
		/* We don't want to execute what we're just tried. */
		RestoreTrainBackup(original_src);
		RestoreTrainBackup(original_dst);
	}

	return CommandCost();
}

/**
 * Why the last road a rescue engine asked for could not be booked, in words:
 * written by the pathfinder at the moment it gives up (CYapfReserveTrack),
 * read by the engine asking, which is the one that writes it into the record.
 * Empty when nothing was said.
 */
std::string _rescue_road_failure;

/**
 * Who is holding a piece of track, said so a person can go and look: what
 * kind of train, which one, and where it stands. For the record of a rescue
 * engine that could not get to its case -- "somebody holds it" was all it
 * ever said, and which somebody is the whole answer.
 * @param tile the tile that could not be had
 * @param casualty the case the engine was going for, told apart from the rest
 * @return the holder, in words
 */
std::string DescribeTrackHolder(TileIndex tile, const Train *casualty)
{
	/* Whoever stands on the tile first. The booking alone cannot say: on a
	 * platform it runs the platform's length, and following it found the
	 * casualty at the far end when the tile was a rake's, standing between. */
	const Train *t = nullptr;
	HasVehicleOnTile(tile, [&t, casualty](const Vehicle *u) {
		if (u->type != VehicleType::Train) return false;
		const Train *f = Train::From(u)->First();
		if (t == nullptr || t == casualty) t = f;
		return t != casualty;
	});
	if (t == nullptr) {
		TrackBits held = GetReservedTrackbits(tile);
		t = held.None() ? nullptr : GetTrainForReservation(tile, FindFirstTrack(held));
	}
	if (t == nullptr) return "nikdo (jina prekazka)";
	t = t->First();
	if (t == casualty) return "sam pripad";
	std::string_view what = t->IsFreeWagon() ? "odpojene vagonky" :
			t->IsWrecked() ? "vrak" :
			t->breakdown_ctr == 1 ? "porouchany vlak" :
			t->vehicle_flags.Test(VehicleFlag::RescueEngine) ? "odtahovka" :
			t->IsSoldForScrap() ? "prodany vlak" :
			t->cur_speed == 0 ? "stojici vlak" : "jedouci vlak";
	/* A rake has no number of its own; its id is what the rig finds it by. */
	return fmt::format("{}{} (id {}), stoji na ({},{})", what, t->unitnumber != 0 ? fmt::format(" {}", t->unitnumber) : std::string{},
			t->index.base(), TileX(t->tile), TileY(t->tile));
}

/**
 * Is this train sitting somewhere on the line waiting for a rescue engine?
 *
 * Broken down or wrecked, still within the time it is prepared to wait, and
 * out on the network rather than tucked away in a depot where nothing needs
 * fetching. See TrainAwaitsRescue() for the waiting itself.
 *
 * @param v the train, front of its consist
 * @return whether it is a casualty an engine could be sent to
 */
bool IsWaitingToBeRescued(const Train *v)
{
	/* An engine stood against it, was refused the coupling until it gave up,
	 * and went home. Sent again, the next one was refused by the same rule --
	 * a joined train longer than the game allows does not get shorter -- and
	 * came home, and the one after that went out: two engines took turns at
	 * one breakdown for as long as it lasted. It waits out its deadline as if
	 * nobody were on call. */
	if (v->flags.Test(VehicleRailFlag::RescueGivenUp)) return false;

	/* A foreign train or rake the track owner called its tow for (rail_sharing.h): waits while that still holds. */
	if (v->foreign_tow_by != INVALID_OWNER) {
		return v->First() == v && !v->vehicle_flags.Test(VehicleFlag::RescueEngine) && !IsWholeTrainInsideDepot(v) &&
				(Train::IsValidID(v->couple_claim) || RailSharingForeignTowPossible(v, v->foreign_tow_by));
	}

	/* Wagons the player has asked to have taken away: a rake standing out on
	 * the line with a call written on it (see CmdRequestWagonTow()). The tow
	 * fetches it like any other case -- it already waits to be coupled -- and
	 * puts it down in the depot as a stored rake. */
	if (v->IsFreeWagon()) {
		if (v->IsInDepot()) return false;
		/* The call stands until it is answered or taken back. A breakdown's
		 * deadline is there because vanilla mends a breakdown by itself in
		 * the end; nothing mends a rake of wagons, and a call the player
		 * made that quietly lapsed while the tow was held up looked to the
		 * player like a tow that had gone to sleep. */
		return v->rescue_deadline != TimerGameEconomy::Date{};
	}
	if (!v->IsFrontEngine()) return false;
	if (v->vehicle_flags.Test(VehicleFlag::RescueEngine)) return false;
	/* Wholly inside a shed there is nothing to fetch. Half inside -- broken
	 * down while entering, its tail still out on the line -- it is a case:
	 * the tow couples to the tail and pushes it the rest of the way in.
	 * See CmdCoupleTrains(). */
	if (IsWholeTrainInsideDepot(v)) return false;
	/* Sold to the scrapyard: not broken, not wrecked, simply not the player's
	 * any more. The call stands until somebody answers it, the same as a rake
	 * the player asked to have taken away -- a deadline is there so that a
	 * breakdown can mend itself in the end, and nothing mends a sold train.
	 * See CmdSellTrainForScrap(). */
	if (v->IsSoldForScrap()) return true;
	if (v->breakdown_ctr != 1 && !v->IsWrecked()) return false;
	if (v->rescue_deadline == TimerGameEconomy::Date{}) return false;
	return TimerGameEconomy::date < v->rescue_deadline;
}

/**
 * Is there anybody who could come for this train at all?
 *
 * Asked so that a train standing and waiting can say which of the two things is
 * happening to it: somebody is on the way, or there is nobody to come. A train
 * the player sold says the second out loud -- "sold, no tow available" -- and
 * that line is the whole of what tells him he has to station an engine
 * somewhere, because a sold train waits for ever and never mends itself.
 *
 * The plain question is asked: has this company an engine standing on call, or
 * is one already coming for this train. Whether that engine will manage to
 * reach it is another matter and one the engine's own window answers (see
 * RescueHold); this is about there being one at all.
 *
 * @param v the train, front of its consist
 * @return whether a rescue engine of this company exists that could be sent
 */
bool IsAnyRescueEngineAvailable(const Train *v)
{
	if (!_settings_game.vehicle.train_rescue_towing) return false;
	if (Train::GetIfValid(v->couple_claim) != nullptr) return true;
	/* Given up on: there are engines, but none is coming. */
	if (v->flags.Test(VehicleRailFlag::RescueGivenUp)) return false;

	for (const Train *tow : Train::Iterate()) {
		if (tow->owner != v->owner) continue;
		if (!tow->IsFrontEngine()) continue;
		if (!tow->vehicle_flags.Test(VehicleFlag::RescueEngine)) continue;
		return true;
	}
	return false;
}

/**
 * Is this rescue engine out on a call, either on its way to a casualty or
 * bringing one in?
 *
 * @param v the train, front of its consist
 * @return whether it is in the middle of a rescue
 */
bool IsOnRescueRun(const Train *v)
{
	return v->IsFrontEngine() && v->vehicle_flags.Test(VehicleFlag::RescueEngine) &&
			v->rescue_target != VehicleID::Invalid();
}

/**
 * Say something about a train in the console, but only when it is news.
 *
 * A train that cannot do what it is trying to do goes on not being able to do
 * it, often for the rest of the game, and a reason printed every attempt
 * buries everything else in the log -- which is the one thing the log is for.
 * Printed on change, the reason is said once and said again the moment it is a
 * different reason. Only the console is written, never any game state, so
 * remembering this outside the savegame is safe: reload and it gets said once
 * more.
 *
 * @param v    the train it is about
 * @param what the whole line, already put together
 */
static void SayOnChange(const Train *v, std::string what)
{
	static std::map<VehicleID, std::string> last_said;
	std::string &prev = last_said[v->index];
	if (prev == what) return;
	prev = std::move(what);
	IConsolePrint(CC_INFO, "{}", prev);
}

/**
 * Is this engine still on its way to a casualty, as opposed to bringing one
 * home?
 *
 * The two halves of a rescue are not the same journey and must not be given
 * the same rules. Going out, the engine has to reach a train that has stopped
 * where it stopped, which on a line worked one way means going up it against
 * the signals -- and it pays for that by booking the whole road before it
 * moves and stopping nowhere along it (see IsSafeWaitingPosition()).
 *
 * Coming back it is an ordinary train with a long load, going to a depot the
 * ordinary way, and it must queue at signals like anything else. Left under
 * the outward rules it could stop nowhere on the way home either: the only
 * place it counted as safe was up against the casualty, which it already had,
 * so on any line busy enough that the road home was not clear end to end it
 * booked nothing and stood at the first signal for good. Which is what the
 * player saw.
 *
 * @param v the engine, front of its consist
 * @return whether the casualty is still out there rather than in hand
 */
/**
 * Is the rescue engine's case coupled up behind it?
 * @param v the tow, front of its consist
 * @return whether its rescue target is now part of this consist
 */
bool IsRescueTargetAttached(const Train *v)
{
	if (!IsOnRescueRun(v)) return false;
	const Train *casualty = Train::GetIfValid(v->rescue_target);
	return casualty != nullptr && casualty->First() == v;
}

/**
 * Is some other train riding inside this one?
 *
 * Two trains coupled up to run as one, or a rescue engine with its casualty
 * in tow: the engine of the carried train keeps its number and its orders
 * (see TryConsistSplice()) and is the only kind of engine that has a number
 * while not being a head. Anything that rebuilds a train vehicle by vehicle
 * -- autoreplace -- must keep away from such a train: what it would replace
 * and sell is somebody else's train, and that train's identity goes with it.
 *
 * @param v the train, its head
 * @return whether a vehicle behind the head is the engine of another train
 */
bool CarriesAnotherTrain(const Train *v)
{
	if (IsRescueTargetAttached(v)) return true;
	/* A road vehicle riding on a wagon is somebody else's vehicle in the same
	 * sense, and rebuilding the wagon under it would leave it on nothing. */
	if (TrainCarriesRoadVehicle(v)) return true;
	for (const Train *u = v->Next(); u != nullptr; u = u->Next()) {
		if (u->IsEngine() && u->unitnumber != 0) return true;
	}
	return false;
}

bool IsFetchingCasualty(const Train *v)
{
	if (!IsOnRescueRun(v)) return false;
	const Train *casualty = Train::GetIfValid(v->rescue_target);
	/* Wagons called for at a platform are fetched the way any collector
	 * fetches a rake -- an ordinary run on an ordinary reservation, stopping
	 * at signals like everybody else. The rescue road rules are for a train
	 * that stopped on the open line with the traffic piling up behind it --
	 * and for a rake that stands so, or hangs off its platform onto the
	 * points (RakeLiesOnPlatform()): the player's save had one, and the tow
	 * asked for a road to its station for the rest of the game. */
	if (casualty != nullptr && casualty->First()->IsFreeWagon() && RakeLiesOnPlatform(casualty->First())) return false;
	/* In hand means part of this very consist. */
	return casualty == nullptr || casualty->First() != v;
}

/**
 * Move a rake of wagons on to one of the orders it is carrying.
 *
 * A rake left at a platform carries two: the job the engine left it doing
 * here, and waiting to be collected. Nothing works through that list by itself
 * -- only the head of a train is asked what to do next, and a rake has no
 * engine at its head -- so both ways of moving between them, the loading
 * finishing and the player pressing Skip, come through here.
 *
 * What actually changes is the live order the rake is working on, since that is
 * what everything else reads. The list index is kept in step so the window
 * shows the right line.
 *
 * @param rake  the rake, its head
 * @param index which of its orders to take up
 */
void AdoptWagonRakeOrder(Train *rake, VehicleOrderID index)
{
	const Order *order = rake->GetOrder(index);
	if (order == nullptr) return;

	/* Adopting an order is the player's (or the finished load's) word that the
	 * rake is to get on with things, so a timetabled stay it was waiting out
	 * ends here -- and a rake that was held back from entering the station by
	 * that stay enters it now, or the order it adopts has no loading stop to
	 * live on. */
	rake->wait_counter = 0;
	if (!rake->current_order.IsType(OT_LOADING) && IsRailStationTile(rake->tile)) {
		TrainEnterStation(rake, GetStationIndex(rake->tile));
	}

	rake->cur_real_order_index = rake->cur_implicit_order_index = index;
	rake->current_order.SetWaitForCouple(order->ShouldWaitForCouple());
	rake->current_order.SetLoadType(order->GetLoadType());
	rake->current_order.SetUnloadType(order->GetUnloadType());
	if (order->ShouldWaitForCouple()) rake->vehicle_flags.Set(VehicleFlag::LoadingFinished);

	InvalidateVehicleOrder(rake, VIWD_MODIFY_ORDERS);
	InvalidateWindowData(WindowClass::VehicleView, rake->index);
}

/**
 * Is this rake still standing in the shadow of the engine that put it down?
 *
 * A decouple leaves the dropper and the rake a coupling's width apart, and
 * the dropper cannot always pull away at once -- a red signal is enough. A
 * collector offered the rake in that state drives in against an occupied
 * platform: it cannot reach either end of the rake cleanly, it must not
 * couple, and the best it can do is give up and wander off. So the rake is
 * simply not on offer until its dropper has pulled clear -- the same
 * measured rule the other way round from "what was put down waits for its
 * dropper" (see TryDecoupleAtStation()). Measured, not timed: the dropper
 * being gone, sold, or a couple of tiles away all end it.
 *
 * The dropper's name is carried in couple_claim; a claim whose owner is
 * coming for this rake (couple_target points back) is a collector's claim
 * and none of this rule's business.
 *
 * @param rake head of a headless rake standing where it was put down
 * @return whether its dropper is still standing beside it
 */
static bool IsRakeHeldByDropper(const Train *rake)
{
	if (rake->couple_claim == VehicleID::Invalid()) return false;
	const Train *dropper = Train::GetIfValid(rake->couple_claim);
	if (dropper == nullptr) return false;
	const Train *head = dropper->First();
	if (head->couple_target == rake->index) return false; // a collector's claim, not a dropper's
	return DistanceManhattan(head->tile, rake->tile) <= 2;
}

/**
 * Is this consist standing where it is, waiting for somebody to come and
 * collect it?
 *
 * The flag on its own is not enough. It is set on an order well before the
 * train gets there, so a train still on its way to the station -- or sitting
 * in a depot about to set off -- would read as waiting and be coupled to on
 * the spot. That is how engines leaving a depot together ended up glued into
 * one train before any of them had gone anywhere.
 *
 * What makes it true is the flag plus being unable to go anywhere: either
 * standing in the station it was sent to, working through the order there, or
 * stranded -- broken down or wrecked. A stranded train is waiting to be
 * collected in the plainest sense there is, which is why a rescue engine needs
 * no machinery of its own to recognise one. See FEATURE_DESIGN_COUPLING_TOW.md.
 *
 * @param v any part of the consist
 * @return whether it is standing there to be collected
 */
bool IsWaitingToBeCoupled(const Train *v)
{
	const Train *head = v->First();
	if (!head->current_order.ShouldWaitForCouple()) return false;

	/* A rake with no engine at its head cannot go anywhere whatever its order
	 * says, so for it the flag is the whole of the answer. This is the ordinary
	 * case -- wagons left at a platform -- and it has to hold once they have
	 * finished loading just as much as while they are still at it. Asking only
	 * about loading made a rake disappear the moment it was done: the engine
	 * sent to collect it then had a destination that matched nowhere, found no
	 * route to it, reserved nothing, and drove on without one.
	 *
	 * Unless it is waiting out a timetabled stay: for that spell it stands
	 * idle and is nobody's -- see Train::Tick(). And not while the engine
	 * that put it down is still standing beside it -- a collector sent then
	 * arrives at an occupied platform it can neither couple at nor pass; see
	 * IsRakeHeldByDropper(). */
	if (head->IsFreeWagon()) return head->wait_counter == 0 && !IsRakeHeldByDropper(head);

	/* Stranded is the same thing said another way. A train that has been sold
	 * is stranded on purpose: it is standing still and stopped, waiting for the
	 * engine that will take it to be broken up, and the brake it is standing
	 * with is not the player saying "hands off" but the sale itself. */
	if (head->breakdown_ctr == 1 || head->IsWrecked() || head->IsSoldForScrap()) return true;

	/* A train the player has stopped is the player's, not a partner. Stopping
	 * is the one gesture that says "hands off" about everything else a train
	 * might do -- it does not load, it does not leave -- and being collected
	 * has to obey it the same way. Without this, an engine sent to couple took
	 * a stopped train standing in a station for one waiting there for it. */
	if (head->vehstatus.Test(VehState::Stopped)) return false;

	/* A train that can drive counts only once it has got where it was sent and
	 * come to a stand. The flag sits on the order long before that, so without
	 * this a train still on its way -- or standing in a depot about to leave --
	 * reads as waiting and gets coupled to on the spot, which is how engines
	 * leaving a depot together glued themselves into one train. */
	if (head->cur_speed != 0) return false;
	if (IsAnyPartInsideDepot(head)) return false;
	if (head->current_order.IsType(OT_LOADING)) return true;
	if (!head->current_order.IsType(OT_GOTO_STATION)) return false;
	return IsConsistStandingAtStation(head, head->current_order.GetDestination().ToStationID());
}

/**
 * Is this train party to a coupling at all -- either the one that came to
 * collect, or the one standing there to be collected?
 *
 * Two entirely different pieces of code have to agree about this and they were
 * each written to their own list of conditions. One is the exception that says
 * a train pulling up against its partner is not a collision; the other is the
 * moment the coupling is actually performed. When the first says yes and the
 * second says no, the train neither crashes nor couples -- it simply carries on
 * through what it came for, which is what a rescue engine was seen to do to the
 * train it had been sent to fetch. They ask this now, so they cannot differ.
 *
 * @param v any part of the consist
 * @return whether a coupling is this train's business
 */
static bool IsPartyToACoupling(const Train *v)
{
	const Train *head = v->First();
	return head->current_order.ShouldGoToCouple() || head->couple_target != VehicleID::Invalid() ||
			IsOnRescueRun(head) || IsWaitingToBeCoupled(head);
}

/**
 * Is a coupling this train's *present* errand -- something its live order or
 * its role says it is doing right now?
 *
 * The difference from #IsPartyToACoupling is the claim on a rake. A claim says
 * where this train was going, and it outlives being told to go somewhere else;
 * that is on purpose, because the pair have to be allowed to part without
 * running into each other, which is what the claim tells the collision check
 * (see CheckTrainCollision()). But it must never be what keeps a train
 * standing: a train whose live order says "go to the depot" is going to the
 * depot, and anything that holds it there instead is disobeying the player.
 *
 * @param v any part of the consist
 * @return whether the train is on a coupling errand at this moment
 */
static bool IsOnALiveCouplingErrand(const Train *v)
{
	const Train *head = v->First();
	return head->current_order.ShouldGoToCouple() || IsOnRescueRun(head) || IsWaitingToBeCoupled(head);
}

/**
 * Call off whatever coupling errand a train was on, because it has been told
 * to do something else.
 *
 * Two commands do this -- skipping past the coupling order, and sending the
 * train to a depot by hand -- and they are the same act, so they share this.
 * Written as one routine because the two were written apart and one of them
 * forgot half of it: a train sent to a depot kept its claim, the claim kept it
 * counting as a party to a coupling, and it stood against its partner refusing
 * to move while its window said it was heading for the depot. The player could
 * only free it by skipping the order, which is the half that was right.
 *
 * What is *not* done here is rubbing out the mark on the rake. That mark is
 * how the collision check tells "these two are parting" from "this one is
 * driving into that one" (see CheckTrainCollision()), and the two are touching
 * at exactly this moment -- wiped now, the engine crashes into what it came to
 * collect as it pulls away. It is stale from this moment (IsCoupleClaimStale()
 * asks the engine, and the engine no longer says it is coming), so it holds
 * nothing up: the rake reads as unclaimed to every other engine at once, and
 * the next one that goes looking tidies the field away.
 *
 * @param t the train, any part of it
 */
void ReleaseCoupleErrand(Train *t)
{
	Train *head = t->First();
	head->couple_target = VehicleID::Invalid();
	head->current_order.SetGoToCouple(false);
	head->current_order.SetWaitForCouple(false);
}

/**
 * Has the engine that spoke for this rake stopped coming for it?
 *
 * A claim is only worth as much as the engine behind it. One that has been
 * sold, crashed, or given something else to do is not coming, and the rake it
 * spoke for would otherwise stand there claimed by a ghost for the rest of the
 * game with no engine able to touch it.
 *
 * @param rake the front of a headless rake
 * @return whether its claim should be let go
 */
static bool IsCoupleClaimStale(const Train *rake)
{
	if (rake->couple_claim == VehicleID::Invalid()) return false;

	const Train *claimer = Train::GetIfValid(rake->couple_claim);
	if (claimer == nullptr) return true;
	if (!claimer->IsFrontEngine()) return true;
	if (claimer->vehstatus.Test(VehState::Crashed) || claimer->IsWrecked() || claimer->IsSoldForScrap()) return true;
	/* The two halves of the claim have to agree. If the engine no longer says
	 * it is coming for this rake -- it was given other orders, or it has
	 * already collected something -- then it is not coming. */
	return claimer->couple_target != rake->index;
}

/**
 * Is an engine on its way for this rake right now?
 *
 * The claim on its own is not the answer: a claim outlives the engine behind
 * it until somebody looks, so anyone asking has to ask both halves of the
 * question at once.
 *
 * @param rake the front of a headless rake
 * @return whether the rake is spoken for
 */
bool IsRakeClaimedForCoupling(const Train *rake)
{
	return rake->couple_claim != VehicleID::Invalid() && !IsCoupleClaimStale(rake);
}

/**
 * Note that a rake has changed hands: it has just been spoken for, or the
 * engine that had spoken for it has stopped coming.
 *
 * The depot window keeps rakes that are spoken for in rows of their own, out
 * of the player's reach, so it has to be told when that set changes -- nothing
 * else would bring the window round, since the engine doing the claiming is
 * usually nowhere near. A claim on a rake standing out in the open is not
 * drawn anywhere, so only a rake in a shed is worth the call.
 *
 * @param rake the front of a headless rake whose claim just changed
 */
void MarkCoupleClaimChanged(const Train *rake)
{
	if (rake->track == Track::Depot) InvalidateWindowData(WindowClass::VehicleDepot, rake->tile);
}


/**
 * Does the rake @p rake answer the description the order @p order gives of
 * what it is going to collect?
 *
 * Three filters: how full the wagons are, what they carry, and how many of
 * them there are. Each narrows the choice further and each is free to be set
 * or left alone; every combination is allowed. Left alone, nothing is asked
 * and the first rake waiting will do.
 *
 * They pick which rake to fetch. They never pick part of one -- a rake either
 * answers and is collected whole, or it does not and is left where it stands.
 * Taking a train apart is what the decoupling order is for.
 *
 * In a depot the count is not one of these questions at all: see
 * AssembleDepotRake(). There the stored wagons are a store to draw from, and
 * asking for a number means taking that many out of it. So the caller says
 * whether the count is being asked here; the load and cargo filters are the
 * same question either way.
 *
 * @param order       the order doing the collecting
 * @param rake        the front of a headless rake waiting to be collected
 * @param check_count whether the wagon count is one of the questions
 * @return whether the rake is what the order asked for
 */
static bool MatchesCoupleFilter(const Order &order, const Train *rake, bool check_count = true)
{
	/* The other question: not "is this rake like that" but "is that in this
	 * rake". Every filter describes one wagon -- this model, carrying this,
	 * this full -- and the count says how many such wagons the rake has to
	 * hold. What is found decides; the rest of the rake is not asked at all.
	 * See Order::couple_search for where it came from. */
	if (order.ShouldSearchInRake()) {
		const bool cargo_named = IsValidCargoType(order.GetCoupleCargo());
		uint found = 0;
		for (const Train *u = rake; u != nullptr; u = u->GetNextUnit()) {
			if (order.GetCoupleBuyEngine() != EngineID::Invalid() && u->engine_type != order.GetCoupleBuyEngine()) continue;
			/* One wagon is all its pieces; a set's long wagon carries in the
			 * middle piece and not in the head. */
			bool carries = false;
			bool has_room = false;
			bool has_load = false;
			for (const Train *p = u; p != nullptr; p = p->HasArticulatedPart() ? p->GetNextArticulatedPart() : nullptr) {
				if (p->cargo_cap == 0) continue;
				if (cargo_named && p->cargo_type != order.GetCoupleCargo()) continue;
				carries = true;
				if (p->cargo.StoredCount() < p->cargo_cap) has_room = true;
				if (p->cargo.StoredCount() != 0) has_load = true;
			}
			if (cargo_named && !carries) continue;
			switch (order.GetCoupleLoad()) {
				/* A wagon that carries nothing is neither full nor empty and
				 * is not one of the ones being looked for. */
				case OrderCoupleLoad::Full:  if (!carries || has_room) continue; break;
				case OrderCoupleLoad::Empty: if (!carries || has_load) continue; break;
				default: break;
			}
			found++;
		}
		/* Founding reads the number as the rake's final size, the same as
		 * the whole-rake reading below does: a rake being built is not that
		 * size yet, and one such wagon in it is enough to go on growing it. */
		if (!check_count || order.GetCoupleCount() == 0 || order.ShouldFoundRake()) return found >= 1;
		if (order.IsCoupleCountMinimum()) return found >= order.GetCoupleCount();
		if (order.IsCoupleCountMaximum()) return found >= 1 && found <= order.GetCoupleCount();
		return found == order.GetCoupleCount();
	}

	/* Name a cargo and the fullness question is asked of the wagons carrying
	 * it and of nothing else. "Fetch the wagons for road vehicles once they
	 * are full" is what the two settings together read as, and it is what the
	 * window promises -- each setting narrows the choice further. Asked of
	 * every vehicle in the rake it meant something else and something
	 * unreachable: one empty oil tanker standing in the same rake has room in
	 * it, so the rake was never full and the collector never came. The
	 * player's own case.
	 *
	 * With no cargo named nothing changes: the question is the whole rake's,
	 * as it always was. */
	auto in_scope = [&order](const Train *u) {
		if (!IsValidCargoType(order.GetCoupleCargo())) return true;
		return u->cargo_type == order.GetCoupleCargo() && u->cargo_cap != 0;
	};

	switch (order.GetCoupleLoad()) {
		case OrderCoupleLoad::Any:
		/* The two preferences take anything. They do not choose whether a rake
		 * will do, only which of the ones that will do is taken first, and that
		 * is asked elsewhere (RakeFullness(), used where a target is picked).
		 * Asked here they would be filters, and the whole point of them is that
		 * they never leave a train waiting. */
		case OrderCoupleLoad::AnyFullFirst:
		case OrderCoupleLoad::AnyEmptyFirst:
			break;

		case OrderCoupleLoad::Empty:
			for (const Train *u = rake; u != nullptr; u = u->Next()) {
				if (in_scope(u) && u->cargo.StoredCount() != 0) return false;
			}
			break;

		case OrderCoupleLoad::Full:
			/* Full is full: every wagon it is asked of has no room left. A rake
			 * whose orders say "no loading" used to count as full whatever was
			 * in it -- read as the player having called it done -- and a
			 * collector told to take full wagons went for a row of empty ones
			 * the player moves up to the loading in pieces, "no loading" on
			 * purpose (Paničky Transport, train 6). The player's word: full is
			 * full, and the filter asks the wagons. */
			/* Room left anywhere means it is not full. A vehicle that
			 * carries nothing at all -- a brake van, say -- has no room either,
			 * so it neither makes a rake full nor stops it being full. */
			for (const Train *u = rake; u != nullptr; u = u->Next()) {
				if (in_scope(u) && u->cargo.StoredCount() < u->cargo_cap) return false;
			}
			break;

		default: NOT_REACHED();
	}

	/* Named a wagon, and only that wagon will do -- every vehicle in the rake
	 * has to be one. The player's reason: a wagon does not carry just any road
	 * vehicle, a lorry is longer than a car, so which wagon it is decides what
	 * can ride on it and a rake of the wrong ones is no use whatever it is
	 * carrying. The same model the order buys when the shed is short (see
	 * BuyWagonsIntoDepot()), because those are the two halves of one thought:
	 * this order works with these wagons. It goes on filtering when the buying
	 * is switched off -- that is what lets a yard buy its wagons once and then
	 * go on collecting its own ones for the rest of the game. */
	if (order.GetCoupleBuyEngine() != EngineID::Invalid()) {
		for (const Train *u = rake; u != nullptr; u = u->Next()) {
			/* The pieces a set builds one wagon out of are not asked. A wagon
			 * of a set is several vehicles and every piece carries its own
			 * model number -- CZTR's freight wagons are three, 1318 at the head
			 * and 1393 in the middle -- so asking every piece whether it is the
			 * model the order names threw out every wagon that had any pieces
			 * at all. The order bought them, they stood in the shed and none was
			 * ever collected, and no counter could say why. The game's own
			 * wagons are single vehicles, which is why it only ever happened
			 * with a set loaded: the player's own words, "without the grf it
			 * couples". Only the heads are asked, which is what a model means. */
			if (u->IsArticulatedPart()) continue;
			if (u->engine_type != order.GetCoupleBuyEngine()) return false;
		}
	}

	if (IsValidCargoType(order.GetCoupleCargo())) {
		bool carries_it = false;
		for (const Train *u = rake; u != nullptr; u = u->Next()) {
			if (u->cargo_type == order.GetCoupleCargo() && u->cargo_cap != 0) {
				carries_it = true;
				break;
			}
		}
		if (!carries_it) return false;
	}

	/* One number, four readings -- and asked of the whole rake, whatever cargo
	 * is named. Deliberately not narrowed the way the fullness question above
	 * is: how many wagons is about the length of the train being made, which a
	 * platform and a train-length limit measure whole, while how full they are
	 * is about the cargo work and belongs to the cargo. The player's call. */
	if (check_count && order.GetCoupleCount() != 0 && !order.ShouldFoundRake()) {
		uint count = 0;
		for (const Train *u = rake; u != nullptr; u = u->GetNextUnit()) count++;
		if (order.IsCoupleCountMinimum()) {
			/* "At least": a rake still being grown is left alone until it has
			 * reached the number, then taken whole, however much bigger it got. */
			if (count < order.GetCoupleCount()) return false;
		} else if (order.IsCoupleCountMaximum()) {
			/* "At most": anything up to the number, and a rake that outgrew it
			 * left for an order that will have it. */
			if (count > order.GetCoupleCount()) return false;
		} else {
			if (count != order.GetCoupleCount()) return false;
		}
	}
	/* Founding is the fourth reading and is not asked here at all: the number
	 * is then the rake's final size, a rake being built is by nature not yet
	 * that size, and whether there is room left in it is asked separately
	 * (RakeHasRoomFor()). */

	return true;
}

/**
 * How full a rake is, as a percentage, for the two orders that say "the fullest
 * first" or "the emptiest first".
 *
 * Asked of the same vehicles the fullness filter is asked of: with a cargo
 * named, only of the wagons carrying it; with none, of the whole rake. The two
 * have to agree, or an order set to "fullest first" would sort by one thing
 * while its cargo filter picked by another.
 *
 * A rake with no room in it at all -- an engine, a brake van -- comes out
 * empty, which puts it last among the full and first among the empty. There is
 * no better answer: it is neither, and nothing is carried either way.
 *
 * @param rake  the rake, its head
 * @param order the order asking
 * @return 0 for empty, 100 for full
 */
static uint RakeFullness(const Train *rake, const Order &order)
{
	uint stored = 0;
	uint cap = 0;
	for (const Train *u = rake; u != nullptr; u = u->Next()) {
		if (IsValidCargoType(order.GetCoupleCargo()) && u->cargo_type != order.GetCoupleCargo()) continue;
		stored += u->cargo.StoredCount();
		cap += u->cargo_cap;
	}
	if (cap == 0) return 0;
	return ClampTo<uint>(stored * 100 / cap);
}

/**
 * Of two rakes this order would take, is the first the one to take first?
 *
 * Only the two preferences have an opinion; every other setting takes whatever
 * comes to hand first, which is what it always did. A preference never refuses
 * a rake -- see MatchesCoupleFilter() -- it only puts them in an order.
 *
 * @param order     the order asking
 * @param candidate the rake being considered
 * @param best      the best one found so far (may be nullptr)
 * @return whether the candidate should be preferred
 */
static bool PreferredOverForCoupling(const Order &order, const Train *candidate, const Train *best)
{
	if (best == nullptr) return true;
	switch (order.GetCoupleLoad()) {
		case OrderCoupleLoad::AnyFullFirst: return RakeFullness(candidate, order) > RakeFullness(best, order);
		case OrderCoupleLoad::AnyEmptyFirst: return RakeFullness(candidate, order) < RakeFullness(best, order);
		default: return false;
	}
}

/**
 * How many units this train would leave standing under a "decouple all" order.
 *
 * The engine is not counted, and a double-headed engine's rear half and any
 * articulated part are stepped over, so this is the same number the player
 * writes into a couple or a decouple order -- and the same one the conditional
 * order asks about (OrderConditionVariable::WagonCount). One meaning of "how
 * many wagons", used everywhere it is asked.
 */
uint WagonUnitsBehindEngine(const Train *v)
{
	uint units = 0;
	for (const Train *u = v->GetNextUnit(); u != nullptr; u = u->GetNextUnit()) units++;
	return units;
}

/**
 * How long a platform is, in pixels. Ground that is not a platform holds
 * anything.
 */
static uint PlatformLengthPx(TileIndex tile)
{
	if (!IsRailStationTile(tile)) return UINT_MAX;
	return BaseStation::GetByTile(tile)->GetPlatformLength(tile) * TILE_SIZE;
}

/**
 * How much of a rake's platform is free beside it, in pixels: the longer of
 * the two stretches between the rake and the platform's ends. A rake put
 * down at the far end leaves all of it at the near end, which is where the
 * feeder comes in. A rake standing on no platform has room without end.
 *
 * @param rake the rake, any vehicle of it
 */
static uint FreeRoomBesideRake(const Train *rake)
{
	const Train *on_platform = nullptr;
	for (const Train *u = rake->First(); u != nullptr; u = u->Next()) {
		if (IsRailStationTile(u->tile)) {
			on_platform = u;
			break;
		}
	}
	if (on_platform == nullptr) return UINT_MAX;

	TileIndex tile = on_platform->tile;
	Axis axis = GetRailStationAxis(tile);
	TileIndexDiff delta = TileOffsByAxis(axis);
	TileIndex low = tile;
	TileIndex high = tile;
	while (IsCompatibleTrainStationTile(low - delta, tile)) low -= delta;
	while (IsCompatibleTrainStationTile(high + delta, tile)) high += delta;
	int platform_min = (axis == Axis::X ? TileX(low) : TileY(low)) * TILE_SIZE;
	int platform_max = (axis == Axis::X ? TileX(high) : TileY(high)) * TILE_SIZE + TILE_SIZE;

	int rake_min = INT_MAX;
	int rake_max = INT_MIN;
	for (const Train *u = rake->First(); u != nullptr; u = u->Next()) {
		int pos = axis == Axis::X ? u->x_pos : u->y_pos;
		int half = (u->gcache.cached_veh_length + 1) / 2;
		rake_min = std::min(rake_min, pos - half);
		rake_max = std::max(rake_max, pos + half);
	}
	int room = std::max(rake_min - platform_min, platform_max - rake_max);
	return room > 0 ? (uint)room : 0;
}

/**
 * Would this rake still be within its bounds with @p feeder's wagons added
 * to it?
 *
 * Two bounds, both the player's: the number on the founding order, when there
 * is one, is the rake's final size; and the feeder, wagons and engine, has to
 * fit on the platform in front of the rake -- overhanging it by one tile at
 * most, the player's allowance for the signal tile in the mouth. So a feeder
 * never sets off for a rake it cannot pull up to: it would stand further out
 * than that, on the station waypoint, exactly where the collector has to come
 * in. A rake that
 * has no room is finished -- the feeder waits for a collector to take it
 * away and then founds the next.
 *
 * @param rake   the rake standing at the station
 * @param feeder the train that would couple to it and put its wagons down
 * @param order  the founding couple order
 */
static bool RakeHasRoomFor(const Train *rake, const Train *feeder, const Order &order)
{
	uint units = 0;
	for (const Train *u = rake; u != nullptr; u = u->Next()) {
		if (!u->IsArticulatedPart() && !u->IsRearDualheaded()) units++;
	}
	if (order.GetCoupleCount() != 0 && units + WagonUnitsBehindEngine(feeder) > order.GetCoupleCount()) return false;
	uint room = FreeRoomBesideRake(rake);
	return room == UINT_MAX || room + TILE_SIZE >= feeder->gcache.cached_total_length;
}

static void CollectPlatformTilesBehindWaypoint(const Train *v, const Waypoint *wp, StationID dest, std::set<TileIndex> &out);

/**
 * Would this train, wagons and engine, fit -- overhanging by a tile at most --
 * on the longest platform it could put its wagons down on at @p dest -- behind
 * @p through when the couple order sits behind a station waypoint, anywhere
 * at the station otherwise?
 */
static bool FeederWagonsFitAt(const Train *v, StationID dest, const Waypoint *through)
{
	uint longest = 0;
	if (through != nullptr) {
		std::set<TileIndex> behind;
		CollectPlatformTilesBehindWaypoint(v, through, dest, behind);
		for (TileIndex t : behind) longest = std::max(longest, PlatformLengthPx(t));
	} else {
		const Station *st = Station::GetIfValid(dest);
		if (st == nullptr) return false;
		for (TileIndex t : st->train_station) {
			if (IsRailStationTile(t) && GetStationIndex(t) == dest) longest = std::max(longest, PlatformLengthPx(t));
		}
	}
	return longest == UINT_MAX || longest + TILE_SIZE >= v->gcache.cached_total_length;
}

/**
 * How many vehicles a rake is, counting an engine or wagon and everything
 * permanently attached to it as one.
 *
 * @param rake the front of a chain
 * @return the number of units in it
 */
static uint CountUnits(const Train *rake)
{
	uint count = 0;
	for (const Train *u = rake; u != nullptr; u = u->GetNextUnit()) count++;
	return count;
}

/**
 * How many wagons a shed stores before orders may add no more to it. The
 * player's number.
 *
 * Nothing else bounds it. The train limit counts trains, the train-length
 * limit measures one train, and a stored wagon is neither; the only other
 * ceiling is the number of vehicles the whole game can hold. An order left
 * buying, or putting wagons down in the same shed lap after lap, fills a shed
 * without end, and a forgotten switch is exactly how that happens.
 *
 * Only the two things orders do are held to it: buying wagons into the shed
 * and putting wagons down in it. The player's own hands in the depot window
 * are not, and neither is a tow bringing something in -- a tow that could be
 * turned away would leave the line blocked.
 */
static constexpr uint DEPOT_WAGON_LIMIT = 420;

/**
 * How many wagons stand stored in a shed: every free chain in it, a wagon of a
 * set counted once. Trains parked there are trains and are not counted.
 */
static uint StoredWagonsInDepot(TileIndex depot_tile)
{
	uint stored = 0;
	for (const Train *t : Train::Iterate()) {
		if (!t->IsFreeWagon()) continue;
		if (t->track != Track::Depot || t->tile != depot_tile) continue;
		stored += CountUnits(t);
	}
	return stored;
}

/**
 * Write down why a train stands instead of buying into or putting wagons down
 * in a shed, and tell the player once, when it starts. Written every time the
 * refusal is decided and quiet while nothing changes, so a train held for a
 * year is announced once and not every tick.
 *
 * @param v      the train, its head
 * @param hold   why it stands, or #DepotHold::None when nothing holds it now
 * @param stored how many wagons the shed stores, for the message
 */
static void SetDepotHold(Train *v, DepotHold hold, uint stored = 0)
{
	if (v->depot_hold == hold) return;
	v->depot_hold = hold;
	SetWindowWidgetDirty(WindowClass::VehicleView, v->index, WID_VV_START_STOP);
	if (hold == DepotHold::None) return;

	if (_show_train_orientation) {
		IConsolePrint(CC_WARNING, "Vlak {}: {} (v depu {} vagonu, limit {})", v->unitnumber,
				hold == DepotHold::BuyFull ? "nekoupi, depo je plne" :
				hold == DepotHold::DecoupleFull ? "neodpoji, depo je plne" :
				"nekoupi, rozkaz chce plne vagony a koupeny je prazdny",
				stored, DEPOT_WAGON_LIMIT);
	}
	if (v->owner != _local_company) return;
	switch (hold) {
		case DepotHold::BuyFull:
			AddVehicleAdviceNewsItem(AdviceType::Order, GetEncodedString(STR_NEWS_TRAIN_DEPOT_FULL_NO_BUY, v->index, stored), v->index);
			break;
		case DepotHold::DecoupleFull:
			AddVehicleAdviceNewsItem(AdviceType::Order, GetEncodedString(STR_NEWS_TRAIN_DEPOT_FULL_NO_DECOUPLE, v->index, stored), v->index);
			break;
		case DepotHold::BuyNeverFull:
			AddVehicleAdviceNewsItem(AdviceType::Order, GetEncodedString(STR_NEWS_TRAIN_BUY_NEVER_FULL, v->index), v->index);
			break;
		default: break;
	}
}

/**
 * Put together, out of the wagons stored in a depot, exactly as many as the
 * order asked for, and hand back the result as one rake.
 *
 * A platform and a shed are not the same kind of place, and a number written
 * on an order does not mean the same thing at each. A rake standing at a
 * platform is something somebody put there whole: asking for four wagons
 * there is asking *which* rake to fetch, and one of five is not it. A shed is
 * a store. Wagons are put into it a few at a time by whatever happened to
 * come by, and they sit there in whatever groups they were dropped in --
 * groups that mean nothing at all to the train coming to collect. Asking for
 * four wagons there is asking for four wagons.
 *
 * So that is what it does: it counts what is in the shed, and if there are
 * enough it takes exactly the number asked for -- across as many of the
 * stored groups as it takes, since the groups are not the point -- and leaves
 * the remainder standing as its own. Not enough, and it takes nothing at all
 * and waits. Half a load is worse than none: everything downstream is built
 * on the number arriving.
 *
 * The wagons it is taking are put together into one rake here and now, rather
 * than noted down to be gathered on arrival. That is what makes a reservation
 * visible and what makes several of them possible: the rake this train has
 * spoken for is a rake, standing in the shed with its own row in the depot
 * window marked reserved, and what is left over is a rake too -- which the
 * next engine sent here draws its own from, and so on. Nothing has to hold
 * "two out of those five" anywhere, because after this there is no such
 * thing: there is a two and there is a three.
 *
 * The load and cargo filters still ask their question of a whole stored rake,
 * as they do at a platform. They pick which of the stored groups may be drawn
 * from; the count says how many to take.
 *
 * @param v          the collecting engine
 * @param depot_tile the shed its order names
 * @param want       how many vehicles it was told to collect
 * @return the assembled rake, or nullptr if the shed cannot fill the order
 */
/**
 * How many stored units in a shed a "go to couple" order could draw on.
 *
 * Count first, touch nothing: a shed that cannot fill the order must be left
 * exactly as it was -- rearranged and then not collected from would be the
 * worst of both. Which is also what makes this the right thing to ask when
 * the question is merely "would there be anything there", with no intention
 * of taking it (see CoupleOrderWouldFindSomething()); asked that way it is
 * the same count from the same rakes through the same filter, so the answer
 * and the collecting can never disagree.
 *
 * @param v          the collecting engine
 * @param order      its "go to couple" order
 * @param depot_tile the shed the order names
 * @param[out] pile  the rakes counted, where the caller means to draw on them
 * @param tidy       whether to let go of claims that have gone stale; a
 *                   question that is only being asked writes nothing at all,
 *                   and a stale claim answers the same either way
 * @return how many units are on offer
 */
static uint FreeDepotUnitsFor(Train *v, const Order &order, TileIndex depot_tile, std::vector<Train *> *pile, bool tidy)
{
	uint available = 0;
	for (Train *rake : Train::Iterate()) {
		if (rake == v) continue;
		if (rake->owner != v->owner) continue;
		if (!rake->IsFreeWagon()) continue;
		if (rake->track != Track::Depot || rake->tile != depot_tile) continue;
		if (rake->index == v->depot_dropped_rake) continue; // this train's own leavings
		bool stale = IsCoupleClaimStale(rake);
		if (stale && tidy) {
			rake->couple_claim = VehicleID::Invalid();
			MarkCoupleClaimChanged(rake);
		}
		if (!stale && rake->couple_claim != VehicleID::Invalid()) continue; // spoken for
		if (!MatchesCoupleFilter(order, rake, false)) continue;

		if (pile != nullptr) pile->push_back(rake);
		available += CountUnits(rake);
	}
	return available;
}

/**
 * Buy the wagons a depot order is short of, into the shed it collects from.
 *
 * The player's design: early on there are no wagons in circulation to collect,
 * so a shunter working a yard buys what it is short of and couples that; once
 * enough of them are going round, the player switches the buying off and the
 * same order goes on collecting what comes back. See Order::couple_buy_engine.
 *
 * It tops up rather than buying a fresh set: what already stands in the shed
 * has been counted by the caller and only the difference is bought. The number
 * is the couple filter's own -- "couple 8" is what the order wants, whether
 * the eight are bought or found.
 *
 * Each wagon is bought already fitted for the cargo the filter asks for, which
 * is why the purchase list opens filtered to it: what can be bought can carry
 * what the order came for, and nothing has to be refitted afterwards.
 *
 * Bought into the shed the order names rather than where the engine happens to
 * be standing, and at the moment the order comes up rather than on arrival.
 * That is not a shortcut -- it is the only moment there is. A collector does
 * not set off for a shed that has not got what it came for (see
 * CoupleOrderWouldFindSomething()), so an engine that waited to arrive before
 * buying would wait for ever.
 *
 * @param v          the collecting engine
 * @param order      its "go to couple" order
 * @param depot_tile the shed the order names
 * @param missing    how many it is short of
 * @return how many were bought
 */
static uint BuyWagonsIntoDepot(Train *v, const Order &order, TileIndex depot_tile, uint missing)
{
	if (!order.ShouldBuyWagons()) return 0;

	EngineID eid = order.GetCoupleBuyEngine();
	const Engine *e = Engine::GetIfValid(eid);
	if (e == nullptr || e->type != VehicleType::Train) return 0;
	if (!e->company_avail.Test(v->owner)) return 0;

	/* A train standing in a shed because it may not put its wagons down there
	 * says so; nothing about buying is allowed to write over that. */
	auto hold = [v](DepotHold h, uint stored = 0) {
		if (v->depot_hold != DepotHold::DecoupleFull) SetDepotHold(v, h, stored);
	};

	/* A wagon is bought empty, and nothing loads it in a shed. An order that
	 * takes only full wagons can never take one it bought, and it went on
	 * buying regardless -- the whole shortfall again on every tick, for as long
	 * as the money lasted: the new wagons stood in the shed, failed the filter,
	 * and the order was exactly as short as before. The rig counted eight
	 * thousand purchases in four thousand ticks. So nothing is bought, and the
	 * train stands and says why. */
	if (order.GetCoupleLoad() == OrderCoupleLoad::Full) {
		hold(DepotHold::BuyNeverFull);
		return 0;
	}

	/* Same trap as every other command run from a vehicle tick: it reads
	 * whichever company happens to be current. */
	AutoRestoreBackup cur_company(_current_company, v->owner);

	CargoType cargo = IsValidCargoType(order.GetCoupleCargo()) ? order.GetCoupleCargo() : INVALID_CARGO;
	uint stored = StoredWagonsInDepot(depot_tile);
	bool full = false;
	uint bought = 0;
	for (uint i = 0; i < missing; i++) {
		/* The shed takes no more (DEPOT_WAGON_LIMIT). What was bought up to
		 * the limit stays bought; the order is short and waits, the same way
		 * it waits when the money runs out. */
		if (stored >= DEPOT_WAGON_LIMIT) {
			full = true;
			break;
		}
		auto [cost, new_id, refit_cap, mail_cap, caps] = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute,
				depot_tile, eid, true, cargo, ClientID::Invalid);
		if (cost.Failed()) {
			/* Out of money, or the shed will not hold another one. Whatever was
			 * bought stays bought; the order is still short, and being short is
			 * the ordinary answer to a filter that is not met -- the train
			 * waits and says so, exactly as it did before. */
			if (_show_train_orientation) {
				SayOnChange(v, fmt::format("Vlak {}: nakup vagonku do depa ({},{}) ODMITNUTO - {}", v->unitnumber,
						TileX(depot_tile), TileY(depot_tile), GetString(cost.GetErrorMessage())));
			}
			break;
		}
		if (Train::GetIfValid(new_id) == nullptr) break;
		bought++;
		stored++;
	}
	hold(full ? DepotHold::BuyFull : DepotHold::None, stored);

	if (bought != 0 && _show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: koupeno {} vagonku ({}) do depa ({},{}), chybelo {}", v->unitnumber, bought,
				GetString(e->info.string_id), TileX(depot_tile), TileY(depot_tile), missing);
	}
	return bought;
}

/**
 * Total length of a chain, in the units the train-length limit is counted in.
 */
static uint ChainLength(const Train *t)
{
	uint len = 0;
	for (const Train *u = t; u != nullptr; u = u->Next()) len += u->gcache.cached_veh_length;
	return len;
}

/**
 * How long the free wagons standing in this shed that the order would take
 * are, together.
 */
static uint DepotPileLength(Train *v, const Order &order, TileIndex depot_tile)
{
	std::vector<Train *> pile;
	FreeDepotUnitsFor(v, order, depot_tile, &pile, false);
	uint len = 0;
	for (const Train *rake : pile) len += ChainLength(rake);
	return len;
}

/**
 * How many wagons a shed is asked for when the order names no number at all:
 * as many as make the train as long as the game allows.
 *
 * The player's own reading of a depot order with no number on it: "a train may
 * be fifteen tiles here, so any is fifteen tiles' worth" -- and either way
 * round, in his words, "it buys the maximum allowed length, or it couples what
 * is in the shed". A yard given no count wants a full train, not one wagon,
 * whether the wagons are bought or already standing there. (The other two
 * readings of the number, "at least" and "at most", are a platform's question
 * and cannot be set on a depot order at all -- the count box opens there
 * without those buttons.)
 *
 * The length is reckoned from the engine, not left to the shed. A shed refuses
 * to splice a rake longer than the limit -- which is the limit on the rake
 * alone. Filled to that, the rake would be a full train by itself and the
 * engine that came for it would not fit in front; so the engine's own length
 * comes off the room first.
 *
 * Buying and counting are one question, not two. A wagon bought into a shed
 * stands there on its own, so buying fifteen tiles' worth and then collecting
 * "any rake" would fetch exactly one of them; the number this returns is the
 * one the ordinary count path then makes a rake of, which is what leaves with
 * the engine.
 *
 * One wagon is bought and measured rather than reckoned from the model: an
 * articulated wagon is several vehicles and its length is not something this
 * can be told. The rest is a division, every wagon of a model being the same.
 *
 * @param v          the collecting engine
 * @param order      its "go to couple" order
 * @param depot_tile the shed the order names
 * @return how many units to take, 0 if not one of them would fit
 */
static uint WantFullTrainFromDepot(Train *v, const Order &order, TileIndex depot_tile)
{
	int room = _settings_game.vehicle.max_train_length * TILE_SIZE - (int)ChainLength(v);
	if (room <= 0) return 0;

	if (order.ShouldBuyWagons()) {
		int have = (int)DepotPileLength(v, order, depot_tile);
		if (have < room && BuyWagonsIntoDepot(v, order, depot_tile, 1) != 0) {
			int one = (int)DepotPileLength(v, order, depot_tile) - have;
			int more = one > 0 ? (room - have - one) / one : 0;
			if (more > 0) BuyWagonsIntoDepot(v, order, depot_tile, more);
		}
	}

	/* What the shed holds now, taken in the order it would be taken in and for
	 * as long as it fits behind this engine. */
	std::vector<Train *> pile;
	FreeDepotUnitsFor(v, order, depot_tile, &pile, true);
	uint units = 0;
	int len = 0;
	for (const Train *rake : pile) {
		int l = (int)ChainLength(rake);
		if (len + l > room) break;
		len += l;
		units += CountUnits(rake);
	}
	return units;
}

static Train *AssembleDepotRake(Train *v, const Order &order, TileIndex depot_tile, uint want)
{
	std::vector<Train *> pile;
	uint available = FreeDepotUnitsFor(v, order, depot_tile, &pile, true);

	/* Which of the shed's wagons go into the rake, when the order has an
	 * opinion about how full they should be. A rake made to a number is made
	 * out of whatever the shed holds, so "the fullest first" has to be said
	 * here as well as where a ready-made rake is picked -- otherwise the
	 * setting would work at a platform and quietly do nothing in a shed, which
	 * is the worst of both. */
	if (order.GetCoupleLoad() == OrderCoupleLoad::AnyFullFirst || order.GetCoupleLoad() == OrderCoupleLoad::AnyEmptyFirst) {
		bool fullest = order.GetCoupleLoad() == OrderCoupleLoad::AnyFullFirst;
		std::stable_sort(pile.begin(), pile.end(), [&order, fullest](const Train *a, const Train *b) {
			uint fa = RakeFullness(a, order);
			uint fb = RakeFullness(b, order);
			return fullest ? fa > fb : fa < fb;
		});
	}

	/* Short, and told to buy what is missing: bought now, and counted again
	 * from scratch -- what was bought is an ordinary free wagon standing in
	 * that shed and has to pass the same filter as anything else that stands
	 * there. See BuyWagonsIntoDepot(). */
	if (available < want && order.ShouldBuyWagons() && BuyWagonsIntoDepot(v, order, depot_tile, want - available) != 0) {
		pile.clear();
		available = FreeDepotUnitsFor(v, order, depot_tile, &pile, true);
	}

	/* Not enough: nothing is taken and nothing is moved. The waiting train says
	 * why for itself, once, from the hold in TrainLocoHandler() -- said again
	 * from here it would be said every tick for as long as the shed stayed
	 * short, which is exactly the console-burying repetition that hold was
	 * rewritten to stop. */
	if (available < want) return nullptr;

	/* Same trap as every other consist surgery: commands read whichever
	 * company happens to be current. */
	AutoRestoreBackup cur_company(_current_company, v->owner);

	Train *head = nullptr;
	uint have = 0;
	for (Train *rake : pile) {
		if (have >= want) break;
		if (head == nullptr) {
			head = rake;
		} else if (TryConsistSplice(DoCommandFlag::Execute, rake, head->Last(), true).Failed()) {
			/* Too long joined, or something else the splice would not have.
			 * Whatever is already together stays together -- it is a perfectly
			 * ordinary stored rake -- and nothing is claimed. */
			break;
		}
		have += CountUnits(rake);
	}

	if (head == nullptr || have < want) return nullptr;

	if (have > want) {
		/* Give back the surplus. Counted off the front, so the wagons that
		 * were first into the shed are the first out of it. */
		Train *split_point = head;
		for (uint i = 0; i < want; i++) {
			split_point = split_point->GetNextVehicle();
			if (split_point == nullptr) return nullptr; // cannot happen: have > want
		}
		if (split_point->IsRearDualheaded()) return nullptr; // can't split a multiheaded engine in half
		if (TryConsistSplice(DoCommandFlag::Execute, split_point, nullptr, true).Failed()) return nullptr;
		head->ConsistChanged(CCF_ARRANGE);
		Train *left_over = split_point->First();
		left_over->ConsistChanged(CCF_ARRANGE);
	}

	InvalidateWindowData(WindowClass::VehicleDepot, depot_tile);
	SetWindowDirty(WindowClass::VehicleDepot, depot_tile);
	return head;
}

/**
 * Could @p v couple to @p partner, ignoring where either of them is?
 *
 * This is the single place that decides what counts as a valid coupling
 * partner; everything else that asks the question (whether a partner is
 * adjacent, whether one is somewhere on a platform, whether one can be
 * coupled to right now) goes through here, so the pathfinder can never
 * route to a spot where the coupling would then be refused, and the
 * coupling can never refuse a spot the pathfinder deliberately aimed for.
 * See FEATURE_DESIGN_COUPLING_TOW.md.
 *
 * @param v       the train looking to couple
 * @param partner candidate partner, front of its own consist (may be nullptr)
 * @return true if the two could be coupled
 */
static bool IsValidCouplePartner(const Train *v, const Train *partner)
{
	if (partner == nullptr) return false;
	if (partner == v->First()) return false; // that's us
	/* Never another company's -- save the one its tow was called for (rail_sharing.h). */
	if (partner->owner != v->owner && !RailSharingTowPair(v->First(), partner)) return false;

	/* And this train has to be here for a coupling in the first place. Without
	 * that the question is only ever asked of trains that are, so nothing was
	 * asking it; now that the collision exception asks as well, it is asked of
	 * every train that comes near another one. An engine simply passing a rake
	 * of wagons is not collecting them. */
	if (!IsPartyToACoupling(v)) return false;

	/* A rescue engine sent to fetch a particular train couples to that train
	 * and to nothing else. What it is going to fetch is a casualty by
	 * definition -- broken down or wrecked, an engine at its head, none of
	 * which describes wagons waiting to be collected -- so it is answered here
	 * on its own terms and none of the ordinary conditions apply to it. */
	if (v->First()->rescue_target == partner->index) return IsOnRescueRun(v->First());

	/* A wreck is not excluded -- fetching one is the whole point. Only vanilla's
	 * own kind of wreckage, which nothing can do anything with, still is. */
	if (partner->vehstatus.Test(VehState::Crashed)) return false;
	if (partner->cur_speed != 0) return false;
	/* A train that has anything to do with a depot is not standing anywhere to
	 * be coupled to. One on its way out is halfway between two worlds, and one
	 * inside has no position at all -- grabbing either by the tail drags it
	 * back into the depot, brake and all, which is what was seen to happen to a
	 * train reversing in while engines came past under a coupling order. */
	if (IsAnyPartInsideDepot(partner)) return false;

	/* And it has to be something that is actually waiting to be collected: a
	 * rake of wagons with no engine, left at a platform under a "wait to be
	 * coupled" order.
	 *
	 * Without this, any train of ours standing still anywhere counted as a
	 * partner -- an engine that has just finished collecting its wagons, or one
	 * sitting broken down on the line. An engine on its way to couple then
	 * drove at it and the two collided, because the exception that says "this
	 * is not a crash, this is what I came for" only covers a headless rake.
	 * Worse, the collecting engine kept seeing a partner in wagons that had
	 * already been collected by somebody else, so it never gave up on them. */
	if (!IsWaitingToBeCoupled(partner)) return false;

	/* A casualty is a rescue engine's business and nobody else's. A train that
	 * has broken down or crashed does count as waiting to be fetched -- that is
	 * what puts it on a rescue engine's list -- but an ordinary engine sent to
	 * collect wagons must not take one for what it came for. It has no way to
	 * put it down again and no reason to be near it; what it does instead is
	 * drive straight into it, and one wreck at a station becomes two.
	 *
	 * The rescue engine reaches its casualty by the answer given further up,
	 * where it is named outright, so this takes nothing away from it. */
	if (partner->breakdown_ctr == 1 || partner->IsWrecked() || partner->IsSoldForScrap()) return false;
	/* Either a rake of wagons or a whole train of its own that is waiting to be
	 * picked up and carried along as part of a bigger one. Two little trains
	 * joining to run as one is the same arrangement as an engine collecting
	 * wagons, seen from the other end. */
	if (!partner->IsFreeWagon() && !partner->IsFrontEngine()) return false;

	/* Once this train has chosen what it is going for, nothing else will do.
	 * Without that, the route search would happily settle on some other rake
	 * that also passes the filter, and the train would end up driving to
	 * whatever it had reserved instead of to what it had picked. */
	const Train *head = v->First();
	if (head->couple_target != VehicleID::Invalid()) return partner->index == head->couple_target;

	/* And it must not already be somebody else's errand. */
	if (partner->couple_claim != VehicleID::Invalid() && partner->couple_claim != head->index &&
			!IsCoupleClaimStale(partner)) {
		return false;
	}

	return MatchesCoupleFilter(head->current_order, partner);
}

/**
 * Collect the platform tiles of station @p dest that lie along the rails
 * around station waypoint @p wp.
 *
 * A station waypoint names the group of platforms its couple order is for --
 * "the number of the platform", in the player's words -- and one station can
 * carry several such groups, each behind its own waypoint. The claim search
 * scoped only by station could not tell them apart and sent a collector to
 * whichever group's rake it found first; the wagons behind the other number
 * were somebody else's plan. So the rails themselves are asked: a bounded
 * walk out of the waypoint's tiles, along everything connected, collecting
 * the platform tiles of the destination station it runs into. Another
 * waypoint's tile ends a branch -- that ground belongs to another number.
 *
 * @param v    the collector (for rail compatibility of the walk)
 * @param wp   the station waypoint the search looks through
 * @param dest the couple order's station
 * @param out  the platform tiles of @p dest found around the waypoint
 */
static void CollectPlatformTilesBehindWaypoint(const Train *v, const Waypoint *wp, StationID dest, std::set<TileIndex> &out)
{
	std::vector<std::pair<TileIndex, Trackdir>> open;
	std::set<uint64_t> seen;
	for (TileIndex t : wp->train_station) {
		if (!IsRailWaypointTile(t) || GetStationIndex(t) != wp->index) continue;
		if (GetRailStationAxis(t) == Axis::X) {
			open.emplace_back(t, Trackdir::X_NE);
			open.emplace_back(t, Trackdir::X_SW);
		} else {
			open.emplace_back(t, Trackdir::Y_NW);
			open.emplace_back(t, Trackdir::Y_SE);
		}
	}

	CFollowTrackRail ft(v, GetAllCompatibleRailTypes(v->railtypes));
	uint budget = 128;
	while (!open.empty()) {
		auto [tile, td] = open.back();
		open.pop_back();
		if (!seen.insert(tile.base() * 16 + to_underlying(td)).second) continue;
		if (budget == 0) break;
		budget--;

		if (IsRailStationTile(tile)) {
			if (GetStationIndex(tile) == dest) {
				/* The whole platform, not the one tile the walk happens to
				 * touch: the track follower crosses a platform in a single
				 * step, reporting only its far end, and the wagons stand in
				 * the middle. Collected tile by tile along the platform's own
				 * axis instead, or a rake parked mid-platform is never "in
				 * reach" of anything. */
				Axis axis = GetRailStationAxis(tile);
				for (DiagDirection dir : {AxisToDiagDir(axis), ReverseDiagDir(AxisToDiagDir(axis))}) {
					for (TileIndex pt = tile; IsRailStationTile(pt) && GetStationIndex(pt) == dest && GetRailStationAxis(pt) == axis; pt = TileAddByDiagDir(pt, dir)) {
						out.insert(pt);
					}
				}
			}
		} else if (IsRailWaypointTile(tile) && GetStationIndex(tile) != wp->index) {
			continue;
		}

		if (!ft.Follow(tile, td)) continue;
		TrackdirBits bits = ft.new_td_bits;
		while (bits.Any()) {
			open.emplace_back(ft.new_tile, RemoveFirstTrackdir(bits));
		}
	}
}

/**
 * Find the rake a train under a "go to couple" order is going to fetch,
 * speaking for it if nobody has yet.
 *
 * An engine sent to collect wagons has nowhere to stop once it has set off --
 * reaching them is the whole route, and the rules that let it pull up against
 * them are the rules that let it past the signals guarding the platform. It
 * has nowhere else to go either, since the order names wagons and not a place
 * to be. So two engines sent to the same rake means one of them arriving to
 * find nothing, with no way to stop and nothing to do instead. The first to
 * want a rake speaks for it, and it is offered to nobody else until that
 * engine has it or has given up.
 *
 * @param v     the train, front of its consist
 * @param order   the "go to couple" order being worked -- usually the current
 *                order, but a train holding short of a station waypoint asks
 *                with the couple order that lies behind it (see the
 *                #WPF_STATION_SEARCH hold in TrainLocoHandler())
 * @param through the station waypoint the search looks through, if any; only
 *                rakes on platforms along its rails are on offer
 * @return the rake it is to fetch, or nullptr if there is nothing for it
 */
static Train *FindOrClaimCoupleTarget(Train *v, const Order &order, const Waypoint *through = nullptr, bool *saw_full_rake = nullptr, bool claim = true)
{
	/* A couple order can name a station or a depot. At a station the offer is
	 * anything waiting there to be coupled -- a rake, or a whole train. In a
	 * depot the only thing on offer is a rake of stored wagons: trains couple
	 * at stations, in the open, where the player can see it. A stored rake
	 * has no "waiting" order to carry, and needs none: a headless chain shut
	 * in a shed is not going anywhere by itself, so standing there is the
	 * whole of what waiting means for it. */
	bool depot_order = order.IsType(OT_GOTO_DEPOT);
	StationID dest = StationID::Invalid();
	TileIndex depot_tile = INVALID_TILE;
	if (depot_order) {
		const Depot *depot = Depot::GetIfValid(order.GetDestination().ToDepotID());
		if (depot == nullptr) {
			v->couple_target = VehicleID::Invalid();
			return nullptr;
		}
		depot_tile = depot->xy;
	} else {
		dest = order.GetDestination().ToStationID();
	}
	/* A shed with a number on the order is a store to take that many out of,
	 * not a shelf of ready-made rakes to pick one off. Anything already spoken
	 * for by this train is looked up the ordinary way below -- the rake was
	 * made up when it was claimed and is not remade every tick. */
	/* No number on the order -- "any rake of my wagon will do" -- and told to
	 * buy. Buying still has to know how many, and with no number the answer is
	 * a full train: a train may be as many tiles long as the game allows, so
	 * that is what any is worth (the player's own reading, WantFullTrainFromDepot()).
	 * Without this the order could never buy at all, because buying was only
	 * ever done on the way to making up a rake of a named size: the train
	 * jumped to the order, found nothing it would take, and stood there. The
	 * player's report, word for word: "poskoci to na ten prikaz ale nejede". */
	uint want = order.GetCoupleCount();
	if (depot_order && want == 0 && v->couple_target == VehicleID::Invalid()) {
		want = WantFullTrainFromDepot(v, order, depot_tile);
	}

	if (depot_order && want != 0 && v->couple_target == VehicleID::Invalid()) {
		Train *made = AssembleDepotRake(v, order, depot_tile, want);
		if (made == nullptr) return nullptr;

		if (_show_train_orientation) {
			/* How full what it made up is: with "the fullest first" set, that
			 * number is the whole of what the setting does, and no other line
			 * says it. */
			IConsolePrint(CC_INFO, "Vlak {}: v depu ({},{}) si odlozil {} vozu k sebrani (rada {}, naplnena na {}%)", v->unitnumber,
					TileX(depot_tile), TileY(depot_tile), want, made->index.base(), RakeFullness(made, order));
		}
		made->couple_claim = v->index;
		v->couple_target = made->index;
		MarkCoupleClaimChanged(made);
		return made;
	}

	std::set<TileIndex> behind;
	if (through != nullptr && !depot_order) CollectPlatformTilesBehindWaypoint(v, through, dest, behind);

	Train *unclaimed = nullptr;

	for (Train *rake : Train::Iterate()) {
		if (rake == v) continue;
		/* Its own company's -- or the foreign rake this tow was called for (rail_sharing.h). */
		if (rake->owner != v->owner && !(rake->foreign_tow_by == v->owner && v->rescue_target == rake->index)) continue;
		if (depot_order) {
			if (!rake->IsFreeWagon()) continue;
			if (rake->track != Track::Depot || rake->tile != depot_tile) continue;
			if (rake->index == v->depot_dropped_rake) continue; // this train's own leavings
		} else {
			/* Wagons waiting to be collected, or a whole little train waiting to be
			 * carried along as part of a bigger one. */
			if (!rake->IsFreeWagon() && !rake->IsFrontEngine()) continue;
			if (!IsWaitingToBeCoupled(rake)) {
				/* Say why the collector is not being sent, when the reason is
				 * the one the player cannot see from the rake itself: the
				 * engine that dropped it has not pulled clear yet. */
				if (_show_train_orientation && rake->IsFreeWagon() && rake->last_station_visited == dest &&
						IsRakeHeldByDropper(rake) && (v->tick_counter & 0x1F) == 0) {
					IConsolePrint(CC_INFO, "Vlak {}: vagonky zatim nejsou k mani - nastupiste jeste obsazene masinkou, ktera je odlozila", v->unitnumber);
				}
				continue;
			}
			if (rake->last_station_visited != dest) continue;
			/* A casualty -- broken down, wrecked, sold for scrap -- does wait to be fetched, but by its rescue
			 * engine alone: IsValidCouplePartner() turns it down for anybody else, and the two have to agree.
			 * Taken here it was a target no road led to, and the collector went on to whatever safe ground it
			 * was given, straight into it (the player's polygon, depot A, 20. 11.: a clone of 89 under "couple
			 * any" claimed 42, broken down as it left station 1 with its partner, and crashed into it -- one
			 * breakdown, two wrecks). */
			if ((rake->breakdown_ctr == 1 || rake->IsWrecked() || rake->IsSoldForScrap()) && v->rescue_target != rake->index) continue;
			if (through != nullptr) {
				bool on_reachable = false;
				for (const Train *u = rake; u != nullptr; u = u->Next()) {
					if (behind.count(u->tile) != 0) {
						on_reachable = true;
						break;
					}
				}
				if (!on_reachable) continue;
			}
		}

		bool stale = IsCoupleClaimStale(rake);
		if (stale && claim) {
			rake->couple_claim = VehicleID::Invalid();
			MarkCoupleClaimChanged(rake);
		}

		if (!stale && rake->couple_claim == v->index) {
			if (claim) v->couple_target = rake->index; // already ours
			return rake;
		}
		if (!stale && rake->couple_claim != VehicleID::Invalid()) continue; // somebody else's
		if (!MatchesCoupleFilter(order, rake)) continue;
		/* A founding order grows a rake only while there is room in it for
		 * what this train brings; a finished rake is left for a collector. */
		if (order.ShouldFoundRake() && !depot_order && !RakeHasRoomFor(rake, v, order)) {
			if (saw_full_rake != nullptr) *saw_full_rake = true;
			continue;
		}

		/* First come, first served -- unless the order says which to take
		 * first, and then the whole offer is looked at before one is picked. */
		if (PreferredOverForCoupling(order, rake, unclaimed)) unclaimed = rake;
	}

	/* Only asked about, not wanted: nothing is spoken for and nothing written. */
	if (!claim) return unclaimed;

	if (unclaimed != nullptr) {
		if (_show_train_orientation && v->couple_target != unclaimed->index) {
			uint stored = 0;
			uint cap = 0;
			for (const Train *u = unclaimed; u != nullptr; u = u->Next()) { stored += u->cargo.StoredCount(); cap += u->cargo_cap; }
			IConsolePrint(CC_INFO, "Vlak {}: zabral cil spojeni {} na ({},{}) (drive {}) - filtr naklad {} ({}), rada veze {}/{}", v->unitnumber,
					unclaimed->index.base(), TileX(unclaimed->tile), TileY(unclaimed->tile), v->couple_target.base(),
					to_underlying(order.GetCoupleLoad()), IsValidCargoType(order.GetCoupleCargo()) ? GetString(CargoSpec::Get(order.GetCoupleCargo())->name) : "-", stored, cap);
		}
		unclaimed->couple_claim = v->index;
		v->couple_target = unclaimed->index;
		MarkCoupleClaimChanged(unclaimed);
	} else {
		if (_show_train_orientation && v->couple_target != VehicleID::Invalid()) {
			IConsolePrint(CC_INFO, "Vlak {}: cil spojeni zmizel (byl {})", v->unitnumber,
					v->couple_target.base());
		}
		v->couple_target = VehicleID::Invalid();
	}
	return unclaimed;
}

/**
 * Would a "go to couple" order find anything, asked without speaking for it?
 *
 * The question a conditional order asks on the player's behalf: "if there is
 * nothing to couple where I am going, send me elsewhere". It is asked of the
 * couple order itself -- its station or shed, its cargo filter, its count --
 * so that there is one place where what this train wants is written down.
 * A filter of its own on the condition would be a second place to say the
 * same thing, and the moment the two differed the condition would be
 * answering about something the train was never going to pick up.
 *
 * Nothing is claimed and nothing is written: this is a look, and a look that
 * spoke for a rake would take it out of the reach of the train that is
 * actually going there.
 *
 * @param v     the train asking
 * @param order the "go to couple" order to ask about
 * @return whether that order would find something
 */
bool CoupleOrderWouldFindSomething(const Train *v, const Order &order)
{
	if (!order.ShouldGoToCouple()) return false;

	/* The search below is written to be able to speak for what it finds, so it
	 * takes the train as something it may write on. Handed "do not claim" it
	 * writes nothing -- which is what makes this cast safe, and the only
	 * reason it is here. */
	Train *asker = const_cast<Train *>(v);

	/* A shed with a number on the order is a store to draw that many out of,
	 * and the search would make the rake up on the spot. Asked rather than
	 * wanted, the question is whether the shed holds that many -- the same
	 * count off the same rakes that the making would start from. */
	if (order.IsType(OT_GOTO_DEPOT) && order.GetCoupleCount() != 0) {
		const Depot *depot = Depot::GetIfValid(order.GetDestination().ToDepotID());
		if (depot == nullptr) return false;
		return FreeDepotUnitsFor(asker, order, depot->xy, nullptr, false) >= order.GetCoupleCount();
	}

	return FindOrClaimCoupleTarget(asker, order, nullptr, nullptr, false) != nullptr;
}

/**
 * Which rake this order would take, without taking it.
 *
 * The same look as CoupleOrderWouldFindSomething(), answering with the rake
 * rather than with yes or no. There for the rig: "prefer the fullest" is a
 * question of which of several is picked, and no counter can see that -- the
 * train ends up coupled either way.
 *
 * @param v     the train asking
 * @param order the "go to couple" order to ask about
 * @return the rake it would take, or nullptr
 */
const Train *CoupleOrderWouldTake(const Train *v, const Order &order)
{
	if (!order.ShouldGoToCouple()) return nullptr;
	return FindOrClaimCoupleTarget(const_cast<Train *>(v), order, nullptr, nullptr, false);
}

/**
 * Would a collecting order naming this very model take this very rake? For the
 * rig.
 *
 * Asked of the rake the model was read off, so the answer has to be yes. It
 * was no for every wagon a set builds out of several pieces, because the
 * filter asked each piece whether it was the named model and the pieces carry
 * model numbers of their own. Nothing about it was visible from outside: the
 * order bought wagons, they stood in the shed, none was collected.
 *
 * @param rake  the rake, its head
 * @param model the model the order would name
 * @return whether the filter would take it
 */
/**
 * For the rig: would this train's current collecting order take this rake,
 * by its filters (cargo, fullness, count, model)? Who has claimed what is not
 * asked.
 * @param v    the collecting train, its head
 * @param rake the rake, its head
 * @return whether the order's filters take it
 */
bool CoupleOrderFilterTakes(const Train *v, const Train *rake)
{
	return MatchesCoupleFilter(v->current_order, rake);
}

bool CoupleTypeFilterWouldTake(const Train *rake, EngineID model)
{
	Order o;
	o.SetCoupleBuyEngine(model);
	return MatchesCoupleFilter(o, rake, false);
}

/**
 * Say, line by line, what a depot collecting order sees in the shed it names
 * and why it takes it or leaves it. For the rig.
 *
 * The one question a counter cannot answer. An order that buys its wagons and
 * then couples none of them looks, from outside, exactly like an order that is
 * working: money leaves, wagons appear. What is missing is which of the
 * filters turned them down, and there are five that can, so guessing costs a
 * build each time. The player had precisely this and could change nothing that
 * helped, because nothing he could change was the reason.
 *
 * @param v     the collecting engine
 * @param index which of its orders
 */
void ExplainDepotCoupling(Train *v, VehicleOrderID index)
{
	const Order *order = v->GetOrder(index);
	if (order == nullptr) {
		IConsolePrint(CC_ERROR, "testdepofiltr: vlak {} nema rozkaz {}.", v->unitnumber, index);
		return;
	}
	if (!order->ShouldGoToCouple()) {
		IConsolePrint(CC_ERROR, "testdepofiltr: rozkaz {} vlaku {} neni pripojit.", index, v->unitnumber);
		return;
	}
	if (!order->IsType(OT_GOTO_DEPOT)) {
		IConsolePrint(CC_ERROR, "testdepofiltr: rozkaz {} vlaku {} nevede do depa.", index, v->unitnumber);
		return;
	}
	const Depot *depot = Depot::GetIfValid(order->GetDestination().ToDepotID());
	if (depot == nullptr) {
		IConsolePrint(CC_ERROR, "testdepofiltr: rozkaz {} vlaku {} jmenuje depo, ktere uz neni.", index, v->unitnumber);
		return;
	}
	const TileIndex depot_tile = depot->xy;

	const Engine *named = Engine::GetIfValid(order->GetCoupleBuyEngine());
	IConsolePrint(CC_INFO, "testdepofiltr: vlak {} rozkaz {} - depo ({},{}), typ {}, nakup {}, naklad {}, pocet {}, plnost {}",
			v->unitnumber, index, TileX(depot_tile), TileY(depot_tile),
			named != nullptr ? GetString(named->info.string_id) : "zadny",
			order->ShouldBuyWagons() ? "zapnuty" : "vypnuty",
			IsValidCargoType(order->GetCoupleCargo()) ? fmt::format("{}", (int)order->GetCoupleCargo()) : "vsechny",
			order->GetCoupleCount(), (int)order->GetCoupleLoad());

	int room = _settings_game.vehicle.max_train_length * TILE_SIZE - (int)ChainLength(v);
	IConsolePrint(CC_INFO, "testdepofiltr: masinka je dlouha {}, povolena delka vlaku {} poli, zbyva {} na vagony",
			ChainLength(v), _settings_game.vehicle.max_train_length, room);

	uint free_rakes = 0;
	uint taken = 0;
	uint units = 0;
	for (Train *rake : Train::Iterate()) {
		if (rake == v) continue;
		if (rake->owner != v->owner) continue;
		if (!rake->IsFreeWagon()) continue;
		if (rake->track != Track::Depot || rake->tile != depot_tile) continue;
		free_rakes++;

		std::string why;
		if (rake->index == v->depot_dropped_rake) {
			why = "tohle tu nechal sam a znovu si to nevezme";
		} else if (!IsCoupleClaimStale(rake) && rake->couple_claim != VehicleID::Invalid()) {
			why = fmt::format("uz si o nej rekl vlak {}", rake->couple_claim.base());
		} else if (named != nullptr) {
			for (const Train *u = rake; u != nullptr; u = u->Next()) {
				if (u->engine_type == order->GetCoupleBuyEngine()) continue;
				const Engine *other = Engine::GetIfValid(u->engine_type);
				why = fmt::format("je v nem {} a rozkaz chce jen {}",
						other != nullptr ? GetString(other->info.string_id) : "neco jineho",
						GetString(named->info.string_id));
				break;
			}
		}
		if (why.empty() && !MatchesCoupleFilter(*order, rake, false)) why = "neprosel filtrem nakladu nebo plnosti";

		if (why.empty()) {
			taken++;
			units += CountUnits(rake);
		}
		IConsolePrint(why.empty() ? CC_INFO : CC_WARNING, "testdepofiltr:   rada {} - {} vozidel, dlouha {} - {}",
				rake->index.base(), CountUnits(rake), ChainLength(rake),
				why.empty() ? "VZAL BY" : why);
	}

	uint want = order->GetCoupleCount();
	if (want == 0) want = WantFullTrainFromDepot(v, *order, depot_tile);
	IConsolePrint(CC_INFO, "testdepofiltr: v depu stoji {} volnych rad, pouzitelnych {} ({} vozidel), rozkaz chce {}",
			free_rakes, taken, units, want);
	if (units < want) {
		IConsolePrint(CC_WARNING, "testdepofiltr: je jich malo, takze se nevezme nic a nic se nespoji");
	}
}

/**
 * How full a rake is, as the couple filter reads it. For the rig.
 * @param rake  the rake, its head
 * @param order the order asking, for the cargo it names
 * @return 0 for empty, 100 for full
 */
uint CoupleRakeFullness(const Train *rake, const Order &order)
{
	return RakeFullness(rake, order);
}

/**
 * Is there a rake waiting for this train to come and fetch it?
 *
 * Asks the question without answering it in the affirmative for anything that
 * is not already this train's, so it can be asked from anywhere -- the vehicle
 * window, for one -- without quietly speaking for a rake as a side effect.
 *
 * @param v the train, front of its consist
 * @return whether it has something to go and collect
 */
bool HasCoupleTarget(const Train *v)
{
	if (!v->current_order.ShouldGoToCouple()) return false;

	if (v->current_order.IsType(OT_GOTO_DEPOT)) {
		const Depot *depot = Depot::GetIfValid(v->current_order.GetDestination().ToDepotID());
		if (depot == nullptr) return false;
		for (const Train *rake : Train::Iterate()) {
			if (rake->couple_claim != v->index) continue;
			if (!rake->IsFreeWagon()) continue;
			if (rake->track != Track::Depot || rake->tile != depot->xy) continue;
			return true;
		}
		return false;
	}

	StationID dest = v->current_order.GetDestination().ToStationID();
	for (const Train *rake : Train::Iterate()) {
		if (rake->couple_claim != v->index) continue;
		if (!rake->IsFreeWagon() && !rake->IsFrontEngine()) continue;
		if (!IsWaitingToBeCoupled(rake)) continue;
		if (rake->last_station_visited != dest) continue;
		return true;
	}
	return false;
}

/**
 * The "go to couple" order this train's current run leads to, when everything
 * between here and it is station waypoints.
 *
 * A station waypoint (see #WPF_STATION_SEARCH) is transparent to the
 * wagon-collecting hold: a collector bound for one, with a couple order
 * behind it, is already on its collecting errand and must not set off into
 * the throat the waypoint guards until it has something to collect. This
 * walks the order list from the current order across consecutive station
 * waypoint orders and hands back the couple order they lead to -- or nothing,
 * when the current order is not a station waypoint run, when an ordinary
 * order interrupts the chain (the player said "drive here first"), or when
 * no couple order follows.
 *
 * @param v the train, front of its consist
 * @return the station couple order behind the station waypoint(s), or nullptr
 */
static const Order *CoupleOrderBehindStationWaypointsFrom(const Train *v, VehicleOrderID idx)
{
	if (v->orders == nullptr || v->GetNumOrders() == 0) return nullptr;

	const Order *order = v->GetOrder(idx);
	if (order == nullptr || !order->IsType(OT_GOTO_WAYPOINT)) return nullptr;
	for (uint left = v->GetNumOrders(); order != nullptr && left > 0; left--) {
		if (order->IsType(OT_IMPLICIT)) {
			/* Not a real order; step over it. */
		} else if (order->IsType(OT_GOTO_WAYPOINT)) {
			const Waypoint *wp = Waypoint::GetIfValid(order->GetDestination().ToStationID());
			if (wp == nullptr || !HasBit(wp->waypoint_flags, WPF_STATION_SEARCH)) return nullptr;
		} else {
			return order->IsType(OT_GOTO_STATION) && order->ShouldGoToCouple() ? order : nullptr;
		}
		idx = (idx + 1) % v->GetNumOrders();
		order = v->GetOrder(idx);
	}
	return nullptr;
}

/** The current-order form of #CoupleOrderBehindStationWaypointsFrom. */
static const Order *CoupleOrderBehindStationWaypoints(const Train *v)
{
	if (!v->current_order.IsType(OT_GOTO_WAYPOINT)) return nullptr;
	return CoupleOrderBehindStationWaypointsFrom(v, v->cur_real_order_index);
}

/**
 * Whether a platform at @p dest has nothing standing on it and is long enough
 * for this train -- somewhere to found the next rake when the one already at
 * the station is finished.
 *
 * Which platforms count is the same question the rest of a founding order
 * asks: those behind the station waypoint when the order sits behind one,
 * every platform of the station when it does not.
 *
 * A train anywhere along a platform takes the whole of it: it is one place,
 * not a row of tiles, and a rake put down beside somebody else's is two rakes
 * on one platform. The asking train itself does not count -- it may well be
 * standing on the platform it is about to found on.
 *
 * @param v the train that would found there
 * @param dest the station
 * @param wp the station waypoint the order sits behind, or nullptr
 */
static bool EmptyPlatformToFoundOn(const Train *v, StationID dest, const Waypoint *wp)
{
	std::set<TileIndex> behind;
	if (wp != nullptr) {
		CollectPlatformTilesBehindWaypoint(v, wp, dest, behind);
	} else {
		const Station *st = Station::GetIfValid(dest);
		if (st == nullptr) return false;
		for (TileIndex t : st->train_station) {
			if (IsRailStationTile(t) && GetStationIndex(t) == dest) behind.insert(t);
		}
	}

	const Train *self = v->First();
	std::set<TileIndex> done;
	for (TileIndex tile : behind) {
		if (!IsRailStationTile(tile) || done.count(tile) != 0) continue;

		Axis axis = GetRailStationAxis(tile);
		TileIndexDiff delta = TileOffsByAxis(axis);
		TileIndex low = tile, high = tile;
		while (IsCompatibleTrainStationTile(low - delta, tile)) low -= delta;
		while (IsCompatibleTrainStationTile(high + delta, tile)) high += delta;

		uint tiles = 0;
		bool taken = false;
		for (TileIndex t = low;; t += delta) {
			done.insert(t);
			tiles++;
			for (const Vehicle *u : VehiclesOnTile(t)) {
				if (u->type != VehicleType::Train || Train::From(u)->First() == self) continue;
				taken = true;
				break;
			}
			if (t == high) break;
		}
		if (taken) continue;
		if (tiles * TILE_SIZE + TILE_SIZE >= v->gcache.cached_total_length) return true;
	}
	return false;
}

/**
 * What a founding couple order does when there is nothing for it to couple to
 * -- or nothing it may couple to.
 *
 * The player's design: the order founds a rake where there is none. Finding no
 * rake at the station, it is concluded like a coupling would conclude it, and
 * the decouple order behind it takes over: the train goes to the platform and
 * puts its wagons down as the start of a rake. Finding a rake with room, it
 * couples to it (the ordinary claim) and the decouple order grows the rake.
 * Finding only a rake with no room -- its number reached, or its platform
 * full -- the train waits where it stands until a collector has taken the rake
 * away, unless the order sits behind a station waypoint and there is an empty
 * platform behind it: then it founds the next rake there instead of waiting.
 * And a train whose own wagons would not fit the platform waits too, rather
 * than found a rake that already overhangs.
 *
 * @param v the train, standing still, its couple order current or behind the
 *          station waypoint it stands short of
 * @param order the founding couple order
 * @param through the station waypoint the order sits behind, or nullptr
 * @param saw_full_rake whether the claim search met a rake it may not grow
 * @return true if the order was concluded and the train has moved on to the
 *         next; false if it is to wait
 */
static bool FoundingCoupleOrderHold(Train *v, const Order &order, const Waypoint *through, bool saw_full_rake)
{
	if (!order.ShouldFoundRake() || !order.IsType(OT_GOTO_STATION)) return false;
	StationID dest = order.GetDestination().ToStationID();
	bool past_full_rake = false;

	if (saw_full_rake) {
		/* An empty platform is somewhere to found the next rake rather than
		 * somewhere to wait for a collector. Which platforms count is the
		 * same question the rest of the order asks: those behind the station
		 * waypoint when the order sits behind one, every platform of the
		 * station when it does not. */
		if (!EmptyPlatformToFoundOn(v, dest, through)) {
			SayOnChange(v, fmt::format("Vlak {}: zaklada radu - rada na stanici {} je hotova (plna), cekam, az ji nekdo odveze", v->unitnumber, dest.base()));
			return false;
		}
		SayOnChange(v, fmt::format("Vlak {}: zaklada radu - rada na stanici {} je hotova (plna), je volne nastupiste, zakladam na nem dalsi", v->unitnumber, dest.base()));
		/* And the road this train holds is no longer the road it wants: it
		 * was booked toward the platform the finished rake is on, and a train
		 * that carried on along it drove into the back of that rake
		 * (measured, one collision). It is given back and planned again
		 * below, rolling or not. */
		past_full_rake = true;
	}
	if (!FeederWagonsFitAt(v, dest, through)) {
		SayOnChange(v, fmt::format("Vlak {}: zaklada radu - cely vlak ({} px) se ani s polickem navic na zadne nastupiste stanice {} nevejde, cekam", v->unitnumber, v->gcache.cached_total_length, dest.base()));
		return false;
	}

	if (_show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: zaklada radu - na stanici {} neni k cemu se pripojit, pripojit se preskakuje, jede odpojit", v->unitnumber, dest.base());
	}
	if (v->current_order.IsType(OT_GOTO_STATION) && v->current_order.ShouldGoToCouple() && IsConsistStandingAtStation(v, dest)) {
		/* Already at the platform: concluded like a coupling would be, and the
		 * decouple order behind it arrives in place. */
		ConcludeCoupleOrderInPlace(v);
	} else {
		v->current_order.SetGoToCouple(false);
		v->DeleteUnreachedImplicitOrders();
		UpdateVehicleTimetable(v, true);
		v->IncrementImplicitOrderIndex();
		ProcessOrders(v);
	}
	/* A train standing still lets go of whatever road it held for the couple
	 * order and keeps only its own ground; one still rolling over the station
	 * waypoint keeps the road it is on -- it ends at the signal before the
	 * platforms, where the decouple order plans its way in. */
	if ((v->cur_speed == 0 || past_full_rake) && !IsWholeTrainInsideDepot(v)) {
		FreeTrainTrackReservation(v);
		v->ReserveTrackUnderConsist();
		/* Booked road or stuck, never an unbooked start (see the founding
		 * release at the station waypoint hold). */
		TryPathReserve(v, true, false);
	}
	return true;
}

/**
 * Whether this train is standing (or is about to stand) short of a station
 * waypoint, waiting for wagons to collect behind it.
 *
 * A station waypoint with a couple order behind it is not a place to drive
 * to: the wagons are searched for through it, and the run in is planned
 * only once a rake has been claimed -- at which point the waypoint order is
 * concluded on the spot and the couple order takes over (see the hold in
 * TrainLocoHandler()). So for as long as that waypoint order is the current
 * one, nothing has been claimed yet, and the train has no destination to
 * find a path to. Every place that asks for a path checks this first; the
 * train comes to a stand wherever its last reservation ends -- the waypoint
 * it just passed, a dead end, a signal -- and waits there, holding nothing.
 * Reserving toward the waypoint first and throwing the reservation away
 * once standing was the earlier order of events, and the road it briefly
 * held ran into the very platforms the wagons stand on.
 *
 * @param v the train, front of its consist
 * @return true when the train is on such a hold
 */
bool IsHoldingShortOfStationWaypoint(const Train *v)
{
	/* A founding run that found nothing behind the waypoint drives to it as
	 * a plain via; the flag is set by the waypoint hold and taken off once
	 * the couple order behind the waypoint is current. */
	if (v->flags.Test(VehicleRailFlag::FoundingViaWaypoint)) return false;
	/* The player's hand ends the wait. "Proceed" on a held train did nothing
	 * at all -- the hold never asked -- and "reverse" turned it round on the
	 * spot and left it standing, now facing the other way; only a stop or a
	 * depot order, which change the order underneath the hold, got it
	 * moving. A train told to go goes: on to the waypoint as a plain via,
	 * and the couple order behind it takes over by arriving, the ordinary
	 * way. "Proceed" carries its own right to drive on without a road, as it
	 * does everywhere; "reverse" only ends the wait (HoldReleased, set in
	 * CmdReverseTrainDirection() and taken off with the waypoint order),
	 * and the train books its road like any other. */
	if (v->force_proceed != TFP_NONE) return false;
	if (v->flags.Test(VehicleRailFlag::HoldReleased)) return false;
	return CoupleOrderBehindStationWaypoints(v) != nullptr;
}

/**
 * The station waypoint the current order was reached through: the nearest
 * real order before it, when that is a station waypoint. A couple order
 * behind such a waypoint is for the platforms behind it and no others, so
 * a search made while the couple order itself is current has to be scoped
 * the same way the hold before the waypoint scoped it.
 *
 * @param v the train, front of its consist
 * @return the station waypoint, or nullptr
 */
static const Waypoint *StationWaypointBeforeCurrentOrder(const Train *v)
{
	if (v->orders == nullptr || v->GetNumOrders() == 0) return nullptr;
	VehicleOrderID idx = v->cur_real_order_index;
	for (uint left = v->GetNumOrders(); left > 0; left--) {
		idx = (idx == 0 ? v->GetNumOrders() : idx) - 1;
		const Order *prev = v->GetOrder(idx);
		if (prev == nullptr) return nullptr;
		if (prev->IsType(OT_IMPLICIT)) continue;
		if (!prev->IsType(OT_GOTO_WAYPOINT)) return nullptr;
		const Waypoint *wp = Waypoint::GetIfValid(prev->GetDestination().ToStationID());
		return (wp != nullptr && HasBit(wp->waypoint_flags, WPF_STATION_SEARCH)) ? wp : nullptr;
	}
	return nullptr;
}

/**
 * Find the train, if any, standing on @p tile that @p v could couple to.
 *
 * @param v    the train looking to couple
 * @param tile the tile to inspect
 * @return the front of the partner train on that tile, or nullptr
 */
static Train *FindCouplePartnerOnTile(const Train *v, TileIndex tile)
{
	if (tile == INVALID_TILE) return nullptr;

	for (Vehicle *u : VehiclesOnTile(tile)) {
		if (u->type != VehicleType::Train) continue;
		Train *partner = Train::From(u)->First();
		if (IsValidCouplePartner(v, partner)) return partner;
	}
	return nullptr;
}

/**
 * Find the train, if any, sitting on the tile immediately beyond @p tile in
 * the direction @p td exits towards, that @p v could couple to.
 *
 * A tile occupied by another train can never itself be reserved, so a
 * reservation walk that stops at @p tile (the last tile it could reserve)
 * always stops one tile short of a partner standing on open track just
 * beyond it -- this checks that next tile explicitly. See
 * #FindCouplePartnerOnTile and FEATURE_DESIGN_COUPLING_TOW.md.
 *
 * @param v    the train looking to couple
 * @param tile tile the search has reached
 * @param td   the trackdir the search is facing on that tile
 * @return the front of the partner train on the adjacent tile, or nullptr
 */
static Train *FindCouplePartnerOnAdjacentTile(const Train *v, TileIndex tile, Trackdir td)
{
	if (tile == INVALID_TILE) return nullptr;

	return FindCouplePartnerOnTile(v, TileAddByDiagDir(tile, TrackdirToExitdir(td)));
}

/**
 * Is a train @p v could couple to standing anywhere on the station platform
 * that @p tile is part of?
 *
 * A "go to couple" order can only name a station, but a station usually has
 * several platforms and only one of them has the partner on it. The
 * pathfinder's destination test (#CYapfDestinationTileOrStationRailT in
 * yapf_destrail.hpp) uses this to accept only that one platform, instead of
 * the first reservable platform of the station it happens to reach -- which
 * is what made a go-to-couple train drive to an empty platform and then sit
 * there with no partner ever becoming adjacent.
 *
 * The whole platform is checked rather than just the single tile the search
 * stopped on, because the track follower skips across a station platform in
 * one step: the tile the search reports is the far end of the platform, not
 * the tile next to the wagons standing part-way along it. See
 * FEATURE_DESIGN_COUPLING_TOW.md.
 *
 * @param v    the train looking to couple
 * @param tile any tile of the platform to inspect
 * @return true if a valid partner stands somewhere on that platform
 */
/**
 * Is the casualty this rescue engine was called out to standing on this tile?
 *
 * A casualty is wherever it broke down, which is out on the open line and not
 * at a station, so the platform rule that lets a collecting engine pull up
 * against wagons has nothing to say about it. The same reasoning does: the
 * thing in the way is the thing that was sent for, so stopping short of it is
 * the end of the journey and not a place to be turned away from.
 *
 * @param v    the train asking, any part of it
 * @param tile the tile being considered as somewhere to stop
 * @return whether that tile is where the casualty is
 */
/**
 * Do these two station tiles belong to one and the same platform?
 *
 * "Compatible station tile" (IsCompatibleTrainStationTile()) says only that
 * two tiles are the same station, the same axis and the same rail -- which is
 * true of the next platform over as well. It is meant to be asked while
 * walking along a platform, where the tiles are on one line by construction.
 * Asked of two arbitrary tiles it answered yes for a parallel platform, and a
 * rescue engine took the platform beside its casualty for the casualty's own:
 * it pulled up alongside it, on another track, and coupled across the gap.
 *
 * @param tile  a rail station tile
 * @param other another rail station tile
 * @return whether walking along the platform from @p other reaches @p tile
 */
bool IsOnSameRailPlatform(TileIndex tile, TileIndex other)
{
	if (!IsRailStationTile(tile) || !IsRailStationTile(other)) return false;
	if (tile == other) return true;
	TileIndexDiff delta = TileOffsByAxis(GetRailStationAxis(other));
	for (TileIndex t = other + delta; IsRailStationTile(t) && IsCompatibleTrainStationTile(t, other); t += delta) {
		if (t == tile) return true;
	}
	for (TileIndex t = other - delta; IsRailStationTile(t) && IsCompatibleTrainStationTile(t, other); t -= delta) {
		if (t == tile) return true;
	}
	return false;
}

/**
 * Is this station tile on the platform the casualty of a rescue engine on
 * its way out is standing on?
 *
 * A platform is booked as a whole, and a casualty standing on part of one
 * holds the booking on all of it. To the engine sent for it that booking is
 * not a stranger's: the free tiles of that platform are the only place it
 * can pull up against the casualty at all. The tiles the casualty itself
 * stands on are another matter, see IsCasualtyPlatformTileFree().
 *
 * @param v    the engine asking, any part of it
 * @param tile a tile being considered
 * @return whether v is fetching a casualty that stands on that platform
 */
bool IsOnCasualtyPlatform(const Train *v, TileIndex tile)
{
	const Train *tow = v->First();
	if (!IsFetchingCasualty(tow) || !IsRailStationTile(tile)) return false;
	const Train *casualty = Train::GetIfValid(tow->rescue_target);
	if (casualty == nullptr || casualty->First() == tow) return false;
	for (const Train *u = casualty->First(); u != nullptr; u = u->Next()) {
		if (IsOnSameRailPlatform(tile, u->tile)) return true;
	}
	return false;
}

/**
 * A tile of the casualty's platform (IsOnCasualtyPlatform()) with nothing
 * standing on it: booked by the casualty's platform booking, and yet free
 * for the engine sent for it to stop on.
 */
bool IsCasualtyPlatformTileFree(const Train *v, TileIndex tile)
{
	if (!IsOnCasualtyPlatform(v, tile)) return false;
	for (const Vehicle *u : VehiclesOnTile(tile)) {
		if (u->type == VehicleType::Train && Train::From(u)->First() != v->First()) return false;
	}
	return true;
}

/**
 * Standing on @p tile facing @p trackdir, is the first train ahead on this
 * platform the casualty this engine was sent for?
 *
 * The follower crosses a platform in one step, so "is the casualty on the
 * next tile" cannot be asked of a platform tile with free tiles between it
 * and the casualty. This walks those tiles one by one. Another train met
 * first is the answer no: the engine could never reach the casualty past it.
 */
bool IsCasualtyAheadOnPlatform(const Train *v, TileIndex tile, Trackdir trackdir)
{
	if (!IsOnCasualtyPlatform(v, tile)) return false;
	const Train *tow = v->First();
	TileIndexDiff diff = TileOffsByDiagDir(TrackdirToExitdir(trackdir));
	for (TileIndex t = tile + diff; IsRailStationTile(t) && IsCompatibleTrainStationTile(t, tile); t += diff) {
		for (const Vehicle *u : VehiclesOnTile(t)) {
			if (u->type != VehicleType::Train) continue;
			const Train *head = Train::From(u)->First();
			if (head == tow) continue;
			return head->index == tow->rescue_target;
		}
	}
	return false;
}

/**
 * How many tiles of a platform lie between its entry tile and the casualty
 * standing further along it -- the part of the platform a rescue engine on
 * its way out may use.
 *
 * The track follower crosses a platform in one step, to its far end. For an
 * engine sent to a casualty standing on that platform the platform ends
 * where the casualty begins: the step must land on the tile before it, so
 * that the search finds its destination there, the safe-position walk sees
 * that tile, and the booking stops against the casualty instead of running
 * on past it to wherever the platform leads.
 *
 * @param v     the engine, any part of it
 * @param entry the first platform tile the step lands on
 * @param dir   direction of travel along the platform
 * @return the number of free platform tiles before the casualty, or 0 when
 *         the platform is not the casualty's, or the casualty stands on the
 *         entry tile itself
 */
uint PlatformLengthBeforeCasualty(const Train *v, TileIndex entry, DiagDirection dir)
{
	if (!IsOnCasualtyPlatform(v, entry)) return 0;
	TileIndexDiff diff = TileOffsByDiagDir(dir);
	uint length = 0;
	for (TileIndex t = entry; IsRailStationTile(t) && IsCompatibleTrainStationTile(t, entry); t += diff) {
		if (IsRescueTargetOnTile(v, t)) return length;
		length++;
	}
	return 0;
}

bool IsRescueTargetOnTile(const Train *v, TileIndex tile)
{
	const Train *tow = v->First();
	if (!IsOnRescueRun(tow)) return false;

	const Train *casualty = Train::GetIfValid(tow->rescue_target);
	if (casualty == nullptr || casualty->First() == tow) return false;

	for (const Train *u = casualty->First(); u != nullptr; u = u->Next()) {
		if (u->tile == tile) return true;
	}
	return false;
}

/**
 * Is the rake this collector has spoken for standing on this tile?
 *
 * The platform rule (IsCouplePartnerOnPlatform()) lets a collector pull up
 * against wagons on a platform. A rake that fills its platform exactly has
 * its outer end a step past the platform's end, on the entry tile -- and a
 * collector coming from that side meets it there, on plain track, where the
 * platform rule has nothing to say. Same reasoning as for a casualty: the
 * thing in the way is the thing that was sent for, so stopping short of it
 * is the end of the journey.
 *
 * @param v    the train asking, any part of it
 * @param tile the tile being considered as somewhere to stop
 * @return whether its couple target stands on that tile
 */
bool IsCoupleTargetOnTile(const Train *v, TileIndex tile)
{
	const Train *head = v->First();
	if (!head->current_order.ShouldGoToCouple()) return false;

	const Train *target = Train::GetIfValid(head->couple_target);
	if (target == nullptr || target->First() == head) return false;

	for (const Train *u = target->First(); u != nullptr; u = u->Next()) {
		if (u->tile == tile) return true;
	}
	return false;
}

/**
 * Is something this collector may couple to standing on this tile -- the
 * rake it has spoken for, or any other it could legitimately take?
 *
 * Where a collector's road ends: its booking runs along the platform until
 * it meets this, and what it meets is what it came for. See the platform
 * booking in CYapfReserveTrack::TryReservePath() (yapf_rail.cpp). The rake
 * spoken for is asked about by name, since a claimed rake no longer reads as
 * waiting to be collected (IsWaitingToBeCoupled()) and the general question
 * would disown the very train the collector is on its way to.
 *
 * @param v    the collector asking, any part of it
 * @param tile the tile its booking has reached
 * @return whether a rake it may couple to stands there
 */
bool IsCouplePartnerStandingOn(const Train *v, TileIndex tile)
{
	const Train *head = v->First();
	if (IsCoupleTargetOnTile(head, tile)) return true;
	for (const Vehicle *u : VehiclesOnTile(tile)) {
		if (u->type != VehicleType::Train) continue;
		const Train *other = Train::From(u)->First();
		if (other != head && IsValidCouplePartner(head, other)) return true;
	}
	return false;
}

/**
 * On which tracks of this tile may a rescue engine's road step onto it,
 * because its casualty stands there?
 *
 * The casualty's own footprint and nothing else. Two things went wrong with
 * "any tile the casualty is on": two wrecks can lie on one tile -- a train
 * sent through a red into another leaves both there -- and the road ran
 * through the second one; and at a junction the road came in from the side,
 * across the middle of the casualty, and the tow crept over its wagons with
 * the collision check waving it through as "what it came for". A tow reaches
 * a casualty along the track the casualty stands on, at one of its ends.
 *
 * @param v    the tow asking, any part of it
 * @param tile the tile the road wants to step onto
 * @return the tracks under the casualty there, or none if it is not there or
 *         somebody else is
 */
TrackBits RescueRoadTracksOnTile(const Train *v, TileIndex tile)
{
	const Train *tow = v->First();
	if (!IsOnRescueRun(tow)) return TrackBits{};
	const Train *casualty = Train::GetIfValid(tow->rescue_target);
	if (casualty == nullptr || casualty->First() == tow) return TrackBits{};
	casualty = casualty->First();

	/* At either end of the casualty any track will do: that is where the
	 * tow meets it, and a casualty lying across the points of a junction --
	 * its nose on a curve -- is reached along the straight and laid along
	 * the tow's own track afterwards (LayCasualtyAlongTow()). In the middle
	 * of it only its own track: coming in from the side there is crossing
	 * it, not reaching it. */
	const Train *front_end = casualty;
	const Train *rear_end = casualty->Last();
	TrackBits along{};
	bool at_end = false;
	for (const Vehicle *u : VehiclesOnTile(tile)) {
		if (u->type != VehicleType::Train) continue;
		const Train *t = Train::From(u);
		const Train *other = t->First();
		if (other == tow) continue;
		if (other != casualty) return TrackBits{};
		if (t == front_end || t == rear_end) at_end = true;
		if (t->track != Track::Depot && t->track != Track::Wormhole) along |= t->track;
	}
	/* Not for a casualty with a part in a shed: that one is pushed in from
	 * its outside end along its own track and cannot be laid anywhere, so a
	 * tow coming in on another piece of the same tile only overlaps it --
	 * and then crept the length of it. */
	if (at_end && along.Any() && !IsAnyPartInsideDepot(casualty)) return TRACK_BIT_ALL;
	return along;
}

/**
 * May a rescue engine's road booking step onto this tile at all because its
 * casualty stands there (and nobody else does)? See RescueRoadTracksOnTile().
 */
bool IsRescueRoadFreeOnTile(const Train *v, TileIndex tile)
{
	return RescueRoadTracksOnTile(v, tile).Any();
}

/**
 * Does the ban on 90-degree turns apply to this train right now?
 *
 * Not to a rescue engine on a call: the player's rule. The last stretch to a
 * casualty is regularly across the points of a junction, exactly where a
 * sharp turn is the only way to line up with it, and the way home with the
 * casualty in tow crosses the same points the other way. Every other train
 * keeps the setting.
 *
 * @param v the train, any part of it
 * @return whether 90-degree turns are forbidden for it
 */
bool Forbid90DegFor(const Train *v)
{
	return _settings_game.pf.forbid_90_deg && !IsOnRescueRun(v->First());
}

bool IsCouplePartnerOnPlatform(const Train *v, TileIndex tile)
{
	if (!IsRailStationTile(tile)) return false;

	TileIndexDiff delta = TileOffsByAxis(GetRailStationAxis(tile));

	if (FindCouplePartnerOnTile(v, tile) != nullptr) return true;
	for (TileIndex t = tile + delta; IsRailStationTile(t) && IsCompatibleTrainStationTile(t, tile); t += delta) {
		if (FindCouplePartnerOnTile(v, t) != nullptr) return true;
	}
	for (TileIndex t = tile - delta; IsRailStationTile(t) && IsCompatibleTrainStationTile(t, tile); t -= delta) {
		if (FindCouplePartnerOnTile(v, t) != nullptr) return true;
	}
	return false;
}

/** How many tiles along the line from a train's end FirstTrainAlongLine() looks: the reach of a coupling (AreConsistsCloseEnoughToCouple()) and some. */
static constexpr int COUPLE_LINE_TILES = 4;

/**
 * The first train standing on the line off a train's end (FindCouplePartnerAlongReservation(),
 * FindCouplePartnerByHand()): on the end's own tile before it, then tile by tile while the rail goes on straight
 * along the same axis -- a plain track, a platform, a level crossing -- up to COUPLE_LINE_TILES; a junction, a curve
 * or the end of the rail ends the look. A train on the next track is not on the line.
 * @param v the train, any part of it
 * @param end its vehicle at the end looked from, on a straight track
 * @param dir the way off that end, along its track
 * @param[out] met whether a train stands there
 * @return the front of that train
 */
static Train *FirstTrainAlongLine(const Train *v, const Train *end, DiagDirection dir, bool &met)
{
	met = false;
	const Axis axis = DiagDirToAxis(dir);
	const Track along = AxisToTrack(axis);
	if (end->track != TrackBits{along}) return nullptr;
	/* On its own tile: a train of another whose vehicle stands before this end. */
	const TileIndexDiffC d = TileIndexDiffCByDiagDir(dir);
	auto ahead_of_end = [&](const Vehicle *o) {
		return (o->x_pos - end->x_pos) * d.x + (o->y_pos - end->y_pos) * d.y > 0;
	};
	TileIndex tile = end->tile;
	for (int k = 0; k <= COUPLE_LINE_TILES; k++) {
		if (k > 0) {
			tile = TileAddByDiagDir(tile, dir);
			if (!IsValidTile(tile)) return nullptr;
			/* The rail goes on straight along the axis here, or the line ends. */
			const bool straight = (IsPlainRailTile(tile) && GetTrackBits(tile) == TrackBits{along}) ||
					(HasStationTileRail(tile) && GetRailStationAxis(tile) == axis) ||
					(IsLevelCrossingTile(tile) && GetCrossingRailAxis(tile) == axis);
			if (!straight) return nullptr;
		}
		for (Vehicle *o : VehiclesOnTile(tile)) {
			if (o->type != VehicleType::Train) continue;
			Train *t = Train::From(o);
			if (t->First() == v->First()) continue;
			if (k == 0 && !ahead_of_end(o)) continue;
			met = true;
			return t->First();
		}
	}
	return nullptr;
}

/**
 * The wagons a train driven by hand may go up to on sight: the first thing standing on the line before its leading
 * end, as its driver sees it from the stand there -- the look a coupling by hand takes (FirstTrainAlongLine()) --
 * when that is a rake of ours with no engine, standing, out of a shed.
 *
 * To the game such wagons are a wall. No road is booked through them (TryPathReserve()), and no train goes onto a
 * tile they stand on, not even one sent past a signal (TrainController()): a train on its orders may come to a
 * platform from any side, and wagons another train left there must not be what it runs into. A train its player
 * drives is not on its orders. The player (#391): "I drive the engine, decouple the wagons, go to the stand at the
 * other end, pull away a little, go back to the first stand -- and forwards does nothing. It goes again only once I
 * have bounced off the end of the track. There is a guard against a collision after decoupling, it may not go that
 * way, to the wagons; but when I drive, the guard is no use." Standing a tile from its wagons and facing them it
 * had no road to book, was marked stuck and stood; past that, the wagons' tile was shut to it.
 *
 * Driven by hand is the desk of the cab taken over (Train::cab_driven), or the train held to a speed from the cab
 * (Vehicle::cab_speed_limit, the arrows there). Such a train goes up to the wagons with nothing booked, at a crawl
 * when the game drives it (ON_SIGHT_SPEED), onto their tile, and comes to a stand against them
 * (TrainLocoHandler()): where its driver couples to them by hand (CoupleTrainByHand()), or goes to the other stand
 * and leaves.
 *
 * Nothing else can be on the way. The look goes along straight rail only -- plain track, a platform, a level
 * crossing -- and stops at the first train: between this train's end and the wagons there is no junction for
 * another to come in by, and no room for one to pass either of them. So nothing booked is nothing missed, and a
 * signal standing on that stretch has nothing to tell the driver: what it guards is the wagons he is looking at
 * (TrainController(), TrainCheckIfLineEnds()).
 *
 * @param consist the train, any part of it
 * @return the head of the rake, or nullptr: not driven by hand, or no such wagons before it
 */
static const Train *WagonsOnSight(const Train *consist)
{
	const Train *head = consist->First();
	if (!head->cab_driven && head->cab_speed_limit == 0) return nullptr;
	if (!head->IsFrontEngine() || head->vehstatus.Test(VehState::Crashed)) return nullptr;
	/* One sent to couple, or standing to be coupled to, is brought up to its partner by that errand's own rules. */
	if (IsPartyToACoupling(head)) return nullptr;
	const Train *front = head->GetMovingFront();
	if (front->track != Track::X && front->track != Track::Y) return nullptr;
	const Direction going = front->GetMovingDirection();
	if (!IsDiagonalDirection(going)) return nullptr;
	const DiagDirection dir = DirToDiagDir(going);
	if (front->track != TrackBits{AxisToTrack(DiagDirToAxis(dir))}) return nullptr;

	bool met = false;
	const Train *rake = FirstTrainAlongLine(head, front, dir, met);
	if (!met || rake == nullptr || !rake->IsFreeWagon() || rake->owner != head->owner) return nullptr;
	if (rake->cur_speed != 0 || rake->vehstatus.Test(VehState::Crashed) || IsAnyPartInsideDepot(rake)) return nullptr;
	return rake;
}

/**
 * Look for a coupling partner off one end of @p v: first along whatever
 * reservation leads away from that end, then on the tile immediately beyond
 * where that reservation stops.
 *
 * The second step is not a fallback for exotic cases, it is the normal one.
 * A reservation walk that finds no other train very often just arrives back
 * at @p v itself, because a train parked against a partner holds no
 * reservation past the tile it is standing on -- the next tile is occupied,
 * and an occupied tile cannot be reserved. "The walk came back to me" must
 * therefore mean "keep looking", not "there is nobody there"; treating it as
 * an answer is what stopped a train that had driven right up to its wagons
 * from ever coupling to them. See FEATURE_DESIGN_COUPLING_TOW.md.
 *
 * @param v         the train looking to couple
 * @param from_rear search off the rear of the consist instead of the front
 * @return the front of the partner train, or nullptr
 */
static Train *FindCouplePartnerAlongReservation(const Train *v, bool from_rear)
{
	/* Physical adjacency first. The partner being looked for is a train
	 * standing right against this end, and the reservation walk below cannot
	 * be trusted to say so on its own: a waiting train holds reservation
	 * under its own vehicles, that reservation sits flush against this
	 * train's path, and the walk glides across the seam and on to wherever
	 * the ribbon of reserved track happens to end -- far past the partner.
	 * The walk then reports a distant empty tile, and the partner right off
	 * this train's nose is never asked about. The rig caught the
	 * consequence: a collecting engine, stopped a coupling's width from its
	 * partner, found "nobody", set off again, and crept up tile by tile
	 * until the two shared one -- concluding the coupling with the pair
	 * parked closer than a coupling's width, which is the distance the
	 * collision check calls a crash the moment they come apart again. */
	const Train *end = Train::From(from_rear ? v->GetMovingBack() : v->GetMovingFront());
	if (end->track != Track::Depot && end->track != Track::Wormhole) {
		Trackdir end_td = end->GetVehicleTrackdir();
		if (end_td != Trackdir::Invalid) {
			if (from_rear) end_td = ReverseTrackdir(end_td);
			Train *beside = FindCouplePartnerOnAdjacentTile(v, end->tile, end_td);
			if (beside != nullptr) return beside;
		}
	}

	/* A train standing on the line within a few tiles of this end is the one it meets, whatever the reservation
	 * says: a waiting train's reservation lies flush with the next one's, the walk below glides over it and names
	 * the train beyond (the player 18. 11.: three draisines uncoupled on one platform, the last coupled to the first
	 * over the middle one). Not a partner (moving, another owner): nothing to couple to through it. */
	if (end->track == Track::X || end->track == Track::Y) {
		Trackdir td = end->GetVehicleTrackdir();
		if (td != Trackdir::Invalid) {
			if (from_rear) td = ReverseTrackdir(td);
			bool met = false;
			Train *first = FirstTrainAlongLine(v, end, TrackdirToExitdir(td), met);
			if (met) return IsValidCouplePartner(v, first) ? first : nullptr;
		}
	}

	Vehicle *train_on_res = nullptr;
	PBSTileInfo res = FollowTrainReservation(v, &train_on_res, from_rear);

	if (train_on_res != nullptr && train_on_res->type == VehicleType::Train) {
		Train *partner = Train::From(train_on_res)->First();
		if (IsValidCouplePartner(v, partner)) return partner;
	}

	return FindCouplePartnerOnAdjacentTile(v, res.tile, res.trackdir);
}

/**
 * Find the train, if any, that a stopped train @p v could couple to:
 * another stopped train immediately adjacent to it on the track, either
 * ahead of or behind @p v.
 *
 * This deliberately does not compare x_pos/y_pos pixel distances (see
 * FEATURE_DESIGN_COUPLING_TOW.md, "Bug C" in the reference patch that
 * inspired this feature) — it works purely in tiles and trackdirs, which is
 * exact and independent of rounding. See #FindCouplePartnerAlongReservation
 * for how each end is searched.
 *
 * Both directions are checked (front first, then rear) because which way
 * either train happens to be facing shouldn't matter for coupling -- real
 * locomotives are frequently bidirectional, and requiring the player to
 * manually turn a train around to match a specific facing just to trigger
 * a couple is exactly the kind of friction this feature exists to remove.
 * Meeting nose-to-nose from opposite directions (i.e. neither train's
 * front or rear is adjacent to the other, they're pointed at each other
 * mid-track) is intentionally still out of scope; see the design doc for
 * the follow-up plan.
 *
 * @param v the train looking to couple; must be the front of its own consist
 * @param partner_is_behind if non-null, set to true if the returned partner
 *        was found behind @p v (partner's front adjacent to v's rear)
 *        rather than ahead of it (the more common case)
 * @return the front of the adjacent train that @p v can couple to, or
 *         nullptr if there is none
 */
Train *GetTrainCouplePartner(const Train *v, bool *partner_is_behind)
{
	if (!v->IsFrontEngine()) return nullptr;
	if (v->vehstatus.Test(VehState::Crashed)) return nullptr;
	if (v->cur_speed != 0) return nullptr;

	bool behind = false;
	Train *partner = FindCouplePartnerAlongReservation(v, false);
	if (partner == nullptr) {
		partner = FindCouplePartnerAlongReservation(v, true);
		behind = true;
	}
	if (partner == nullptr) return nullptr;

	if (partner_is_behind != nullptr) *partner_is_behind = behind;
	return partner;
}

/**
 * Is @p b close enough to @p a that coupling them should pull the two together,
 * rather than drag vehicles across the map?
 *
 * A train stops short of its partner by roughly a tile, because it cannot
 * reserve the tile the partner stands on, so some gap is normal and expected.
 * This only rejects the absurd, and is deliberately generous.
 *
 * @param a One consist.
 * @param b The other consist.
 * @return true if the two are near enough to be closed up.
 */
static bool AreConsistsCloseEnoughToCouple(const Train *a, const Train *b)
{
	for (const Train *u = a; u != nullptr; u = u->Next()) {
		for (const Train *w = b; w != nullptr; w = w->Next()) {
			if (abs(u->z_pos - w->z_pos) > 8) continue;

			int x_diff = u->x_pos - w->x_pos;
			int y_diff = u->y_pos - w->y_pos;
			int reach = 2 * TILE_SIZE;
			if (x_diff * x_diff + y_diff * y_diff <= reach * reach) return true;
		}
	}
	return false;
}

/**
 * Are the two consists within a collision's reach of each other -- so close
 * that driving on would put one over the other?
 *
 * @param a One consist.
 * @param b The other consist.
 * @return true if any two of their vehicles are that close.
 */
static bool AreConsistsTouching(const Train *a, const Train *b)
{
	for (const Train *u = a; u != nullptr; u = u->Next()) {
		for (const Train *w = b; w != nullptr; w = w->Next()) {
			if (abs(u->z_pos - w->z_pos) > 8) continue;
			int x_diff = u->x_pos - w->x_pos;
			int y_diff = u->y_pos - w->y_pos;
			if (x_diff * x_diff + y_diff * y_diff <= 8 * 8) return true;
		}
	}
	return false;
}

/**
 * A rescue engine leaving a train it stood against -- it gave the case up,
 * or the case is gone -- turns away from it first when that train is in front
 * of it. Standing against it, it faces it; set going home as it stood, it
 * drove straight on into it, since nothing on plain track stops a train that
 * has no road booked. Turned, its way home is the way it came.
 * @param tow the rescue engine
 * @param other the train it stood against
 */
static void TurnTowAwayFrom(Train *tow, const Train *other)
{
	if (other == nullptr || !AreConsistsTouching(tow, other)) return;
	const Train *front = tow->GetMovingFront();
	TileIndexDiffC ahead = TileIndexDiffCByDir(front->GetMovingDirection());
	for (const Train *w = other; w != nullptr; w = w->Next()) {
		int x_diff = w->x_pos - front->x_pos;
		int y_diff = w->y_pos - front->y_pos;
		if (x_diff * x_diff + y_diff * y_diff > 16 * 16) continue;
		if (ahead.x * x_diff + ahead.y * y_diff <= 0) continue;
		ReverseTrainDirection(tow, "odtah - otaci se od vlaku, u ktereho stala");
		return;
	}
}

/**
 * Are the two meeting ends of a coupling joined by actual rail, close by?
 *
 * Being near each other on the map is not the same as being connected: at a
 * junction the two can stand a tile apart with nothing but an impassable
 * crossing between them. Splicing them anyway builds a train with a hole bent
 * round a corner in it, the close-up walk cannot drive that shut, and a wagon
 * that later looks for the vehicle ahead of it finds it on a tile that is not
 * even adjacent -- which is an assert and the game goes down. So walk the
 * rails: from the end of one train, along every branch, a few tiles at most,
 * and see whether the other train's end is standing on track we can reach.
 *
 * @param from the vehicle at the meeting end of one consist
 * @param to   the vehicle at the meeting end of the other
 * @return true if @p to stands on rail reachable from @p from within the gap
 *         a coupling is allowed to close
 */
static bool IsRailStationPlatformOccupied(TileIndex tile, const Train *ignore = nullptr);

static bool AreCoupleEndsRailConnected(const Train *from, const Train *to)
{
	/* A wormhole has no per-tile geometry to walk. */
	if (from->track.Test(Track::Wormhole) || to->track.Test(Track::Wormhole)) return true;

	/* Two chains stacked in the same shed couple by the shed's own rules. One
	 * end in a shed and the other outside is not that: the shed has a door and
	 * a line leading from it, and that is where the walk starts. This used to
	 * say "connected" for any end in a shed, which made a rescue engine parked
	 * inside one connected to whatever stood anywhere near its door. */
	bool from_in_depot = from->track.Test(Track::Depot);
	bool to_in_depot = to->track.Test(Track::Depot);
	if (from_in_depot && to_in_depot) return from->tile == to->tile;
	if (to_in_depot) {
		std::swap(from, to);
		std::swap(from_in_depot, to_in_depot);
	}
	if (!from_in_depot && from->tile == to->tile) return from->track == to->track;

	/* Two ends standing on the same platform are joined by the platform: a
	 * platform is straight connected track by construction. This cannot be
	 * left to the walk below, because the track follower crosses a whole
	 * platform in one step and never visits the tiles in the middle. */
	/* A train of neither standing between them: the two do not meet, it does (the player 18. 11.: three draisines
	 * uncoupled on one platform, the last coupled to the first over the middle one, the close-up dragged the first
	 * through it and the game went down, "Disconnecting train"). */
	auto third_train_on = [&](TileIndex tile) {
		for (const Vehicle *o : VehiclesOnTile(tile)) {
			if (o->type != VehicleType::Train) continue;
			const Train *t = Train::From(o);
			if (t->First() != from->First() && t->First() != to->First()) return true;
		}
		return false;
	};
	if (!from_in_depot && IsRailStationTile(from->tile) && IsRailStationTile(to->tile) &&
			IsCompatibleTrainStationTile(to->tile, from->tile)) {
		TileIndexDiff delta = TileOffsByAxis(GetRailStationAxis(from->tile));
		for (TileIndex t = from->tile + delta; IsRailStationTile(t) && IsCompatibleTrainStationTile(t, from->tile); t += delta) {
			if (t == to->tile) return true;
			if (third_train_on(t)) break;
		}
		for (TileIndex t = from->tile - delta; IsRailStationTile(t) && IsCompatibleTrainStationTile(t, from->tile); t -= delta) {
			if (t == to->tile) return true;
			if (third_train_on(t)) break;
		}
	}

	/* A tile on the way with a vehicle of either train standing on it is a
	 * wall: the end found beyond it is not the end that faces this one,
	 * whatever the rails say. A casualty lying round a curve had its head on
	 * the tow's line just past the shed door and its second engine on the tile
	 * in between; the rails ran from door to head, the head was spliced on,
	 * and the close-up walk tore the train apart over the vehicle standing in
	 * the hole (save eka, scene ekaodtah). Vehicles of the far train on its
	 * own end's tile are its body behind that end and do not count. */
	auto walled = [&](TileIndex tile) {
		for (const Vehicle *o : VehiclesOnTile(tile)) {
			if (o->type == VehicleType::Train) return true; // either train's, or a third one standing between them
		}
		return false;
	};

	Track target = TrackBitsToTrack(to->track);

	std::vector<std::pair<TileIndex, Trackdir>> queue;
	std::vector<std::pair<TileIndex, Trackdir>> seen;
	if (from_in_depot) {
		queue.emplace_back(from->tile, DiagDirToDiagTrackdir(GetRailDepotDirection(from->tile)));
	} else {
		for (Trackdir td : TRACKDIR_BIT_MASK) {
			if (TrackdirToTrack(td) != TrackBitsToTrack(from->track)) continue;
			queue.emplace_back(from->tile, td);
		}
	}

	/* The distance test in AreConsistsCloseEnoughToCouple() allows about two
	 * tiles of gap, so anything genuinely connected is connected within a
	 * couple of steps. */
	static const uint MAX_STEPS = 4;
	for (uint step = 0; step < MAX_STEPS && !queue.empty(); step++) {
		std::vector<std::pair<TileIndex, Trackdir>> next;
		for (const auto &[tile, td] : queue) {
			CFollowTrackRail ft(from->First());
			if (!ft.Follow(tile, td)) continue;
			for (Trackdir cand : ft.new_td_bits) {
				if (ft.new_tile == to->tile && TrackdirToTrack(cand) == target) return true;
				/* A step onto a platform lands on its far end -- the follower
				 * crosses the whole platform in one step -- so standing on the
				 * tiles it crossed counts as reached, up to a train between.
				 * Those tiles, not any of the station's platforms along the
				 * axis (IsCompatibleTrainStationTile() says yes to the next
				 * track's too: the player 18. 11., a draisine coupled to a
				 * wagon standing on the next track of the station, the
				 * close-up ran the wagon off the end of its rail and the game
				 * went down, "Disconnecting train"). */
				if (TrackdirToTrack(cand) == target && ft.is_station && IsRailStationTile(to->tile)) {
					TileIndex t = TileAddByDiagDir(tile, ft.exitdir);
					for (int k = 0; k <= ft.tiles_skipped; k++, t = TileAddByDiagDir(t, ft.exitdir)) {
						if (t == to->tile) return true;
						if (walled(t)) break;
					}
				}
				if (walled(ft.new_tile)) continue;
				auto key = std::pair(ft.new_tile, cand);
				if (std::ranges::find(seen, key) != seen.end()) continue;
				seen.push_back(key);
				next.push_back(key);
			}
		}
		queue = std::move(next);
	}
	return false;
}

/**
 * Do the two meeting ends stand on the very next pieces of rail along one
 * track -- one step of the track follower from one lands on the other's tile
 * and track? Curves included: two ends met so lie along one path, and the
 * close-up walk pulls the one along it behind the other, the same as on a
 * straight. What it rules out is what "not clean" was written for, two ends
 * on one curved piece overlapping (AreCoupleEndsRailConnected() says yes to
 * those, being within a few steps).
 * @param a the vehicle at the meeting end of one consist
 * @param b the vehicle at the meeting end of the other
 * @return whether they stand on consecutive pieces of one track
 */
static bool AreCoupleEndsAdjacentOnRail(const Train *a, const Train *b)
{
	if (a->tile == b->tile) return false;
	for (const auto &[from, to] : {std::pair{a, b}, std::pair{b, a}}) {
		if (from->track.Any({Track::Depot, Track::Wormhole}) || to->track.Any({Track::Depot, Track::Wormhole})) return false;
		Track target = TrackBitsToTrack(to->track);
		for (Trackdir td : TRACKDIR_BIT_MASK) {
			if (TrackdirToTrack(td) != TrackBitsToTrack(from->track)) continue;
			CFollowTrackRail ft(from->First());
			if (!ft.Follow(from->tile, td)) continue;
			if (ft.new_tile != to->tile) continue;
			for (Trackdir cand : ft.new_td_bits) {
				if (TrackdirToTrack(cand) == target) return true;
			}
		}
	}
	return false;
}

/**
 * Lift a casualty off wherever it is lying and lay it down along the rails at
 * the rescue engine's coupling end, one vehicle per tile, so the two can be
 * coupled as if the engine had driven right up to it.
 *
 * This exists for the case the geometry cannot solve: a casualty on a set of
 * points has no track leading nose-to-nose to it, so no amount of driving gets
 * the rescue engine in front of it. A rescue engine is not an ordinary train
 * though -- it is a recovery job, and recovering a wreck includes getting it
 * back on the rails in a line. So when the ordinary approach is impossible,
 * the wreck is straightened: laid out along the track the engine is facing,
 * spaced a tile apart, for the ordinary close-up walk to pull snug. Nothing
 * here applies to ordinary couplings; those are refused instead, see
 * CmdCoupleTrains().
 *
 * The laying refuses honestly rather than force anything: a stranger's train
 * on the bed, a tunnel or bridge mouth, or track running out before the whole
 * casualty is down each abort the attempt, and the coupling then simply does
 * not happen this tick.
 *
 * @param tow      the rescue engine, front of its consist
 * @param casualty the train to straighten, front of its consist
 * @return true if the casualty now lies along the tow's track, ready to splice
 */
static bool LayCasualtyAlongTow(Train *tow, Train *casualty)
{
	/* Every refusal says why. A refusal is asked again every tick and ends,
	 * after long enough, in the tow giving the case up -- and "it gave up" is
	 * all anybody learns if the reason is not written down here. */
	auto refuse = [tow](std::string_view why, TileIndex where = INVALID_TILE) {
		if (_show_train_orientation) {
			SayOnChange(tow, where == INVALID_TILE
					? fmt::format("Vlak {}: nenarovnavam - {}", tow->unitnumber, why)
					: fmt::format("Vlak {}: nenarovnavam - {} na ({},{})", tow->unitnumber, why, TileX(where), TileY(where)));
		}
		return false;
	};

	Train *mf = tow->GetMovingFront();
	if (mf->track.Any({Track::Depot, Track::Wormhole})) return refuse("odtahovka stoji v depu nebo v tunelu");

	Trackdir cur_td = TrackDirectionToTrackdir(TrackBitsToTrack(mf->track), mf->GetMovingDirection());
	if (!IsValidTrackdir(cur_td)) return refuse("odtahovka nema platny smer na sve koleji", mf->tile);
	TileIndex cur_tile = mf->tile;

	/* The tiles ahead of the engine's nose, one after another, as far as the
	 * bed needs to reach. */
	struct Berth {
		TileIndex tile;
		Track track;
		DiagDirection enterdir;
	};
	std::vector<Berth> ahead;

	/* Walk one step of the bed: follow the rails, refuse anything that cannot
	 * carry the wreck, prefer the branch that leads on toward where the
	 * casualty is lying (so it is dragged into line, not around the block). */
	CFollowTrackRail ft(tow);
	/* Which ways the bed has run so far. A bed never doubles back on itself:
	 * "toward the casualty" pulls it back once it has passed the casualty's
	 * head, and at a pair of curves that turn it round it was laid in a U.
	 * The close-up walk cannot pull a train round a U -- a vehicle on the
	 * curves covers a tile in half the steps of its neighbour on the
	 * straight, runs two tiles ahead of it round the corner, and the
	 * neighbour then has no track to its tile: the game went down that way
	 * (rig scene protlacit, once breakdowns were moved nearer stations). So
	 * a branch that heads back the way the bed came is not taken, and with no
	 * other branch the laying refuses, like a tunnel or a stranger does. */
	uint8_t bed_dirs = 0;
	auto heads_back = [&bed_dirs](DiagDirection d) { return HasBit(bed_dirs, to_underlying(ReverseDiagDir(d))); };
	auto step = [&]() -> bool {
		if (!ft.Follow(cur_tile, cur_td)) return refuse("kolej dal nevede", cur_tile);
		if (IsTileType(ft.new_tile, TileType::TunnelBridge)) return refuse("tunel nebo most", ft.new_tile);
		if (heads_back(ft.exitdir)) return refuse("luzko by se otocilo zpatky", ft.new_tile);
		Trackdir pick = Trackdir::Invalid;
		uint best = UINT_MAX;
		for (Trackdir cand : ft.new_td_bits) {
			if (heads_back(TrackdirToExitdir(cand))) continue;
			uint d = DistanceManhattan(TileAddByDiagDir(ft.new_tile, TrackdirToExitdir(cand)), casualty->tile);
			if (d < best) { best = d; pick = cand; }
		}
		if (pick == Trackdir::Invalid) return refuse("luzko by se otocilo zpatky", ft.new_tile);
		SetBit(bed_dirs, to_underlying(ft.exitdir));
		SetBit(bed_dirs, to_underlying(TrackdirToExitdir(pick)));
		/* The track follower crosses a platform in one step and lands on its
		 * far end. The bed is one vehicle per tile, so every tile of the
		 * platform is a berth too -- taken in order from the near end. Left
		 * to the follower, the first berth lay a whole platform further from
		 * the engine than meant, and the close-up walk that pulls the bed
		 * snug ran out of steps before it got there: the casualty was coupled
		 * up with tile-wide holes in it and came apart in the first depot
		 * doorway (save obmenaporucha, TEMATA 4.25). */
		TileIndexDiff diff = TileOffsByDiagDir(ft.exitdir);
		for (uint i = ft.tiles_skipped; i > 0; i--) {
			ahead.push_back({ft.new_tile - diff * (int)i, TrackdirToTrack(pick), ft.exitdir});
		}
		ahead.push_back({ft.new_tile, TrackdirToTrack(pick), ft.exitdir});
		for (auto it = ahead.end() - (ft.tiles_skipped + 1); it != ahead.end(); ++it) {
			for (const Vehicle *o : VehiclesOnTile(it->tile)) {
				if (o->type != VehicleType::Train) return refuse("na luzku stoji neco, co neni vlak", it->tile);
				const Train *of = Train::From(o)->First();
				if (of != casualty && of != tow) return refuse(fmt::format("na luzku stoji cizi vlak {}", of->unitnumber), it->tile);
			}
		}
		cur_tile = ft.new_tile;
		cur_td = pick;
		return true;
	};

	/* Plan the whole bed before moving anything, so a failure half-way leaves
	 * the casualty exactly where it was. One spare tile between the engine and
	 * the first vehicle keeps the pair from being put down overlapping; the
	 * close-up walk only knows how to pull a gap shut, not push one open. */
	uint wanted = 1;
	for (const Train *u = casualty; u != nullptr; u = u->Next()) wanted++;
	while (ahead.size() < wanted) {
		if (!step()) return false;
	}
	/* The first tile off the engine's nose has to hold the casualty: that is
	 * what "lying across the points in front of me" means. A casualty that
	 * is merely near -- on the platform next door, a track's width away -- is
	 * not on this line at all, and laying it along this line would drag it
	 * across the gap. */
	TileIndex first_ahead = ahead.front().tile;
	if (!IsRescueTargetOnTile(tow, first_ahead)) {
		if (_show_train_orientation) {
			IConsolePrint(CC_INFO, "Vlak {}: porucha nelezi na me koleji - prvni policko pred nosem ({},{}) je bez ni, nenarovnavam", tow->unitnumber, TileX(first_ahead), TileY(first_ahead));
		}
		return false;
	}
	std::vector<Berth> bed(ahead.begin() + 1, ahead.begin() + wanted);

	/* Remember what ground it is being lifted off, to be tidied below. */
	std::vector<std::pair<TileIndex, TrackBits>> vacated;
	for (const Train *u = casualty; u != nullptr; u = u->Next()) vacated.emplace_back(u->tile, u->track);

	auto it = bed.begin();
	for (Train *u = casualty; u != nullptr; u = u->Next(), ++it) {
		GetNewVehiclePosResult gp{};
		gp.x = TileX(it->tile) * TILE_SIZE;
		gp.y = TileY(it->tile) * TILE_SIZE;
		Direction dir = VehicleEnterTileCoordinates(gp, it->enterdir, it->track);
		if (dir == Direction::Invalid) return refuse("vuz nejde na luzko postavit", it->tile);

		u->tile = it->tile;
		u->track = TrackBits{it->track};
		u->direction = dir;
		u->x_pos = gp.x;
		u->y_pos = gp.y;
		u->z_pos = GetSlopePixelZ(gp.x, gp.y, true);
		u->UpdatePosition();
		u->UpdateViewport(true, true);
	}

	/* The ground the casualty was lifted off: give back what it was holding
	 * there, exactly the way deleting a wreck's wagon gives its tile back --
	 * reservation, crossing, signals. Skipped for any tile something is still
	 * standing on (the bed can reuse part of the old ground). */
	for (const auto &[tile, bits] : vacated) {
		if (bits.Any({Track::Wormhole, Track::Depot})) continue;
		/* Skipped only for a train standing on the same piece of track, not
		 * for anybody anywhere on the tile: on a junction the tow itself can
		 * stand on the straight piece while the wreck is lifted off the
		 * curve, and a whole-tile skip then left the curve's reservation
		 * orphaned for good -- a reserved piece of line with nothing on it
		 * and nothing ever coming to release it. */
		bool still_used = false;
		for (const Vehicle *o : VehiclesOnTile(tile)) {
			if (o->type == VehicleType::Train && Train::From(o)->track == bits) { still_used = true; break; }
		}
		if (still_used) continue;
		Track track = TrackBitsToTrack(bits);
		if (HasReservedTracks(tile, bits)) UnreserveRailTrack(tile, track);
		if (IsLevelCrossingTile(tile)) UpdateLevelCrossing(tile);
		if (IsRailStationTile(tile)) {
			bool occupied = IsRailStationPlatformOccupied(tile, nullptr);
			DiagDirection dir = AxisToDiagDir(GetRailStationAxis(tile));
			SetRailStationPlatformReservation(tile, dir, occupied);
			SetRailStationPlatformReservation(tile, ReverseDiagDir(dir), occupied);
		}
		SetSignalsOnBothDir(tile, track, casualty->owner);
	}

	if (_show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: narovnal vrak vlaku {} k sobe na kolej", tow->unitnumber, casualty->unitnumber);
	}

	return true;
}

/**
 * Write the whole of a consist into the record, one line per vehicle: what it
 * is, where it stands, which way it faces, what track it is on and how far it
 * is from the vehicle ahead of it in movement order against how far it should
 * be.
 *
 * TEMPORARY. This is here to catch a consist that comes apart while being
 * coupled -- the player plays a savegame where it happens within a few minutes
 * and there is no other way to see the state the coupling left behind. It is
 * to come out again once that is understood: the record is for things the game
 * had to work around, not for a running commentary.
 *
 * @param consist the train, its list head
 * @param why     what the dump is about, said on the first line
 */
static void LogConsistState(const Train *consist, std::string_view why)
{
	const Train *first = consist->First();
	/* Every line carries the number of the dump it belongs to. The record
	 * writes a repeated line only once in a while (see LogAnomaly()), and two
	 * dumps of a train that has not moved are the same lines twice -- which is
	 * exactly the pair worth comparing, so they have to be told apart. */
	static uint dump_no = 0;
	dump_no++;
	LogAnomaly("VYPIS #{} {}: {} {}, {} clanku, couva {}, rychlost {}, rozkaz {}, celo {}",
			dump_no, why, first->IsFrontEngine() ? "vlak" : "rada", first->IsFrontEngine() ? first->unitnumber : (UnitID)0,
			CountVehiclesInChain(first), first->vehicle_flags.Test(VehicleFlag::DrivingBackwards) ? "ano" : "ne",
			first->cur_speed, first->current_order.GetType(),
			first->GetMovingFront() == first ? "hlava seznamu" : "konec seznamu");

	uint index = 0;
	for (const Train *u = first; u != nullptr; u = u->Next(), index++) {
		const Train *ahead = u->GetMovingPrev();
		int gap = -1;
		int want = -1;
		if (ahead != nullptr) {
			gap = std::max(abs(ahead->x_pos - u->x_pos), abs(ahead->y_pos - u->y_pos));
			want = ahead->CalcNextVehicleOffset();
		}
		LogAnomalyFileOnly(fmt::format("VYPIS #{}  {:2d} {:5} poz ({},{},{}) smer {} kolej {:#x} delka {} mezera {} chce {} preklopen {} vezeno {}",
				dump_no, index, u->IsArticulatedPart() ? "cast" : (u->IsEngine() ? "masin" : "vagon"),
				u->x_pos, u->y_pos, u->z_pos, to_underlying(u->direction), u->track.base(),
				u->gcache.cached_veh_length, gap, want,
				u->flags.Test(VehicleRailFlag::Flipped) ? "ano" : "ne",
				u->carrying == VehicleID::Invalid() ? -1 : (int)u->carrying.base()));
	}
}

/**
 * Does the list agree with the ground? Walk the consist in movement order and
 * check that each vehicle stands behind the one it follows.
 *
 * This is the one thing a coupling must leave true. Splicing two lists
 * together says nothing about where the vehicles stand: the two ends that meet
 * in the middle of the new list have to be the two that meet on the rails, and
 * when they are not, the list runs one way and the train lies the other. Then
 * the close-up walk drags vehicles through each other -- pieces end up stacked,
 * a rake looks shorter than it was, an engine appears at the end it did not
 * come back to -- and a few tiles later a follower asks which track connects it
 * to the vehicle ahead, finds it behind instead, and the game has nowhere to go.
 * Every crash report of this so far reads that way.
 *
 * Said rather than mended: what to do about it is a decision, and a decision
 * wants the state it was made on, which is what the dump above is for.
 *
 * @param consist the freshly joined train
 * @return whether the list and the ground agree
 */
static bool ConsistListAgreesWithGround(const Train *consist)
{
	bool ok = true;
	uint index = 0;
	for (const Train *u = consist->GetMovingFront(); u != nullptr; u = u->GetMovingNext(), index++) {
		const Train *next = u->GetMovingNext();
		if (next == nullptr) break;
		/* The one it pulls must lie behind it. Behind is measured against the
		 * way it is travelling, so a vehicle on a curve -- up to 45 degrees off
		 * the line to its neighbour -- is still behind and still right. */
		TileIndexDiffC ahead = TileIndexDiffCByDir(u->GetMovingDirection());
		int towards_x = next->x_pos - u->x_pos;
		int towards_y = next->y_pos - u->y_pos;
		if (ahead.x * towards_x + ahead.y * towards_y <= 2) continue;
		ok = false;
		LogAnomaly("SPOJENI ROZHAZENE: clanek {} na ({},{}) stoji pred clankem {} na ({},{}), ktery ho ma tahnout (smer jizdy {})",
				index + 1, next->x_pos, next->y_pos, index, u->x_pos, u->y_pos, to_underlying(u->GetMovingDirection()));
	}
	return ok;
}

/**
 * Pull a freshly coupled part up against the rest of its train, closing the gap
 * the coupling was made across.
 *
 * Splicing two consists together moves nothing, so the join is only sound if
 * they were already touching -- and they never are. A train cannot reserve the
 * tile its partner occupies, so it stops about a tile short, and joining there
 * produces a train with a hole in it. A wagon behind that hole then has to work
 * out which track connects it to the vehicle ahead, finds none, and the game
 * asserts a few tiles later. So the hole has to be walked shut.
 *
 * This mirrors #AdvanceWagonsAfterSwap, which closes the same kind of spacing
 * gap after a consist is rearranged, but is kept as its own copy rather than
 * bent to fit: that one computes an exact differential from vehicle lengths for
 * a train whose parts are already snug, which is not the situation here, and
 * TrainController() is used by the whole game and is no place for our special
 * case. See FEATURE_DESIGN_COUPLING_TOW.md.
 *
 * @param consist The merged train.
 */
/** While a fresh coupling is pulled shut (CloseUpCoupledConsist()): a follower without track refuses its step (TrainController()). */
static bool _closing_up_coupled = false;

static void CloseUpCoupledConsist(Train *consist)
{
	AutoRestoreBackup closing(_closing_up_coupled, true);
	/* Bounded so a consist that somehow refuses to close cannot spin here for
	 * ever, but generously: the tile-and-a-bit of an ordinary coupling, plus a
	 * tile for every vehicle of a casualty laid out one per tile
	 * (LayCasualtyAlongTow()), each of which has to be pulled its own tile's
	 * worth. A bound of four tiles flat ran out on a five-vehicle casualty
	 * laid beyond a platform, and the holes it left were a crash in the next
	 * depot doorway. */
	uint max_steps = 4 * TILE_SIZE + CountVehiclesInChain(consist) * TILE_SIZE;
	uint step = 0;
	for (; step < max_steps; step++) {
		/* Find the first place the train is further apart than it should be.
		 * Walking in movement order rather than chain order matters: the two
		 * run opposite ways round for a train that is driving backwards, and
		 * TrainController() moves a vehicle and everything behind it in
		 * movement order -- hand it the wrong end and it drags the wrong half
		 * of the train. Most couplings happen to a reversing train, so that is
		 * the common case, not the exception. */
		Train *behind_gap = nullptr;
		for (Train *u = consist->GetMovingFront(); u != nullptr; u = u->GetMovingNext()) {
			Train *next = u->GetMovingNext();
			if (next == nullptr) break;

			/* Measured the way the game measures a train's spacing
			 * (CheckTrainsLengths()): the larger of the two differences. A
			 * vehicle on a curve piece steps one pixel each way at a time,
			 * so two of them a vehicle's length apart stand that far apart
			 * in both x and y. Measured as the crow flies they were pulled
			 * to within five of each other on every curve, and the game
			 * reported the train as broken and paused at every load. */
			int want = u->CalcNextVehicleOffset();
			if (std::max(abs(u->x_pos - next->x_pos), abs(u->y_pos - next->y_pos)) > want) {
				behind_gap = next;
				break;
			}
		}
		if (behind_gap == nullptr) break;

		if (!TrainController(behind_gap, nullptr)) {
			if (_show_train_orientation) {
				IConsolePrint(CC_ERROR, "Vlak {}: dotazeni odmitnuto u clanku {} na ({},{}) po {} krocich", consist->unitnumber,
						behind_gap->index.base(), TileX(behind_gap->tile), TileY(behind_gap->tile), step);
			}
			break;
		}
	}

	/* And the other way: two pieces closer than a vehicle's length, which is
	 * how every coupling ended -- a train stops against its partner a pixel
	 * inside it on the straight (the collision check stops it a pixel short
	 * of the length), four inside it round a curve -- and stayed so, the
	 * pieces overlapping for the rest of the game and the game reporting the
	 * train as broken at every load. The part ahead of the pinch is driven
	 * on a step at a time, the way a train leaving a shed is spread out
	 * (AdvanceWagonsAfterSwap()), until the pinch is a length wide. Not
	 * turned round at the end of the line: a refusal there ends it. */
	for (uint spread = 0; spread < 4 * TILE_SIZE; spread++) {
		Train *pinch = nullptr;
		for (Train *u = consist->GetMovingFront(); u != nullptr; u = u->GetMovingNext()) {
			Train *next = u->GetMovingNext();
			if (next == nullptr) break;
			if (u->track.Any({Track::Depot, Track::Wormhole}) || next->track.Any({Track::Depot, Track::Wormhole})) continue;
			if (std::max(abs(u->x_pos - next->x_pos), abs(u->y_pos - next->y_pos)) < u->CalcNextVehicleOffset()) {
				pinch = next;
				break;
			}
		}
		if (pinch == nullptr) break;
		if (!TrainController(consist->GetMovingFront(), pinch, false)) {
			if (_show_train_orientation) {
				IConsolePrint(CC_ERROR, "Vlak {}: rozestup odmitnut pred clankem {} na ({},{}) po {} krocich", consist->unitnumber,
						pinch->index.base(), TileX(pinch->tile), TileY(pinch->tile), spread);
			}
			break;
		}
	}

	/* A hole left here is a crash later -- a follower that enters a tile after
	 * the vehicle ahead has gone into a depot has no track to follow -- so a
	 * consist that did not close says so, whatever the console is set to. */
	for (const Train *u = consist->GetMovingFront(); u != nullptr; u = u->GetMovingNext()) {
		const Train *next = u->GetMovingNext();
		if (next == nullptr) break;
		int gap = std::max(abs(u->x_pos - next->x_pos), abs(u->y_pos - next->y_pos));
		int want = u->CalcNextVehicleOffset();
		if (gap > want) {
			IConsolePrint(CC_ERROR, "Vlak {}: souprava nedotazena - mezi clanky {} a {} zbyva {} px (chce {}), kroku {} z {}",
					consist->unitnumber, u->index.base(), next->index.base(), gap, want, step, max_steps);
			break;
		}
	}

	consist->ConsistChanged(CCF_TRACK);
	consist->UpdateViewport(true, true);
}

/**
 * Squared pixel distance between two vehicles, used only to compare which of
 * two ends of a consist is the nearer one.
 */
static int64_t DistanceSquaredBetweenVehicles(const Train *a, const Train *b)
{
	int64_t x_diff = a->x_pos - b->x_pos;
	int64_t y_diff = a->y_pos - b->y_pos;
	return x_diff * x_diff + y_diff * y_diff;
}

/**
 * Reverse the order of a consist's vehicle list, leaving every vehicle exactly
 * where it stands.
 *
 * A train's vehicle list has to run the same way along the track as its
 * vehicles physically lie, so joining two consists that lie the opposite way
 * round to each other needs one of them turned round. There are two ways to do
 * that, and only one of them is right here. Vanilla's #ReverseTrainSwapVehicles
 * keeps the list order and swaps where the vehicles sit -- first with last,
 * second with second-last -- which turns the train round on the ground. Doing
 * that to a rake of wagons waiting at a platform is absurd: the wagons visibly
 * swap places with each other while standing still, and an engine that decides
 * anything by it is letting the wagons dictate to it.
 *
 * So this does the mirror image. Nothing moves; the list is relinked back to
 * front, so it runs the other way while every vehicle stays put. Articulated
 * parts and the two halves of a dual-headed engine keep their own order inside
 * the unit they belong to, which is what GetNextVehicle() and
 * GetLastEnginePart() are for.
 *
 * @param head Head of the consist to relink.
 * @return The new head, which is what used to be the last unit.
 */
static void NormaliseCoupledConsistFacing(Train *consist);

/**
 * Make the rear head of a dual-headed engine its front head, and the other
 * way round.
 *
 * The two heads of such an engine are the same vehicle twice over -- same
 * type, same cargo, same value -- and differ only in which of them is written
 * down as "the engine" (the front, which the train is asked about) and which
 * as the part that merely rides along at the back. The game's own
 * bookkeeping insists the front comes first in the list; so when a list is
 * turned round, the roles turn round with it -- the roles, and nothing that
 * is drawn.
 *
 * @param front the head currently written as the engine
 * @param rear  its other half, currently the rear part
 */
/**
 * Hand everything that makes a vehicle "the train" from one vehicle to
 * another: orders, number, name, timetable, the current order, and the
 * coupling and rescue state this build keeps on a head.
 *
 * Only ever between the two heads of one dual-headed engine (see
 * SwapDualHeadRoles()): the one that carried the train's identity gives it to
 * the one that is going to be first in the list. A train travelling as
 * another one's wagons keeps its own identity dormant on its engine
 * (keep_absorbed_identity in TryConsistSplice()); that engine can be a dual
 * head too, so the hand-over is done wherever the front head has anything to
 * hand over, not only for the head of the list.
 *
 * @param from the head carrying the identity
 * @param to   the head that is to carry it
 */
static void TransferTrainIdentity(Train *from, Train *to)
{
	/* Where the train is in its orders goes with the orders. Copied first:
	 * letting go of the list resets the giver's place in it to the start
	 * (DeleteVehicleOrders()), and copying after that handed the taker a
	 * train at its first order. Measured on the polygon: a unit collected
	 * nose to nose, put down at a station not on its list, went back to
	 * the station it had been waiting at and waited again, instead of
	 * going on to its next stop -- its wait order had come round a second
	 * time. */
	to->CopyConsistPropertiesFrom(from);
	to->current_order = from->current_order;
	from->current_order.Free();
	if (from->orders != nullptr) {
		to->orders = from->orders;
		to->AddToShared(from);
		DeleteVehicleOrders(from);
	}
	from->name.clear();

	/* The number moves; nothing is released, so nothing can be handed out
	 * to somebody else in between. */
	to->unitnumber = from->unitnumber;
	from->unitnumber = 0;

	/* And whether the train is parked. Every vehicle is built parked and only
	 * a head ever has the brake let off, so an engine that has never led
	 * still carries the brake it was built with -- made the head, it stood
	 * still at the platform with its orders in hand. */
	to->vehstatus.Set(VehState::Stopped, from->vehstatus.Test(VehState::Stopped));

	to->dest_tile = from->dest_tile;
	to->last_station_visited = from->last_station_visited;
	to->last_loading_station = from->last_loading_station;
	to->last_loading_tick = from->last_loading_tick;
	to->profit_this_year = from->profit_this_year;
	to->profit_last_year = from->profit_last_year;
	from->profit_this_year = 0;
	from->profit_last_year = 0;

	for (VehicleFlag f : {VehicleFlag::DrivingBackwards, VehicleFlag::RescueEngine, VehicleFlag::LoadingFinished,
			VehicleFlag::StopLoading, VehicleFlag::PathfinderLost}) {
		to->vehicle_flags.Set(f, from->vehicle_flags.Test(f));
		from->vehicle_flags.Reset(f);
	}
	for (VehicleRailFlag f : {VehicleRailFlag::Stuck, VehicleRailFlag::Reversing, VehicleRailFlag::LeavingStation, VehicleRailFlag::RescueGivenUp}) {
		to->flags.Set(f, from->flags.Test(f));
		from->flags.Reset(f);
	}

	to->couple_target = from->couple_target;
	to->couple_claim = from->couple_claim;
	to->rescue_target = from->rescue_target;
	to->rescue_deadline = from->rescue_deadline;
	to->rescue_hold = from->rescue_hold;
	from->couple_target = VehicleID::Invalid();
	from->couple_claim = VehicleID::Invalid();
	from->rescue_target = VehicleID::Invalid();
	from->rescue_deadline = {};
	from->rescue_hold = RescueHold::None;

	to->wait_counter = from->wait_counter;
	to->force_proceed = from->force_proceed;
	from->wait_counter = 0;
	from->force_proceed = TFP_NONE;

	/* Driven from its cab: the desk goes with the head. */
	to->cab_driven = from->cab_driven;
	to->cab_power = from->cab_power;
	to->cab_dynamic = from->cab_dynamic;
	to->cab_brake = from->cab_brake;
	to->cab_engine_brake = from->cab_engine_brake;
	to->cab_emergency = from->cab_emergency;
	to->cab_reverser = from->cab_reverser;
	to->cab_pantograph_down = from->cab_pantograph_down;
	from->cab_driven = false;
	from->cab_power = from->cab_dynamic = from->cab_brake = from->cab_engine_brake = 0;
	from->cab_emergency = false;
	from->cab_reverser = 1;
	from->cab_pantograph_down = false;

	/* And everything on the screen that follows the train by the index of
	 * its head: its windows, the news about it, the viewports centred on it.
	 * Left on the old head, the vehicle window kept showing a vehicle that
	 * was no longer the head of anything, and the first time it refreshed it
	 * asked that vehicle a question only a head may be asked
	 * (IsStoppedInDepot()) and the game went down on the assert. The rig
	 * never saw it: the rig has no windows. The player did, with the window
	 * of a steam engine open while it coupled nose first and turned round.
	 * These three are what autoreplace does when it hands a train a new
	 * head, which is the only other place a head changes identity. */
	extern void ChangeVehicleViewports(VehicleID from_index, VehicleID to_index);
	extern void ChangeVehicleNews(VehicleID from_index, VehicleID to_index);
	extern void ChangeVehicleViewWindow(VehicleID from_index, VehicleID to_index);
	ChangeVehicleViewports(from->index, to->index);
	ChangeVehicleViewWindow(from->index, to->index);
	ChangeVehicleNews(from->index, to->index);

	if (_show_train_orientation) {
		IConsolePrint(CC_INFO, "  identita vlaku {}: z clanku {} na clanek {}, rozkazu {}, c.{}/{}", to->unitnumber,
				from->index.base(), to->index.base(), to->GetNumOrders(), to->cur_real_order_index, to->cur_implicit_order_index);
	}
}

static void SwapDualHeadRoles(Train *front, Train *rear)
{
	assert(front->IsMultiheaded() && front->IsEngine());
	assert(rear->IsRearDualheaded() && front->other_multiheaded_part == rear && rear->other_multiheaded_part == front);
	front->ClearEngine();
	rear->SetEngine();
	/* Not the sprites. Each head keeps the picture it was built with: the
	 * role is a place in the list and nothing on the ground has moved, so
	 * nothing on the ground may look different. Swapping the sprite sets
	 * along with the roles turned both heads' noses round -- and the facing
	 * normalisation after a coupling, which is picture-preserving by itself
	 * (direction reversed, Flipped toggled), then turned them round again
	 * the other way: a unit that arrived nose first at its partner came out
	 * of the coupling with both cabs facing the coach between them, and
	 * stayed so after the decoupling. Measured on the player's EMU save. */
	/* Whatever the front head was to the game -- the train itself, or a
	 * train riding along dormant -- the new front head is now. */
	TransferTrainIdentity(front, rear);
}

/**
 * Turn one unit round inside itself: its pieces trade places on the ground.
 *
 * A wagon drawn in several pieces has to be turned round inside itself when
 * its place in the train is mirrored. The list says where each piece of a unit
 * stands -- the first piece is its front and the rest follow behind it -- so a
 * unit whose place in the train has just been mirrored is now read from the
 * wrong end: its pieces are laid out along the rails the opposite way to the
 * order the list gives them.
 *
 * Nothing moves on the ground here: the pieces trade places with each other,
 * exactly as ReverseTrainSwapVeh() has whole vehicles trade places when a
 * train is turned round. The piece that was at the back of the wagon is now
 * the one at its front, which is what the list says.
 *
 * Left undone, the player's own game showed what follows: every wagon of a
 * freshly coupled train lay backwards, the gap-closing walk then dragged the
 * pieces into each other until the train had folded up -- wagons ahead of the
 * engine, the engine under the last wagon, the two halves driving apart -- and
 * a few tiles later a piece asked which track connected it to the one ahead
 * and found it behind.
 *
 * @param unit the first piece of the unit
 */
static void MirrorUnitPieces(Train *unit)
{
	std::vector<Train *> pieces;
	for (Train *p = unit; p != nullptr; p = p->HasArticulatedPart() ? p->GetNextArticulatedPart() : nullptr) pieces.push_back(p);
	for (size_t i = 0, j = pieces.size(); i + 1 < j--; i++) {
		Train *a = pieces[i];
		Train *b = pieces[j];
		bool a_hidden = a->vehstatus.Test(VehState::Hidden);
		bool b_hidden = b->vehstatus.Test(VehState::Hidden);
		a->vehstatus.Set(VehState::Hidden, b_hidden);
		b->vehstatus.Set(VehState::Hidden, a_hidden);
		std::swap(a->track, b->track);
		std::swap(a->direction, b->direction);
		std::swap(a->x_pos, b->x_pos);
		std::swap(a->y_pos, b->y_pos);
		std::swap(a->tile, b->tile);
		std::swap(a->z_pos, b->z_pos);
	}
}

/**
 * Is this one articulated unit the same shape read from either end?
 *
 * Pieces the same length two by two from the ends: a body between two
 * invisible stubs, a body between two like cabs. Such a unit can be turned
 * round inside itself (MirrorUnitPieces()) without anything on the ground
 * moving -- each piece lands exactly where a piece of its own length stood --
 * and drawn flipped its picture is the one it had (PieceDrawnAs()). A unit of
 * unequal pieces cannot: turned round, its long piece would stand where its
 * short one was, and that shows.
 *
 * @param unit the first piece of the unit
 * @return whether the unit's pieces mirror each other in length
 */
static bool IsMirrorSymmetricUnit(const Train *unit)
{
	std::vector<uint8_t> lengths;
	for (const Train *p = unit; p != nullptr; p = p->HasArticulatedPart() ? p->GetNextArticulatedPart() : nullptr) {
		lengths.push_back(p->gcache.cached_veh_length);
	}
	for (size_t i = 0, j = lengths.size(); i + 1 < j--; i++) {
		if (lengths[i] != lengths[j]) return false;
	}
	return true;
}

static Train *ReverseConsistOrder(Train *head)
{
	std::vector<Train *> units;
	for (Train *u = head; u != nullptr; u = u->GetNextVehicle()) units.push_back(u);

	/* One unit alone has no order of units to turn round -- but a unit of
	 * several pieces still reads from one end, and it is that end the splice
	 * hangs the other train on. So the pieces trade places on the ground
	 * (nothing visibly moves for a unit that mirrors itself, which is the only
	 * kind asked to do this, see ConsistCanBeRelinked()), and the same physical
	 * end that led before now leads as the list's tail. The player's shunting
	 * engine is such a unit -- a body between two invisible stubs -- and it
	 * couples at its nose like the one-piece engine it looks like. */
	if (units.size() < 2) {
		if (!head->HasArticulatedPart()) return head;
		MirrorUnitPieces(head);
		head->vehicle_flags.Flip(VehicleFlag::DrivingBackwards);
		return head;
	}

	bool driving_backwards = head->vehicle_flags.Test(VehicleFlag::DrivingBackwards);

	/* A coupling mark says "the join is just in front of me" (see
	 * FindCoupledBoundary()). Turned round, the same join is just in front of
	 * the unit that used to stand before this one -- so the mark walks one
	 * unit towards the old head. Nothing can be joined in front of a head. */
	{
		std::vector<bool> marked(units.size());
		for (size_t i = 0; i < units.size(); i++) {
			marked[i] = units[i]->flags.Test(VehicleRailFlag::CoupledHere);
			units[i]->flags.Reset(VehicleRailFlag::CoupledHere);
		}
		for (size_t i = 1; i < units.size(); i++) {
			if (marked[i]) units[i - 1]->flags.Set(VehicleRailFlag::CoupledHere);
		}
	}

	for (Train *u : units) RemoveFromConsist(u);

	Train *new_head = units.back();
	for (size_t i = units.size() - 1; i > 0; i--) {
		InsertInConsist(units[i]->GetLastEnginePart(), units[i - 1]);
	}

	/* A wagon drawn in several pieces has to be turned round inside itself as
	 * well, see MirrorUnitPieces(). */
	for (Train *u : units) MirrorUnitPieces(u);

	/* A dual-headed engine lies in the list front head first, rear head last,
	 * and everything that tidies a train after a change relies on that: the
	 * rear is moved to sit behind its front wherever it is found. Turned
	 * round, the rear now comes first -- and the tidying moves it out from
	 * under the very pointer that names the new head, which is how a joined
	 * pair of multiple units came down on an assert. So the two heads swap
	 * roles along with their places: whichever is first is the front. */
	for (Train *u : units) {
		if (!u->IsMultiheaded() || !u->IsEngine()) continue;
		Train *rear = u->other_multiheaded_part;
		if (rear == nullptr || rear->First() != u->First()) continue;
		/* Is the rear now ahead of its front in the list? */
		bool rear_first = false;
		for (Train *w = new_head; w != nullptr; w = w->Next()) {
			if (w == rear) { rear_first = true; break; }
			if (w == u) break;
		}
		if (rear_first) SwapDualHeadRoles(u, rear);
	}

	/* Nothing has moved: the vehicles are on the tiles they were on and the
	 * same physical end of the train still leads. But which end that is is
	 * written down as "the head" or "the tail" -- a place in the list -- and
	 * the list has just been turned round, so the writing has to be turned
	 * round with it or it now names the other end.
	 *
	 * This belongs here rather than at each call, because forgetting it is
	 * invisible until a train drives off the wrong way, and it has been
	 * forgotten twice already. */
	new_head->vehicle_flags.Set(VehicleFlag::DrivingBackwards, !driving_backwards);

	return new_head;
}

/**
 * Put the engine of a chain at the head of its list, turning the list round if
 * that is where the engine is not.
 *
 * A train that has travelled as another one's wagons can come apart lying the
 * other way round in the list, engine last. Everything in the game that asks
 * whether something is a train asks the head of the list and nothing else, so
 * in that state a whole train reads as a nameless set of wagons -- it loses its
 * orders, it cannot be driven, and the code that puts it down gives up on it
 * half way through.
 *
 * Nothing moves here. The vehicles stay on the tiles they are standing on and
 * only their order in the list changes, along with the two pieces of
 * bookkeeping that are written in terms of that order: which end leads, and
 * which way each vehicle is recorded as facing.
 *
 * @param chain Head of the chain that has just been put down.
 * @return Its head afterwards, which is a different vehicle if the list was
 *         turned round.
 */
static Train *MakeEngineLeadTheList(Train *chain)
{
	if (chain->IsFrontEngine() || !ChainHasEngine(chain)) return chain;

	Train *new_head = ReverseConsistOrder(chain);
	NormaliseSubtypes(new_head);
	NormaliseCoupledConsistFacing(new_head);
	return new_head;
}

/**
 * Bring every vehicle's recorded facing into line with the chain it now sits
 * in, after two consists have been joined.
 *
 * Within one train each vehicle's direction points from the back of the train
 * towards its front, i.e. from a vehicle towards the one before it in the
 * list. Two consists that met never agreed on that: an engine that drove up to
 * a rake nose first is facing the exact opposite way to the wagons it has just
 * been joined to. Left alone that is a train whose halves disagree about which
 * way is forwards, and the movement code has no way to make sense of it.
 *
 * Reversing such a vehicle's direction is only a change of bookkeeping -- it
 * has not turned round, it is standing still -- so its Flipped flag is toggled
 * to match. GetImage() reverses the direction again for a flipped vehicle, so
 * the picture on screen does not change at all; what changes is that the train
 * now agrees with itself. And that flag is exactly the truth of the matter: an
 * engine coupled to its wagons the other way round is an engine running
 * flipped, which is also what makes it visible as such in the depot list.
 *
 * @param consist Head of the freshly joined consist.
 */
static void NormaliseCoupledConsistFacing(Train *consist)
{
	Train *unit = nullptr; // the piece the articulated ones behind it belong to
	for (Train *u = consist; u != nullptr; u = u->Next()) {
		/* An articulated piece is not a vehicle of its own. It is part of the
		 * one in front of it -- one wagon, drawn in several pieces -- and it
		 * faces the way that one faces, whatever the arithmetic below would
		 * make of it on its own. Deciding for each piece separately is how a
		 * wagon came to be pointing two ways at once: pieces standing in a
		 * shed are all at the one spot, so there is no line between them to
		 * hold a facing up against, and a piece then kept the facing its own
		 * head had just been turned out of. The train that came of it walked
		 * apart in both directions at once -- half its pieces one way, half
		 * the other -- which is the broken step reported three times over. */
		if (u->IsArticulatedPart()) {
			/* Turned round when it faces against its unit -- not given the unit's direction outright. A piece of an
			 * engine standing across a curve faces up to 45 degrees off the piece in front of it and is right so: the
			 * head of an M62 on the curve of a junction faces east, its body on the straight behind it south-east.
			 * Copied over, the body faced east on a straight piece of track, a direction no track there has; pulling
			 * the coupling shut then walked the wagon behind it off the rails, and the game ended on "Disconnecting
			 * train" (the player, 18. 11.: a wagon put down off a station, coupled from the cab). Compared as directions,
			 * as the vehicles below are: only the opposite way is wrong. In a shed, where the pieces stand at one spot,
			 * this turns a piece left facing the old way round the same as before. */
			if (unit != nullptr) {
				const TileIndexDiffC piece = TileIndexDiffCByDir(u->direction), whole = TileIndexDiffCByDir(unit->direction);
				if (piece.x * whole.x + piece.y * whole.y < 0) {
					u->direction = ReverseDir(u->direction);
					u->flags.Flip(VehicleRailFlag::Flipped);
				}
			}
			continue;
		}
		unit = u;

		/* Line each vehicle up against the one ahead of it in the list. The
		 * head has none, so it uses the one behind it and the opposite sense:
		 * its facing points away from the body of the train. */
		const Train *ahead = u->Previous();
		const Train *reference = (ahead != nullptr) ? ahead : u->Next();
		if (reference == nullptr) break; // A single vehicle has nothing to disagree with.

		int towards_x = reference->x_pos - u->x_pos;
		int towards_y = reference->y_pos - u->y_pos;
		if (ahead == nullptr) {
			towards_x = -towards_x;
			towards_y = -towards_y;
		}

		/* Only a facing that points the opposite way is wrong. A vehicle on a
		 * curve is up to 45 degrees off the line to its neighbour and is
		 * perfectly correct, so compare the two as directions and not for
		 * equality. */
		TileIndexDiffC facing = TileIndexDiffCByDir(u->direction);
		if (facing.x * towards_x + facing.y * towards_y >= 0) continue;

		u->direction = ReverseDir(u->direction);
		u->flags.Flip(VehicleRailFlag::Flipped);
	}
}

/**
 * How long a casualty waits to be fetched before sorting itself out the vanilla
 * way, counted from the trouble rather than from a rescue engine setting off.
 * One length for both kinds of casualty -- a breakdown and a crash wait exactly
 * as long -- because from the player's side they are the same wait, and two
 * different lengths would only be something to guess at.
 *
 * The length is the player's, in the game settings under the breakdown
 * frequency: it is what a breakdown lasts in this game, and it is the reach of
 * a rescue engine -- the further the shed, the longer the casualty has to
 * hold out. The player's default is a fortnight; the rig runs it at a quarter
 * of a year to have time to watch.
 */
static inline int RescueDeadlineDays()
{
	return _settings_game.vehicle.rescue_wait_days;
}

/**
 * Should this broken-down train stay broken down and wait to be fetched?
 *
 * A vanilla breakdown fixes itself after a short delay, which leaves nothing
 * for a rescue engine to be sent to. A train that is waiting for one therefore
 * stays broken until it is fetched -- but not for ever: if no rescue engine
 * can reach it, or the player has none, the deadline runs out and the
 * breakdown clears itself as it always did, so a line can never be blocked
 * permanently by a feature the player did not set up. The deadline is measured
 * from the breakdown rather than from a rescue engine setting off, so a
 * casualty nobody is coming for is not stuck waiting for a call-out that will
 * never happen. See FEATURE_DESIGN_COUPLING_TOW.md.
 *
 * @param v The broken-down train (its head).
 * @return true if the breakdown should be kept.
 */
bool TrainAwaitsRescue(Train *v)
{
	v = v->First();

	/* Turned off, nothing waits for anybody: a breakdown mends itself and a
	 * crash falls apart where it stands, exactly as in the unmodified game. */
	if (!_settings_game.vehicle.train_rescue_towing) return false;

	/* A rescue engine that breaks down on its way to a casualty is not a
	 * casualty waiting for itself. It fixes itself the vanilla way. */
	if (v->vehicle_flags.Test(VehicleFlag::RescueEngine)) return false;

	if (v->rescue_deadline == TimerGameEconomy::Date{}) {
		v->rescue_deadline = TimerGameEconomy::date + RescueDeadlineDays();
		/* A new case; whatever an engine gave up on was the last one. */
		v->flags.Reset(VehicleRailFlag::RescueGivenUp);

		/* From this moment the train is going nowhere until it is fetched, so
		 * the path it had reserved ahead of itself is track it will never
		 * drive -- and track the rescue engine may well need to come in over.
		 * Held, it kept the tow out for the whole of the wait: the approach
		 * could not be reserved across it, the tow never left its depot, and
		 * the deadline ran out with nobody having moved. Same rule as every
		 * other train that stands to be collected: it keeps the ground under
		 * itself and nothing else. */
		FreeTrainTrackReservation(v);
		v->ReserveTrackUnderConsist();

		SetWindowDirty(WindowClass::VehicleView, v->index);
	}

	/* A train stranded on the line is waiting to be collected, in the plainest
	 * sense of the words, so it says so on its order and needs nothing else. An
	 * engine coming to fetch it then treats it exactly as it treats wagons
	 * waiting at a platform -- same partner test, same approach, same coupling
	 * -- and rescue stops being a case of its own.
	 *
	 * Nothing about this shows in the window: what a vehicle is reported as
	 * doing puts a breakdown and a wreck ahead of any order, so it goes on
	 * saying broken down or crashed, which is what the player needs to see. */
	if (!v->current_order.ShouldWaitForCouple()) {
		v->current_order.SetWaitForCouple(true);
		v->current_order.SetGoToCouple(false);
	}

	if (TimerGameEconomy::date < v->rescue_deadline) {
		/* Vanilla puffs smoke once, for as long as the breakdown was going to
		 * last. A breakdown that now lasts until someone comes would go quiet
		 * long before that, and a silent stationary train in the middle of a
		 * line tells the player nothing about why it is there. Keep it
		 * smoking. */
		if (!v->vehstatus.Test(VehState::Hidden) && (v->tick_counter & 0xFF) == 0 &&
				!EngInfo(v->engine_type)->misc_flags.Test(EngineMiscFlag::NoBreakdownSmoke)) {
			/* Each puff counts its own animation_state down and deletes
			 * itself when it reaches zero. Leaving it at zero does not mean
			 * "no time", it means the very first decrement goes below zero and
			 * wraps, so the puff never expires -- which is why the smoke
			 * outlived the breakdown and hung over the track for good. Give it
			 * a life a little longer than the gap between puffs, so the trail
			 * is continuous while the wait lasts and gone shortly after. */
			EffectVehicle *smoke = CreateEffectVehicleRel(v, 4, 4, 5, EV_BREAKDOWN_SMOKE);
			if (smoke != nullptr) smoke->animation_state = 0x140;
		}
		return true;
	}

	/* Waited long enough. Give up on being fetched and let vanilla run its
	 * course, which is what clears the line.
	 *
	 * The deadline deliberately stays where it is rather than being cleared.
	 * Clearing it would read as "nothing is wrong here" to the next call a
	 * moment later, which would set a fresh deadline and start the wait over:
	 * a crashed train would lose one wagon every half year instead of one
	 * every few ticks, which is indistinguishable from never. It is cleared
	 * where the trouble actually ends -- the breakdown lifting, or the depot
	 * putting the train right. */
	/* Worth a line, but only if somebody could have come. A player with no
	 * rescue engine at all gets an ordinary vanilla breakdown that mends
	 * itself after the wait, and writing that down is writing down ordinary
	 * play -- the player's own polygon produced six such lines in three
	 * months of an empty line. With an engine on call it is the opposite: one
	 * existed, it had the whole deadline, and it never got there. */
	bool could_have_come = false;
	for (const Train *tow : Train::Iterate()) {
		if (tow->IsFrontEngine() && tow->owner == v->owner && tow->vehicle_flags.Test(VehicleFlag::RescueEngine)) {
			could_have_come = true;
			break;
		}
	}
	if (could_have_come) {
		LogAnomaly("Vlak {}: cekal na odtah na ({},{}) a nikdo nedojel - lhuta vyprsela",
				v->unitnumber, TileX(v->tile), TileY(v->tile));
	}
	return false;
}

/**
 * Give a train whose breakdown has just mended itself its own errand back.
 *
 * Waiting to be fetched is written on the order the train carries with it:
 * TrainAwaitsRescue() marks it waiting and takes "going to couple" off it,
 * because a casualty is something to be collected, not a collector. When the
 * breakdown ended on its own only the waiting was rubbed out again, and the
 * going-to-couple stayed lost. The train then drove to the platform its order
 * named as if the order were a plain stop -- booked its road to the station
 * and not to the wagons standing there, stood against them, and never coupled;
 * the order did not move on, because it was never told it had been worked.
 * The player's report: after a breakdown it only goes to the stop.
 *
 * So both marks are put back the way the order in the list says them, as long
 * as the carried order is still that one -- same kind, same place. A train
 * sent somewhere else meanwhile (a depot for servicing, say) keeps what it
 * carries, and only stops waiting. A train fetched by a tow instead has its
 * carried order cleared in the depot and reads the list afresh, which comes
 * to the same thing (HandleRescueEngineInDepot()).
 *
 * @param v the train, front of its consist
 */
void RestoreCoupleErrandAfterBreakdown(Train *v)
{
	v = v->First();
	const Order *real = v->GetOrder(v->cur_real_order_index);
	if (real != nullptr && v->current_order.GetType() == real->GetType() &&
			(real->IsType(OT_GOTO_STATION) || real->IsType(OT_GOTO_DEPOT)) &&
			v->current_order.GetDestination() == real->GetDestination()) {
		v->current_order.SetGoToCouple(real->ShouldGoToCouple());
		v->current_order.SetWaitForCouple(real->ShouldWaitForCouple());
		if (_show_train_orientation && real->ShouldGoToCouple()) {
			IConsolePrint(CC_INFO, "Vlak {}: porucha spravena - znovu jede pripojit (rozkaz c.{})", v->unitnumber, v->cur_real_order_index);
		}
	} else {
		v->current_order.SetWaitForCouple(false);
	}
}

/**
 * Let go of a call-out, from either end.
 *
 * An errand is written down twice -- the engine says what it is going for and
 * the casualty says who is coming -- so ending it means rubbing out both.
 * Leaving half of it behind leaves an engine that is no longer coming for
 * anything still recognised as coming for it: it would go on being excused from
 * crashing into that train, and would still couple to it if it happened to
 * touch it. And the casualty would go on being spoken for by an engine that has
 * been given something else to do, so nobody else would be sent.
 *
 * One place does it, because there is more than one way to end an errand: the
 * player stands the engine down, or writes it orders, and both mean the same
 * thing here.
 *
 * @param tow the rescue engine, front of its consist
 */
void EndRescueErrand(Train *tow)
{
	Train *casualty = Train::GetIfValid(tow->rescue_target);
	if (casualty != nullptr && casualty->couple_claim == tow->index) casualty->couple_claim = VehicleID::Invalid();

	tow->rescue_target = VehicleID::Invalid();
	tow->couple_target = VehicleID::Invalid();

	/* And whatever was holding the errand up is no longer holding anything, so
	 * it stops being said. Left set, an engine back on call in its shed would
	 * go on telling the player it has a casualty it cannot put down. */
	tow->rescue_hold = RescueHold::None;
}

/**
 * Station a train in the depot it is standing in as a rescue engine, or stand
 * it back down again.
 *
 * A rescue engine is not doing a job, it is on call: it waits in its depot
 * until something breaks down or crashes, goes and fetches it, and comes back
 * here. That is a standing arrangement rather than an order, which is why it
 * is set once from the vehicle window and stays set, and why a train that has
 * orders of its own cannot be one -- it would have two contradictory ideas of
 * where it ought to be. See FEATURE_DESIGN_COUPLING_TOW.md.
 *
 * @param flags type of operation
 * @param veh_id the train to station (or stand down)
 * @param rescue whether it is to be a rescue engine
 * @return the cost of this operation or an error
 */
/**
 * Ask for a rake of wagons standing out on the line to be taken to a depot by
 * a rescue engine, or take the call back.
 *
 * The player's way of cleaning up: a rake left by a decouple that went wrong
 * -- with engines riding inside it as wagons, even -- is a rake all the same,
 * and it stands there until somebody comes for it. This writes a call on it,
 * the same rescue deadline a breakdown writes on an engine, and from then on
 * the rescue engine on call sees it as a case: it fetches it with the
 * ordinary coupling (the rake already waits to be coupled) and puts it down
 * in the depot as a stored rake. See HandleRescueEngineInDepot().
 *
 * @param flags   type of operation
 * @param veh_id  head of the rake
 * @param request true to call a tow, false to take the call back
 * @return the cost of this operation or an error
 */
CommandCost CmdRequestWagonTow(DoCommandFlags flags, VehicleID veh_id, bool request, bool sell)
{
	Train *v = Train::GetIfValid(veh_id);
	if (v == nullptr || v->First() != v || !v->IsFreeWagon()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	if (v->IsInDepot()) return CMD_ERROR;

	/* Selling is a call with a sale on the end of it, never a call taken back,
	 * and never made twice: once they are sold the engine is already coming
	 * and there is nothing left to decide. */
	if (sell && (!request || v->IsSoldForScrap())) return CMD_ERROR;

	if (!request) {
		/* Once an engine is on its way the call stands, as with a breakdown:
		 * a tow that has been sent is not called back from here. */
		const Train *tow = Train::GetIfValid(v->couple_claim);
		if (tow != nullptr && tow->First()->vehicle_flags.Test(VehicleFlag::RescueEngine) &&
				tow->First()->rescue_target == v->index) {
			return CommandCost(STR_ERROR_TOW_ALREADY_COMING);
		}
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		v->rescue_deadline = request ? TimerGameEconomy::date + RescueDeadlineDays() : TimerGameEconomy::Date{};
		v->flags.Reset(VehicleRailFlag::RescueGivenUp);
		/* Whatever it was doing, from now on it is a rake waiting to be
		 * fetched -- which is what lets the tow couple to it at all. */
		if (request) v->current_order.SetWaitForCouple(true);
		/* And the one thing that tells the tow what to do with them at the far
		 * end: put them away in the shed, or sell them there. The same flag a
		 * decouple order sets when it is told to sell what it drops, read in
		 * the same place (HandleRescueEngineInDepot()), so the icon and the
		 * order cannot end up meaning two different things. */
		if (sell) v->vehicle_flags.Set(VehicleFlag::SoldForScrap);
		InvalidateWindowData(WindowClass::VehicleView, v->index);
	}
	return CommandCost();
}

/**
 * How long the papers leave a company alone after writing that it sold a train
 * for scrap: two months, the player's figure.
 *
 * One line per sale would mean thirty lines from a player who is tidying up,
 * and a newspaper that says the same thing thirty times is a newspaper nobody
 * reads. It is counted per company, so one player's clear-out never uses up
 * another's line.
 */
static const int SCRAP_NEWS_QUIET_DAYS = 62;

/**
 * How many ticks in a row a rescue engine stands against its case being refused
 * the coupling before it gives the case up.
 *
 * Long, because most refusals come right: the ends are not lined up yet and the
 * engine is still straightening the casualty out, which takes a while on a
 * junction. What this is for is the refusal that never comes right -- a
 * casualty that would make the joined train longer than the game allows is
 * refused on the first tick and on every tick for ever after.
 */
static const uint16_t COUPLE_REFUSALS_BEFORE_GIVING_UP = 600;

/**
 * Put a train sold for scrap in the papers, if the papers will have it.
 *
 * Two rules, and both are the player's. The papers leave a company alone for
 * two months after writing about it, so that tidying up a railway does not
 * fill them; and the seller is not shown his own news when there is anybody
 * else to read it, because he knows perfectly well what he did -- he pressed
 * the button and answered the question. What the paper is for is the others.
 * On his own he is the only reader there is, so he gets it.
 *
 * The date is company state and is written on every client alike; only whether
 * the paper is put in front of this one player is decided here, and a news
 * item is neither saved nor part of what the clients agree on, so the two
 * cannot drift apart.
 *
 * @param v the sold train, front of its consist
 */
static void ReportTrainSoldForScrap(Owner owner, TileIndex tile, Money paid)
{
	Company *c = Company::GetIfValid(owner);
	if (c == nullptr) return;
	if (TimerGameEconomy::date - c->last_scrap_news < SCRAP_NEWS_QUIET_DAYS) return;
	c->last_scrap_news = TimerGameEconomy::date;

	if (_networking && owner == _local_company) return;
	/* The figure is the one that was actually paid, not a round number put
	 * there for the joke: a newspaper that prints a price nobody got is a
	 * newspaper telling a lie, and the player would rather it did not. Which
	 * is why this is said at the sale and not when the tow sets off -- before
	 * the sale there is no figure to print. */
	AddTileNewsItem(GetEncodedString(STR_NEWS_TRAIN_SOLD_FOR_SCRAP, owner, paid), NewsType::General, tile);
}

/**
 * Sell a train to the scrapyard where it stands.
 *
 * The player's way of getting rid of a train that is nowhere near a depot and
 * is not worth driving to one. The money is paid at once and the papers write
 * it up, and from that moment the train is not the player's to drive any more:
 * it stands where it stood, waiting for a rescue engine, exactly as a breakdown
 * waits. The engine that comes for it takes it to a depot and the depot breaks
 * it up -- the same road a wreck travels (see HandleRescueEngineInDepot()), and
 * deliberately so: one mechanism does both, and the two never meet, because a
 * train that is already broken down or already a wreck cannot be sold at all.
 *
 * Standing in a depot there is nobody to wait for. The breaking-up is what the
 * shed is for, so it happens on the spot.
 *
 * @param flags type of operation
 * @param veh_id the train to sell
 * @return the scrap price, paid to the player, or an error
 */
/**
 * Set one of a train driver's own settings -- the driver window
 * (ShowTrainDriverWindow(), a click on the train's name in its window).
 * @param veh_id the train, the head of its consist
 * @param field  which setting (TrainDriverField)
 * @param value  the value; 0 means "as the game setting says"
 */
CommandCost CmdSetTrainDriver(DoCommandFlags flags, VehicleID veh_id, TrainDriverField field, uint8_t value)
{
	Train *v = Train::GetIfValid(veh_id);
	if (v == nullptr || !v->IsFrontEngine()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	uint8_t most;
	switch (field) {
		case TDF_SIGHT:      most = 5; break;
		case TDF_SIGNALS:    most = 3; break;
		case TDF_STOP_BRAKE: most = 2; break;
		case TDF_MEMORY:     most = 6; break;
		default:
			if (field < TDF_BAND || field >= TDF_END) return CMD_ERROR;
			most = 60;
			break;
	}
	if (value > most) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		switch (field) {
			case TDF_SIGHT:      v->driver_sight = value; break;
			case TDF_SIGNALS:    v->driver_signals = value; break;
			case TDF_STOP_BRAKE: v->driver_stop_brake = value; break;
			case TDF_MEMORY:     v->driver_memory = value; break;
			default:             v->driver_drop[field - TDF_BAND] = value; break;
		}
		InvalidateWindowData(WindowClass::TrainDriver, v->index);
		SetWindowDirty(WindowClass::VehicleView, v->index);
	}
	return CommandCost();
}

/**
 * Give a train's driver a name, or take it away (empty text): the first row
 * of the driver window. The train's window shows it after the train's name.
 * @param flags type of operation
 * @param veh_id the train, the head of its consist
 * @param text the name, as long as a vehicle's name may be
 * @return the cost of this operation or an error
 */
CommandCost CmdSetTrainDriverName(DoCommandFlags flags, VehicleID veh_id, const std::string &text)
{
	Train *v = Train::GetIfValid(veh_id);
	if (v == nullptr || !v->IsFrontEngine()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	if (Utf8StringLength(text) >= MAX_LENGTH_VEHICLE_NAME_CHARS) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		v->driver_name = text;
		InvalidateWindowData(WindowClass::TrainDriver, v->index);
		SetWindowDirty(WindowClass::VehicleView, v->index);
	}
	return CommandCost();
}

/**
 * Why this train cannot be sold to the scrapyard, if it cannot.
 *
 * One place decides, and both the command and the button in the orders window
 * ask it -- the button so that it can grey itself out, the command so that the
 * sale is refused whoever asks for it. Written as one function for the reason
 * every such pair is: a window carrying its own copy of the conditions can say
 * one thing while the game does another.
 *
 * @param v the train, front of its consist
 * @return the refusal to show, or STR_NULL when it may be sold
 */
StringID SellTrainForScrapRefusal(const Train *v)
{
	if (v == nullptr || !v->IsFrontEngine()) return STR_ERROR_CAN_T_SELL_TRAIN;

	/* Sold once. Selling a sold train would pay for it twice and start a second
	 * wait on top of the first. */
	if (v->IsSoldForScrap()) return STR_ERROR_TRAIN_ALREADY_SOLD;

	/* Nobody buys a breakdown and nobody buys a wreck -- the player's rule. It
	 * is also what keeps the two uses of the rescue engine apart: a broken-down
	 * train is already waiting for one, and a train that could be sold on top of
	 * that would be waiting for the same engine twice over, with two different
	 * ideas of what should happen when it arrives. */
	if (v->vehstatus.Test(VehState::Crashed) || v->IsWrecked()) return STR_ERROR_SCRAPYARD_REFUSES_WRECK;
	if (v->breakdown_ctr == 1) return STR_ERROR_SCRAPYARD_REFUSES_BREAKDOWN;

	/* An engine on call is an arrangement, not a train doing a job, and one out
	 * fetching somebody is in the middle of one. Neither is something to sell
	 * out from under itself. */
	if (v->vehicle_flags.Test(VehicleFlag::RescueEngine)) return STR_ERROR_RESCUE_ENGINE_IS_TOWING;

	/* Somebody is already coming for it, which can only be an engine collecting
	 * wagons it is part of or a tow fetching a case. Either way it is spoken
	 * for and the sale would leave that errand pointing at a train that is
	 * about to be somebody else's business. */
	if (v->couple_claim != VehicleID::Invalid()) return STR_ERROR_SCRAPYARD_REFUSES_CLAIMED;

	return STR_NULL;
}

/* Selling a chain is one thing wherever it is done -- the ordinary sale for
 * the ordinary price -- so both the sale in a shed and the one the tow ends
 * with go through the same function. Declared here, defined further down with
 * the rest of the decoupling. */
static bool SellDroppedRake(Train *rake, Money *paid = nullptr);

CommandCost CmdSellTrainForScrap(DoCommandFlags flags, VehicleID veh_id)
{
	Train *v = Train::GetIfValid(veh_id);
	if (v == nullptr || !v->IsFrontEngine()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	StringID refusal = SellTrainForScrapRefusal(v);
	if (refusal != STR_NULL) return CommandCost(refusal);

	if (flags.Test(DoCommandFlag::Execute)) {
		if (IsWholeTrainInsideDepot(v)) {
			/* In a shed already: nobody has to come for it -- so this is the
			 * only moment the papers will ever have, and they get it now.
			 * Everywhere else they wait for the tow (see
			 * TryDispatchRescueEngine()), because what is worth looking at is
			 * the train standing there with an engine on its way to it. */
			if (_show_train_orientation) {
				IConsolePrint(CC_INFO, "Vlak {}: prodan a rovnou prodan v depu ({},{})", v->unitnumber, TileX(v->tile), TileY(v->tile));
			}
			TileIndex depot = v->tile;
			/* Sold, not broken up: the ordinary sale, for the ordinary price --
			 * what the player would get for selling it here himself, which is
			 * what he is doing. The papers come after it, because what they
			 * print is what it fetched. */
			/* Taken before the sale: selling deletes the train, and the news
			 * is about a train that is no longer there to be asked. */
			Owner owner = v->owner;
			Money paid = 0;
			if (SellDroppedRake(v, &paid)) ReportTrainSoldForScrap(owner, depot, paid);
			InvalidateWindowData(WindowClass::VehicleDepot, depot);
			SetWindowClassesDirty(WindowClass::TrainList);
			return CommandCost();
		}

		v->vehicle_flags.Set(VehicleFlag::SoldForScrap);

		/* It stops where it is, the same three lines a crash uses. */
		v->vehstatus.Set(VehState::Stopped);
		v->cur_speed = 0;
		v->subspeed = 0;

		/* And it gives back the road it had booked ahead of itself, keeping only
		 * the ground under its own wheels. It is never going to drive that road,
		 * and the engine coming for it may well have to come in over it -- the
		 * same reasoning as a breakdown's, see TrainAwaitsRescue(). */
		FreeTrainTrackReservation(v);
		v->ReserveTrackUnderConsist();

		/* From here it is a case like any other: it says it is waiting to be
		 * coupled, and an engine on call reads that and comes. The call stands
		 * until it is answered -- there is no deadline on it, because a deadline
		 * is there to let a breakdown mend itself in the end, and nothing mends
		 * a sold train back into an unsold one. */
		v->rescue_deadline = TimerGameEconomy::date + RescueDeadlineDays();
		v->flags.Reset(VehicleRailFlag::RescueGivenUp);
		v->current_order.SetWaitForCouple(true);
		v->current_order.SetGoToCouple(false);

		if (_show_train_orientation) {
			IConsolePrint(CC_INFO, "Vlak {}: PRODAN do srotu na ({},{}), ceka na odtah", v->unitnumber, TileX(v->tile), TileY(v->tile));
		}

		InvalidateWindowData(WindowClass::VehicleView, v->index);
		InvalidateWindowData(WindowClass::VehicleOrders, v->index);
		SetWindowDirty(WindowClass::VehicleDetails, v->index);
		SetWindowClassesDirty(WindowClass::TrainList);
	}

	/* Nothing is paid here. The train is sold where a train is sold -- in a
	 * shed, once the tow has brought it in -- and the money comes then, for
	 * what it is worth by then. The player's own rule, and his own answer to
	 * what happens when the tow gives the case up and the train disappears:
	 * "when it disappears he gets nothing". What was never sold is never paid
	 * for. See HandleRescueEngineInDepot(). */
	return CommandCost();
}

CommandCost CmdSetRescueEngine(DoCommandFlags flags, VehicleID veh_id, bool rescue)
{
	Train *v = Train::GetIfValid(veh_id);
	if (v == nullptr || !v->IsFrontEngine()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	if (!rescue) {
		/* One that has a casualty coupled on behind it has to see the job
		 * through. Letting go of it here would leave the casualty merged into
		 * this train with nothing left that knows to put it down again -- and
		 * the train it used to be would never come back. It can be stood down
		 * on the way out, before it has picked anything up, and it can be stood
		 * down once it has handed its load over. */
		const Train *in_tow = Train::GetIfValid(v->rescue_target);
		if (in_tow != nullptr && in_tow != v && in_tow->First() == v) {
			return CommandCost(STR_ERROR_RESCUE_ENGINE_IS_TOWING);
		}
	}

	if (rescue) {
		/* Standing one down is otherwise always allowed, whatever state it is
		 * in -- otherwise a train could get stuck being a rescue engine. Only
		 * taking the job on has conditions. */
		if (!v->IsInDepot() || !v->vehstatus.Test(VehState::Stopped)) return CommandCost(STR_ERROR_RESCUE_ENGINE_NOT_IN_DEPOT);
		if (v->GetNumOrders() != 0) return CommandCost(STR_ERROR_RESCUE_ENGINE_HAS_ORDERS);
		/* It has to leave at a moment's notice and bring something back, so it
		 * cannot already be pulling something: wagons rule it out exactly as
		 * orders do. */
		if (v->GetNextUnit() != nullptr) return CommandCost(STR_ERROR_RESCUE_ENGINE_HAS_WAGONS);
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		v->vehicle_flags.Set(VehicleFlag::RescueEngine, rescue);
		/* Where it lives, and so where it comes back to. Taking it from
		 * where the train is standing rather than from an order means a
		 * player moves a rescue engine simply by driving it to another
		 * depot and stationing it there. */
		v->rescue_home_depot = rescue ? v->tile : INVALID_TILE;
		/* Standing one down in the middle of a call-out lets go of the errand.
		 * One that is already towing cannot get here at all -- see above. */
		EndRescueErrand(v);

		/* The vehicle window works out which of its buttons are lowered in
		 * UpdateButtons(), which only runs on an invalidate. Merely marking
		 * the window dirty repaints it exactly as it was, so the button would
		 * spring back up and pressing it would look like it did nothing. */
		InvalidateWindowData(WindowClass::VehicleView, v->index);
		SetWindowDirty(WindowClass::VehicleDepot, v->tile);
		SetWindowClassesDirty(WindowClass::TrainList);
	}

	return CommandCost();
}

/**
 * Is @p tile a rail station tile belonging to station @p station?
 */
static bool IsRailStationTileOfStation(TileIndex tile, StationID station)
{
	return IsRailStationTile(tile) && GetStationIndex(tile) == station;
}

/**
 * Is any part of @p consist standing on a platform of station @p station?
 * Being merely near it does not count; the vehicle has to be on the station's
 * own tiles.
 */
bool IsConsistStandingAtStation(const Train *consist, StationID station)
{
	for (const Train *u = consist; u != nullptr; u = u->Next()) {
		if (IsRailStationTileOfStation(u->tile, station)) return true;
	}
	return false;
}

/**
 * Send an idle rescue engine out to the nearest train that is waiting to be
 * fetched.
 *
 * Called from the engine's own tick while it stands on call in its depot, so
 * the work of looking scales with the number of rescue engines a player has
 * set up -- which is a handful -- rather than with the number of things that
 * could go wrong.
 *
 * It is given no orders. A casualty is a place on the map and not a station,
 * and an order names a station; what it is given instead is the tile, and
 * being on a call is what keeps that tile from being wiped by the order code
 * (see ProcessOrders). Two engines are never sent to the same casualty.
 *
 * @param tow the rescue engine, front of its consist
 */
static void TryDispatchRescueEngine(Train *tow)
{
	if (tow->rescue_target != VehicleID::Invalid()) return;
	if (!tow->IsInDepot()) return;
	/* Looking means reading every train in the game twice over, and a train
	 * that has just broken down is in no hurry. Once every few seconds is
	 * often enough, and the counter is the train's own, so every client works
	 * it out on the same tick. */
	if ((tow->tick_counter & 0x3F) != 0) return;

	/* Every way out of here writes down which one it was, and the vehicle window
	 * reads it back. An engine on call that never leaves is otherwise a closed
	 * box: five conditions have to hold and not one of them says a word, so
	 * "it just sits there" is all anyone can report. The place that decides is
	 * the place that says so, rather than a second copy of the same conditions
	 * written somewhere else to explain the first. */
	auto hold = [&](RescueHold reason) { tow->rescue_hold = reason; };

	/* Brake off is what puts one on call; a rescue engine standing with its
	 * brake on is parked, not waiting. */
	if (tow->vehstatus.Test(VehState::Stopped)) return hold(RescueHold::Braked);
	/* Orders it was given, not visits the game wrote down for it: a rescue
	 * engine used to be stopped by every platform on its road and came home
	 * with a list of implicit orders, and that list kept it in the shed for
	 * good. It stops nowhere on the way now (Order::ShouldStopAtStation), and
	 * a list holding nothing but such visits is thrown away here. */
	if (tow->GetNumManualOrders() != 0) return hold(RescueHold::HasOrders);
	if (tow->GetNumOrders() != 0) {
		if (_show_train_orientation) {
			IConsolePrint(CC_INFO, "Vlak {}: odtah - mazu {} zapsanych prujezdu, nejsou to rozkazy", tow->unitnumber, tow->GetNumOrders());
		}
		DeleteVehicleOrders(tow);
		InvalidateWindowData(WindowClass::VehicleOrders, tow->index);
	}

	Train *nearest = nullptr;
	uint nearest_distance = UINT_MAX;
	Train *skipped = nullptr;
	bool saw_trouble = false;
	bool saw_casualty = false;
	for (Train *casualty : Train::Iterate()) {
		/* Anything wrong anywhere, whoever it belongs to and wherever it is.
		 * Told apart from "waiting to be fetched" so that an engine which never
		 * leaves says which of the two it is looking at, rather than the same
		 * "nothing to do" for both. */
		if (casualty->IsFrontEngine() && (casualty->breakdown_ctr == 1 || casualty->IsWrecked() || casualty->IsSoldForScrap())) saw_trouble = true;

		/* Its own company's -- or a foreign one this company called it for (rail_sharing.h), and that one only so. */
		if (casualty->foreign_tow_by != INVALID_OWNER ? casualty->foreign_tow_by != tow->owner : casualty->owner != tow->owner) continue;
		if (!IsWaitingToBeRescued(casualty)) continue;
		saw_casualty = true;

		/* Somebody else's call-out. */
		bool taken = false;
		for (const Train *other : Train::Iterate()) {
			if (other->rescue_target == casualty->index) {
				taken = true;
				break;
			}
		}
		if (taken) continue;

		/* The one it gave up on for want of a road: only if nobody else. */
		if (casualty->index == tow->rescue_skip) {
			skipped = casualty;
			continue;
		}

		uint distance = DistanceManhattan(tow->tile, casualty->tile);
		if (distance < nearest_distance) {
			nearest = casualty;
			nearest_distance = distance;
		}
	}

	if (nearest == nullptr && skipped != nullptr) {
		/* Falling back on the one it gave up on: its distance has to be worked
		 * out here, because the loop above passed it over without measuring it.
		 * Left at "infinity" every other engine would count as nearer and this
		 * one would defer to all of them for ever. */
		nearest = skipped;
		nearest_distance = DistanceManhattan(tow->tile, skipped->tile);
	}
	if (nearest == nullptr) {
		if (saw_casualty) return hold(RescueHold::AllTaken);
		return hold(saw_trouble ? RescueHold::NotEligible : RescueHold::NobodyWaiting);
	}

	/* Is somebody nearer to it? Each engine used to ask only which casualty was
	 * nearest to itself and then take it, and whose turn came first decided who
	 * went -- the engines never compared themselves with each other. So an
	 * engine at the far end of the map took a breakdown that another one was
	 * standing a few tiles from, which is what the player found.
	 *
	 * Only genuinely free engines count here. One that is braked, has orders of
	 * its own, or is already out on a call is not going to come, and deferring
	 * to it would leave the casualty with nobody. Ties go to the lower vehicle
	 * id, so of two engines the same distance away exactly one holds back and
	 * the other goes.
	 *
	 * Nothing is reserved by this: the nearer engine takes the case on its own
	 * next look, within a few dozen ticks. If it stops being free in the
	 * meantime, this one stops deferring and goes. */
	for (const Train *other : Train::Iterate()) {
		if (other == tow) continue;
		if (other->First() != other || !other->IsFrontEngine()) continue;
		if (other->owner != tow->owner) continue;
		if (!other->vehicle_flags.Test(VehicleFlag::RescueEngine)) continue;
		if (other->rescue_target != VehicleID::Invalid()) continue; // already out
		if (!other->IsInDepot()) continue;
		if (other->vehstatus.Test(VehState::Stopped)) continue;
		if (other->GetNumManualOrders() != 0) continue;
		if (other->rescue_skip == nearest->index) continue; // it gave this one up

		uint other_distance = DistanceManhattan(other->tile, nearest->tile);
		/* Standing on the casualty's own tile is not "nearer", it is behind it:
		 * that is the shed whose door the casualty is blocking, and the engine
		 * inside is the one that cannot get out past it. Measured on the rig:
		 * deferring to it turned a scene that did eleven couplings into one
		 * that did none. */
		if (other_distance == 0) continue;
		if (other_distance > nearest_distance) continue;
		if (other_distance == nearest_distance && other->index > tow->index) continue;

		if (_show_train_orientation) {
			SayOnChange(tow, fmt::format("Vlak {}: odtah - pro {} jede odtahovka {}, stoji bliz ({} proti {})",
					tow->unitnumber, nearest->index.base(), other->unitnumber, other_distance, nearest_distance));
		}
		return hold(RescueHold::CloserOne);
	}

	tow->rescue_hold = RescueHold::None;
	tow->rescue_nopath_tries = 0;
	if (_show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: odtah - vyjizdim pro {} ({}) na ({},{}) (tik {})", tow->unitnumber, nearest->index.base(),
				nearest->IsFreeWagon() ? "vagonky" : (nearest->IsSoldForScrap() ? "prodany vlak" : "poruchu"), TileX(nearest->tile), TileY(nearest->tile), TimerGameTick::counter);
	}
	/* Going for somebody else clears the way for another try at the one
	 * given up on; going for that one is the try. */
	tow->rescue_skip = VehicleID::Invalid();

	tow->rescue_target = nearest->index;
	/* Spoken for, in the same words every other coupling uses: the casualty
	 * says which engine is coming and the engine says what it is going for. */
	tow->couple_target = nearest->index;
	nearest->couple_claim = tow->index;

	/* A wreck the player made with a late stop: the papers write it up a
	 * second time as the tow sets out for it (NoteFailedToBrakeCrash()). */
	if (nearest->stop_crash_news) {
		nearest->stop_crash_news = false;
		if (_show_train_orientation) IConsolePrint(CC_WARNING, "Vlak {}: noviny - odtahovka {} vyjizdi k vraku", nearest->unitnumber, tow->unitnumber);
		AddTileNewsItem(GetEncodedString(STR_NEWS_TRAIN_STOP_CRASH_TOW), NewsType::Accident, nearest->tile);
	}

	/* The papers used to be written here, the moment an engine was sent. They
	 * are not any more: what they print is the price the train fetched, and
	 * before the sale there is no such price -- an estimate would be a figure
	 * nobody ever got, which is the one thing the player did not want in
	 * them. So they wait for the shed, where the sale actually happens. See
	 * HandleRescueEngineInDepot(). */

	/* Where to go for it: a case half inside a shed is reached at the end
	 * that stands outside, the shed itself being no place for a road. */
	TileIndex target_tile = nearest->tile;
	for (const Train *u = nearest; u != nullptr; u = u->Next()) {
		if (u->track != Track::Depot) { target_tile = u->tile; break; }
	}
	tow->SetDestTile(target_tile);
	StationID rake_station = nearest->IsFreeWagon() && RakeLiesOnPlatform(nearest) ? StationUnderChain(nearest) : StationID::Invalid();
	if (rake_station != StationID::Invalid()) {
		/* Wagons standing at a platform -- the whole of them, see
		 * RakeLiesOnPlatform(): the tow goes for them the way any
		 * collector goes for a rake, on a station order to couple. That is
		 * the one search that knows how to find a partner on a platform --
		 * a platform is one step to the path search, and a bare tile as the
		 * destination is walked straight over. Not an order in the list, the
		 * tow has none; the running order only, as a depot run is. */
		tow->current_order.MakeGoToStation(rake_station);
		tow->current_order.SetNonStopType(OrderNonStopFlags{OrderNonStopFlag::NonStop});
		tow->current_order.SetLoadType(OrderLoadType::NoLoad);
		tow->current_order.SetUnloadType(OrderUnloadType::NoUnload);
		tow->current_order.SetGoToCouple(true);
	} else {
		tow->current_order.MakeDummy();
	}
	InvalidateWindowData(WindowClass::VehicleView, tow->index);
	SetWindowDirty(WindowClass::VehicleDepot, tow->tile);
}

/**
 * Point a rescue engine home once its errand is over -- or, if it has no home
 * to go to, or is standing in it, leave it on call where it is. Named
 * explicitly rather than asking for the nearest depot: it lives in one
 * particular depot, that is where the player put it.
 *
 * Without the halt: a halted depot order pulls the brake on arrival, and the
 * brake is the player's -- pulled, the engine reads as parked and takes no
 * more calls. In the shed the on-call block holds it by itself.
 *
 * @param tow the rescue engine, front of its consist
 */
static void SendTowHome(Train *tow)
{
	if (tow->tile != tow->rescue_home_depot && IsRailDepotTile(tow->rescue_home_depot)) {
		tow->current_order.MakeGoToDepot(GetDepotIndex(tow->rescue_home_depot), OrderDepotTypeFlags{},
				OrderNonStopFlags{}, OrderDepotActionFlags{});
		tow->SetDestTile(tow->rescue_home_depot);
	} else {
		tow->current_order.MakeDummy();
		tow->SetDestTile(INVALID_TILE);
	}
	tow->vehstatus.Reset(VehState::Stopped);
}

/**
 * Deal with a rescue engine standing in a depot with a call-out on it.
 *
 * Two things bring one here. It has towed a casualty in, in which case the
 * casualty is put down: repaired and sent on its way again where it left off,
 * or, if it was a wreck, scrapped -- a depot is where a wreck stops being
 * something the line has to work around. Or it has simply got itself home
 * afterwards, in which case it goes back on call.
 *
 * There is a third thing that looks exactly like the first two from here and
 * is the opposite of both: an engine that has only just been given the job and
 * has not left yet. A call-out is handed out while the engine stands in its
 * depot, so on the very next tick it is a rescue engine, in a depot, with a
 * rescue target -- word for word the state of one that has come home. Without
 * telling the two apart, every call-out was read as a finished errand and
 * rubbed out the tick after it was written, so no engine ever left, and the
 * window went on saying "on call" because that is what it truthfully was again
 * a tick later. What separates them is whether the casualty is actually
 * coupled on behind: a finished errand has it in hand, a fresh one has it
 * still out on the line.
 *
 * @param tow the train standing in the depot, front of its consist
 * @return whether the errand was dealt with here; false means the engine has
 *         somewhere to go and must be left alone to go there
 */
/**
 * Put a rescue engine standing in a depot back the way it was built: list
 * head leading, nose the way the depot faces, nothing flipped.
 *
 * A tow comes back from every job the way the job left it -- turned round on
 * a dead end, led by its tail, its nose written the other way after a
 * coupling -- and the next call would start from that. The player's rule:
 * after every tow, once the case is put down, it is straightened out before
 * it waits for the next one. Inside a depot nothing moves, so this is
 * bookkeeping only, and the way out of the shed is the way the shed faces.
 *
 * Once per homecoming, never while it stands there: it used to run every
 * tick a tow spent on call at home, and that took the player's own reverse
 * button back off him -- the tow turned round and was put straight again
 * before the next tick, so a tow could not be sent out tail first on
 * purpose, which an engine that is not a tow can be. Called where the job is
 * put down (HandleRescueEngineInDepot()) and where the tow drives back in
 * through its own door (VehicleEnterDepot()); what the player does with it
 * after that is his.
 *
 * @param tow the rescue engine, standing in a depot
 */
void StraightenTowInDepot(Train *tow)
{
	if (!tow->IsInDepot()) return;
	Direction dir = DiagDirToDir(GetRailDepotDirection(tow->tile));
	bool changed = tow->vehicle_flags.Test(VehicleFlag::DrivingBackwards);
	tow->vehicle_flags.Reset(VehicleFlag::DrivingBackwards);
	for (Train *u = tow; u != nullptr; u = u->Next()) {
		if (u->direction != dir || u->flags.Test(VehicleRailFlag::Flipped)) changed = true;
		u->direction = dir;
		u->flags.Reset(VehicleRailFlag::Flipped);
	}
	if (!changed) return;
	tow->ConsistChanged(CCF_ARRANGE);
	if (_show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: odtahovka narovnana v depu ({},{}) - smer i hlava do normalu", tow->unitnumber, TileX(tow->tile), TileY(tow->tile));
	}
}

/**
 * Take the engines out of a rake put down in a shed, so that each stands as a
 * parked train of its own and the wagons as stored rakes.
 *
 * A rake with an engine riding inside it is a decouple gone wrong, and the
 * player calls a tow for it to clear it away; brought in, it stood in the shed
 * as it was, engine and all, for him to take apart by hand. It is taken apart
 * here instead, at the only cut that is certainly right: an engine is a train
 * and a wagon is a wagon. Which wagons were the engine's own is not to be
 * read off the rake with any confidence -- the marks a coupling leaves
 * (VehicleRailFlag::CoupledHere) sat on the engine and on a wagon behind it
 * in the player's save -- so nothing is guessed, and the player puts together
 * what he wants in the shed window.
 *
 * Every piece is parked. The player's rule for what the tow brings in on a
 * call written by hand: nothing of it drives off.
 *
 * @param chain head of the rake, standing in a shed
 */
static void SplitStoredRakeAtEngines(Train *chain)
{
	if (!ChainHasEngine(chain)) return;
	std::vector<Train *> heads;
	/* Cut behind the head's unit if the head is an engine, and in front of
	 * every engine after it; each cut leaves the rest as a chain of its own,
	 * cut in turn. */
	Train *piece = chain;
	while (piece != nullptr) {
		heads.push_back(piece);
		Train *cut = nullptr;
		if (piece->IsEngine()) {
			cut = piece->GetNextUnit();
		} else {
			for (Train *u = piece->GetNextUnit(); u != nullptr; u = u->GetNextUnit()) {
				if (u->IsEngine()) { cut = u; break; }
			}
		}
		if (cut == nullptr) break;
		if (TryConsistSplice(DoCommandFlag::Execute, cut, nullptr, true).Failed()) break;
		piece = cut->First();
	}
	for (Train *h : heads) {
		if (h->First() != h) continue;
		h->current_order.Free();
		h->SetDestTile(INVALID_TILE);
		h->vehstatus.Set(VehState::Stopped);
		h->cur_speed = 0;
		h->subspeed = 0;
		h->ConsistChanged(CCF_ARRANGE);
		InvalidateWindowData(WindowClass::VehicleView, h->index);
		if (_show_train_orientation) {
			IConsolePrint(CC_INFO, "  z odlozene rady: {} {} ({} clanku) stoji zabrzdeny v depu", h->IsFrontEngine() ? "vlak" : "rada",
					h->IsFrontEngine() ? h->unitnumber : 0, CountVehiclesInChain(h));
		}
	}
	SetWindowDirty(WindowClass::VehicleDepot, chain->tile);
}

/**
 * Put a train that has just been taken off a rescue engine in a depot back
 * the way round it was when the engine coupled to it.
 *
 * The player's rule: a casualty carries on with its orders the way it was
 * going -- forwards or backwards, and led by the engine that led it. Being
 * towed rewrote all of that (see CmdCoupleTrains(), where the old state is
 * written down), and the shed is where it is put right again: inside a shed
 * nothing moves, so this is bookkeeping only, the same as
 * StraightenTowInDepot() does for the tow itself.
 *
 * Three things are restored. The list is turned round if the engine that
 * headed the train is now at its tail -- a train picked up by its rear engine
 * comes apart led by that one, and would set off as a different train. Every
 * vehicle's Flipped flag goes back to what it was; being coupled nose to nose
 * with the tow had flipped the lot, which is what drew them facing the back
 * wall. And whether the train was driving backwards is read back onto its
 * head, with each vehicle's facing set the way a train in a shed has it for
 * that: nose to the door when the head leads out, nose to the wall when the
 * tail does.
 *
 * @param casualty head of the chain that was put down, an engine
 * @param called the vehicle the call was written on -- the head it had when
 *               it was picked up
 * @return its head afterwards, which is a different vehicle if the list was
 *         turned round
 */
static Train *RestoreCasualtyOrientation(Train *casualty, Train *called)
{
	if (!casualty->IsInDepot()) return casualty;

	/* The head it had is the head it keeps. */
	if (called != nullptr && called != casualty && called->IsEngine() && called->First() == casualty && called == casualty->Last()) {
		casualty = ReverseConsistOrder(casualty);
		NormaliseSubtypes(casualty);
	}

	bool backwards = called != nullptr && called->flags.Test(VehicleRailFlag::BackwardsBeforeTow);
	Direction out = DiagDirToDir(GetRailDepotDirection(casualty->tile));
	uint flipped = 0;
	for (Train *u = casualty; u != nullptr; u = u->Next()) {
		u->flags.Set(VehicleRailFlag::Flipped, u->flags.Test(VehicleRailFlag::FlippedBeforeTow));
		u->flags.Reset({VehicleRailFlag::FlippedBeforeTow, VehicleRailFlag::BackwardsBeforeTow});
		if (u->flags.Test(VehicleRailFlag::Flipped)) flipped++;
		u->direction = backwards ? ReverseDir(out) : out;
	}
	casualty->vehicle_flags.Set(VehicleFlag::DrivingBackwards, backwards);
	casualty->ConsistChanged(CCF_ARRANGE);

	if (_show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: postaven v depu ({},{}) jak byl - couva {}, v cele {}, otocenych vozidel {}",
				casualty->unitnumber, TileX(casualty->tile), TileY(casualty->tile), backwards ? "ano" : "ne", casualty->index.base(), flipped);
	}
	return casualty;
}

bool HandleRescueEngineInDepot(Train *tow)
{
	if (!tow->IsFrontEngine()) return false;
	if (!tow->vehicle_flags.Test(VehicleFlag::RescueEngine)) return false;

	if (tow->rescue_target == VehicleID::Invalid()) {
		/* Home again with nothing in tow: back on call. Entering a depot always
		 * stops a vehicle, and a stopped rescue engine reads as parked rather
		 * than waiting, so let the brake off again. */
		if (tow->tile == tow->rescue_home_depot) {
			tow->current_order.MakeDummy();
			tow->vehstatus.Reset(VehState::Stopped);
			StraightenTowInDepot(tow);
			InvalidateWindowData(WindowClass::VehicleView, tow->index);
		}
		return true;
	}

	/* Putting a casualty down is the same surgery as decoupling, and asks the
	 * game the same question about who is acting. See TryDecoupleAtStation(). */
	AutoRestoreBackup cur_company(_current_company, tow->owner);

	Train *casualty = Train::GetIfValid(tow->rescue_target);
	bool in_tow = casualty != nullptr && casualty != tow && casualty->First() == tow;
	/* The vehicle the call was written on, kept past the errand's end below. */
	Train *called = casualty;

	/* Still to be fetched, so the job is not over and there is nothing here to
	 * put down. Say so rather than doing anything: the caller has to let the
	 * engine reach the code that lets a train out of a depot. */
	if (!in_tow && casualty != nullptr && IsWaitingToBeRescued(casualty->First())) {
		/* Unless the brake is on. Brake off is what puts an engine on call and
		 * brake on is what parks it -- that is already the rule for being given
		 * a job (see TryDispatchRescueEngine()), and it has to mean the same for
		 * a job already given. Parked, this engine is never going to leave the
		 * shed: the code that lets a train out is a long way past the gate that
		 * stops a stopped one, and so is the giving-up that happens when no road
		 * to the casualty can be found. So it stood here with the case in its
		 * hand for good, while every other engine on call read the case as taken
		 * and stayed at home -- the player's "another one is going, the stopped
		 * one". It lets the case go instead, and the next engine's look picks it
		 * up within a few dozen ticks.
		 *
		 * In a shed only: an engine the player stops out on the line is stopped,
		 * not stood down, and keeps what it was sent for (the player's ruling).
		 * And with nothing in tow, which is the case this branch is. The road it
		 * booked towards the casualty was booked for this errand and goes back
		 * with it; it keeps the ground under itself like anything standing. */
		if (tow->vehstatus.Test(VehState::Stopped)) {
			if (_show_train_orientation) {
				IConsolePrint(CC_INFO, "Vlak {}: odtah - zabrzdena v depu, pousti pripad {} pro ostatni (tik {})",
						tow->unitnumber, tow->rescue_target.base(), TimerGameTick::counter);
			}
			FreeTrainTrackReservation(tow);
			tow->ReserveTrackUnderConsist();
			EndRescueErrand(tow);
			tow->rescue_hold = RescueHold::Braked;
			tow->current_order.MakeDummy();
			tow->SetDestTile(INVALID_TILE);
			InvalidateWindowData(WindowClass::VehicleView, tow->index);
			SetWindowDirty(WindowClass::VehicleDepot, tow->tile);
		}
		return false;
	}

	/* A foreign train in tow (rail_sharing.h) is put down only in the depot it is taken to: a depot on the way is where
	 * the path turns round, not the end of it. */
	if (in_tow && called != nullptr && called->foreign_tow_by == tow->owner && tow->current_order.IsType(OT_GOTO_DEPOT) &&
			tow->current_order.GetDestination().ToDepotID() != GetDepotIndex(tow->tile)) {
		return false;
	}

	EndRescueErrand(tow);

	/* Nothing was ever picked up -- the casualty was sold, or sorted itself out
	 * before this engine got there. Nothing to put down. */
	bool wagons = false;
	bool sold = false;
	if (in_tow) {
		bool wrecked = casualty->IsWrecked();
		/* Asked here, on the vehicle the call was written on, because once the
		 * chain has been split and turned round the head may be a different
		 * vehicle and the flag is only ever on the one that was sold. */
		sold = casualty->IsSoldForScrap();

		/* Split it back off. It is standing in a depot, which is where taking
		 * trains apart is an ordinary thing to do.
		 *
		 * Cut behind the tow's own engine, not at the casualty's head. Picked
		 * up off the end that faced the tow, the casualty lies the other way
		 * round in the joined list, its head last -- and a cut at the head put
		 * down that one vehicle and kept the rest on the tow, which then went
		 * out on its next call dragging them along. A tow is an engine on its
		 * own, so everything behind its own unit is what it fetched. */
		Train *fetched = tow->GetNextUnit();
		if (fetched == nullptr) return true;
		TryConsistSplice(DoCommandFlag::Execute, fetched, nullptr, true);
		casualty = fetched;

		/* And put it back the right way round in the list, for the same reason
		 * it has to be done when a train is decoupled at a platform: it was
		 * picked up off the end facing the engine that came for it, so its own
		 * order in the joined train's list was the reverse of its own, and
		 * being carried never needed that put right.
		 *
		 * Left as it was, the vehicle this function is holding is not the head
		 * of anything and the test below gives up on it -- so the casualty is
		 * left half repaired and half handed over, and the rescue engine is
		 * left holding an errand it has already finished. Which is exactly what
		 * "they swapped roles" looks like from the outside. */
		casualty = MakeEngineLeadTheList(casualty->First());

		/* If for any reason it would not come apart, leave it exactly where it
		 * is rather than acting on a train that is still half of another one.
		 * Scrapping from the middle of a consist, or handing orders to a
		 * vehicle that is not the head of anything, does lasting damage. */
		if (casualty->First() != casualty) return true;

		/* The call was written on the vehicle that headed the rake when it was
		 * made -- a wagon, for a rake; a casualty is called by its engine. That
		 * vehicle need not head the chain now: a rake with engines riding
		 * inside it (a coupling that went wrong, left as it was by the
		 * player's choice) comes to lie engine first once it is turned round,
		 * and reads as a train. It is still what the player called a tow for:
		 * wagons to be put away, not a casualty to be repaired and sent on
		 * its way. */
		bool called_for_wagons = called != nullptr && !called->IsEngine();

		if (called != nullptr && called->foreign_tow_by == tow->owner) {
			/* A foreign train or rake the track owner called this tow for (rail_sharing.h): left in a depot of its
			 * owner, standing; sold in any other, the money to its owner. */
			if (casualty->IsFrontEngine()) casualty = RestoreCasualtyOrientation(casualty, called);
			const bool owners = GetTileOwner(tow->tile) == casualty->owner;
			if (_show_train_orientation) {
				IConsolePrint(CC_INFO, "Vlak {}: odtah ciziho - {} v depu na ({},{})", tow->unitnumber,
						owners ? "nechan v depu majitele" : "prodan, penize majiteli", TileX(tow->tile), TileY(tow->tile));
			}
			called->foreign_tow_by = INVALID_OWNER;
			wagons = !casualty->IsFrontEngine();
			sold = !owners;
			RailSharingPutDownTowed(casualty, tow->tile);
			casualty = nullptr;
		} else if (casualty->IsFreeWagon() || called_for_wagons) {
			/* Wagons fetched on the player's call: they are simply stored here
			 * now, a rake in a shed for the next engine to collect, and the
			 * call is answered. */
			wagons = true;

			/* Unless the call was made to have them sold. A shed is where a
			 * vehicle is sold, and this is the shed they were fetched to, so
			 * the errand ends with the sale rather than with a rake put away.
			 * The price is the ordinary one -- what the player would get for
			 * selling them himself. See TryDecoupleAtStation(). */
			if (sold) {
				if (called != nullptr) called->rescue_deadline = TimerGameEconomy::Date{};
				casualty->rescue_deadline = TimerGameEconomy::Date{};
				casualty->couple_claim = VehicleID::Invalid();
				casualty->current_order.Free();
				casualty->SetDestTile(INVALID_TILE);
				/* Standing still: a sale is refused to anything that is not stopped
				 * in its shed, and being coupled up, dragged here and split off
				 * again does not leave a rake the way it was found. */
				casualty->vehstatus.Set(VehState::Stopped);
				casualty->cur_speed = 0;
				casualty->subspeed = 0;
				casualty->ConsistChanged(CCF_ARRANGE);
				SellDroppedRake(casualty);
				casualty = nullptr;
			} else {
				if (casualty->IsFrontEngine()) casualty = RestoreCasualtyOrientation(casualty, called);
				casualty->rescue_deadline = TimerGameEconomy::Date{};
				casualty->couple_claim = VehicleID::Invalid();
				if (called != nullptr) called->rescue_deadline = TimerGameEconomy::Date{};
				casualty->current_order.Free();
				casualty->SetDestTile(INVALID_TILE);
				if (casualty->IsFrontEngine()) {
					/* An engine at its head makes it a train again. Parked, as a
					 * whole train put down in a shed is (see TryDecoupleAtDepot()):
					 * it keeps whatever orders it had and moves when the player
					 * lets the brake off, not the moment it is put down. */
					casualty->vehstatus.Set(VehState::Stopped);
					casualty->ConsistChanged(CCF_ARRANGE);
				}
				InvalidateWindowData(WindowClass::VehicleView, casualty->index);
				/* Engines riding inside the rake -- the coupling that went wrong
				 * -- are taken out of it here: each stands in the shed as a
				 * parked train of its own, the wagons as stored rakes. The
				 * player's rule for what the tow brings in by hand: nothing of
				 * it drives off. */
				SplitStoredRakeAtEngines(casualty);
			}
		} else if (wrecked || sold) {
			/* A wreck brought into a depot is scrapped there and nothing is due
			 * for it. A train the player sold is a different thing: this shed
			 * is where the sale happens, so it is sold here, for the ordinary
			 * price, and that is the moment the money arrives. */
			if (sold) {
				if (_show_train_orientation) {
					IConsolePrint(CC_INFO, "Vlak {}: odtah - prodany vlak PRODAN v depu ({},{})", casualty->unitnumber, TileX(tow->tile), TileY(tow->tile));
				}
				casualty->rescue_deadline = TimerGameEconomy::Date{};
				casualty->couple_claim = VehicleID::Invalid();
				casualty->current_order.Free();
				casualty->SetDestTile(INVALID_TILE);
				/* Standing still, because a sale is refused to anything that is
				 * not stopped in its shed. It was stopped when it was sold, out
				 * on the line -- but it has been coupled up, dragged here and
				 * split off again since, and it does not come out of that the
				 * way it went in. Without this the sale was refused and the
				 * train simply stood in the shed, sold and unsellable, which is
				 * what the player found. */
				casualty->vehstatus.Set(VehState::Stopped);
				casualty->cur_speed = 0;
				casualty->subspeed = 0;
				casualty->ConsistChanged(CCF_ARRANGE);
				/* Taken before the sale, which deletes the train. */
				Owner owner = casualty->owner;
				TileIndex where = tow->tile;
				Money paid = 0;
				if (SellDroppedRake(casualty, &paid)) {
					ReportTrainSoldForScrap(owner, where, paid);
				}
			} else {
				delete casualty;
			}
			casualty = nullptr;
		} else {
			/* First the way round it was going when it broke down -- the same
			 * end leading, the same engine at its head. Which end led while it
			 * was being pushed or towed was the tow's business and is undone
			 * here; everything below is written on the head that comes out of
			 * it. */
			casualty = RestoreCasualtyOrientation(casualty, called);

			/* Whatever was wrong with it is put right, as a depot puts anything
			 * right, and it carries on from the order it had got to. It has had
			 * its own orders the whole way -- being towed does not take a train's
			 * orders off it, see TryConsistSplice. */
			casualty->breakdown_ctr = 0;
			casualty->raid_broken_until = 0;
			casualty->breakdown_delay = 0;
			casualty->rescue_deadline = TimerGameEconomy::Date{};
			/* Put right means serviced: reliability back up, the next
			 * breakdown as far off as after any depot visit. It came in as
			 * part of the tow, so the shed serviced the tow and not it -- and
			 * it broke down again on the doorstep on the way out. */
			VehicleServiceInDepot(casualty);
			/* Collected and put right, so it is no longer waiting for anybody. */
			casualty->current_order.SetWaitForCouple(false);
			casualty->vehstatus.Reset(VehState::Stopped);

			/* And it takes its orders up again from the beginning of whichever
			 * one it had got to, rather than from the copy it was carrying when
			 * it broke down. That copy is a snapshot of a journey that ended on
			 * the open line half a year ago; a train left holding one has
			 * nothing to do and stands in the depot doing it. Cleared, the
			 * ordinary order machinery reads the list on the next tick. */
			casualty->current_order.Free();
			casualty->SetDestTile(INVALID_TILE);
			casualty->force_proceed = TFP_NONE;
			InvalidateWindowData(WindowClass::VehicleView, casualty->index);

			/* It has arrived at a depot, the same as if it had driven in, and
			 * a train that drives in is offered for replacement. It could not
			 * be offered while it was part of the tow -- autoreplace keeps
			 * away from a train carrying another, see CarriesAnotherTrain() --
			 * so it is offered now, on its own. */
			QueueVehicleForAutoreplace(casualty);
		}
	}

	/* Said out loud because the errand only counts as done here, and the
	 * headless rig had no way of telling. Every rescue scene in the battery
	 * ended its measurement at the coupling and called that a pass, so a tow
	 * that coupled up and then stood on the open line for the rest of the game
	 * read as green -- which is exactly the fault the player then found. The
	 * scenes now wait for this line instead.
	 *
	 * Only when something really was put down. An errand can end here having
	 * fetched nothing -- the casualty gave up waiting and sorted itself out
	 * while the engine was still on its way -- and saying "done" for that is
	 * the same false green all over again, one measurement further along: the
	 * loop scene reported a delivery for an engine that never left its shed. */
	if (in_tow && _show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: odtah dokoncen - {} v depu na ({},{})",
				tow->unitnumber, (wagons && sold) ? "vagonky prodany" : wagons ? "vagonky odlozeny" : (sold ? "prodany vlak prodan" : "porucha slozena"), TileX(tow->tile), TileY(tow->tile));
	}

	/* Home if this is not home, otherwise straight back on call. */
	SendTowHome(tow);

	/* The job is put down; the engine is straightened out before it waits
	 * for the next, whichever shed it is standing in. */
	StraightenTowInDepot(tow);

	InvalidateWindowData(WindowClass::VehicleView, tow->index);
	SetWindowDirty(WindowClass::VehicleDepot, tow->tile);
	SetWindowClassesDirty(WindowClass::TrainList);
	return true;
}

/**
 * Put a loading train's cargo work to rest before its consist is taken apart
 * or spliced into another.
 *
 * A train standing in a loading stop is not a settled thing: cargo it is to
 * pick up has been reserved off the station into its wagons, and cargo it
 * arrived carrying is staged for unloading or transfer. The consist surgery
 * both coupling and decoupling run through was written for depots, where no
 * train is ever loading, and its cargo bookkeeping refuses a vehicle with
 * work in flight -- the assert put the game down the first time a player
 * combined "full load" with "decouple everything" at a platform with cargo
 * actually on it.
 *
 * So the work is put to rest the same way an ordinary departure puts it to
 * rest: reservations go back to the station, everything staged is kept on
 * board, the payment is closed out. Nothing is lost -- whichever part of the
 * train goes on standing here starts its stop afresh (see the PrepareUnload()
 * calls at the callers) and stages the very same work again over the consist
 * it then actually is.
 *
 * @param head front engine of a train about to be spliced or split
 */
static void SettleLoadingBeforeSplice(Train *head)
{
	if (!head->current_order.IsType(OT_LOADING)) return;
	if (!Station::IsValidID(head->last_station_visited)) return;
	Station *st = Station::Get(head->last_station_visited);
	st->loading_vehicles.remove(head);
	head->CancelReservation(StationID::Invalid(), st);
	delete head->cargo_payment;
}

/**
 * Conclude a couple order on the train standing where it is, the way arriving
 * would have -- see the notes inside for why nothing else can. Used when the
 * coupling has happened, and by a founding order that found nothing to couple
 * to and lets its decouple order take over (FoundingCoupleOrderHold()).
 *
 * @param new_head the train, standing at the station its couple order names
 */
static void ConcludeCoupleOrderInPlace(Train *new_head)
{
	/* The coupling this order asked for has happened, so the order is done.
	 * Left set, the merged train goes on reading itself as still waiting for a
	 * partner and simply stands there for good -- it has no reason left to
	 * move and never advances to whatever the engine was supposed to do next.
	 * Clearing it on the current order only, not in the order list, so a train
	 * looping back round to this order couples again as intended. */
	bool was_go_to_couple = new_head->current_order.ShouldGoToCouple();
	new_head->current_order.SetGoToCouple(false);
	new_head->current_order.SetWaitForCouple(false);

	/* A train that came here under a "go to couple" order has now done what
	 * that order asked, so the order is finished and the next one is due.
	 *
	 * Nothing else will conclude that for it. A train only moves on from a
	 * station order by arriving: the platform's own tile handler notices the
	 * front reach the stop location, the train loads, and departing advances
	 * the order. But a train sent to collect wagons stops when it touches
	 * them, which is short of the stop location while they are standing in
	 * the rest of the platform, so that handler never fires. The order stays
	 * current, the train still reads it as "get to this station", and off it
	 * goes -- round the loop and back to the same platform, whose only
	 * purpose is to finally trigger the arrival that lets the order advance.
	 * That is the pointless lap round the station.
	 *
	 * So do here what arriving would have done: mark the station reached and
	 * let the next order be picked up. In place, never by handing the train
	 * to the station -- entering starts a loading stop, and coupling is not
	 * an arrival for cargo. A train that has just coupled does not load or
	 * unload here at all: it has what it came for and it departs. Cargo work
	 * at this station belongs to an order of its own, written by the player. */
	if (was_go_to_couple && new_head->current_order.IsType(OT_GOTO_STATION)) {
		StationID dest = new_head->current_order.GetDestination().ToStationID();
		if (IsConsistStandingAtStation(new_head, dest)) {
			/* The reverse-out flag on a couple order is "collect and go back
			 * the way you came" -- the player's own call, the one sanctioned
			 * way a coupling ends in a turn. It used to be honoured by the
			 * loading stop's departure; couple orders conclude here instead
			 * now, so it is honoured here, the same way: the flag is set and
			 * the ordinary reversal path does the work next tick. Read before
			 * the order is concluded away below. */
			bool reverse_out = new_head->current_order.ShouldReverseOutOfStation();
			bool automatic = new_head->current_order.ShouldDepartAutomatically();

			new_head->DeleteUnreachedImplicitOrders();
			new_head->last_station_visited = dest;
			UpdateVehicleTimetable(new_head, true);
			new_head->IncrementImplicitOrderIndex();

			/* And concluded completely, here and now. Bumping the index alone
			 * leaves the switch to the next order for the tick handler's own
			 * ProcessOrders() call, which reports it as an order advance -- and
			 * on every order advance the game asks the pathfinder whether the
			 * train would rather go the other way. For a train whose next stop
			 * lies back the way it came, on a network with no way round, that
			 * question turns it round on the spot despite everything settled
			 * above: the wagons it should push out of the far side get pulled
			 * back out of the near one instead. That one-tick gap is how the
			 * turn kept happening no matter what the coupling itself decided.
			 * Taking the order advance ourselves closes it: the tick handler
			 * then sees no advance, asks nothing, and the train departs the way
			 * the coupling pointed it. A train that really is to go back has
			 * the player's reverse-out flag for saying so. */
			ProcessOrders(new_head);

			if (reverse_out) new_head->flags.Set(VehicleRailFlag::Reversing);

			/* The automatic departure, honoured here for the same reason
			 * reversing out is: the order advance was just taken above, so
			 * the tick handler will see none and ask nothing (that is the
			 * point of taking it, see the note above), and the two halves of
			 * "engine first, then the shortest way" have to be settled on the
			 * spot. Engine first: what is about to lead out was picked by the
			 * coupling -- the end the partner was attached to -- and if that
			 * end cannot lead, the train came in pushing and turns, exactly
			 * as reversing out turns it. Then the shorter way, but only for a
			 * train that can lead from both ends, asked of the pathfinder
			 * under the same permission an ordinary departure gives it and
			 * spent at once. A train with one engine has its answer already:
			 * the shorter way is engine first. */
			if (automatic && !reverse_out) {
				bool turn = false;
				const char *why;
				if (!new_head->GetMovingFront()->CanLeadTrain()) {
					turn = true;
					why = "cele neumi vest, masinka napred";
				} else if (new_head->Last()->CanLeadTrain()) {
					new_head->flags.Set(VehicleRailFlag::AutomaticDeparture);
					turn = CheckReverseTrain(new_head);
					new_head->flags.Reset(VehicleRailFlag::AutomaticDeparture);
					why = turn ? "oba konce vedou, kratsi je zpatky" : "oba konce vedou, kratsi je dopredu";
				} else {
					why = "masinka uz je v cele";
				}
				if (turn) new_head->flags.Set(VehicleRailFlag::Reversing);
				if (_show_train_orientation) {
					IConsolePrint(CC_INFO, "Vlak {}: automaticky po spojeni - {} -> {}", new_head->unitnumber, why, turn ? "otacim" : "jedu dal");
				}
			}

			/* The order taken up just now may name the very station the train
			 * is standing in -- couple here, then do something else here: drop
			 * the collected wagons again, load, wait for another partner. That
			 * order can only ever be worked by arriving, and this train cannot
			 * arrive any more: the conclusion above wrote the station into
			 * last_station_visited, and "stop only when we've not just been
			 * there" (Order::ShouldStopAtStation) reads that as done with this
			 * place -- not only now, but on every later lap too, until some
			 * other station or waypoint overwrites it. The player watched the
			 * result: couple and decouple written on the same platform, the
			 * coupling worked, and the decouple never ran again for the rest
			 * of the game -- unless a waypoint sat between the two orders,
			 * whose passing rewrites last_station_visited and unlocks the stop.
			 *
			 * An ordinary departure would have swallowed the follow-up order
			 * whole (Vehicle::HandleLoading advances past a next order naming
			 * the station just left), but swallowing is for orders that ask
			 * nothing beyond the visit itself; this one carries work.
			 *
			 * So the train arrives for it without moving: it is standing at
			 * that station, which is all arriving means. The honest arrival
			 * routine makes the order current the way any stop would --
			 * loading begins, a decouple fires off the loading state as
			 * always, and the eventual departure leaves through
			 * Vehicle::LeaveStation() with a path reserved like everybody
			 * else's. A via order is left alone -- passing through is not a
			 * stop -- and so is a train whose moving front has ended up off
			 * the platform, which cannot begin loading. */
			if (new_head->current_order.IsType(OT_GOTO_STATION) &&
					new_head->current_order.GetDestination().ToStationID() == dest &&
					!new_head->current_order.GetNonStopType().Test(OrderNonStopFlag::GoVia) &&
					IsRailStationTileOfStation(new_head->GetMovingFront()->tile, dest)) {
				TrainEnterStation(new_head, dest);
				if (_show_train_orientation) {
					IConsolePrint(CC_INFO, "Vlak {}: prijezd na miste pro dalsi rozkaz - typ {}, odpojit {}, rychlost {}",
							new_head->unitnumber, to_underlying(new_head->current_order.GetType()),
							new_head->current_order.ShouldDecoupleOnDeparture() ? "ano" : "ne", new_head->cur_speed);
				}
			}
		}
	}
}

/**
 * Whether the end of @p feeder that meets @p partner is an engine.
 *
 * Measured, not read off a flag: the doorstep guard can flip an arriving
 * train's driving direction one step before it couples, so the way it says
 * it is going is not to be trusted here, but where its two ends stand is.
 *
 * @param feeder  the train arriving to couple, front of its consist
 * @param partner the train it has pulled up against, front of its consist
 * @return true if the vehicle of @p feeder nearest to @p partner is an engine
 */
static bool FoundingEndIsEngine(const Train *feeder, const Train *partner)
{
	const Train *f_first = feeder->First();
	const Train *f_last = f_first->Last();
	const Train *p_first = partner->First();
	const Train *p_last = p_first->Last();
	int64_t first_near = std::min(DistanceSquaredBetweenVehicles(f_first, p_first), DistanceSquaredBetweenVehicles(f_first, p_last));
	int64_t last_near = std::min(DistanceSquaredBetweenVehicles(f_last, p_first), DistanceSquaredBetweenVehicles(f_last, p_last));
	const Train *meeting = first_near <= last_near ? f_first : f_last;
	return meeting->IsEngine();
}

/** Whether any vehicle of @p v is a wagon. */
static bool HasAnyWagon(const Train *v)
{
	for (const Train *u = v->First(); u != nullptr; u = u->Next()) {
		if (u->IsWagon()) return true;
	}
	return false;
}

/**
 * Whether @p v is a feeder standing against the rake it came to grow, held
 * because it arrived engine first (see the refusal in CmdCoupleTrains()).
 *
 * @param v the train, front of its consist
 * @return true when that hold is what is keeping it standing
 */
bool IsFoundingHeldEngineFirst(const Train *v)
{
	if (v->cur_speed != 0 || !v->current_order.IsType(OT_GOTO_STATION) || !v->current_order.ShouldFoundRake()) return false;
	if (!HasAnyWagon(v)) return false;
	const Train *partner = GetTrainCouplePartner(v);
	return partner != nullptr && FoundingEndIsEngine(v, partner);
}

/**
 * Whether the end of @p unit that meets @p other is the head of its list,
 * measured the way CmdCoupleTrains() measures it before it relinks a consist
 * back to front: the head against the other train's head vehicle, the tail
 * likewise.
 */
static bool MeetsOtherHeadEndFirst(const Train *unit, const Train *other)
{
	const Train *first = unit->First();
	return DistanceSquaredBetweenVehicles(first, other) < DistanceSquaredBetweenVehicles(first->Last(), other);
}

/** What one vehicle looks like where it stands: its spot, and the sprites drawn there. */
struct PieceLook {
	int x, y, z;
	VehicleSpriteSeq seq;
	VehicleID id;
};

/** Spell a sprite sequence out for the record: sprite/palette, plus-joined. */
static std::string DescribeLook(const VehicleSpriteSeq &seq)
{
	std::string out;
	for (uint i = 0; i < seq.count; i++) {
		if (!out.empty()) out += '+';
		out += fmt::format("{}/{}", seq.seq[i].sprite, seq.seq[i].pal);
	}
	return out.empty() ? std::string("nic") : out;
}

/**
 * The look of every vehicle of a consist, as it stands now.
 * @param consist the train, any part of it
 */
static std::vector<PieceLook> LookOfConsist(const Train *consist)
{
	std::vector<PieceLook> looks;
	for (const Train *u = consist->First(); u != nullptr; u = u->Next()) {
		PieceLook look{u->x_pos, u->y_pos, u->z_pos, {}, u->index};
		u->GetImage(u->direction, EngineImageType::OnMap, &look.seq);
		looks.push_back(look);
	}
	return looks;
}

/**
 * Has a coupling left every spot looking as it did?
 *
 * Joining two trains turns lists round, flips vehicles and has the pieces of
 * a unit trade places -- all bookkeeping, none of it movement, so the promise
 * is that the picture on the screen does not change by a pixel. This asks
 * that promise directly: for every vehicle of the joined train standing where
 * some vehicle stood before, the sprites drawn there are the same sprites.
 * Which vehicle it is does not matter; the spot does. A spot nothing stood on
 * before is not asked about (the close-up walk moves the collector afterwards,
 * and this runs before it).
 *
 * A broken promise goes into the record with both pictures, because from the
 * screen it is only "the wagons look wrong" and the player cannot say more:
 * the first report was two wagons drawn over each other, one each way.
 *
 * @param before the looks taken before anything was touched (LookOfConsist())
 * @param joined the joined train, its head
 */
static void PictureKeptAfterJoin(const std::vector<PieceLook> &before, const Train *joined)
{
	for (const Train *u = joined; u != nullptr; u = u->Next()) {
		/* A spot is only a spot when one vehicle stood on it. Everything in a
		 * shed stands on the one hidden spot, engine and wagons alike, and
		 * there the question has no answer -- the battery's depot scene said
		 * so with four lines about an engine's spot now showing a wagon. */
		if (u->vehstatus.Test(VehState::Hidden)) continue;
		const PieceLook *was = nullptr;
		uint stood_here = 0;
		for (const PieceLook &look : before) {
			if (look.x == u->x_pos && look.y == u->y_pos && look.z == u->z_pos) { was = &look; stood_here++; }
		}
		if (stood_here != 1) continue;
		VehicleSpriteSeq now;
		u->GetImage(u->direction, EngineImageType::OnMap, &now);
		if (now == was->seq) continue;
		LogAnomaly("SPOJENI PREKRESLILO: na ({},{},{}) kreslil vuz {} {} a ted tam vuz {} kresli {} (smer {}, preklopen {})",
				u->x_pos, u->y_pos, u->z_pos, was->id.base(), DescribeLook(was->seq), u->index.base(), DescribeLook(now),
				to_underlying(u->direction), u->flags.Test(VehicleRailFlag::Flipped) ? "ano" : "ne");
	}
}

/**
 * Whether a consist can be relinked back to front at all.
 *
 * A list is turned round unit by unit, and a consist that is one unit with
 * articulated parts is one unit: there is no order of units to turn. Its
 * parts follow its head in the list whichever way it stands on the rails, so
 * the only end of it anything can hang off is the far end of its last part.
 *
 * Unless the unit is the same shape from either end (IsMirrorSymmetricUnit()):
 * then its pieces can trade places on the ground with nothing visibly moving,
 * and the far end of its last part is whichever end faces the partner. That is
 * the shape of a set's shunting engine drawn with an invisible stub at each
 * end, and it is why such an engine couples at its nose like the one-piece
 * engine it looks like. A unit of unequal pieces -- a tender that is not a pair
 * (MakeTenderRearHead()), a Garratt -- stays what it was: not turnable.
 */
static bool ConsistCanBeRelinked(const Train *consist)
{
	if (consist->GetNextVehicle() != nullptr || consist->Next() == nullptr) return true;
	return IsMirrorSymmetricUnit(consist);
}

/**
 * Whether @p v is a collector standing against its partner, held because it
 * arrived nose first and is a single articulated unit that cannot be relinked
 * (see the refusal in CmdCoupleTrains()).
 *
 * @param v the train, front of its consist
 * @return true when that hold is what is keeping it standing
 */
bool IsCoupleHeldNoseFirst(const Train *v)
{
	if (v->cur_speed != 0 || !v->current_order.ShouldGoToCouple()) return false;
	if (ConsistCanBeRelinked(v)) return false;
	const Train *partner = GetTrainCouplePartner(v);
	return partner != nullptr && MeetsOtherHeadEndFirst(v, partner);
}

/**
 * The train that goes on being the train had its list turned round for a coupling (CoupleTrainTo()): what makes it
 * the train -- its orders, its number, its brake let off -- goes to the engine now first in the list.
 *
 * A train of an engine at each end met its partner nose first, so its list was relinked back to front and the engine
 * that stood at its tail came first. Everything the game asks a train it asks the head of the list, and the identity
 * stayed on the engine that had led: the splice made the new head a front engine with a fresh number, no orders and
 * its brake on. The player's polygon, depots A and B (engine, wagon, engine), every collector that came to its
 * partner going forwards (#390, 21. 11.: "after the coupling the trains lose their orders, half of all couplings
 * stand with a stop sign and no orders" -- train 83 with its partner became a "train 41"). The rule is the one of the
 * two heads of a multiple unit (SwapDualHeadRoles()) and of a chain put down (LetIdentityLeadDroppedChain()): the
 * identity goes with whichever engine leads the list. Which end leads on the ground is the list's own business and
 * stays as the turning left it (ReverseConsistOrder()).
 *
 * @param was_head the head of the list before it was turned
 * @param head the head of the list now
 */
static void LetIdentityLeadTurnedList(Train *was_head, Train *head)
{
	if (head == was_head || was_head->unitnumber == 0 || head->unitnumber != 0) return;
	if (!head->IsEngine() || head->IsArticulatedPart() || head->IsRearDualheaded()) return;
	const bool backwards = head->vehicle_flags.Test(VehicleFlag::DrivingBackwards);
	TransferTrainIdentity(was_head, head);
	head->vehicle_flags.Set(VehicleFlag::DrivingBackwards, backwards);
}

/**
 * Set a standing vehicle's uphill/downhill bookkeeping for the way it is going to travel now.
 *
 * The bookkeeping is written when a vehicle enters a tile, for the way it is going then, and its height is counted
 * on from it step by step (GroundVehicle::UpdateZPosition()). A train that starts the other way has every vehicle's
 * turned round (ReverseTrainDirection()); a coupling changes which way a train travels without that -- the train
 * collected is drawn back the way it came, or on the way its collector was going -- and its vehicles standing on a
 * slope kept the bookkeeping of their arrival: counted the wrong way on the first steps, the height no longer the
 * ground's, and the game stopped on that (the player's #390: a rescue engine coupled on level track to a train of
 * twenty-two vehicles lying over a slope, twelve ticks later "z_pos == GetSlopePixelZ()"). Worked out from the
 * ground instead, as when it comes onto the tile: the tile's middle against the edge it came in over, for the way
 * it travels now. Only on straight track (TileMayHaveSlopedTrack()); a vehicle in a bore, on a bridge or in a shed
 * keeps what it has.
 *
 * @param u the vehicle, standing
 */
static void SetInclinationForTravel(Train *u)
{
	/* (As Train::TileMayHaveSlopedTrack(): any track that is not along x or y cannot be sloped.) */
	if (u->track != Track::X && u->track != Track::Y) return;
	const int tx = u->x_pos & ~TILE_UNIT_MASK, ty = u->y_pos & ~TILE_UNIT_MASK;
	int ex = tx + TILE_SIZE / 2, ey = ty + TILE_SIZE / 2;
	switch (DirToDiagDir(u->GetMovingDirection())) {
		case DiagDirection::NE: ex = tx + TILE_SIZE - 1; break; // towards -x: in over the edge of +x
		case DiagDirection::SW: ex = tx; break;
		case DiagDirection::SE: ey = ty; break;
		case DiagDirection::NW: ey = ty + TILE_SIZE - 1; break;
		default: return;
	}
	const int entry_z = GetSlopePixelZ(ex, ey, true), middle_z = GetSlopePixelZ(tx + TILE_SIZE / 2, ty + TILE_SIZE / 2, true);
	u->gv_flags.Reset({GroundVehicleFlag::GoingUp, GroundVehicleFlag::GoingDown});
	if (middle_z != entry_z) u->gv_flags.Set(middle_z > entry_z ? GroundVehicleFlag::GoingUp : GroundVehicleFlag::GoingDown);
}

/**
 * Send a tow with its casualty in hand to the nearest depot. A foreign train it was called for goes to a depot of its
 * owner, to be left there; none reached, to one of the tow's company, to be sold there, the money to its owner
 * (rail_sharing.h).
 * @param tow the tow, front of the joined train
 * @return the depot order's outcome
 */
static CommandCost SendTowToDepot(Train *tow)
{
	AutoRestoreBackup cur_company(_current_company, tow->owner);
	auto send = [&](Owner depot_owner) {
		AutoRestoreBackup cur_owner(_rail_sharing_depot_owner, depot_owner);
		return Command<Commands::SendVehicleToDepot>::Do(DoCommandFlag::Execute, tow->index,
				DepotCommandFlags{DepotCommandFlag::DontCancel}, VehicleListIdentifier{});
	};
	const Train *fetched = Train::GetIfValid(tow->rescue_target);
	if (fetched == nullptr || fetched->foreign_tow_by != tow->owner) return send(INVALID_OWNER);
	CommandCost owners = send(fetched->owner);
	if (owners.Succeeded()) return owners;
	return send(tow->owner);
}

/**
 * Couple a stopped train to another stopped train immediately adjacent to
 * it on the open track (as opposed to #CmdMoveRailVehicle, which rearranges
 * consists inside a depot). See #GetTrainCouplePartner for exactly which
 * geometry is currently recognised, and FEATURE_DESIGN_COUPLING_TOW.md for
 * the full design this is one piece of.
 *
 * @param flags  type of operation
 * @param v the train initiating the coupling
 * @param partner the front of the train it couples to
 * @param partner_is_behind the partner stands off the rear of @p v rather than off its front
 * @return the cost of this operation or an error
 */
static CommandCost CoupleTrainTo(DoCommandFlags flags, Train *v, Train *partner, bool partner_is_behind)
{
	/* Re-check ownership of the partner explicitly: GetTrainCouplePartner()
	 * already requires matching owners, but CheckOwnership() also handles
	 * the "spectator"/deity edge cases that a plain == comparison would not. */
	CommandCost ret = RailSharingTowPair(v->First(), partner) ? CommandCost() : CheckOwnership(partner->owner);
	if (ret.Failed()) return ret;

	/* The head of the merged chain has to be an engine. A chain heading with a
	 * wagon is not a train at all but a "free wagon" set (NormaliseSubtypes
	 * decides exactly that way): it stops being a primary vehicle, so it loses
	 * its orders, refuses new ones, and the vehicle window trips
	 * assert(v->IsPrimaryVehicle()) the moment it is touched. So the engine
	 * takes the head, whichever of the two trains it happens to be and
	 * whichever end it arrived from -- the geometry is made to fit around that
	 * below, rather than the other way round. */
	Train *leading = partner_is_behind ? v : partner;
	Train *trailing = partner_is_behind ? partner : v;
	if (!leading->IsFrontEngine()) std::swap(leading, trailing);
	if (!leading->IsFrontEngine()) return CommandCost(STR_ERROR_CAN_T_COUPLE_TRAIN_WRONG_END);

	/* On a rescue the two ends are both engines, so the rule above settles
	 * nothing: geometry would hand the head to whichever happens to be in
	 * front, and that could be a train that has broken down or been wrecked and
	 * is in no state to drive anything anywhere. The engine that came to fetch
	 * takes the head. */
	Train *tow = nullptr;
	if (IsOnRescueRun(v->First()) && v->First()->rescue_target == partner->index) tow = v->First();
	if (IsOnRescueRun(partner) && partner->rescue_target == v->First()->index) tow = partner;
	if (tow != nullptr && leading != tow) std::swap(leading, trailing);

	/* Same question when two ordinary trains join: which of them drives the
	 * result. Geometry would hand it to whichever happens to be in front, and
	 * that is not a decision -- it is an accident of which way they were
	 * pointing. The one that came to collect leads, and the one that was
	 * waiting to be collected travels as its wagons until it is put down again.
	 * See FEATURE_DESIGN_COUPLING_TOW.md. */
	Train *collector = nullptr;
	if (v->First()->current_order.ShouldGoToCouple()) collector = v->First();
	else if (partner->current_order.ShouldGoToCouple()) collector = partner;
	if (collector != nullptr && collector->IsFrontEngine() && leading != collector) std::swap(leading, trailing);

	/* A feeder founding a rake adds its wagons to the rake and drives off
	 * without them, so its engine has to stay on the outside: the wagons
	 * meet the rake, the engine is at the far end. Arriving engine first,
	 * the coupling below would put the engine inside the joined chain and
	 * hand the whole thing over as a headless rake -- the feeder, orders and
	 * number and all, swallowed by the rake it came to grow, and carried off
	 * by the next collector as wagons (the rig saw exactly that). So it does
	 * not couple that way round: it stands against the rake, the window says
	 * why (IsFoundingHeldEngineFirst()), and the player turns it round --
	 * a stub or a terminus on the way in, so it comes pushing. */
	if (collector != nullptr && collector->current_order.ShouldFoundRake() && HasAnyWagon(collector)) {
		const Train *other = collector == v->First() ? partner : v->First();
		if (FoundingEndIsEngine(collector, other)) {
			LogAnomaly("Vlak {}: zaklada radu - prijel masinkou napred na ({},{}), tak to nejde a stoji; ceka na otoceni",
					collector->unitnumber, TileX(collector->tile), TileY(collector->tile));
			return CommandCost(STR_ERROR_CAN_T_COUPLE_TRAIN_FOUND_ENGINE_FIRST);
		}
	}

	/* How the collecting train came in. Read now, before any relinking below
	 * moves a head about, because the way out of the platform is measured
	 * against it -- see the note where the joined train's leading end is
	 * settled. */
	Direction arrived_heading = (collector != nullptr ? collector : leading)->GetMovingDirection();

	/* Some gap is normal -- a train cannot reserve the tile its partner stands
	 * on, so it stops about a tile short and the two are closed up after the
	 * splice by CloseUpCoupledConsist(). Only refuse a distance that no amount
	 * of closing up should be asked to cover. */
	if (!AreConsistsCloseEnoughToCouple(v, partner)) return CommandCost(STR_ERROR_CAN_T_COUPLE_TRAIN_GAP);

	/* The splice below hangs the partner off the end of the list, so a train
	 * that meets its partner with the head of its list has that list turned
	 * round first -- and a single vehicle with articulated parts cannot be
	 * turned round: an engine and its tender are one unit, and the tender
	 * follows the engine in the list whichever way they stand on the rails.
	 * Spliced anyway, the list says the tender is next to the wagons while
	 * the engine actually is, and the close-up walk drags the tender through
	 * the engine towards them: the player's steam engine, turned round in a
	 * shed by its orders and back at its rake nose first, came apart on the
	 * first step (save sivy2). Wagons can only hang off the tender, so it
	 * stands here, the window says why (IsCoupleHeldNoseFirst()), and the
	 * player turns it round -- or stops turning it round on the way.
	 *
	 * Since MakeTenderRearHead() this no longer applies to a steam engine with
	 * a tender: the pair is two heads and its list turns round like any
	 * other, and the coupling goes through nose first and clean (measured by
	 * 'testspoj tendr'). Nor to an engine whose pieces mirror each other --
	 * a body between two invisible stubs, the shape a set draws its shunting
	 * engines in: its pieces trade places on the ground with nothing visibly
	 * moving (ReverseConsistOrder()), and the player's shunter couples at its
	 * nose, which is what a shunter is for. What is left under it is an
	 * engine built of unequal articulated parts, which cannot be turned round
	 * without showing, and for that the refusal is as true as it ever was. It
	 * was switched off for an afternoon to watch what it was holding back,
	 * and what it was holding back was seventeen broken steps. */
	if (!ConsistCanBeRelinked(leading) && MeetsOtherHeadEndFirst(leading, trailing)) {
		LogAnomaly("Vlak {}: spojeni nosem napred - kloubova masinka z nestejnych clanku je jeden vuz a vozy jdou jen za jeji posledni clanek; stoji na ({},{}) a ceka na otoceni",
				leading->unitnumber, TileX(leading->tile), TileY(leading->tile));
		return CommandCost(STR_ERROR_CAN_T_COUPLE_TRAIN_NOSE_FIRST);
	}

	/* Said here rather than above, where it is worked out: a train standing
	 * still with a partner somewhere along its booked road is asked to couple
	 * on every tick, and most of those askings are a train that has simply not
	 * arrived yet -- the player stopping a rescue engine halfway to its
	 * casualty leaves it saying this twenty times a second, into the one log
	 * that has to stay readable. Past the distance check it is a coupling that
	 * is really about to happen. */
	if (_show_train_orientation) {
		const Train *c = collector != nullptr ? collector : leading;
		IConsolePrint(CC_INFO, "Vlak {}: pred spojenim - smer prijezdu {}, couva {}, nos {}",
				c->unitnumber, to_underlying(arrived_heading),
				c->First()->vehicle_flags.Test(VehicleFlag::DrivingBackwards) ? "ano" : "ne",
				to_underlying(c->direction));
	}

	/* Near is not joined. At a junction the two ends can stand a tile apart
	 * with no rail leading from one to the other, and a splice made there is a
	 * train with a bent hole in it -- the close-up cannot walk it shut and the
	 * game goes down on an assert a few steps later. So measure it: walk the
	 * rails between the two meeting ends. An ordinary coupling that is not
	 * joined simply does not happen -- the train stands and the player
	 * repositions. A rescue is the one case with another answer: the casualty
	 * cannot be repositioned by driving, because it cannot drive, and the
	 * engine cannot get in front of a nose parked across points however it
	 * approaches. Recovery includes getting the wreck back into a line, so the
	 * tow straightens it -- see LayCasualtyAlongTow(). */
	const Train *l_end = leading;
	const Train *t_end = trailing;
	{
		const Train *l_last = leading->Last();
		const Train *t_last = trailing->Last();
		if (DistanceSquaredBetweenVehicles(leading, trailing) > DistanceSquaredBetweenVehicles(l_last, trailing) ||
				DistanceSquaredBetweenVehicles(leading, t_last) > DistanceSquaredBetweenVehicles(l_last, t_last)) {
			l_end = l_last;
		}
		if (DistanceSquaredBetweenVehicles(l_end, trailing) > DistanceSquaredBetweenVehicles(l_end, t_last)) t_end = t_last;
	}
	/* "Connected" alone is not "clean". A meeting on the curve of a junction
	 * can be reachable by rail and still put the two ends onto the same curved
	 * piece, overlapping; the joined train then has one end facing into the
	 * junction and the other out of it, and the close-up walk drags them
	 * apart until a follower steps somewhere its neighbour cannot be reached
	 * from. Clean is what every platform coupling has always been: both
	 * meeting ends standing on straight track. Platforms are straight by
	 * construction, so nothing that worked changes. */
	auto on_straight_rail = [](const Train *t) {
		return t->track.Any({Track::X, Track::Y}) && !t->track.Any({Track::Depot, Track::Wormhole});
	};
	bool ends_rail_connected = AreCoupleEndsRailConnected(l_end, t_end);
	bool ends_clean = ends_rail_connected &&
			(on_straight_rail(l_end) || l_end->track == Track::Depot) &&
			(on_straight_rail(t_end) || t_end->track == Track::Depot);
	/* A rescue met round a curve is clean enough when the two ends stand on
	 * consecutive pieces of the one track (AreCoupleEndsAdjacentOnRail()):
	 * the casualty already lies along the tow's road, and there may be no
	 * room to lay it out afresh -- the player's rake hung off the end of a
	 * dead-end platform onto the curve, with three tiles of platform for
	 * seven wagons, and the tow stood against it refusing until it gave up. */
	if (!ends_clean && tow != nullptr && ends_rail_connected && AreCoupleEndsAdjacentOnRail(l_end, t_end)) ends_clean = true;
	/* Nor is it clean where the body of one train stands nearer the other's meeting end than its own end does. Two
	 * tracks run together into one, and an engine come up the other leg stands against the side of the train on the
	 * first: that train's end lies beyond, past its own vehicles, and no rail leads to it but through them. Spliced
	 * there the list says the end follows the engine while the ground has a vehicle between the two (the player's
	 * polygon, 21. 11.: a tow out of the shed next door met a casualty stopped in the points before its own shed's door
	 * at its middle wagon; the record wrote SPOJENI ROZHAZENE and a broken step, the train was dragged off bent, and the
	 * shed's door and the tow's road home stayed booked by nobody). Measured, and of both trains alike: no end is
	 * named. A collector so met stands and is the player's to move; a tow straightens its case where it can
	 * (LayCasualtyAlongTow()) and gives it up where it cannot. */
	auto body_nearer_than_end = [](const Train *end, const Train *other_end) {
		const int64_t reach = DistanceSquaredBetweenVehicles(end, other_end);
		for (const Train *u = other_end->First(); u != nullptr; u = u->Next()) {
			if (u != other_end && DistanceSquaredBetweenVehicles(end, u) < reach) return true;
		}
		return false;
	};
	if (ends_clean && (body_nearer_than_end(l_end, t_end) || body_nearer_than_end(t_end, l_end))) {
		ends_clean = false;
		if (_show_train_orientation) {
			SayOnChange(leading, fmt::format("Vlak {}: konce spoje nejsou ciste - u konce ({},{}) stoji bliz jiny vuz tehoz vlaku nez jeho konec (prijezd z boku)",
					(collector != nullptr ? collector : leading)->unitnumber, TileX(l_end->tile), TileY(l_end->tile)));
		}
	}
	if (!ends_clean && _show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: konce spoje nejsou ciste - navaznost {}, konec A ({},{}) kolej {:#x}, konec B ({},{}) kolej {:#x}",
				(collector != nullptr ? collector : leading)->unitnumber, ends_rail_connected ? "ano" : "ne",
				TileX(l_end->tile), TileY(l_end->tile), l_end->track.base(),
				TileX(t_end->tile), TileY(t_end->tile), t_end->track.base());
	}
	if (!ends_clean && tow == nullptr) return CommandCost(STR_ERROR_CAN_T_COUPLE_TRAIN_GAP);

	/* The same question of the other train, once its ends are known to meet
	 * cleanly: a casualty about to be straightened is laid down head nearest
	 * the tow (LayCasualtyAlongTow()), so it never needs turning. */
	if (ends_clean && !ConsistCanBeRelinked(trailing) && !MeetsOtherHeadEndFirst(trailing, leading)) {
		LogAnomaly("Vlak {}: partner {} stoji nosem k nemu a je jeden kloubovy vuz z nestejnych clanku - seznam se otocit neda, spojeni odmitnuto",
				leading->unitnumber, trailing->unitnumber);
		return CommandCost(STR_ERROR_CAN_T_COUPLE_TRAIN_NOSE_FIRST);
	}

	/* What every piece of both trains looks like where it stands, before
	 * anything is turned round; asked again after, see PictureKeptAfterJoin(). */
	std::vector<PieceLook> looks;
	/* Which of the two lists were turned round below, to be turned back if the
	 * splice is refused after all -- see where it is tried. */
	bool leading_turned = false;
	bool trailing_turned = false;
	if (flags.Test(DoCommandFlag::Execute)) {
		looks = LookOfConsist(v->First());
		std::vector<PieceLook> more = LookOfConsist(partner);
		looks.insert(looks.end(), more.begin(), more.end());

		/* A casualty is taken in tow exactly as it stood and is put down in
		 * the shed the same way, so that it carries on with its orders the way
		 * round it was going. Being towed rewrites all of that -- the list is
		 * turned round to hang it off the tow, every vehicle's facing is
		 * lined up with the tow's, which end leads becomes the tow's business
		 * -- so what it was is written down here, before any of that, and
		 * read back in RestoreCasualtyOrientation(). Left unrecorded, the
		 * player found his repaired train standing in the shed drawn nose to
		 * the back wall, running backwards ever after. */
		if (tow != nullptr) {
			Train *casualty = (tow == v->First()) ? partner : v->First();
			casualty->flags.Set(VehicleRailFlag::BackwardsBeforeTow, casualty->vehicle_flags.Test(VehicleFlag::DrivingBackwards));
			for (Train *u = casualty; u != nullptr; u = u->Next()) {
				u->flags.Set(VehicleRailFlag::FlippedBeforeTow, u->flags.Test(VehicleRailFlag::Flipped));
			}
		}

		/* Let go of the track each of them was holding, and do it now, before
		 * anything about either train changes.
		 *
		 * Track is released by walking forward from the end that leads, along
		 * the reservation, until it runs out. That only reaches the path a train
		 * is about to drive over. A moment from now this train leads with its
		 * other end -- it has to leave the way it came in -- so the way it came
		 * in stops being in front of it and becomes something behind it that
		 * nothing will ever walk along again. It stayed reserved for the rest of
		 * the game: the joined train could not leave over it, and no other train
		 * could ever use it either.
		 *
		 * Done here, while both trains still face the way they arrived, so what
		 * is released is exactly what each of them holds. See
		 * FEATURE_DESIGN_COUPLING_TOW.md. */
		FreeTrainTrackReservation(v->First());
		FreeTrainTrackReservation(partner);

		/* And what each of them was loading is put to rest the same way --
		 * before anything about either train changes, while each head is
		 * still the head its loading state is written on. A waiter is
		 * standing in a loading stop by definition, and a collector that
		 * stops everywhere on the way couples out of one too; splicing
		 * either with reservations or staged unloads in flight is what the
		 * cargo bookkeeping's assert refuses. */
		SettleLoadingBeforeSplice(v->First());
		SettleLoadingBeforeSplice(partner);

		/* The ends do not meet cleanly on the rails, and this is a rescue:
		 * straighten the casualty onto the tow's own track first, whole,
		 * exactly as it is. If there is no room to lay it down, nothing
		 * happens and nothing has been half-done -- the tow keeps standing
		 * and this is asked again next tick. */
		if (!ends_clean) {
			Train *casualty = leading == tow ? trailing : leading;
			/* One with a part in a shed cannot be laid anywhere: it is pushed
			 * in as it lies, and the tow has to meet its outside end cleanly. */
			if (IsAnyPartInsideDepot(casualty)) {
				if (_show_train_orientation) SayOnChange(tow, fmt::format("Vlak {}: nenarovnavam - porucha trci z depa", tow->unitnumber));
				return CommandCost(STR_ERROR_CAN_T_COUPLE_TRAIN_GAP);
			}
			if (!LayCasualtyAlongTow(tow, casualty)) return CommandCost(STR_ERROR_CAN_T_COUPLE_TRAIN_GAP);
		}

		/* Splicing appends the trailing list to the end of the leading one, so
		 * the two ends that meet in the middle have to be the two ends that
		 * meet on the rails: the leading train's last vehicle and the trailing
		 * train's first. Either train may be lying the other way round -- an
		 * engine that comes back to a rake from the end it did not leave by is
		 * the whole point of this -- and the one that is has its list relinked
		 * back to front, which moves nothing. Measuring which ends face each
		 * other rather than deriving it from which way anything faces keeps
		 * this right for a train that reversed on its way here, which is the
		 * usual case. */
		if (DistanceSquaredBetweenVehicles(leading->First(), trailing) < DistanceSquaredBetweenVehicles(leading->Last(), trailing)) {
			Train *led = leading;
			leading = ReverseConsistOrder(leading);
			leading_turned = true;
			LetIdentityLeadTurnedList(led, leading);
		}
		if (DistanceSquaredBetweenVehicles(trailing->Last(), leading) < DistanceSquaredBetweenVehicles(trailing->First(), leading)) {
			trailing = ReverseConsistOrder(trailing);
			trailing_turned = true;
		}
	}

	/* A splice refused after the lists were got ready for it -- a joined train
	 * longer than the game allows is found out only by the splice itself --
	 * leaves both trains as they stood: each list turned back the way it was,
	 * and each standing on its own ground again. Left turned, a casualty was
	 * a rake with a wagon at its head and its engine at the back: no longer the
	 * tow's partner, so the collision check no longer let the two touch, and
	 * the tow standing against it crashed into it on the next step. The player
	 * lost two rescue engines that way, one after the other. */
	auto put_back = [&]() {
		if (!flags.Test(DoCommandFlag::Execute)) return;
		if (trailing_turned) trailing = ReverseConsistOrder(trailing);
		if (leading_turned) {
			/* (And its identity back on the engine that carried it, LetIdentityLeadTurnedList().) */
			Train *led = leading;
			leading = ReverseConsistOrder(leading);
			LetIdentityLeadTurnedList(led, leading);
		}
		leading->ReserveTrackUnderConsist();
		trailing->ReserveTrackUnderConsist();
	};

	Train *src = trailing->GetFirstEnginePart();
	Train *dst = leading->Last()->GetLastEnginePart();

	if (src->IsRearDualheaded()) {
		put_back();
		return CommandCost(STR_ERROR_REAR_ENGINE_FOLLOW_FRONT);
	}

	/* Every coupling done here is meant to come apart again, so whichever train
	 * ends up travelling as the other one's wagons stays the train it was: it
	 * keeps its orders, its number and its name and simply does nothing about
	 * them until it is put down. That is what makes two little trains able to
	 * run as one and then go their separate ways again, and it is what lets a
	 * fetched casualty carry its own orders rather than having them handed
	 * about. See FEATURE_DESIGN_COUPLING_TOW.md. */
	Train *new_head = leading;
	ret = TryConsistSplice(flags, src, dst, true, true);
	if (ret.Failed()) put_back();
	if (ret.Failed() || !flags.Test(DoCommandFlag::Execute)) return ret;

	/* Remember where the two met. A "decouple the whole train" order later
	 * cuts exactly here, whatever lies on either side; see
	 * FindCoupledBoundary(). A rescue engine does not: what it picked up is
	 * put down by its own rule (HandleRescueEngineInDepot()). */
	if (tow == nullptr && dst->Next() != nullptr) dst->Next()->flags.Set(VehicleRailFlag::CoupledHere);

	/* The vehicles of the two halves point every which way relative to each
	 * other; line them up along the list so nothing reads a nose that
	 * contradicts its neighbours. */
	NormaliseCoupledConsistFacing(new_head);

	/* Nothing has moved on the ground yet, so nothing may look different. */
	PictureKeptAfterJoin(looks, new_head);

	/* Which end of the joined train leads: always the end the partner was
	 * attached to. Not measured, because there is nothing left to measure --
	 * the rule "a train keeps its direction of travel" and the shape this
	 * train now has pin the answer completely:
	 *
	 * The engine drove TO its partner, so its direction of travel at the
	 * meeting points through the partner -- carrying on means driving through
	 * what it came for, pushing it out ahead. And the splice above always
	 * hangs the partner off the tail of the list, while the facing
	 * normalisation always leaves the head's nose pointing away from the body
	 * -- away from the partner. So "carry on the way you were going" is,
	 * structurally, "the tail end leads": DrivingBackwards, every time.
	 *
	 * This replaces measuring the collector's heading at the moment of
	 * coupling, which was the same answer taken by a longer and breakable
	 * road: the free-wagon doorstep guard flips an arriving collector round
	 * on the spot one step before it couples ("konec koleje (pri jizde)" at
	 * the wagons), and a heading read after that flip points back where the
	 * train came from. The measurement then concluded, faithfully, that
	 * "carrying on" meant going home -- and the joined train left by the side
	 * it arrived, wagons in tow, exactly what this rule exists to prevent.
	 * The rig's clean scene never flips on approach, so the measurement
	 * looked right there and wrong on every real station.
	 *
	 * A train that really is to go back has the player's reverse-out flag,
	 * honoured at the conclusion below; and the route to wherever the next
	 * order points is the pathfinder's job after departure, never a reason to
	 * turn on the spot here.
	 *
	 * A rescue is the one case where the answer is the other one, and for the
	 * same reason read the other way round. A collector carries wagons onward:
	 * where it was going is where they are wanted. A rescue engine is not
	 * delivering anything -- it went up the line the wrong way to reach a train
	 * that had stopped, and its whole errand is to bring that train back off
	 * the line. Carrying on would push the casualty ahead of it into exactly
	 * the traffic that piled up behind the breakdown, which is where it has no
	 * business being and often cannot go at all: the player found his rescue
	 * engine coupled up and standing still, with another train behind the
	 * casualty, and had to turn it round by hand.
	 *
	 * So the tow leads. The splice hangs the casualty off the tail and the
	 * facing normalisation leaves the head's nose pointing away from the body,
	 * so "the head leads" is, structurally, "back the way the tow came" -- the
	 * road it booked to get here, which is the one road it knows is clear. It
	 * is also what an engine does with a dead train: drags it, rather than
	 * propelling it ahead into oncoming traffic. */
	/* And the one case where the tow does not lead: a casualty that broke
	 * down half inside a shed. Its head is in, its tail is what the tow
	 * coupled to, and dragging it back out over the vehicles already inside
	 * is not a movement the game knows. The player's rule: push it the rest
	 * of the way in -- the tail end leads, the casualty's own head at the
	 * front, into the shed it was entering; the shed takes them both apart. */
	bool push_in = tow != nullptr && IsAnyPartInsideDepot(new_head);
	new_head->vehicle_flags.Set(VehicleFlag::DrivingBackwards, tow == nullptr || push_in);

	/* No driving-cab override on top of that. It was tried twice and it is
	 * wrong both times, and the headless rig caught it red-handed: the facing
	 * normalisation above always leaves the head engine's recorded nose
	 * pointing away from the body of the train -- away from whatever was just
	 * collected -- so "the cab end leads" always reads as "go back the way
	 * you came", whichever way the engine actually arrived. */
	new_head->flags.Reset(VehicleRailFlag::Reversing);
	new_head->ConsistChanged(CCF_TRACK);

	/* Which way the joined train travels is settled: every vehicle's uphill/downhill bookkeeping for that way, before
	 * anything of it is moved (SetInclinationForTravel()). */
	for (Train *u = new_head; u != nullptr; u = u->Next()) SetInclinationForTravel(u);

	/* The two halves were joined across a gap; walk it shut before anything
	 * tries to drive this train. */
	LogConsistState(new_head, "po sesiti, pred dotazenim"); // TEMPORARY, see LogConsistState()
	/* Before anything is dragged anywhere: does the list the splice produced
	 * agree with where the vehicles actually stand? */
	bool agrees = ConsistListAgreesWithGround(new_head);
	CloseUpCoupledConsist(new_head);
	LogConsistState(new_head, "po dotazeni"); // TEMPORARY, see LogConsistState()
	if (agrees && !ConsistListAgreesWithGround(new_head)) {
		LogAnomaly("SPOJENI ROZHAZENE: seznam sedel po sesiti a nesedi po dotazeni - rozhodilo to dotazeni");
	}

	if (_show_train_orientation) {
		const Train *front = new_head->GetMovingFront();
		IConsolePrint(CC_INFO, "Vlak {}: spojeno - couva {}, celo: {} na ({},{}), kolej {}, smer {}",
				new_head->unitnumber, new_head->vehicle_flags.Test(VehicleFlag::DrivingBackwards) ? "ano" : "ne",
				front->IsEngine() ? "masinka" : "vagon", TileX(front->tile), TileY(front->tile),
				front->track.base(), to_underlying(front->direction));
		for (const Train *u = new_head; u != nullptr; u = u->Next()) {
			IConsolePrint(CC_INFO, "  clanek {} na ({},{}) delka {} rozestup chce {}",
					u->index, u->x_pos, u->y_pos, u->gcache.cached_veh_length, u->CalcNextVehicleOffset());
		}
	}

	/* It has what it came for, so it is not coming for anything any more. The
	 * matching half written on the collected train is rubbed out by the splice.
	 */
	new_head->couple_target = VehicleID::Invalid();

	/* No engine at the head: the collector came in nose first with wagons
	 * behind it, and its engine now rides inside the chain. Not a train any
	 * more but a rake, and it is left as one -- waiting to be collected, so
	 * an engine sent to couple here, or the tow the player calls from its
	 * window, can take it away. Nothing below is about a rake. */
	if (!new_head->IsFrontEngine()) {
		LeaveHeadlessChainWaiting(new_head);
		return CommandCost();
	}

	ConcludeCoupleOrderInPlace(new_head);

	/* A merged train that is still working a loading stop -- a collector that
	 * coupled in the middle of its own stop, or a waiter that was coupled onto
	 * before it finished -- had that stop put to rest for the splice above.
	 * Left like that it is a train loading at a station the station does not
	 * know about: nothing feeds it, its load never finishes, and it stands at
	 * the platform for good. So the stop is started afresh over the train as
	 * it now is. An in-place arrival above already did this through the
	 * ordinary arrival path, which is what the payment check recognises. */
	if (new_head->current_order.IsType(OT_LOADING) && new_head->cargo_payment == nullptr &&
			Station::IsValidID(new_head->last_station_visited)) {
		PrepareUnload(new_head);
	}

	/* Both paths were thrown away before the splice, so the route this train was
	 * following is gone and will be planned again from here. That is wanted for
	 * its own sake as well: the old route was worked out while the wagons now
	 * being carried were a separate headless consist standing in the way --
	 * impassable, so anything leading past them was ruled out and the search
	 * settled on a way round. That obstacle has just become part of this train,
	 * so the route it forced is a route around nothing. Hold the ground the
	 * joined train is standing on, and then ask for a way out of it. */
	new_head->ReserveTrackUnderConsist();

	/* Nothing asks the pathfinder here whether the train would rather go the other
	 * way, and that is deliberate. It was tried: the next order does lie the other way
	 * at three of the four test platforms, so asking turned the train round at three of
	 * them, and turning a train round the instant it has coupled is exactly what the
	 * player cannot see coming. A train that has to go the other way reverses the way
	 * any other train does -- at the end of the platform, on its own account, once it is
	 * moving -- and that is a thing the player has watched trains do since the beginning.
	 *
	 * Asking is the part that was missing, and it let a train drive out of a
	 * platform on no reservation at all.
	 *
	 * One place in the game reserves a way out for a train that is standing in
	 * a station and about to go, and it is reached only when the train is
	 * marked as leaving. Every ordinary departure passes through
	 * Vehicle::LeaveStation(), which sets that mark. A train that couples does
	 * not: it never arrived in the usual sense, its old path was thrown away
	 * for the splice, and the order it was working on was concluded here by
	 * hand. So it stood there holding its own two tiles, and then simply set
	 * off -- across the throat of the station, against the traffic, with
	 * nothing reserved in front of it, until it met a signal and the ordinary
	 * machinery took over. What it met on the way was somebody else's problem.
	 *
	 * So it leaves the way everything else leaves. Not while it is loading:
	 * then it really is standing in a station with time to spare, the normal
	 * departure is still to come, and a path reserved now would be held
	 * against everyone else for as long as the loading lasts. */
	if (!new_head->current_order.IsType(OT_LOADING)) {
		new_head->flags.Set(VehicleRailFlag::LeavingStation);
	}

	/* A rescue engine has what it came for. Where it takes it is the nearest
	 * depot -- a casualty is fetched to get it off the line, and the nearest
	 * way off the line is the best one. What happens to it there is
	 * HandleRescueEngineInDepot()'s business. */
	if (tow != nullptr && push_in) {
		/* The shed it is already half inside. Nothing to search for: the
		 * order names it, and the moving front is on its tile. */
		TileIndex shed = INVALID_TILE;
		for (const Train *u = new_head; u != nullptr; u = u->Next()) {
			if (u->track == Track::Depot) { shed = u->tile; break; }
		}
		new_head->current_order.MakeGoToDepot(GetDepotIndex(shed), OrderDepotTypeFlags{}, OrderNonStopFlags{}, OrderDepotActionFlags{});
		new_head->SetDestTile(shed);
		new_head->rescue_hold = RescueHold::None;
		if (_show_train_orientation) {
			IConsolePrint(CC_INFO, "Vlak {}: odtah - porucha trci z depa ({},{}), tlacim ji dovnitr", new_head->unitnumber, TileX(shed), TileY(shed));
		}
	} else if (tow != nullptr) {
		CommandCost sent = SendTowToDepot(new_head);
		/* This can fail -- no depot within reach at this instant -- and its
		 * result used to be thrown away. A rescue engine that has just coupled
		 * to a casualty and been given nowhere to take it is a train standing
		 * on the open line with a dead train hanging off it and nothing to do
		 * about either, for good: the casualty is no longer waiting for
		 * anybody, so nobody else comes either. Asked again from
		 * TrainLocoHandler() until it takes. */
		new_head->rescue_hold = sent.Succeeded() ? RescueHold::None : RescueHold::NoDepot;
		if (sent.Failed() && _show_train_orientation) {
			IConsolePrint(CC_WARNING, "Vlak {}: odtah spojen, ale nemam kam s nim - depo zatim mimo dosah", new_head->unitnumber);
		}
	}

	return ret;
}

/**
 * Couple a stopped train to another stopped train immediately adjacent to it
 * (see CoupleTrainTo()), as its orders say.
 * @param flags  type of operation
 * @param veh_id the train initiating the coupling
 * @return the cost of this operation or an error
 */
CommandCost CmdCoupleTrains(DoCommandFlags flags, VehicleID veh_id)
{
	Train *v = Train::GetIfValid(veh_id);
	if (v == nullptr) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	bool partner_is_behind = false;
	Train *partner = GetTrainCouplePartner(v, &partner_is_behind);
	if (partner == nullptr) return CommandCost(STR_ERROR_CAN_T_COUPLE_TRAIN_NO_PARTNER);
	return CoupleTrainTo(flags, v, partner, partner_is_behind);
}

/**
 * The train or the wagons the player couples to by hand from a driver's stand
 * (CabDriveOp::CoupleFront, CoupleRear): standing still off that end of @p v,
 * within the reach a coupling closes up (AreConsistsCloseEnoughToCouple()).
 *
 * No order is asked, unlike IsValidCouplePartner(): the player standing at the
 * stand and pressing the button is the order (the player, test5: "the button
 * couples and decouples only on the side of the engine where the driver's stand
 * is"). Only what makes a coupling possible at all still counts: ours, standing,
 * not in a shed, not a wreck, and wagons or a train with an engine at its head.
 *
 * @param v the front engine the player drives, standing
 * @param rear off its rear, towards what follows it in its list (the stand at its back)
 * @return the front of the partner, or nullptr
 */
static Train *FindCouplePartnerByHand(const Train *v, bool rear)
{
	const Train *end = rear ? v->Last() : v;
	/* Which way that end looks out: away from its neighbour in the list, or for
	 * a lone engine along its own facing (backwards at its back). */
	int out_x, out_y;
	const Train *inner = rear ? end->Previous() : end->Next();
	if (inner != nullptr) {
		out_x = end->x_pos - inner->x_pos;
		out_y = end->y_pos - inner->y_pos;
	} else {
		static const int8_t facing_x[] = {-1, -1, -1, 0, 1, 1, 1, 0};
		static const int8_t facing_y[] = {-1, 0, 1, 1, 1, 0, -1, -1};
		const uint8_t d = to_underlying(end->direction) & 7;
		out_x = rear ? -facing_x[d] : facing_x[d];
		out_y = rear ? -facing_y[d] : facing_y[d];
	}

	const int reach = 2 * TILE_SIZE;
	auto fits = [&](const Train *partner) {
		if (partner->owner != v->owner || partner->vehstatus.Test(VehState::Crashed) || partner->cur_speed != 0) return false;
		if (IsAnyPartInsideDepot(partner)) return false;
		if (partner->breakdown_ctr == 1 || partner->IsWrecked() || partner->IsSoldForScrap()) return false;
		return partner->IsFreeWagon() || partner->IsFrontEngine();
	};

	/* On a straight track the line off that end says what it meets, not the nearest by air: that may stand on the
	 * next track (the player 18. 11., a draisine at a platform coupled to a wagon beside it on the station's other
	 * track, the close-up ran the wagon off the end of its rail and the game went down, "Disconnecting train"). The
	 * train met there out of reach or no partner: nothing to couple to, the one behind it is not met. */
	if (end->track == Track::X || end->track == Track::Y) {
		const bool along_x = end->track == Track::X;
		const int out = along_x ? out_x : out_y;
		if (out != 0) {
			const DiagDirection dir = along_x ? (out > 0 ? DiagDirection::SW : DiagDirection::NE) : (out > 0 ? DiagDirection::SE : DiagDirection::NW);
			bool met = false;
			Train *first = FirstTrainAlongLine(v, end, dir, met);
			if (met) {
				if (!fits(first)) return nullptr;
				for (const Train *w = first; w != nullptr; w = w->Next()) {
					const int dx = w->x_pos - end->x_pos;
					const int dy = w->y_pos - end->y_pos;
					if (std::abs(w->z_pos - end->z_pos) <= 8 && dx * dx + dy * dy <= reach * reach) return first;
				}
				return nullptr;
			}
		}
	}

	Train *best = nullptr;
	int best_dist = reach * reach + 1;
	for (Vehicle *u : VehiclesNearTileXY(end->x_pos, end->y_pos, reach)) {
		if (u->type != VehicleType::Train) continue;
		Train *partner = Train::From(u)->First();
		if (partner == v) continue;
		if (std::abs(u->z_pos - end->z_pos) > 8) continue;
		const int dx = u->x_pos - end->x_pos;
		const int dy = u->y_pos - end->y_pos;
		if (dx * out_x + dy * out_y <= 0) continue;
		const int dist = dx * dx + dy * dy;
		if (dist >= best_dist) continue;
		if (!fits(partner)) continue;
		best = partner;
		best_dist = dist;
	}
	return best;
}

/**
 * Couple by hand at a driver's stand (CabDriveOp::CoupleFront, CoupleRear) to
 * what stands off that end of @p v (FindCouplePartnerByHand()), the coupling
 * itself the same as by orders (CoupleTrainTo()).
 * @param flags type of operation
 * @param v the front engine the player drives
 * @param rear at the stand at its back
 * @return the cost of the coupling or an error; nothing there is no error, the button does nothing then
 */
CommandCost CoupleTrainByHand(DoCommandFlags flags, Train *v, bool rear)
{
	if (!v->IsFrontEngine() || v->cur_speed != 0 || v->vehstatus.Test(VehState::Crashed)) return CommandCost();
	Train *partner = FindCouplePartnerByHand(v, rear);
	if (partner == nullptr) {
		if (_show_train_orientation && flags.Test(DoCommandFlag::Execute)) IConsolePrint(CC_INFO, "Vlak {}: rucni spojeni {} - nic tam nestoji", v->unitnumber, rear ? "vzadu" : "vpredu");
		return CommandCost();
	}
	CommandCost ret = CoupleTrainTo(flags, v, partner, rear);
	if (ret.Failed() && _show_train_orientation && flags.Test(DoCommandFlag::Execute)) {
		IConsolePrint(CC_INFO, "Vlak {}: rucni spojeni {} s {} odmitnuto: {}", v->unitnumber, rear ? "vzadu" : "vpredu", partner->index.base(), GetString(ret.GetErrorMessage()));
	}
	return ret;
}

/**
 * The station a chain is standing at, if any.
 *
 * Asked of the whole chain rather than of its head: a chain that fills a
 * platform exactly has its head a step past the end of it, on the signal
 * tile, and is standing at the station in every sense that matters. The
 * station of the first vehicle found on a platform tile.
 *
 * @param chain head of the chain
 * @return the station under it, or StationID::Invalid() if it is not at one
 */
static StationID StationUnderChain(const Train *chain)
{
	for (const Train *u = chain; u != nullptr; u = u->Next()) {
		if (IsRailStationTile(u->tile)) return GetStationIndex(u->tile);
	}
	return StationID::Invalid();
}

/**
 * Does the whole of a rake stand on the platforms of one station? A rake
 * hanging off the end of its platform onto the points -- a decouple gone wrong
 * left one so, with an engine riding inside it -- is not to be had by a
 * station order: the collector's search looks for it along the platform, and
 * the tile its tail stands on is the one tile the road in has to cross. Such
 * a rake is fetched the way a breakdown is, by its tile along the track it
 * stands on (IsFetchingCasualty()).
 * @param chain head of the rake
 * @return whether every piece of it stands on a platform of the same station
 */
static bool RakeLiesOnPlatform(const Train *chain)
{
	StationID station = StationID::Invalid();
	for (const Train *u = chain; u != nullptr; u = u->Next()) {
		if (!IsRailStationTile(u->tile)) return false;
		if (station == StationID::Invalid()) station = GetStationIndex(u->tile);
		if (GetStationIndex(u->tile) != station) return false;
	}
	return station != StationID::Invalid();
}

/**
 * Give a headless rake standing at a station the order that makes it a rake
 * waiting to be collected there: the station, what the wagons do with cargo
 * meanwhile, and the wait itself -- plus the written pair of orders the
 * player can skip through. The caller settles who holds it and enters it
 * into the station.
 *
 * @param rake        head of the rake
 * @param station     the station it is standing at
 * @param load_type   how the wagons load while they stand here
 * @param unload_type how they unload
 * @param cargo_dest  where the cargo they are to load is bound, or
 *                    StationID::Invalid() for no such hint (see the third
 *                    order below and Order::decouple_cargo_dest)
 */
static void LeaveRakeWaitingAtStation(Train *rake, StationID station, OrderLoadType load_type, OrderUnloadType unload_type, StationID cargo_dest = StationID::Invalid())
{
	rake->current_order.MakeGoToStation(station);
	/* The wagons keep being handled the way the train was told to handle
	 * them here. They are the same wagons at the same platform a moment
	 * later, so an order not to load that applied to them while they were
	 * coupled has to go on applying once they are not -- otherwise the
	 * engine departs under orders not to load and the wagons it left
	 * behind start filling up on their own.
	 *
	 * And that order is theirs to finish before they are anybody's to
	 * collect. Wagons told to fill up are doing a job here, not waiting;
	 * only once the job is done do they become something an engine can be
	 * sent for. Saying both at once -- filling up and waiting -- was wrong
	 * and is what let a half-loaded rake be carried off. See Train::Tick(),
	 * which is where the one turns into the other. */
	rake->current_order.SetLoadType(load_type);
	rake->current_order.SetUnloadType(unload_type);

	/* Told to fill up, the rake has a job to finish here and is not waiting
	 * for anybody until it is done. Told anything else, there is nothing to
	 * finish, so it is waiting from the moment it is put down. */
	rake->current_order.SetWaitForCouple(!rake->current_order.IsFullLoadOrder());

	/* And the rake gets a real pair of orders: what the engine left it doing
	 * here, and then waiting to be collected. Two orders, so the player can
	 * open the ordinary orders window and press the ordinary Skip button to
	 * go from the first to the second -- which is how you say "never mind
	 * the load, take them away" when the industry that was filling them has
	 * closed. No special button anywhere, and the same shape the reference
	 * has.
	 *
	 * Nothing works through this list on its own: only the head of a train
	 * is ever asked what to do next, and a rake has no engine at its head.
	 * It is there to be read, skipped, and edited. Train::Tick() moves it on
	 * from the first to the second when the loading really does finish. */
	/* An order list is a pooled object, and the pool insists on being asked
	 * whether it has room before anything is taken from it -- CanAllocateItem()
	 * is not advice, it is the permission the allocation itself checks for,
	 * and taking without asking is what brought the game down the moment an
	 * engine put its wagons down. Every other place that gives a vehicle its
	 * first order asks first (see CmdInsertOrder); this one has to as well,
	 * and if the answer is no the rake simply goes without a written list.
	 * It is still standing there waiting to be collected either way -- that
	 * lives on the order it is working from, not on the list. */
	if (rake->orders == nullptr && OrderList::CanAllocateItem()) {
		Order job = rake->current_order;
		job.SetWaitForCouple(false);

		Order waiting{};
		waiting.MakeGoToStation(station);
		waiting.SetLoadType(OrderLoadType::NoLoad);
		waiting.SetUnloadType(OrderUnloadType::NoUnload);
		waiting.SetWaitForCouple(true);

		InsertOrder(rake, std::move(job), 0);
		InsertOrder(rake, std::move(waiting), 1);
		rake->cur_real_order_index = rake->cur_implicit_order_index =
				rake->current_order.ShouldWaitForCouple() ? 1 : 0;

		/* And, if the player said where the load is bound, a third order
		 * naming that station. The rake never reaches it -- it has no engine,
		 * and the waiting order it sits on is one it never moves off (see
		 * Train::Tick(), which only advances a rake that is NOT waiting for a
		 * couple). It is there to be read, by the one thing that reads an
		 * order list without driving it: the walk that answers "which stations
		 * will you stop at", which is what a station hands its cargo out by.
		 *
		 * That walk skips every order naming the station the vehicle is
		 * already at and stops at the first one that names another -- which is
		 * exactly why the two orders above answer nothing at all, both naming
		 * this platform. This third one is the first that names somewhere
		 * else, so it is the answer, and the wagons are handed the cargo that
		 * wants to go there. Nothing else in the game is told anything new.
		 *
		 * Only worth writing in a game with cargo distribution on; with it off
		 * every load is offered to everybody and this would say nothing. */
		if (cargo_dest != StationID::Invalid() && cargo_dest != station) {
			Order bound{};
			bound.MakeGoToStation(cargo_dest);
			/* Left to load and unload as an ordinary stop would, because the
			 * walk skips any order that can do neither (Order::CanLoadOrUnload(),
			 * asked by OrderList::GetNextDecisionNode()). Written with "load
			 * nothing, unload nothing" -- which is what it does, since the rake
			 * never gets there -- the walk stepped straight over it and the
			 * whole thing said nothing at all. It is a name to be read, and it
			 * has to look like a stop to be read as one. */
			InsertOrder(rake, std::move(bound), 2);
		}
	}
}

/**
 * A coupling has produced a chain with no engine at its head -- an engine
 * that came in nose first with wagons behind it, so that the joined list
 * reads wagon, engine, partner. That is a rake with an engine riding inside
 * it, and the player's answer is to leave it exactly that: a rake, waiting
 * to be collected like any other, with the tow button in its window. What
 * it lacked was the waiting itself -- it stood there with no order at all,
 * so neither a collecting engine nor the tow could see it.
 *
 * At a station it waits the way a put-down rake waits; anywhere else the
 * wait alone is written on it, which is all a tow needs.
 *
 * @param chain       head of the headless chain
 * @param load_type   how the wagons load while they stand at a station (a
 *                    coupling leaves them not loading; a legacy import keeps
 *                    what the old game told them, see SettleLegacyImportedTrains())
 * @param unload_type how they unload there
 * @param cargo_dest  where the cargo they are to load is bound, or
 *                    StationID::Invalid() for no such hint
 */
void LeaveHeadlessChainWaiting(Train *chain, OrderLoadType load_type, OrderUnloadType unload_type, StationID cargo_dest)
{
	assert(chain->First() == chain && !chain->IsFrontEngine());

	chain->couple_claim = VehicleID::Invalid();
	chain->couple_target = VehicleID::Invalid();
	chain->flags.Reset(VehicleRailFlag::LeavingStation);
	chain->wait_counter = 0;

	/* A chain that is already standing in a stop the station knows about --
	 * a rake put down earlier and waiting, or one still filling up -- is
	 * about to be entered into the station afresh below. Two stops over the
	 * one chain is not a thing: the station would list it twice and the
	 * second payment would be opened over the first, which is the assert in
	 * PrepareUnload(). So the stop it is in is put to rest first, the way a
	 * splice puts one to rest, and the fresh one is started over it as it
	 * now is. The coupling that calls this never arrives here mid-stop (the
	 * splice settled both halves already), so this is for the rig command
	 * that asks for the wait on whatever it finds outside a depot. */
	SettleLoadingBeforeSplice(chain);

	/* At a station only if its leading end really stands on a platform of
	 * it: entering a station is asked of the leading end (BeginLoading()
	 * insists on it), and a chain hanging off the end of its platform onto
	 * the points, as a legacy import can bring in, has a leading end that
	 * is not on one. That chain waits the open-track way instead. */
	StationID at = StationUnderChain(chain);
	if (at != StationID::Invalid() && !IsRailStationTileOfStation(chain->GetMovingFront()->tile, at)) at = StationID::Invalid();
	if (at != StationID::Invalid()) {
		LeaveRakeWaitingAtStation(chain, at, load_type, unload_type, cargo_dest);
		TrainEnterStation(chain, at);
	} else {
		chain->current_order.Free();
		chain->current_order.SetWaitForCouple(true);
		chain->SetDestTile(INVALID_TILE);
	}
	/* It keeps the ground under itself and nothing else, like every rake. */
	FreeTrainTrackReservation(chain);
	chain->ReserveTrackUnderConsist();
	InvalidateWindowData(WindowClass::VehicleView, chain->index);

	if (_show_train_orientation) {
		IConsolePrint(CC_INFO, "Rada na ({},{}): bez cela (masinka uvnitr) - ceka na spojeni {}",
				TileX(chain->tile), TileY(chain->tile),
				at == StationID::Invalid() ? std::string("na siré trati") : fmt::format("u stanice {}", at));
	}
}

/**
 * The rail depot of the train's own company nearest to where it stands that
 * it can run in and out of, for SettleLegacyImportedTrains().
 * @param t the train
 * @param[out] tier which reading of "can use" found it: 0 under its own
 *                  power, 1 by the head engine's rails, 2 any depot at all
 * @return the depot tile, or INVALID_TILE when the company has no rail depot
 */
static TileIndex NearestDepotForImportedTrain(const Train *t, int &tier)
{
	/* Three readings of "a depot it can use", tried in turn: one the whole
	 * train can run in and out of under its own power; failing that, one on
	 * the rails the head engine was built for -- a train led by a powerless
	 * dummy engine (the Czech sets' "invisible" engine, with the power in a
	 * wagon behind it) can run on nothing by the first reading, yet it ran in
	 * the old game and stands on its rails now; failing that, any depot of
	 * the company, so the train is at least somewhere the player can find
	 * it. Which reading answered is reported, so he knows to look. */
	for (tier = 0; tier < 3; tier++) {
		TileIndex best = INVALID_TILE;
		uint best_distance = UINT_MAX;
		for (const Depot *d : Depot::Iterate()) {
			TileIndex tile = d->xy;
			if (!IsRailDepotTile(tile) || !IsTileOwner(tile, t->owner)) continue;
			RailType rt = GetRailType(tile);
			switch (tier) {
				case 0: if (!t->compatible_railtypes.Test(rt) || !HasPowerOnRail(t->railtypes, rt)) continue; break;
				case 1: if (!t->railtypes.Test(rt) && !HasPowerOnRail(t->railtypes, rt)) continue; break;
				default: break;
			}
			uint distance = DistanceManhattan(t->tile, tile);
			if (distance < best_distance) {
				best_distance = distance;
				best = tile;
			}
		}
		if (best != INVALID_TILE) return best;
	}
	return INVALID_TILE;
}

/**
 * Put the trains a legacy import brought in where the player asked for them:
 * see the comment on _sl_legacy_decouple_import (saveload.cpp).
 *
 * Every train with an engine goes, stopped, into the nearest depot of its
 * company that it can use -- the player wants to look each one's orders over
 * and let it out himself, one at a time, rather than have a hundred trains
 * set off at once under orders that were translated from another game's. A
 * train that was mid-stop at a platform is taken out of the station's books
 * first, the way a splice takes one out, so the station is not left waiting
 * on a train that is no longer there. Its live order is emptied: starting
 * from the depot it picks up the order its place in the list names, which
 * is the one it was on, translated.
 *
 * Every headless rake -- wagons the old game had put down to be collected --
 * stays exactly where it is and is given our wait where it stands, under
 * the loading the old game had told it: a rake filling up goes on filling
 * up and is collected when it is done, one standing ready is ready. Its own
 * list of orders from the old game (that fork's rakes carried one) is let
 * go: ours writes a rake's list afresh, in our shape, as it puts it down.
 * Free wagons standing in a depot are left as they are, like any other.
 *
 * Road vehicles, ships and aircraft are not touched; they go on as they
 * were. Everything done here is said in the console, train by train, so the
 * player can find each one.
 *
 * Runs after the vehicles' caches are built (AfterLoadVehiclesPhase2(), which
 * is what makes the rail types a train can use known) and after every rail
 * reservation on the map has been let go (AfterLoadLegacyDecoupleImportMap()).
 */
/**
 * Whether the trains of an imported old game are stood stopped in the nearest depot (the player, 16. 10.: "leave the
 * trains in the depot and I let them out one by one"); else they stay on their way as the other vehicles do (the
 * player, 17. 11.: "the load of a save of 0.10.4 leaves the trains in the depot now. try to leave the trains on their
 * way. the other vehicles are on their way already"). The console: 'legacyimport depo'.
 */
bool _legacy_import_trains_to_depot = false;

void SettleLegacyImportedTrains()
{
	uint on_way = 0;
	uint to_depot = 0;
	uint stayed = 0;
	uint rakes = 0;
	uint rakes_in_depot = 0;
	uint crashed = 0;
	uint pushed = 0;

	/* A train of the old game that ran wagons first, its engine at the back
	 * pushing: the fork marked its head wagon as the head of a rake
	 * (LEGACY_GVSF_FRONT_WAGON, afterload.cpp), so it came in as a headless
	 * rake with its engine at the end of the list -- ours has a rake wait to be
	 * collected, and the player sat in the cab of a "wagon" that could not be
	 * driven (červenej jihlava.sav: seven of them, the engine always last). Ours
	 * writes such a train engine first, driving backwards; turned round so here,
	 * nothing moving on the ground, and it is a train again, with the orders and
	 * the place in them it had. An engine standing in the middle of a chain is
	 * not a train either way round and stays a rake. */
	std::vector<Train *> pushed_rakes;
	for (Train *t : Train::Iterate()) {
		if (t->First() != t || !t->IsFreeWagon() || t->vehstatus.Test(VehState::Crashed)) continue;
		const Train *last = t;
		for (const Train *u = t; u != nullptr; u = u->GetNextVehicle()) last = u;
		if (last != t && last->IsEngine() && !last->IsRearDualheaded()) pushed_rakes.push_back(t);
	}
	for (Train *t : pushed_rakes) {
		SettleLoadingBeforeSplice(t);
		if (t->current_order.IsType(OT_LOADING)) t->current_order.Free();
		Train *head = MakeEngineLeadTheList(t);
		if (head == t || !head->IsFrontEngine()) continue;
		const bool backwards = head->vehicle_flags.Test(VehicleFlag::DrivingBackwards);
		TransferTrainIdentity(t, head);
		head->vehicle_flags.Set(VehicleFlag::DrivingBackwards, backwards);
		NormaliseTrainHead(head);
		pushed++;
		IConsolePrint(CC_INFO, "Prenos stare hry: rada na ({},{}) s masinkou vzadu ({}) je vlak {}, masinka tlaci.",
				TileX(head->tile), TileY(head->tile), GetString(STR_ENGINE_NAME, head->engine_type), head->unitnumber);
	}

	for (Train *t : Train::Iterate()) {
		if (!t->IsFrontEngine() && !t->IsFreeWagon()) continue;

		if (t->vehstatus.Test(VehState::Crashed)) {
			crashed++;
			continue;
		}

		if (!t->IsFrontEngine()) {
			/* A rake. What the old game told its wagons to do where they
			 * stand is read off its live order if that is a stop, else off
			 * the first station order of its own list; and the first order
			 * naming another station says where its load is bound. Then the
			 * old list goes and the wait is written afresh. */
			OrderLoadType load_type = OrderLoadType::NoLoad;
			OrderUnloadType unload_type = OrderUnloadType::NoUnload;
			StationID at = StationUnderChain(t);
			StationID cargo_dest = StationID::Invalid();
			bool from_live = t->current_order.IsType(OT_GOTO_STATION) || t->current_order.IsType(OT_LOADING);
			if (from_live) {
				load_type = t->current_order.GetLoadType();
				unload_type = t->current_order.GetUnloadType();
			}
			if (t->orders != nullptr) {
				for (const Order &o : t->orders->GetOrders()) {
					if (!o.IsType(OT_GOTO_STATION) && !o.IsType(OT_IMPLICIT)) continue;
					if (!from_live && o.IsType(OT_GOTO_STATION)) {
						load_type = o.GetLoadType();
						unload_type = o.GetUnloadType();
						from_live = true;
					}
					if (cargo_dest == StationID::Invalid() && o.GetDestination().ToStationID() != at && Station::IsValidID(o.GetDestination().ToStationID())) {
						cargo_dest = o.GetDestination().ToStationID();
					}
				}
				DeleteVehicleOrders(t);
			}

			if (t->IsInDepot()) {
				t->current_order.Free();
				rakes_in_depot++;
				continue;
			}

			LeaveHeadlessChainWaiting(t, load_type, unload_type, cargo_dest);
			rakes++;
			IConsolePrint(CC_INFO, "Prenos stare hry: rada vozu na ({},{}) {} ceka na spojeni{}.",
					TileX(t->tile), TileY(t->tile),
					at == StationID::Invalid() ? std::string("na siré trati") : fmt::format("ve stanici {}", GetString(STR_STATION_NAME, at)),
					t->current_order.IsFullLoadOrder() ? std::string(", az se naplni") : std::string());
			continue;
		}

		/* A train with an engine stays where it is and goes on, as the road vehicles, ships and aircraft do: every
		 * reservation of the map was let go (AfterLoadLegacyDecoupleImportMap()), so it books the track under itself
		 * and, out on the line, its way on from there -- as a train that turned round does. Its live order, emptied
		 * if it was one of the old game's own kinds, is picked up again from its list by its index. */
		if (!_legacy_import_trains_to_depot) {
			if (!IsWholeTrainInsideDepot(t)) {
				t->ReserveTrackUnderConsist();
				if (!t->vehstatus.Test(VehState::Stopped) && !t->current_order.IsType(OT_LOADING)) TryPathReserve(t, true, false);
			}
			on_way++;
			IConsolePrint(CC_INFO, "Prenos stare hry: vlak {} ({}) na ({},{}) zustava na trase{}.", t->unitnumber, GetString(STR_ENGINE_NAME, t->engine_type),
					TileX(t->tile), TileY(t->tile), t->IsInDepot() ? " (v depu)" : "");
			continue;
		}

		/* A train with an engine: into a depot, stopped. */
		TileIndex from = t->tile;
		int tier = 0;
		TileIndex depot = t->IsInDepot() ? t->tile : NearestDepotForImportedTrain(t, tier);
		if (depot == INVALID_TILE) {
			/* The company has no rail depot at all: the train stays where it
			 * is, stopped, and the player is told to see to it. */
			SettleLoadingBeforeSplice(t);
			if (t->current_order.IsType(OT_LOADING)) t->current_order.Free();
			t->vehstatus.Set(VehState::Stopped);
			t->cur_speed = 0;
			t->subspeed = 0;
			stayed++;
			IConsolePrint(CC_WARNING, "Prenos stare hry: vlak {} ({}) na ({},{}): firma nema zadne depo - zastaven na miste.",
					t->unitnumber, GetString(STR_ENGINE_NAME, t->engine_type), TileX(from), TileY(from));
			continue;
		}

		/* Out of the station's books if it was mid-stop there. */
		SettleLoadingBeforeSplice(t);

		/* The same placing a freshly built engine gets (CmdBuildRailVehicle()). */
		DiagDirection dir = GetRailDepotDirection(depot);
		int x = TileX(depot) * TILE_SIZE + _vehicle_initial_x_fract[dir];
		int y = TileY(depot) * TILE_SIZE + _vehicle_initial_y_fract[dir];
		for (Train *u = t; u != nullptr; u = u->Next()) {
			u->tile = depot;
			u->direction = DiagDirToDir(dir);
			u->x_pos = x;
			u->y_pos = y;
			u->z_pos = GetSlopePixelZ(x, y, true);
			u->track = Track::Depot;
			u->vehstatus.Set(VehState::Hidden);
			u->cur_speed = 0;
			u->subspeed = 0;
			u->progress = 0;
			u->flags.Reset(VehicleRailFlag::Reversing);
			u->flags.Reset(VehicleRailFlag::Stuck);
			u->flags.Reset(VehicleRailFlag::LeavingStation);
			u->flags.Reset(VehicleRailFlag::Reversed);
			u->UpdatePosition();
			u->UpdateViewport(true, true);
		}
		/* And what arriving in a depot does to the head (VehicleEnterDepot()). */
		t->vehstatus.Set(VehState::Stopped);
		t->wait_counter = 0;
		t->force_proceed = TFP_NONE;
		t->current_order.Free();
		t->SetDestTile(TileIndex{});
		t->ConsistChanged(CCF_ARRANGE);
		to_depot++;

		if (from == depot) {
			IConsolePrint(CC_INFO, "Prenos stare hry: vlak {} uz stal v depu ({},{}) - zastaven.", t->unitnumber, TileX(depot), TileY(depot));
		} else {
			std::string_view note = tier == 0 ? "" : tier == 1 ? " (vlak sam nema vykon - depo podle kolejí jeho masinky)" : " (zadne depo na jeho kolejich - nejblizsi depo firmy, zkontroluj)";
			IConsolePrint(tier == 0 ? CC_INFO : CC_WARNING, "Prenos stare hry: vlak {} ({}) z ({},{}) do depa ({},{}), {} poli daleko - zastaven{}.",
					t->unitnumber, GetString(STR_ENGINE_NAME, t->engine_type), TileX(from), TileY(from), TileX(depot), TileY(depot), DistanceManhattan(from, depot), note);
		}
	}

	IConsolePrint(CC_INFO, "Prenos stare hry: {} vlaku zustalo na trase, {} zastaveno v depech, {} zastaveno na miste (bez depa), {} rad vozu ceka na spojeni, {} volnych vozu v depech, {} havarovanych ponechano, {} rad s masinkou vzadu z nich vlakem.",
			on_way, to_depot, stayed, rakes, rakes_in_depot, crashed, pushed);
}

/**
 * Where does what this train coupled on the way begin?
 *
 * The player's second answer to "what stays on" is not a number of wagons but
 * "what I came with": the train drops exactly what it coupled, at the coupling
 * that joined it. Counting wagons cannot say that -- a locomotive at both ends
 * of a train reads as an engine like any other, and the count's rule "the
 * second train begins at its engine" cuts such a train behind its own front
 * engine. So the coupling writes the join down, as a mark on the first
 * vehicle of the part it hung on (VehicleRailFlag::CoupledHere), and this
 * reads it back: the first marked unit behind the head. A train that coupled
 * several times has several marks, and the first one is where everything it
 * coupled begins, so "the whole train" is the train as it left its shed.
 *
 * The mark rides with the vehicle through save and load, walks with the join
 * when the list is turned round (ReverseConsistOrder()), is copied when the
 * vehicle is replaced (autoreplace), and is wiped when the player rebuilds the
 * train by hand in a depot (CmdMoveRailVehicle()) -- a rebuilt train has no
 * "what I came with" any more.
 *
 * @param v head of the train
 * @return the first unit behind the head that a coupling put there, or
 *         nullptr if nothing is remembered
 */
/**
 * See that a chain about to be cut off comes out led by the engine that is
 * the train: the one carrying a dormant identity (orders, number, name --
 * see keep_absorbed_identity in TryConsistSplice()).
 *
 * A train picked up off its far end lies the other way round in the joined
 * list, its head engine last. Cut off whole, the chain starts with its rear
 * locomotive, and the splice makes that one the front engine and hands it a
 * fresh number, while the real identity sleeps on the engine at the tail: the
 * player's train comes back as a nameless one with no orders. The same rule as
 * for the two heads of a multiple unit (SwapDualHeadRoles()): the identity goes
 * with whichever engine leads. Done before the cut, so the splice finds a head
 * that already has a number and hands out none.
 *
 * @param split_point the first vehicle of the chain about to be cut off
 */
static void LetIdentityLeadDroppedChain(Train *split_point)
{
	if (!split_point->IsEngine() || split_point->IsArticulatedPart() || split_point->unitnumber != 0) return;
	for (Train *u = split_point->Next(); u != nullptr; u = u->Next()) {
		if (u->IsEngine() && !u->IsRearDualheaded() && !u->IsArticulatedPart() && u->unitnumber != 0) {
			if (_show_train_orientation) {
				IConsolePrint(CC_INFO, "  identita vlaku {} prechazi z clanku {} na vedouci masinku {}", u->unitnumber, u->index.base(), split_point->index.base());
			}
			TransferTrainIdentity(u, split_point);
			return;
		}
	}
}

Train *FindCoupledBoundary(Train *v)
{
	for (Train *u = v->GetNextUnit(); u != nullptr; u = u->GetNextUnit()) {
		if (u->flags.Test(VehicleRailFlag::CoupledHere)) return u;
	}
	return nullptr;
}

/**
 * Decouple a stopped train down to its front @p keep_count "real"
 * (non-articulated-part) vehicles, splitting the rest off into a new
 * standalone train left behind. Called from #TrainLocoHandler the moment
 * the train stands loading at the station its decouple order names --
 * on arrival, not on departure. The engine has no reason to sit through
 * a load that belongs to the wagons it is leaving: they load perfectly
 * well on their own, and once split off, that is exactly what they do.
 * What the kept part itself has to load or unload here, it still does,
 * through the rest of its own stop; a light engine has nothing and goes.
 * See FEATURE_DESIGN_COUPLING_TOW.md.
 *
 * If @p keep_count is 0 or is not achievable with the train's current
 * length (e.g. the consist has since been shortened, or it's a
 * multiheaded engine that can't be split at that point), this silently
 * does nothing rather than failing loudly - the order's decouple count is
 * a per-order setting that can outlive changes to the consist it was set
 * on, similar to how e.g. full-load orders don't error on a consist that
 * can never fill up. Doing nothing is also what makes calling this every
 * loading tick safe: the first call splits, every later one finds the
 * train already at its kept length and bows out.
 *
 * Right after the split, the left-behind remainder is given a synthetic
 * "wait to couple" order at the station it's still standing on, so it
 * immediately reads as "Waiting for couple" (rather than "No orders") and
 * is ready to accept a partner the moment one becomes adjacent -- matching
 * the mental model that a decoupled remainder is always left in a state
 * ready to be picked up again. See FEATURE_DESIGN_COUPLING_TOW.md.
 *
 * A timetabled stay on the decouple order belongs to the wagons, not to the
 * engine: the point of the stay is that the rake stands out a spell at the
 * platform -- idle, taking no cargo away from the platform next door and
 * offering itself to nobody -- while the engine goes and works other rakes.
 * So the stay is handed to the rake as @p hold_ticks: it stands inert for
 * that long (see Train::Tick()) before it starts the job it was left with,
 * and the engine is released from the timetabled wait by the caller.
 *
 * @param v          front of the consist standing at its decouple stop
 * @param keep_count number of vehicles to keep at the front
 * @param whole_train drop exactly what the train coupled instead (see
 *                   FindCoupledBoundary()); falls back to keeping nothing
 *                   when no coupling is remembered
 * @param hold_ticks how long the put-down rake stands idle before it starts
 *                   its job -- the decouple order's timetabled stay
 * @param cargo_dest where the cargo the put-down wagons are to load is bound,
 *                   or StationID::Invalid() for no such hint; see
 *                   Order::decouple_cargo_dest
 * @return whether the train was actually split
 */
/**
 * Sell a rake of wagons an order has just put down, for what the player would
 * be paid for selling them by hand.
 *
 * The ordinary sell command does it, which is the whole point: the price, the
 * expense line and the windows are the ones the player already knows, and a
 * rake sold this way is worth exactly what the same rake sold in a shed is
 * worth. Nothing here is scrap -- that is the train sale, which is a different
 * thing at a different price (see CmdSellTrainForScrap()).
 *
 * @param rake head of the headless chain to sell
 * @return whether it was sold
 */
static bool SellDroppedRake(Train *rake, Money *paid)
{
	AutoRestoreBackup cur_company(_current_company, rake->owner);

	UnitID number = rake->unitnumber;
	TileIndex where = rake->tile;
	/* Wagons or a whole train: the same sale either way, and the line says
	 * which it was rather than calling a train a rake of wagons. */
	const char *what = rake->IsFrontEngine() ? "vlak" : "odlozene vagonky";

	/* First whatever is riding on it, then it. A wagon with a lorry on its
	 * back is not for sale -- the lorry would be left standing on nothing --
	 * and that rule is right where the player is doing the selling: he gets it
	 * off first. Here nobody can. This is a sale that has already been made,
	 * being carried out in a shed by an engine sent to do it, and the refusal
	 * left the whole train standing there sold and unsellable, which is what
	 * the player found twice. The lorries go the way they go whenever the
	 * wagon under them goes (UnlinkCarriedRoadVehicle()), and the record says
	 * so for each of them. The player's own words: "nejdriv auta, pak vlak". */
	for (Train *u = rake; u != nullptr; u = u->Next()) {
		if (u->carrying != VehicleID::Invalid()) UnlinkCarriedRoadVehicle(u);
	}
	CommandCost cost = ExtractCommandCost(Command<Commands::SellVehicle>::Do(DoCommandFlag::Execute, rake->index, true, false, ClientID::Invalid));
	if (cost.Failed()) {
		if (_show_train_orientation) {
			IConsolePrint(CC_ERROR, "Vlak {}: {} prodat nejde - {}", number, what, GetString(cost.GetErrorMessage()));
		}
		/* Into the record, not only the console. A sale that does not happen
		 * leaves something standing in a shed marked sold, which nothing in the
		 * game will touch again -- and the reason it was refused is the whole
		 * of what tells us why. It is the one thing the player could not see
		 * when this happened to him. */
		LogAnomaly("Vlak {}: {} na ({},{}) PRODAT NEJDE - {}. Zustava stat prodane", number, what,
				TileX(where), TileY(where), GetString(cost.GetErrorMessage()));
		return false;
	}
	/* What the sale fetched, so that whoever asked for it can say so. A sale
	 * costs a negative amount -- money coming in -- and the figure the player
	 * reads is that turned round. */
	if (paid != nullptr) *paid = -cost.GetCost();
	if (_show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: {} PRODAN na ({},{}) za {}", number, what, TileX(where), TileY(where), -cost.GetCost());
	}
	return true;
}

bool TryDecoupleAtStation(Train *v, uint8_t keep_count, bool whole_train, OrderLoadType load_type, OrderUnloadType unload_type, uint16_t hold_ticks, StationID cargo_dest, bool sell)
{
	if (v->vehstatus.Test(VehState::Crashed) || v->IsWrecked()) return false;
	/* At another company's station or on its tracks only with its leave (rail_sharing.h). */
	if (!RailSharingMayDetachHere(v)) {
		SayOnChange(v, fmt::format("Vlak {}: odpojeni - cizi koleje, majitel odpojovani nedovolil", v->unitnumber));
		return false;
	}

	/* Said on the way in, not only on the way out: a refusal tells you what
	 * the train looked like when it was refused, which is no help at all if
	 * the wagons went somewhere else before anyone asked. */
	if (_show_train_orientation) {
		std::string chain;
		for (const Train *u = v; u != nullptr; u = u->Next()) {
			chain += fmt::format(" {}{}", u->index.base(), u->IsEngine() ? "M" : (u->IsWagon() ? "v" : "?"));
		}
		SayOnChange(v, fmt::format("Vlak {}: odpojeni zadano - nechat {} vozu, cely vlak {}, seznam:{}",
				v->unitnumber, keep_count, whole_train ? "ano" : "ne", chain));
	}

	/* "The whole train" is a place in the list, not a count. Where that place
	 * is not written down there is nothing to keep but the engine, which is
	 * what a count of nought says -- and what the player asked for, once told
	 * the memory is gone. */
	Train *boundary = whole_train ? FindCoupledBoundary(v) : nullptr;
	if (whole_train && boundary == nullptr) {
		keep_count = 0;
		if (_show_train_orientation) {
			IConsolePrint(CC_WARNING, "Vlak {}: odpojit cely vlak - nevim, co bylo pripojeno, odpojuji vse za masinkou", v->unitnumber);
		}
	}

	if (_show_train_orientation) {
		/* How much of the train's cargo is settled and how much is mid-action
		 * (reserved off the station, staged for unloading). Anything not
		 * settled here is exactly what the splice's cargo bookkeeping cannot
		 * survive -- printed so a run shows whether that state was even
		 * reached. */
		uint total = 0, settled = 0;
		for (const Train *u = v; u != nullptr; u = u->Next()) {
			total += u->cargo.TotalCount();
			settled += u->cargo.ActionCount(VehicleCargoList::MoveToAction::Keep);
		}
		if (total != 0 || settled != 0) {
			IConsolePrint(CC_INFO, "Vlak {}: odpojeni u nakladky - naklad {} jednotek, v klidu {}", v->unitnumber, total, settled);
		}
	}

	/* Taking a train apart is the same work the move command does, and parts of
	 * that work ask the game which company is acting -- handing out a unit
	 * number to the half that becomes a train of its own reads it straight from
	 * _current_company. During a vehicle tick that is simply whatever ran last,
	 * which is regularly nobody at all, and asking the company list for "nobody"
	 * puts the game down on the spot. It is the same trap CmdCoupleTrains() is
	 * called through, and the same answer: say who is acting before acting. */
	AutoRestoreBackup cur_company(_current_company, v->First()->owner);

	/* The engine stays and is not counted; keep_count is wagons. Stepping by
	 * whole units rather than by vehicles is what makes that true of a
	 * double-headed engine too -- GetNextUnit() steps over its rear half and
	 * over articulated parts, so the split can never land inside one. */
	Train *split_point = v->GetNextUnit();
	for (uint8_t i = 0; i < keep_count && split_point != nullptr; i++) {
		split_point = split_point->GetNextUnit();
	}
	if (boundary != nullptr) split_point = boundary;

	/* Two trains running as one come apart where the second one begins: at
	 * its engine, which rides along as a wagon of the first (its identity
	 * dormant on it, see keep_absorbed_identity in TryConsistSplice()). Counted
	 * by wagons the split would land inside the first train's own multiple
	 * unit -- a car between its two heads -- and the game rightly refuses to
	 * cut there, so "decouple all" on a joined pair did nothing at all. The
	 * count still says how many of the first train's own wagons stay; it can
	 * never reach into the second train. */
	Train *absorbed = nullptr;
	for (Train *u = v->Next(); u != nullptr; u = u->Next()) {
		if (u->IsArticulatedPart()) continue;
		if (!u->IsEngine() && !u->IsRearDualheaded()) continue;
		if (u == v->other_multiheaded_part) continue;
		absorbed = u;
		break;
	}
	auto at_or_after = [](const Train *from, const Train *what) {
		for (const Train *u = from; u != nullptr; u = u->Next()) {
			if (u == what) return true;
		}
		return false;
	};
	/* A remembered coupling is the one place the count's guesswork must not
	 * move: the engine it would stop at may be the train's own rear
	 * locomotive. */
	if (boundary == nullptr && absorbed != nullptr && (split_point == nullptr || at_or_after(absorbed, split_point))) split_point = absorbed;
	/* The head's own rear head can never be left behind: a cut that would
	 * strand it is moved to the second train, or is no cut at all. */
	if (split_point != nullptr && v->other_multiheaded_part != nullptr && at_or_after(split_point, v->other_multiheaded_part)) {
		split_point = boundary != nullptr ? boundary : absorbed;
	}
	if (split_point != nullptr && split_point->IsRearDualheaded()) {
		/* The second train lies the other way round in the list, rear head
		 * first: it was turned round to meet the first one end to end. A
		 * chain has to start with an engine, so its two heads swap roles
		 * first -- the one that will lead the put-down train becomes its
		 * front, and takes the dormant identity with it. */
		SwapDualHeadRoles(split_point->other_multiheaded_part, split_point);
	}

	/* Nothing behind what is kept, so there is nothing to leave here. */
	if (split_point == nullptr) return false;

	LetIdentityLeadDroppedChain(split_point);

	/* The split is now certain, so the loading stop it happens in the middle
	 * of is put to rest first -- asked any earlier, this would cancel the
	 * loading of a train that is not being taken apart at all, since this
	 * function is asked every loading tick and bows out above when there is
	 * nothing to leave. Both halves get their stop back afresh right after:
	 * the engine below, over what it still is; the put-down rake through the
	 * ordinary arrival TrainEnterStation() gives it. */
	SettleLoadingBeforeSplice(v);

	/* Which end leads belongs to the whole train and has to be handed on to the
	 * part being put down before the front engine's own copy is reset below. */
	bool was_driving_backwards = v->vehicle_flags.Test(VehicleFlag::DrivingBackwards);

	/* Release the whole train's current reservation before splitting,
	 * not just what's about to become each half's own footprint. A
	 * train stopped at a station commonly holds a PBS reservation
	 * extending some distance beyond its own physical body (the normal
	 * "safe waiting position" lookahead) -- TryConsistSplice() below
	 * only ever re-asserts reservation for each new consist's own
	 * tiles (via ReserveTrackUnderConsist()), so any such excess was
	 * never released by anything and just sat there, phantom, forever
	 * (visible in-game as a reserved-looking track segment past the
	 * decoupled wagons with nothing on it) -- and then confused later
	 * pathfinding attempts that ran into it. v is still one whole train
	 * with a normal front engine here, so this safely clears
	 * everything; TryConsistSplice() re-reserves exactly what each half
	 * actually needs from a clean slate right after. See
	 * FEATURE_DESIGN_COUPLING_TOW.md. */
	FreeTrainTrackReservation(v);

	CommandCost cut = TryConsistSplice(DoCommandFlag::Execute, split_point, nullptr, true);
	if (cut.Failed()) {
		if (_show_train_orientation) {
			IConsolePrint(CC_ERROR, "Vlak {}: deleni odmitnuto u clanku {}: {}", v->unitnumber, split_point->index.base(), GetString(cut.GetErrorMessage()));
		}
		return false;
	}
	/* The cut is that join undone; nothing is joined in front of a head. */
	split_point->flags.Reset(VehicleRailFlag::CoupledHere);
	if (whole_train) {
		/* Once. This is asked every loading tick, and a count keeps asking
		 * harmlessly -- at its kept length the train splits into nothing. A
		 * cut at the join has no such rest: the join is gone, and asked again
		 * the order would read "nothing remembered", fall back to nought and
		 * take the train's own wagons off it. So the stop's copy of the order
		 * stops asking; the real order is untouched. */
		v->current_order.SetDecouple(false);
		if (_show_train_orientation) {
			IConsolePrint(CC_INFO, "Vlak {}: odpojen cely pripojeny vlak - rez u clanku {}", v->unitnumber, split_point->index.base());
		}
	}

	/* The engine keeps the front of the list and the wagons it is leaving are
	 * everything behind it, so whichever way the train came in, the way out is
	 * the end the engine is on.
	 *
	 * That matters for a train that reversed in. It drove in led by its last
	 * vehicle, and going on being led by its last vehicle now means being led
	 * straight at the wagons it has just put down -- a headless rake, which the
	 * route search treats as solid, so no route out exists at all and the
	 * engine simply stands there waiting for a path that can never come.
	 * Leading with its own end instead takes it back out the way it came in,
	 * which is the only way out of a platform it backed into.
	 *
	 * Nothing is turned round on the ground by this. A train that reverses in
	 * is already sitting with its nose pointing back out; driving backwards is
	 * the state of leading with the other end, and that state is what ends
	 * here. For a train that arrived nose first there was never anything to
	 * change. Coupling settles the same question the same way at its end -- see
	 * CmdCoupleTrains(). */
	if (was_driving_backwards) {
		/* Changing which end leads is not only a flag. When the game starts a train
		 * driving the other way, it also walks every vehicle: the uphill/downhill
		 * bookkeeping turns round with the direction of travel, and each vehicle is
		 * re-entered on its tile so it knows again which track it is standing on.
		 * Flipping the flag without that work leaves each vehicle carrying the track it
		 * had for the old direction, and a few tiles later a wagon steps onto a tile
		 * that does not offer the track its neighbour claims to be on -- which is the
		 * crash the movement code's assertion reports. This is why a train that arrived
		 * here led by its far end -- after a reverse-out departure, typically -- blew up
		 * on decoupling while one that arrived engine first never did: for the latter
		 * the flag change is a no-op. */
		v->vehicle_flags.Reset(VehicleFlag::DrivingBackwards);
		for (Train *u = v; u != nullptr; u = u->Next()) {
			if (u->gv_flags.Any({GroundVehicleFlag::GoingUp, GroundVehicleFlag::GoingDown})) {
				u->gv_flags.Flip({GroundVehicleFlag::GoingUp, GroundVehicleFlag::GoingDown});
			}
			UpdateStatusAfterSwap(u, false);
		}
	}
	v->flags.Reset(VehicleRailFlag::Reversing);
	v->ConsistChanged(CCF_TRACK);
	FreeTrainTrackReservation(v);
	v->ReserveTrackUnderConsist();

	/* The kept part goes on standing in its loading stop only for its own
	 * cargo work -- the settle before the split took the whole old consist's
	 * work out of flight, and this stages exactly the kept share of it again.
	 *
	 * "Its own cargo work" means the wagons that stayed on. An engine that
	 * kept none goes, whatever a NewGRF says about its capacity -- a steam
	 * engine's tender reads as cargo room under some sets, and asking "can
	 * anything aboard carry?" instead of "did any wagons stay?" left exactly
	 * such an engine standing at the platform, waiting to fill its own
	 * firebox with a cargo the station never had. The vanilla engine has no
	 * capacity, so the same save without the set behaved -- which is how the
	 * player caught the question being the wrong one. And a kept part whose
	 * wagons cannot hold anything (a brake van, say) has no cargo work
	 * either. The stop is re-armed only when wagons stayed and something
	 * aboard can actually be filled or emptied; everything else gets the
	 * finished mark outright and leaves through the ordinary departure. */
	if (v->current_order.IsType(OT_LOADING) && v->cargo_payment == nullptr &&
			Station::IsValidID(v->last_station_visited)) {
		bool can_carry = false;
		for (const Train *u = v; u != nullptr; u = u->Next()) {
			if (u->cargo_cap != 0) {
				can_carry = true;
				break;
			}
		}
		if (v->GetNextUnit() != nullptr && can_carry) {
			PrepareUnload(v);
		} else {
			v->vehicle_flags.Set(VehicleFlag::LoadingFinished);
		}
	}

	Train *remainder = split_point->First();

	/* What has just been put down may be a whole train lying the other way
	 * round in the list, with its engine at the tail.
	 *
	 * That is not a mistake anybody made; it is how it was picked up. Coupling
	 * has to put the two halves into the list in the order they physically
	 * stand on the track, and when a train is collected off the end that faces
	 * the collecting engine, its own list order is the reverse of the joined
	 * train's. Nothing put it back, because while it was being carried nothing
	 * needed it to: it was somebody else's wagons.
	 *
	 * Now it is a train again, and everything in the game that asks "is this a
	 * train" asks the head of the list and nothing else. Left as it is, it is a
	 * nameless set of wagons standing at a platform -- which is exactly what
	 * was seen, and only ever on the platforms where the two met that way
	 * round.
	 *
	 * So the list is turned round. Nothing moves: the vehicles stay on the
	 * tiles they are standing on and only their order in the list changes,
	 * which is the whole of what ReverseConsistOrder() does. Two things have to
	 * follow it, and both are bookkeeping about the list rather than about the
	 * ground: each vehicle's recorded facing, which is expressed as "towards
	 * the one ahead of me in the list", and which end leads, which is expressed
	 * as "the head" or "the tail". The physical end that leads has not changed,
	 * so the flag that names it by list position has to. */
	/* It leaves the same way round as the train it was part of. Which end leads
	 * is a property of the whole train, and the part being put down is still
	 * lying the way it was lying a moment ago.
	 *
	 * Written down before the list is turned round below, because that is what
	 * turns this round with it. */
	remainder->vehicle_flags.Set(VehicleFlag::DrivingBackwards, was_driving_backwards);

	/* MakeEngineLeadTheList reverses the list order when the engine is at the tail.
	 * ReverseConsistOrder (called inside) flips DrivingBackwards but does not fix
	 * per-vehicle GoingUp/GoingDown or re-register each vehicle on its tile -- the
	 * same omission that caused the engine-part explosion before the was_driving_backwards
	 * block above was added.  Detect the reversal by pointer identity and apply the
	 * same bookkeeping repair to the remainder immediately after. */
	Train *pre_reverse_remainder = remainder;
	remainder = MakeEngineLeadTheList(remainder);
	if (remainder != pre_reverse_remainder) {
		for (Train *u = remainder; u != nullptr; u = u->Next()) {
			if (u->gv_flags.Any({GroundVehicleFlag::GoingUp, GroundVehicleFlag::GoingDown})) {
				u->gv_flags.Flip({GroundVehicleFlag::GoingUp, GroundVehicleFlag::GoingDown});
			}
			UpdateStatusAfterSwap(u, false);
		}
	}

	/* Nobody has spoken for these wagons yet; whatever this vehicle was doing
	 * in an earlier life is over. */
	remainder->couple_claim = VehicleID::Invalid();

	/* What is put down is not always wagons. Two little trains can join to run
	 * as one big one, and when they come apart the one that was travelling as
	 * wagons is a train again -- it kept its orders all along (see
	 * TryConsistSplice) and now goes back to working through them.
	 *
	 * The order it was standing on when it was picked up is done: it waited
	 * there, it was collected, and it has been carried to wherever it is now.
	 * So it moves on to the next one. And if that next order names the very
	 * station it has just been put down at, it works through it here rather
	 * than driving off to reach somewhere it has never left -- the same lap
	 * round the station that collecting used to make. */
	if (remainder->IsFrontEngine()) {
		/* The other half of "drive away from what you put down": what was put
		 * down waits for the one that put it down to pull clear. Both halves
		 * stand a coupling's width apart the moment they come apart, and a
		 * dropped train that sets off after its own orders in the same breath
		 * -- towards the same throat, as a reverse-out delivery leaves it --
		 * runs straight into the back of the engine that dropped it. The rig
		 * caught exactly that, four times out of four. Written down as who it
		 * is waiting for, and let go by measure, not by timer: the moment the
		 * dropper is a couple of tiles away (or gone), the wait ends. See
		 * TrainLocoHandler(). */
		remainder->couple_claim = v->index;

		/* It was running when it was collected -- a braked train is never
		 * offered for coupling, see IsWaitingToBeCoupled() -- and it was
		 * braked for the ride (TryConsistSplice()). Put down, it runs again. */
		remainder->vehstatus.Reset(VehState::Stopped);

		remainder->ConsistChanged(CCF_TRACK);

		if (_show_train_orientation) {
			IConsolePrint(CC_INFO, "Vlak {}: odlozen - hlava clanek {} na ({},{}) {}, rozkazu {}, c.{}/{}", remainder->unitnumber,
					remainder->index.base(), TileX(remainder->tile), TileY(remainder->tile),
					IsRailStationTile(remainder->tile) ? "nastupiste" : "mimo nastupiste",
					remainder->GetNumOrders(), remainder->cur_real_order_index, remainder->cur_implicit_order_index);
		}
		if (IsRailStationTile(remainder->tile) && remainder->GetNumOrders() != 0) {
			StationID station = GetStationIndex(remainder->tile);
			remainder->last_station_visited = station;
			remainder->DeleteUnreachedImplicitOrders();
			remainder->IncrementImplicitOrderIndex();
			remainder->UpdateRealOrderIndex();

			const Order *next = remainder->GetOrder(remainder->cur_real_order_index);
			if (next != nullptr && next->IsType(OT_GOTO_STATION) && next->GetDestination().ToStationID() == station &&
					IsRailStationTileOfStation(remainder->GetMovingFront()->tile, station)) {
				remainder->current_order = *next;
				remainder->current_order.SetGoToCouple(false);
				remainder->current_order.SetWaitForCouple(false);
				TrainEnterStation(remainder, station);
			} else {
				UpdateVehicleTimetable(remainder, true);
				remainder->current_order.Free();
				remainder->SetDestTile(INVALID_TILE);
			}
		} else {
			remainder->current_order.Free();
			remainder->SetDestTile(INVALID_TILE);
		}

		FreeTrainTrackReservation(remainder);
		remainder->ReserveTrackUnderConsist();

		/* A decouple that works leaves no word in the log, which made twelve
		 * refusals on the next tick read as twelve failures. Both halves are
		 * named here, and with them the one thing a standing train must have:
		 * the ground under itself. Everything else's safety is that booking --
		 * a train that has let go of it is a train nobody's path search can
		 * see. */
		if (_show_train_orientation) {
			auto booked = [](const Train *chain) {
				uint held = 0, on = 0, parts = 0;
				for (const Train *u = chain; u != nullptr; u = u->Next()) {
					parts++;
					if (u->track == Track::Depot) continue;
					on++;
					if (GetReservedTrackbits(u->tile).Any()) held++;
				}
				return fmt::format("{} clanku, drzi {}/{} policek", parts, held, on);
			};
			IConsolePrint(CC_INFO, "Vlak {}: odpojeno - masinka: {}; odlozena rada: {}",
					v->unitnumber, booked(v), booked(remainder));
		}
		return true;
	}

	/* Any part of the rake on a platform makes it a rake left at that station.
	 * Asking only its head tile missed a rake whose end wagon stood a few
	 * pixels past the platform's mouth: a feeder pushing its pair onto a rake
	 * that had been put down at the near end joined on from outside the
	 * platform, and the grown rake -- half on the platform, all of it
	 * headless -- was registered nowhere. No collector saw it, no feeder saw
	 * it, and the next founding run started a second rake beside it. */
	TileIndex on_platform = INVALID_TILE;
	for (const Train *u = remainder; u != nullptr; u = u->Next()) {
		if (IsRailStationTile(u->tile)) {
			on_platform = u->tile;
			break;
		}
	}
	if (on_platform != INVALID_TILE) {
		StationID station = GetStationIndex(on_platform);
		LeaveRakeWaitingAtStation(remainder, station, load_type, unload_type, cargo_dest);

		/* Until the engine that put them down has pulled clear, the wagons
		 * are not on offer: a collector sent now would find the platform
		 * still occupied and no clean way onto either end of them. The
		 * dropper's name rides in couple_claim and the hold ends by measure
		 * -- see IsRakeHeldByDropper(); the first collector look after that
		 * clears the stale name off. Mirror of the dropped-train wait. */
		remainder->couple_claim = v->index;

		/* A timetabled stay holds the whole of the rake's life here back: it
		 * does not enter the station -- so it loads and unloads nothing --
		 * and it is nobody's to collect (see IsWaitingToBeCoupled()), until
		 * the time runs out in Train::Tick() or the player skips its order. */
		remainder->wait_counter = hold_ticks;
		if (hold_ticks == 0) {
			TrainEnterStation(remainder, station);
		} else {
			InvalidateWindowData(WindowClass::VehicleView, remainder->index);
		}

		/* Sold rather than left for a collector: the wagons are still an
		 * ordinary rake standing at an ordinary platform -- that is what makes
		 * a rescue engine able to come for them at all -- but a call is written
		 * on them, the same call the player writes by hand when he wants a rake
		 * taken away, and a mark saying what is to happen when it gets them to
		 * a shed. They are sold there, because a shed is where a vehicle is
		 * sold. See HandleRescueEngineInDepot().
		 *
		 * No ordinary collector will take them: a rake under this mark is not a
		 * partner (see IsTrainCouplePartner()), so the only engine that can
		 * come is one named outright, which is the tow. */
		if (sell) {
			remainder->rescue_deadline = TimerGameEconomy::date + RescueDeadlineDays();
			remainder->flags.Reset(VehicleRailFlag::RescueGivenUp);
			remainder->current_order.SetWaitForCouple(true);
			remainder->vehicle_flags.Set(VehicleFlag::SoldForScrap);
			if (_show_train_orientation) {
				IConsolePrint(CC_INFO, "Vlak {}: odlozene vagonky na prodej - ceka na odtah na ({},{})",
						remainder->unitnumber, TileX(remainder->tile), TileY(remainder->tile));
			}
		}
	}

	if (_show_train_orientation) {
		auto booked = [](const Train *chain) {
			uint held = 0, on = 0, parts = 0;
			for (const Train *u = chain; u != nullptr; u = u->Next()) {
				parts++;
				if (u->track == Track::Depot) continue;
				on++;
				if (GetReservedTrackbits(u->tile).Any()) held++;
			}
			return fmt::format("{} clanku, drzi {}/{} policek", parts, held, on);
		};
		IConsolePrint(CC_INFO, "Vlak {}: odpojeno (rada na nastupisti) - masinka: {}; odlozena rada: {}",
				v->unitnumber, booked(v), booked(remainder));
	}
	return true;
}

/**
 * Honour the decoupling a depot order asked for, now that the train stands
 * whole inside the shed and nothing is walking along its consist.
 *
 * The depot version of TryDecoupleAtStation(), and much the plainer of the
 * two: everything is hidden on the one tile, so there is no geometry, no
 * reservation and no direction to sort out. The part put down stays stored in
 * the depot. A rake of wagons needs no orders there -- a headless chain shut
 * in a shed is not going anywhere, so standing there is the whole of what
 * waiting means for it, and a "go to couple" order naming this depot is how
 * it is fetched. A whole train put down is parked with its brake on instead:
 * it keeps its own orders and moves again when the player says so.
 *
 * @param v          front of the arriving consist
 * @param keep_count how many vehicles the departing train keeps
 * @param whole_train drop exactly what the train coupled instead; see
 *                    TryDecoupleAtStation()
 */
static void TryDecoupleAtDepot(Train *v, uint8_t keep_count, bool whole_train, bool sell)
{
	/* In another company's shed only with its leave (rail_sharing.h). */
	if (!RailSharingMayDetachHere(v)) return;
	/* Every way of doing nothing here says so. The player watched a train
	 * stand in a shed with its wagons still on it under an order that plainly
	 * said to put them down, and there was nothing to go on: four separate
	 * exits, all silent, and no way to tell from outside which one it took. */
	auto nic = [&](const char *proc) {
		if (_show_train_orientation) {
			IConsolePrint(CC_WARNING, "Vlak {}: v depu neodpojuji ({}), nechat si {}", v->unitnumber, proc, keep_count);
		}
	};

	if (v->vehstatus.Test(VehState::Crashed) || v->IsWrecked()) return nic("havarovany vlak");

	/* Same trap as every other consist surgery done from a vehicle tick:
	 * commands read whichever company happens to be current. */
	AutoRestoreBackup cur_company(_current_company, v->First()->owner);

	/* See the matching walk in TryDecoupleAtStation(): the engine is kept and
	 * never counted, and stepping by units keeps the split out of the middle of
	 * a double-headed engine. */
	Train *boundary = whole_train ? FindCoupledBoundary(v) : nullptr;
	if (whole_train && boundary == nullptr) {
		keep_count = 0;
		if (_show_train_orientation) {
			IConsolePrint(CC_WARNING, "Vlak {}: odpojit cely vlak - nevim, co bylo pripojeno, odpojuji vse za masinkou", v->unitnumber);
		}
	}
	Train *split_point = v->GetNextUnit();
	for (uint8_t i = 0; i < keep_count && split_point != nullptr; i++) {
		split_point = split_point->GetNextUnit();
	}
	if (boundary != nullptr) split_point = boundary;

	if (split_point == nullptr) return nic("za tim, co si necha, uz nic neni");

	LetIdentityLeadDroppedChain(split_point);
	if (TryConsistSplice(DoCommandFlag::Execute, split_point, nullptr, true).Failed()) return nic("rozpojeni samo selhalo");
	split_point->flags.Reset(VehicleRailFlag::CoupledHere);

	v->ConsistChanged(CCF_ARRANGE);

	Train *remainder = split_point->First();
	remainder->couple_claim = VehicleID::Invalid();
	remainder = MakeEngineLeadTheList(remainder);

	/* The same order may go on to collect a rake from this very shed, and what
	 * it has just put down is not what it came for. Without this the train
	 * takes its own leavings straight back on the next tick and the order
	 * never ends. See Train::depot_dropped_rake. */
	v->depot_dropped_rake = remainder->index;

	if (remainder->IsFrontEngine()) {
		/* Parked, not abandoned: it stays a train, keeps its orders, and waits
		 * for the player to let the brake off. Never sold, whatever the order
		 * says: what the button sells is wagons, and a part that came apart
		 * with an engine at its head is a train. */
		remainder->vehstatus.Set(VehState::Stopped);
		remainder->ConsistChanged(CCF_ARRANGE);
		InvalidateWindowData(WindowClass::VehicleView, remainder->index);
	} else if (sell) {
		/* Wagons put down in a shed and sold there. Nobody has to come for
		 * them -- this is the place they would have been brought to. */
		v->depot_dropped_rake = VehicleID::Invalid();
		SellDroppedRake(remainder);
	}

	InvalidateWindowData(WindowClass::VehicleDepot, v->tile);
	SetWindowDirty(WindowClass::VehicleDepot, v->tile);
}

/**
 * How many wagons TryDecoupleAtDepot() would leave stored in the shed, found
 * the same way it finds where to split. A part with an engine in it is put
 * down as a parked train, not stored, and counts nothing.
 *
 * @param v          front of the consist standing in the shed
 * @param keep_count how many vehicles the departing train keeps
 * @param whole_train drop exactly what the train coupled instead
 */
static uint DepotDecoupleStoredUnits(Train *v, uint8_t keep_count, bool whole_train)
{
	Train *boundary = whole_train ? FindCoupledBoundary(v) : nullptr;
	if (whole_train && boundary == nullptr) keep_count = 0;
	Train *split_point = v->GetNextUnit();
	for (uint8_t i = 0; i < keep_count && split_point != nullptr; i++) {
		split_point = split_point->GetNextUnit();
	}
	if (boundary != nullptr) split_point = boundary;

	uint units = 0;
	for (const Train *u = split_point; u != nullptr; u = u->GetNextUnit()) {
		if (u->IsEngine()) return 0;
		units++;
	}
	return units;
}

/**
 * Couple an engine standing in a depot to the rake of stored wagons it came
 * for, and leave the result exactly as if the whole train had driven in and
 * been turned round -- which is the one depot formation the player already
 * knows by sight: the wagons come out of the door first and the engine pushes
 * them, the end it drove in with leaving the shed last.
 *
 * The wagons therefore couple onto whichever end of the engine faces the
 * door, and which end that is the player chose by how they drove in: nose
 * first puts them on the tail, backing in puts them on the nose. Nothing is
 * measured and nothing turns by itself; the entry made the choice. The one
 * exception is a train whose next order founds a rake: that leaves wagons
 * first whichever way it came in, see below.
 *
 * @param engine front of the collecting consist, standing whole in the depot
 * @param rake   head of the stored wagon chain it has claimed
 */
static void TryCoupleAtDepot(Train *engine, Train *rake)
{
	AutoRestoreBackup cur_company(_current_company, engine->owner);

	/* However this ends, the errand is decided here: either the wagons become
	 * part of this train, or they cannot (the joined train would be too long,
	 * say) and the claim is let go so neither side stands spoken-for forever. */
	engine->couple_target = VehicleID::Invalid();
	engine->depot_dropped_rake = VehicleID::Invalid();
	rake->couple_claim = VehicleID::Invalid();

	Train *dst = engine->Last()->GetLastEnginePart();
	if (TryConsistSplice(DoCommandFlag::Execute, rake, dst, true).Failed()) return;

	/* Where the two met; see FindCoupledBoundary(). */
	if (dst->Next() != nullptr) dst->Next()->flags.Set(VehicleRailFlag::CoupledHere);

	/* Everything on one hidden tile means facing cannot be measured off the
	 * ground the way NormaliseCoupledConsistFacing() does at a platform; it is
	 * set instead. The rake lines up with the engine -- the "driven in whole"
	 * formation -- and a vehicle whose recorded facing turns right round keeps
	 * its picture by flipping, same as at a platform. */
	for (Train *u = engine->Next(); u != nullptr; u = u->Next()) {
		if (u->direction == engine->direction) continue;
		if (u->direction == ReverseDir(engine->direction)) u->flags.Flip(VehicleRailFlag::Flipped);
		u->direction = engine->direction;
	}

	engine->ConsistChanged(CCF_TRACK);

	/* Which end leads is not touched here, and that is the whole rule: the
	 * wagons go on the engine's back, and the train leaves the way it came
	 * in. Drove in nose first, it pulls out nose first with the engine at
	 * the head; backed in, it backs out with the wagons at the head and the
	 * engine last. Exactly a train standing in a shed with the turn-round
	 * button pressed -- which is the thing every player already knows, so it
	 * is the thing this should feel like.
	 *
	 * It used to force the train round so the wagons always stood at the
	 * door and always came out first. That is a decision about which way a
	 * train faces, and nothing here has any business making it: the driver
	 * decided that when he chose which way to drive in. */
	/* The one order that does decide the facing: a founding run. The order
	 * after this one says "add these wagons to the rake at the station", and a
	 * feeder can only do that by its wagon end -- engine first, the coupling
	 * at the platform is refused (CmdCoupleTrains()), because the engine would
	 * end up inside the rake it came to grow. A shunter does this by pushing
	 * the wagons out of the yard onto the rake and driving off the way it
	 * came, nose first; back at the yard it goes in nose first again and the
	 * next round is the same. No stub, no run-round -- and with a shed that
	 * keeps the way a train drove in, no other arrangement of orders gives a
	 * cycle that does not turn the train the wrong way round every other
	 * trip (the rig proved every one of them). So the wagons lead out. */
	if (engine->orders != nullptr && engine->GetNumOrders() > 0) {
		VehicleOrderID idx = engine->cur_real_order_index;
		for (uint left = engine->GetNumOrders(); left > 0; left--) {
			idx = (idx + 1) % engine->GetNumOrders();
			const Order *next = engine->GetOrder(idx);
			if (next == nullptr || next->IsType(OT_IMPLICIT)) continue;
			/* A station waypoint on the way is not the errand: the founding
			 * order sits behind it, and the wagons still have to lead. Read as
			 * the errand itself, the feeder came out of the shed nose first
			 * and then stood at the platform refusing to put its wagons down
			 * -- quite right, since they would have stayed behind the engine. */
			if (next->IsType(OT_GOTO_WAYPOINT)) {
				const Order *behind = CoupleOrderBehindStationWaypointsFrom(engine, idx);
				if (behind != nullptr) next = behind;
			}
			if (next->IsType(OT_GOTO_STATION) && next->ShouldGoToCouple() && next->ShouldFoundRake() &&
					!engine->vehicle_flags.Test(VehicleFlag::DrivingBackwards)) {
				/* Turned round whole, the way a train that backed in stands:
				 * inside a shed every vehicle's recorded facing points out of
				 * the door (the entry turned it), and the way a train moves is
				 * that facing, reversed when it drives backwards. The flag alone
				 * would have it moving into the back wall -- it stepped out,
				 * read the wall as the end of the line, turned, and stepped out
				 * again, for good. */
				engine->vehicle_flags.Set(VehicleFlag::DrivingBackwards);
				for (Train *u = engine; u != nullptr; u = u->Next()) {
					u->direction = ReverseDir(u->direction);
				}
			}
			break;
		}
	}

	if (_show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: spojeno v depu - vagonky na zada, vede {}", engine->unitnumber,
				engine->vehicle_flags.Test(VehicleFlag::DrivingBackwards) ? "zadek (couva, vagonky prvni)" : "masinka (jede predkem)");
	}

	/* An engine that arrived here on its couple order had that order concluded
	 * by the ordinary depot entry. One that was already standing in this depot
	 * when the order came up never enters anything, so nothing concluded it --
	 * and left current, the order reads as still going to collect, claims the
	 * next rake in the shed, and the engine glues up everything stored here
	 * one chain at a time. Concluded the same way arriving would have, and
	 * completely (see the station conclusion in CmdCoupleTrains for why the
	 * order advance is taken here and not left to the tick handler). */
	if (engine->current_order.IsType(OT_GOTO_DEPOT) && engine->current_order.ShouldGoToCouple() &&
			engine->current_order.GetDestination().ToDepotID() == GetDepotIndex(engine->tile)) {
		engine->DeleteUnreachedImplicitOrders();
		UpdateVehicleTimetable(engine, true);
		engine->IncrementImplicitOrderIndex();
		engine->current_order.MakeDummy();
		ProcessOrders(engine);
	}

	InvalidateWindowData(WindowClass::VehicleDepot, engine->tile);
	SetWindowDirty(WindowClass::VehicleDepot, engine->tile);
	InvalidateWindowData(WindowClass::VehicleView, engine->index);
}

/**
 * Sell a (single) train wagon/engine.
 * @param flags type of operation
 * @param t     the train wagon to sell
 * @param sell_chain  the selling mode
 * - sell_chain = false: only sell the single dragged wagon/engine (and any belonging rear-engines)
 * - sell_chain = true:  sell the vehicle and all vehicles following it in the chain
 *                       if the wagon is dragged, don't delete the possibly belonging rear-engine to some front
 * @param backup_order make order backup?
 * @param user  the user for the order backup.
 * @return the cost of this operation or an error
 */
CommandCost CmdSellRailWagon(DoCommandFlags flags, Vehicle *t, bool sell_chain, bool backup_order, ClientID user)
{
	Train *v = Train::From(t)->GetFirstEnginePart();
	Train *first = v->First();

	if (v->IsRearDualheaded()) return CommandCost(STR_ERROR_REAR_ENGINE_FOLLOW_FRONT);

	/* First make a backup of the order of the train. That way we can do
	 * whatever we want with the order and later on easily revert. */
	TrainList original;
	MakeTrainBackup(original, first);

	/* We need to keep track of the new head and the head of what we're going to sell. */
	Train *new_head = first;
	Train *sell_head = nullptr;

	/* Split the train in the wanted way. */
	ArrangeTrains(&sell_head, nullptr, &new_head, v, sell_chain);

	/* We don't need to validate the second train; it's going to be sold. */
	CommandCost ret = ValidateTrains(nullptr, nullptr, first, new_head, !flags.Test(DoCommandFlag::AutoReplace));
	if (ret.Failed()) {
		/* Restore the train we had. */
		RestoreTrainBackup(original);
		return ret;
	}

	if (first->orders == nullptr && !OrderList::CanAllocateItem()) {
		/* Restore the train we had. */
		RestoreTrainBackup(original);
		return CommandCost(STR_ERROR_NO_MORE_SPACE_FOR_ORDERS);
	}

	/* A wagon with a road vehicle riding on it is not for sale: the vehicle
	 * would be left on nothing. The player gets it off first, by letting the
	 * train stand where the vehicle's order wants to get off. See
	 * road_on_rail.h. */
	for (const Train *part = sell_head; part != nullptr; part = part->Next()) {
		if (part->carrying != VehicleID::Invalid()) {
			RestoreTrainBackup(original);
			return CommandCost(STR_ERROR_WAGON_CARRIES_ROAD_VEHICLE);
		}
	}

	CommandCost cost(ExpensesType::NewVehicles);
	for (Train *part = sell_head; part != nullptr; part = part->Next()) cost.AddCost(-part->value);

	/* do it? */
	if (flags.Test(DoCommandFlag::Execute)) {
		/* First normalise the sub types of the chain. */
		NormaliseSubtypes(new_head);

		if (v == first && !sell_chain && new_head != nullptr && new_head->IsFrontEngine()) {
			if (v->IsEngine()) {
				/* We are selling the front engine. In this case we want to
				 * 'give' the order, unit number and such to the new head. */
				new_head->orders = first->orders;
				new_head->AddToShared(first);
				DeleteVehicleOrders(first);

				/* Copy other important data from the front engine */
				new_head->CopyVehicleConfigAndStatistics(first);
			}
			GroupStatistics::CountVehicle(new_head, 1); // after copying over the profit, if required
		} else if (v->IsPrimaryVehicle() && backup_order) {
			OrderBackup::Backup(v, user);
		}

		/* We need to update the information about the train. */
		NormaliseTrainHead(new_head);

		/* We are undoubtedly changing something in the depot and train list. */
		InvalidateWindowData(WindowClass::VehicleDepot, v->tile);
		InvalidateWindowClassesData(WindowClass::TrainList, 0);

		/* Actually delete the sold 'goods' */
		delete sell_head;
	} else {
		/* We don't want to execute what we're just tried. */
		RestoreTrainBackup(original);
	}

	return cost;
}

void Train::UpdateDeltaXY()
{
	/* Set common defaults. */
	this->bounds = {{-1, -1, 0}, {3, 3, 6}, {}};

	/* Set if flipped and engine is NOT flagged with custom flip handling. */
	int flipped = this->flags.Test(VehicleRailFlag::Flipped) && !EngInfo(this->engine_type)->misc_flags.Test(EngineMiscFlag::RailFlips);
	/* If flipped and vehicle length is odd, we need to adjust the bounding box offset slightly. */
	int flip_offs = flipped && (this->gcache.cached_veh_length & 1);

	Direction dir = this->direction;
	if (flipped) dir = ReverseDir(dir);

	if (!IsDiagonalDirection(dir)) {
		static constexpr DiagDirectionIndexArray<Point> _sign_table{{{
			/* x, y */
			{-1, -1}, // DiagDirection::N
			{-1,  1}, // DiagDirection::E
			{ 1,  1}, // DiagDirection::S
			{ 1, -1}, // DiagDirection::W
		}}};

		int half_shorten = (VEHICLE_LENGTH - this->gcache.cached_veh_length + flipped) / 2;

		/* For all straight directions, move the bound box to the centre of the vehicle, but keep the size. */
		this->bounds.offset.x -= half_shorten * _sign_table[DirToDiagDir(dir)].x;
		this->bounds.offset.y -= half_shorten * _sign_table[DirToDiagDir(dir)].y;
	} else {
		switch (dir) {
				/* Shorten southern corner of the bounding box according the vehicle length
				 * and center the bounding box on the vehicle. */
			case Direction::NE:
				this->bounds.origin.x = -(this->gcache.cached_veh_length + 1) / 2 + flip_offs;
				this->bounds.extent.x = this->gcache.cached_veh_length;
				this->bounds.offset.x = 1;
				break;

			case Direction::NW:
				this->bounds.origin.y = -(this->gcache.cached_veh_length + 1) / 2 + flip_offs;
				this->bounds.extent.y = this->gcache.cached_veh_length;
				this->bounds.offset.y = 1;
				break;

				/* Move northern corner of the bounding box down according to vehicle length
				 * and center the bounding box on the vehicle. */
			case Direction::SW:
				this->bounds.origin.x = -(this->gcache.cached_veh_length) / 2 - flip_offs;
				this->bounds.extent.x = this->gcache.cached_veh_length;
				this->bounds.offset.x = 1 - (VEHICLE_LENGTH - this->gcache.cached_veh_length);
				break;

			case Direction::SE:
				this->bounds.origin.y = -(this->gcache.cached_veh_length) / 2 - flip_offs;
				this->bounds.extent.y = this->gcache.cached_veh_length;
				this->bounds.offset.y = 1 - (VEHICLE_LENGTH - this->gcache.cached_veh_length);
				break;

			default:
				NOT_REACHED();
		}
	}
}

/**
 * Mark a train as stuck and stop it if it isn't stopped right now.
 * @param consist %Train to mark as being stuck.
 */
static void MarkTrainAsStuck(Train *consist)
{
	if (!consist->flags.Test(VehicleRailFlag::Stuck)) {
		if (_show_train_orientation) {
			IConsolePrint(CC_INFO, "Vlak {}: oznacen za zaseknuty na ({},{})", consist->unitnumber, TileX(consist->tile), TileY(consist->tile));
		}
		/* It is the first time the problem occurred, set the "train stuck" flag. */
		consist->flags.Set(VehicleRailFlag::Stuck);

		consist->wait_counter = 0;

		/* Stop train */
		consist->cur_speed = 0;
		consist->subspeed = 0;
		consist->SetLastSpeed();

		SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
	}
}

/**
 * Swap the two up/down flags in two ways:
 * - Swap values of \a swap_flag1 and \a swap_flag2, and
 * - If going up previously (#GroundVehicleFlag::GoingUp set), the #GroundVehicleFlag::GoingDown is set, and vice versa.
 * @param[in,out] swap_flag1 First train flag.
 * @param[in,out] swap_flag2 Second train flag.
 */
static void SwapTrainFlags(GroundVehicleFlags *swap_flag1, GroundVehicleFlags *swap_flag2)
{
	GroundVehicleFlags flag1 = *swap_flag1;
	GroundVehicleFlags flag2 = *swap_flag2;

	/* Reverse the rail-flags (if needed) */
	swap_flag2->Set(GroundVehicleFlag::GoingDown, flag1.Test(GroundVehicleFlag::GoingUp));
	swap_flag2->Set(GroundVehicleFlag::GoingUp, flag1.Test(GroundVehicleFlag::GoingDown));
	swap_flag1->Set(GroundVehicleFlag::GoingDown, flag2.Test(GroundVehicleFlag::GoingUp));
	swap_flag1->Set(GroundVehicleFlag::GoingUp, flag2.Test(GroundVehicleFlag::GoingDown));
}

/**
 * Updates some variables after swapping the vehicle.
 * @param v swapped vehicle
 * @param reverse Should we reverse the direction of the vehicle?
 */
static void UpdateStatusAfterSwap(Train *v, bool reverse)
{
	/* Maybe reverse the direction. */
	if (reverse) v->direction = ReverseDir(v->direction);

	/* Call the proper EnterTile function unless we are in a wormhole. */
	if (v->track != Track::Wormhole) {
		VehicleEnterTile(v, v->tile, v->x_pos, v->y_pos);
	} else {
		/* VehicleEnterTile_TunnelBridge() sets Track::Wormhole when the vehicle
		 * is on the last bit of the bridge head (frame == TILE_SIZE - 1).
		 * If we were swapped with such a vehicle, we have set Track::Wormhole,
		 * when we shouldn't have. Check if this is the case. */
		TileIndex vt = TileVirtXY(v->x_pos, v->y_pos);
		if (IsTileType(vt, TileType::TunnelBridge)) {
			VehicleEnterTile(v, vt, v->x_pos, v->y_pos);
			if (v->track != Track::Wormhole && IsBridgeTile(v->tile)) {
				/* We have just left the wormhole, possibly set the
				 * "goingdown" bit. UpdateInclination() can be used
				 * because we are at the border of the tile. */
				v->UpdatePosition();
				v->UpdateInclination(true, true);
				return;
			}
		}
	}

	v->UpdatePosition();
	v->UpdateViewport(true, true);
}

/**
 * Swap vehicles \a l and \a r in consist \a v, and reverse their direction.
 * UpdateStatusAfterSwap calls should be made after all ReverseTrainSwapVeh calls have been completed.
 * @param v Consist to change.
 * @param l %Vehicle index in the consist of the first vehicle.
 * @param r %Vehicle index in the consist of the second vehicle.
 */
static void ReverseTrainSwapVeh(Train *v, int l, int r)
{
	Train *a, *b;

	/* locate vehicles to swap */
	for (a = v; l != 0; l--) a = a->Next();
	for (b = v; r != 0; r--) b = b->Next();

	if (a != b) {
		/* swap the hidden bits */
		{
			bool a_hidden = a->vehstatus.Test(VehState::Hidden);
			bool b_hidden = b->vehstatus.Test(VehState::Hidden);
			b->vehstatus.Set(VehState::Hidden, a_hidden);
			a->vehstatus.Set(VehState::Hidden, b_hidden);
		}

		std::swap(a->track, b->track);
		std::swap(a->direction, b->direction);
		std::swap(a->x_pos, b->x_pos);
		std::swap(a->y_pos, b->y_pos);
		std::swap(a->tile,  b->tile);
		std::swap(a->z_pos, b->z_pos);

		SwapTrainFlags(&a->gv_flags, &b->gv_flags);
	} else {
		/* Swap GroundVehicleFlag::GoingUp/GroundVehicleFlag::GoingDown.
		 * This is a little bit redundant way, a->gv_flags will
		 * be (re)set twice, but it reduces code duplication */
		SwapTrainFlags(&a->gv_flags, &a->gv_flags);
	}
}

/**
 * Swap vehicles in chain starting from \a v, and reverse their direction.
 * @param v First vehicle in chain to change.
 */
void ReverseTrainSwapVehicles(Train *v)
{
	int r = CountVehiclesInChain(v) - 1;  // number of vehicles - 1

	/* swap start<>end, start+1<>end-1, ... */
	int l = 0;
	do {
		ReverseTrainSwapVeh(v, l++, r--);
	} while (l <= r);

	for (Train *u = v; u != nullptr; u = u->Next()) {
		UpdateStatusAfterSwap(u);
	}
}

/**
 * Check if the vehicle is a train
 * @param v vehicle on tile
 * @return true if v is a train
 */
static bool IsTrain(const Vehicle *v)
{
	return v->type == VehicleType::Train;
}

/**
 * Check if a level crossing tile has a train on it
 * @param tile tile to test
 * @return true if a train is on the crossing
 * @pre tile is a level crossing
 */
bool TrainOnCrossing(TileIndex tile)
{
	assert(IsLevelCrossingTile(tile));

	return HasVehicleOnTile(tile, IsTrain);
}

/**
 * Checks if a train is approaching a rail-road crossing
 * @param v vehicle on tile
 * @param tile tile with crossing we are testing
 * @return true if v is approaching a crossing
 */
static bool TrainApproachingCrossingEnum(const Vehicle *v, TileIndex tile)
{
	if (v->type != VehicleType::Train || v->vehstatus.Test(VehState::Crashed)) return false;

	const Train *t = Train::From(v);
	if (!t->IsMovingFront()) return false;

	return TrainApproachingCrossingTile(t) == tile;
}


/**
 * Finds a vehicle approaching rail-road crossing
 * @param tile tile to test
 * @return true if a vehicle is approaching the crossing
 * @pre tile is a rail-road crossing
 */
static bool TrainApproachingCrossing(TileIndex tile)
{
	assert(IsLevelCrossingTile(tile));

	DiagDirection dir = AxisToDiagDir(GetCrossingRailAxis(tile));
	TileIndex tile_from = tile + TileOffsByDiagDir(dir);

	if (HasVehicleOnTile(tile_from, [&](const Vehicle *v) {
			return TrainApproachingCrossingEnum(v, tile);
		})) return true;

	dir = ReverseDiagDir(dir);
	tile_from = tile + TileOffsByDiagDir(dir);

	return HasVehicleOnTile(tile_from, [&](const Vehicle *v) {
		return TrainApproachingCrossingEnum(v, tile);
	});
}

/**
 * Check if a level crossing should be barred.
 * @param tile The tile to check.
 * @return True if the crossing should be barred, else false.
 */
static inline bool CheckLevelCrossing(TileIndex tile)
{
	/* The game's own pipeline and power line cross a road under it and over it (DrawThreeDTrackOn() of rail_cmd.cpp):
	 * never barred, the cars drive on (the player, 14. 11.). */
	if (IsOwnConduitRailType(GetRailType(tile))) return false;
	/* reserved || train on crossing || train approaching crossing */
	return HasCrossingReservation(tile) || TrainOnCrossing(tile) || TrainApproachingCrossing(tile);
}

/**
 * Sets a level crossing tile to the correct state.
 * @param tile Tile to update.
 * @param sound Should we play sound?
 * @param force_barred Should we set the crossing to barred?
 * @pre tile is a rail-road crossing.
 */
static void UpdateLevelCrossingTile(TileIndex tile, bool sound, bool force_barred)
{
	assert(IsLevelCrossingTile(tile));
	bool set_barred;

	/* We force the crossing to be barred when an adjacent crossing is barred, otherwise let it decide for itself. */
	set_barred = (force_barred && !IsOwnConduitRailType(GetRailType(tile))) || CheckLevelCrossing(tile);

	/* The state has changed */
	if (set_barred != IsCrossingBarred(tile)) {
		if (set_barred && sound && _settings_client.sound.ambient) SndPlayTileFx(SND_0E_LEVEL_CROSSING, tile);
		SetCrossingBarred(tile, set_barred);
		MarkTileDirtyByTile(tile);
	}
}

/**
 * Update a level crossing to barred or open (crossing may include multiple adjacent tiles).
 * @param tile Tile which causes the update.
 * @param sound Should we play sound?
 * @param force_bar Should we force the crossing to be barred?
 */
void UpdateLevelCrossing(TileIndex tile, bool sound, bool force_bar)
{
	if (!IsLevelCrossingTile(tile)) return;

	bool forced_state = force_bar;

	Axis axis = GetCrossingRoadAxis(tile);
	DiagDirections diagdirs = AxisToDiagDirs(axis);

	/* Check if an adjacent crossing is barred. */
	for (DiagDirection dir : diagdirs) {
		for (TileIndex t = tile; !forced_state && t < Map::Size() && IsLevelCrossingTile(t) && GetCrossingRoadAxis(t) == axis; t = TileAddByDiagDir(t, dir)) {
			forced_state |= CheckLevelCrossing(t);
		}
	}

	/* Now that we know whether all tiles in this crossing should be barred or open,
	 * we need to update those tiles. We start with the tile itself, then look along the road axis. */
	UpdateLevelCrossingTile(tile, sound, forced_state);
	for (DiagDirection dir : diagdirs) {
		for (TileIndex t = TileAddByDiagDir(tile, dir); t < Map::Size() && IsLevelCrossingTile(t) && GetCrossingRoadAxis(t) == axis; t = TileAddByDiagDir(t, dir)) {
			UpdateLevelCrossingTile(t, sound, forced_state);
		}
	}
}

/**
 * Find adjacent level crossing tiles in this multi-track crossing and mark them dirty.
 * @param tile The tile which causes the update.
 * @param road_axis The road axis.
 */
void MarkDirtyAdjacentLevelCrossingTiles(TileIndex tile, Axis road_axis)
{
	for (DiagDirection dir : AxisToDiagDirs(road_axis)) {
		const TileIndex t = TileAddByDiagDir(tile, dir);
		if (t < Map::Size() && IsLevelCrossingTile(t) && GetCrossingRoadAxis(t) == road_axis) {
			MarkTileDirtyByTile(t);
		}
	}
}

/**
 * Update adjacent level crossing tiles in this multi-track crossing, due to removal of a level crossing tile.
 * @param tile The crossing tile which has been or is about to be removed, and which caused the update.
 * @param road_axis The road axis.
 */
void UpdateAdjacentLevelCrossingTilesOnLevelCrossingRemoval(TileIndex tile, Axis road_axis)
{
	for (DiagDirection dir : AxisToDiagDirs(road_axis)) {
		const TileIndexDiff diff = TileOffsByDiagDir(dir);
		bool occupied = false;
		for (TileIndex t = tile + diff; t < Map::Size() && IsLevelCrossingTile(t) && GetCrossingRoadAxis(t) == road_axis; t += diff) {
			occupied |= CheckLevelCrossing(t);
		}
		if (occupied) {
			/* Mark the immediately adjacent tile dirty */
			const TileIndex t = tile + diff;
			if (t < Map::Size() && IsLevelCrossingTile(t) && GetCrossingRoadAxis(t) == road_axis) {
				MarkTileDirtyByTile(t);
			}
		} else {
			/* Unbar the crossing tiles in this direction as necessary */
			for (TileIndex t = tile + diff; t < Map::Size() && IsLevelCrossingTile(t) && GetCrossingRoadAxis(t) == road_axis; t += diff) {
				if (IsCrossingBarred(t)) {
					/* The crossing tile is barred, unbar it and continue to check the next tile */
					SetCrossingBarred(t, false);
					MarkTileDirtyByTile(t);
				} else {
					/* The crossing tile is already unbarred, mark the tile dirty and stop checking */
					MarkTileDirtyByTile(t);
					break;
				}
			}
		}
	}
}

/**
 * Bars crossing and plays ding-ding sound if not barred already
 * @param tile tile with crossing
 * @pre tile is a rail-road crossing
 */
static inline void MaybeBarCrossingWithSound(TileIndex tile)
{
	if (!IsCrossingBarred(tile)) {
		SetCrossingReservation(tile, true);
		UpdateLevelCrossing(tile, true);
	}
}


/**
 * Advances wagons for train reversing, needed for variable length wagons.
 * This one is called before the train is reversed.
 * @param moving_front Moving front vehicle
 */
static void AdvanceWagonsBeforeSwap(Train *moving_front)
{
	Train *base = moving_front;
	Train *first = base; // first vehicle to move
	Train *last = moving_front->GetMovingBack(); // last vehicle to move
	uint length = CountVehiclesInChain(moving_front->First());

	while (length > 2) {
		last = last->GetMovingPrev();
		first = first->GetMovingNext();

		int differential = base->CalcNextVehicleOffset() - last->CalcNextVehicleOffset();

		/* do not update images now
		 * negative differential will be handled in AdvanceWagonsAfterSwap() */
		for (int i = 0; i < differential; i++) TrainController(first, last->GetMovingNext());

		base = first; // == base->GetMovingNext()
		length -= 2;
	}
}


/**
 * Advances wagons for train reversing, needed for variable length wagons.
 * This one is called after the train is reversed.
 * @param moving_front Moving front vehicle
 */
static void AdvanceWagonsAfterSwap(Train *moving_front)
{
	/* first of all, fix the situation when the train was entering a depot */
	Train *dep = moving_front; // last vehicle in front of just left depot
	while (dep->GetMovingNext() != nullptr && (dep->track == Track::Depot || dep->GetMovingNext()->track != Track::Depot)) {
		dep = dep->GetMovingNext(); // find first vehicle outside of a depot, with next vehicle inside a depot
	}

	Train *leave = dep->GetMovingNext(); // first vehicle in a depot we are leaving now

	if (leave != nullptr) {
		/* 'pull' next wagon out of the depot, so we won't miss it (it could stay in depot forever) */
		int d = TicksToLeaveDepot(dep);

		if (d <= 0) {
			leave->vehstatus.Reset(VehState::Hidden); // move it out of the depot
			leave->track = GetRailDepotTrack(leave->tile);
			for (int i = 0; i >= d; i--) TrainController(leave, nullptr); // maybe move it, and maybe let another wagon leave
		}
	} else {
		dep = nullptr; // no vehicle in a depot, so no vehicle leaving a depot
	}

	Train *base = moving_front;
	Train *first = base; // first vehicle to move
	Train *last = moving_front->GetMovingBack(); // last vehicle to move
	uint length = CountVehiclesInChain(moving_front->First());

	/* We have to make sure all wagons that leave a depot because of train reversing are moved correctly
	 * they have already correct spacing, so we have to make sure they are moved how they should */
	bool nomove = (dep == nullptr); // If there is no vehicle leaving a depot, limit the number of wagons moved immediately.

	while (length > 2) {
		/* we reached vehicle (originally) in front of a depot, stop now
		 * (we would move wagons that are already moved with new wagon length). */
		if (base == dep) break;

		/* the last wagon was that one leaving a depot, so do not move it anymore */
		if (last == dep) nomove = true;

		last = last->GetMovingPrev();
		first = first->GetMovingNext();

		int differential = last->CalcNextVehicleOffset() - base->CalcNextVehicleOffset();

		/* do not update images now */
		for (int i = 0; i < differential; i++) TrainController(first, (nomove ? last->GetMovingNext() : nullptr));

		base = first; // == base->GetMovingNext()
		length -= 2;
	}
}

bool IsWholeTrainInsideDepot(const Train *v)
{
	/* Whichever part of the train was handed in, the question is about all of
	 * it, so start from the head. Walking from somewhere in the middle would
	 * answer for the tail only -- and a train reversing into a depot puts its
	 * tail in first, so that answer comes back "yes, all in" while most of the
	 * train is still out on the track behind. */
	const Train *head = v->First();
	TileIndex tile = head->tile;
	for (const Train *u = head; u != nullptr; u = u->Next()) {
		if (u->track != Track::Depot) return false;
		if (u->tile != tile) return false;
	}
	return true;
}

/**
 * Face every vehicle of a train that is wholly inside a depot the way it is
 * going to drive out.
 *
 * Inside a shed the facing is not a fact about where anything is, it is the
 * other half of which end leads: a train moves the way its vehicles face,
 * reversed when it drives backwards, and a depot has one way out. So the two
 * have to agree -- facing the door for a train led by its head, facing the
 * wall for one led by its tail -- and every way into a shed keeps them so
 * (the entry, TurnTrainInsideDepot(), RestoreCasualtyOrientation()).
 *
 * Taking a train apart by hand did not. An engine taken off the front of a
 * turned train came away facing the wall but no longer turned round, and the
 * rest of that train got a new head that had never been turned either. Either
 * one, started, drove at the back wall, read the wall as the end of the line
 * and backed up -- by then with its first vehicle out on the depot tile and
 * the rest still hidden behind it, so it backed out of the door alone, every
 * other vehicle left in the shed, and the game came down on the step assert
 * a few tiles on (the player's MSTS unit, forced out past a red). Which end
 * leads is what the depot window draws and what the player arranged, so that
 * is kept, and the facing follows it.
 *
 * @param head any vehicle of the train
 * @return how many vehicles had to be turned; 0 also when the train is not wholly inside a depot
 */
static uint FaceTrainOutOfDepot(Train *head)
{
	head = head->First();
	if (!IsWholeTrainInsideDepot(head) || !IsRailDepotTile(head->tile)) return 0;
	Direction out = DiagDirToDir(GetRailDepotDirection(head->tile));
	Direction facing = head->IsDrivingBackwards() ? ReverseDir(out) : out;
	uint turned = 0;
	for (Train *u = head; u != nullptr; u = u->Next()) {
		if (u->direction == facing) continue;
		u->direction = facing;
		turned++;
	}
	return turned;
}

/**
 * Is any part of this train still standing inside a depot?
 *
 * A train inside a depot is hidden on a single tile and has no extent, and a
 * train outside one lies along the track: those are two different worlds, and
 * a train leaving a depot is in both at once for a few ticks. Anything that
 * rearranges a train has to keep away from it while that lasts.
 */
/**
 * Whether a train's status line spells out which way round it is running.
 * Off by default; the console command "vlak123" turns it on. See train.h.
 */
bool _show_train_orientation = false;

bool IsAnyPartInsideDepot(const Train *v)
{
	for (const Train *u = v; u != nullptr; u = u->Next()) {
		if (u->track == Track::Depot) return true;
	}
	return false;
}

/**
 * Is the road outside the door of the depot this train stands in booked by
 * some other train on its way in?
 *
 * A reservation has no owner written on it. A train that has just parked in
 * a shed and wants to give back "whatever it still held" can only walk out of
 * the door and free what it finds contiguous there -- and what it finds may
 * be the road another train has this moment booked to the same door. That is
 * the player's own save: a train comes off a breakdown in the doorway and
 * drives in, another one has been waiting at the platform for that door and
 * books up to it the instant the doorway clears, the parking train frees that
 * booking on arrival, and the two of them meet on the mouth tile at speed.
 *
 * The one thing that tells the two apart: a booking through this door leads
 * into this shed and nowhere else, so its holder's reservation ends at the
 * shed or on its doorstep. Nothing of the parked train's own can end there --
 * it consumed its road tile by tile on the way in.
 *
 * @param v a train standing wholly inside a depot
 * @return true if some other train's reservation ends at that depot or on the
 *         tile in front of its door
 */
bool IsDepotDoorBookedByAnother(const Train *v)
{
	const Train *head = v->First();
	if (!IsRailDepotTile(head->tile)) return false;
	TileIndex depot = head->tile;
	DiagDirection dir = GetRailDepotDirection(depot);
	TileIndex mouth = TileAddByDiagDir(depot, dir);
	if (!IsValidTile(mouth) || !HasReservedTracks(mouth, DiagdirReachesTracks(dir))) return false;

	for (const Train *t : Train::Iterate()) {
		if (!t->IsFrontEngine() || t == head) continue;
		if (t->vehstatus.Test(VehState::Crashed)) continue;
		if (t->GetMovingFront()->track == Track::Depot) continue;
		if (!IsValidTrackdir(t->GetMovingFront()->GetVehicleTrackdir())) continue;
		PBSTileInfo res = FollowTrainReservation(t);
		if (res.tile == depot || res.tile == mouth) {
			if (_show_train_orientation) {
				IConsolePrint(CC_INFO, "Vlak {}: v depu ({},{}) - cestu pred vraty drzi vlak {}, nechavam ji", head->unitnumber, TileX(depot), TileY(depot), t->unitnumber);
			}
			return true;
		}
	}
	return false;
}

/**
 * Would turning this train round drive it into a headless consist standing
 * right behind it?
 *
 * A train that cannot find a path is left stuck, and a train that stays stuck
 * long enough turns itself round to try the other way -- sound enough when
 * what is behind it is open track. It is not sound when what is behind it is
 * the rake of wagons the train itself has just uncoupled and left standing
 * there: turning round drives straight into them. The check that refuses to
 * enter a headless chain's tile cannot help here, because after decoupling the
 * two are touching and often share a tile, so there is no new tile to refuse.
 *
 * @param consist The stuck train.
 * @return true if there is a headless consist immediately behind it.
 */
static bool WouldReverseIntoFreeWagons(const Train *consist)
{
	const Train *back = consist->GetMovingBack();
	Trackdir td = back->GetVehicleTrackdir();
	if (td == Trackdir::Invalid) return false;

	for (TileIndex tile : {back->tile, TileAddByDiagDir(back->tile, TrackdirToExitdir(ReverseTrackdir(td)))}) {
		for (const Vehicle *u : VehiclesOnTile(tile)) {
			if (u->type != VehicleType::Train) continue;
			const Train *t = Train::From(u)->First();
			if (t == consist->First() || t->IsFrontEngine()) continue;
			return true;
		}
	}
	return false;
}

/**
 * Turn a whole train round while it stands entirely inside a depot.
 *
 * A depot is the one place where this is trivially safe: the vehicles have no
 * extent there, all hidden on the one tile, so turning is pure bookkeeping --
 * swap which end leads, and turn every vehicle round so that end still faces
 * the door. This is the operation the player sees as "drive a train in and
 * turn it", and coupling in a depot ends by producing exactly this state, so
 * both go through this one function rather than each keeping its own copy of
 * what turning in a depot means.
 *
 * @param consist %Train standing entirely inside a depot.
 */
static void TurnTrainInsideDepot(Train *consist)
{
	consist->vehicle_flags.Flip(VehicleFlag::DrivingBackwards);
	for (Train *u = consist; u != nullptr; u = u->Next()) {
		u->direction = ReverseDir(u->direction);
	}
	consist->flags.Flip(VehicleRailFlag::Reversed);
	consist->flags.Reset(VehicleRailFlag::Reversing);
	consist->ConsistChanged(CCF_TRACK);
	for (Train *u = consist; u != nullptr; u = u->Next()) u->UpdateViewport(false, false);
	InvalidateWindowData(WindowClass::VehicleDepot, consist->tile);
	SetWindowDirty(WindowClass::VehicleView, consist->index);
}

/**
 * Turn a train around.
 * @param consist %Train to turn around.
 * @param why What caused this reversal, for the vlak123 console trace. Every
 *            caller says; "which mechanism turned the train" is exactly the
 *            question that has been mis-guessed from reading alone, so the
 *            game answers it itself whenever the trace is on.
 */
/** A train turned round just now backs up whatever its make-up (ChangeTrainStand()): its vehicles stay where they are. */
static bool _reverse_by_backing_up = false;

static void ReverseTrainDirection(Train *consist, const char *why)
{
	if (IsConduitTrain(consist)) {
		ConduitReverse(consist);
		return;
	}

	/* The trace prints at the points of no return below, not here -- a call
	 * that bounces off the depot guard has not turned anything. */
	Train *moving_front = consist->GetMovingFront();
	if (IsRailDepotTile(moving_front->tile)) {
		/* A train half in a depot and half out used to be refused here -- and
		 * refused silently, which was the freeze the player kept meeting: the
		 * button turns a moving train round by setting a mark and letting it
		 * brake, and when the braking ended here and nothing happened, the
		 * mark stayed and the train stood on the doorstep waiting for a turn
		 * that never came. The refusal was there because turning such a train
		 * round parked it (see VehicleEnterTile_Rail()). It is not refused any
		 * more: a train that is turned round in the doorway backs the rest of
		 * the way in, or pulls the hidden part of itself back out, the same
		 * way it would have driven on. */
		if (IsWholeTrainInsideDepot(consist)) {
			/* Everything below works on where vehicles sit along the track and
			 * which tiles they occupy, none of which means anything for a
			 * train that is entirely inside a depot: its vehicles are hidden,
			 * all on the one tile. Doing none of it used to mean the reverse
			 * button simply did nothing here, which is unhelpful, because a
			 * depot is the one place where turning a train round is trivially
			 * safe.
			 *
			 * What has to change is which end leads out -- but a depot has one
			 * way out, and a train parked in one is always left with its
			 * leading end facing that way, whichever end that is. Flipping
			 * which end leads without turning the vehicles round leaves the new
			 * leading end facing the dead end instead, and the train drives
			 * straight at the back wall and stops there. So both are done, the
			 * same pair of mirrored operations a depot entrance chooses
			 * between, here applied together: swap the leading end, and turn
			 * every vehicle round so that end still faces out. See
			 * FEATURE_DESIGN_COUPLING_TOW.md. */
			if (_show_train_orientation) IConsolePrint(CC_WARNING, "Vlak {}: zmenen vedouci konec - {}", consist->unitnumber, why);
			TurnTrainInsideDepot(consist);
			return;
		}
		InvalidateWindowData(WindowClass::VehicleDepot, moving_front->tile);
	}

	if (_show_train_orientation) IConsolePrint(CC_WARNING, "Vlak {}: zmenen vedouci konec - {}", consist->unitnumber, why);

	/* Clear path reservation in front if train is not stuck. */
	if (!consist->flags.Test(VehicleRailFlag::Stuck)) FreeTrainTrackReservation(consist);

	/* Check if we were approaching a rail/road-crossing */
	TileIndex crossing = TrainApproachingCrossingTile(moving_front);

	/* Check if we should back up or flip the train. Its driver changing the stand (ChangeTrainStand()): backed up always. */
	if (_reverse_by_backing_up || consist->vehicle_flags.Test(VehicleFlag::DrivingBackwards) || _settings_game.difficulty.train_flip_reverse_allowed == TrainFlipReversingAllowed::None || consist->Last()->CanLeadTrain()) {
		/* The train will back up. */
		consist->vehicle_flags.Flip(VehicleFlag::DrivingBackwards);

		for (Train *u = consist; u != nullptr; u = u->Next()) {
			/* Invert going up/down */
			if (u->gv_flags.Any({GroundVehicleFlag::GoingUp, GroundVehicleFlag::GoingDown})) {
				u->gv_flags.Flip({GroundVehicleFlag::GoingUp, GroundVehicleFlag::GoingDown});
			}
			/* A vehicle inside a bore says which mouth it went in by, and
			 * everything that reads a bore -- which way its traffic runs, who
			 * may follow whom in, what the mouths show -- reads that. Turned
			 * round, it is going the other way, so it says the other mouth. */
			if (u->track == Track::Wormhole && IsTileType(u->tile, TileType::TunnelBridge)) {
				u->tile = GetOtherTunnelBridgeEnd(u->tile);
			}
			UpdateStatusAfterSwap(u, false);
		}
		if (moving_front->track == Track::Wormhole && IsTileType(moving_front->tile, TileType::TunnelBridge)) {
			UpdateTunnelBridgeSignals(moving_front->tile);
		}
		/* We may have entered a depot and stopped driving backwards. */
		moving_front = consist->GetMovingFront();
	} else {
		/* The train will flip. */
		AdvanceWagonsBeforeSwap(moving_front);

		/* swap start<>end, start+1<>end-1, ... */
		ReverseTrainSwapVehicles(consist);

		AdvanceWagonsAfterSwap(moving_front);
	}

	if (IsRailDepotTile(moving_front->tile)) {
		InvalidateWindowData(WindowClass::VehicleDepot, moving_front->tile);
	}

	consist->flags.Flip(VehicleRailFlag::Reversed);
	consist->flags.Reset(VehicleRailFlag::Reversing);

	/* recalculate cached data */
	consist->ConsistChanged(CCF_TRACK);

	/* update all images */
	for (Train *u = consist; u != nullptr; u = u->Next()) u->UpdateViewport(false, false);

	/* update crossing we were approaching */
	if (crossing != INVALID_TILE) UpdateLevelCrossing(crossing);

	/* maybe we are approaching crossing now, after reversal */
	crossing = TrainApproachingCrossingTile(moving_front);
	if (crossing != INVALID_TILE) MaybeBarCrossingWithSound(crossing);

	/* If we are inside a depot after reversing, don't bother with path reserving. */
	if (moving_front->track == Track::Depot) {
		/* Can't be stuck here as inside a depot is always a safe tile. */
		if (consist->flags.Test(VehicleRailFlag::Stuck)) SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
		consist->flags.Reset(VehicleRailFlag::Stuck);
		return;
	}

	/* VehicleExitDir does not always produce the desired dir for depots and
	 * tunnels/bridges that is needed for UpdateSignalsOnSegment. */
	DiagDirection dir = VehicleExitDir(moving_front->GetMovingDirection(), moving_front->track);
	if (IsRailDepotTile(moving_front->tile) || IsTileType(moving_front->tile, TileType::TunnelBridge)) dir = DiagDirection::Invalid;

	if (UpdateSignalsOnSegment(moving_front->tile, dir, consist->owner) == SigSegState::Path || _settings_game.pf.reserve_paths) {
		/* If we are currently on a tile with conventional signals, we can't treat the
		 * current tile as a safe tile or we would enter a PBS block without a reservation. */
		bool first_tile_okay = !HasBlockSignalOnTrackdir(moving_front->tile, moving_front->GetVehicleTrackdir());

		/* If we are on a depot tile facing outwards, do not treat the current tile as safe. */
		if (IsRailDepotTile(moving_front->tile) && TrackdirToExitdir(moving_front->GetVehicleTrackdir()) == GetRailDepotDirection(moving_front->tile)) first_tile_okay = false;

		if (IsRailStationTile(moving_front->tile)) SetRailStationPlatformReservation(moving_front->tile, TrackdirToExitdir(moving_front->GetVehicleTrackdir()), true);
		if (TryPathReserve(consist, false, first_tile_okay)) {
			/* Do a look-ahead now in case our current tile was already a safe tile. */
			CheckNextTrainTile(consist);
		} else if (consist->current_order.GetType() != OT_LOADING) {
			/* Do not wait for a way out when we're still loading */
			MarkTrainAsStuck(consist);
		}
	} else if (consist->flags.Test(VehicleRailFlag::Stuck)) {
		/* A train not inside a PBS block can't be stuck. */
		consist->flags.Reset(VehicleRailFlag::Stuck);
		consist->wait_counter = 0;
	}
}

/**
 * Reverse train.
 * @param flags type of operation
 * @param veh_id train to reverse
 * @param reverse_single_veh if true, reverse a unit in a train (needs to be in a depot)
 * @return the cost of this operation or an error
 */
/**
 * The driver of a standing train goes to the stand at its other end (CabDriveOp::Stand): the train goes the other way
 * from now on with its vehicles where they are -- pushing its wagons, as an engine does whose driver changed the cab.
 * Turned round as the game turns a train with an engine at one end only, its vehicles would change places: the engine
 * the player sits in came out at the far end of its wagons (the player, 17. 11.: "the Sergej bounces off the wagons,
 * turns, I am at the other stand and the wagons behind are not coupled").
 */
void ChangeTrainStand(Train *v)
{
	if (!v->IsFrontEngine() || v->cur_speed != 0 || v->vehstatus.Test(VehState::Crashed) || v->breakdown_ctr != 0) return;
	v->force_proceed = TFP_NONE;
	AutoRestoreBackup backing(_reverse_by_backing_up, true);
	ReverseTrainDirection(v, "zmena stanoviste (ridic v kabine)");
	InvalidateWindowData(WindowClass::VehicleView, v->index);
	SetWindowDirty(WindowClass::FirstPerson, 0);
}

CommandCost CmdReverseTrainDirection(DoCommandFlags flags, VehicleID veh_id, bool reverse_single_veh)
{
	Train *v = Train::GetIfValid(veh_id);
	if (v == nullptr) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	if (reverse_single_veh) {
		/* turn a single unit around */

		if (v->IsMultiheaded() || EngInfo(v->engine_type)->callback_mask.Test(VehicleCallbackMask::ArticEngine)) {
			return CommandCost(STR_ERROR_CAN_T_REVERSE_DIRECTION_RAIL_VEHICLE_MULTIPLE_UNITS);
		}

		Train *front = v->First();
		/* make sure the vehicle is stopped in the depot */
		if (!front->IsStoppedInDepot()) {
			return CommandCost(STR_ERROR_TRAINS_CAN_ONLY_BE_ALTERED_INSIDE_A_DEPOT);
		}

		if (flags.Test(DoCommandFlag::Execute)) {
			v->flags.Flip(VehicleRailFlag::Flipped);

			front->ConsistChanged(CCF_ARRANGE);
			SetWindowDirty(WindowClass::VehicleDepot, front->tile);
			SetWindowDirty(WindowClass::VehicleDetails, front->index);
			InvalidateWindowData(WindowClass::VehicleView, front->index);
			SetWindowClassesDirty(WindowClass::TrainList);
		}
	} else {
		/* turn the whole train around */
		if (!v->IsPrimaryVehicle()) return CMD_ERROR;
		if (v->vehstatus.Test(VehState::Crashed) || v->breakdown_ctr != 0) return CMD_ERROR;

		if (flags.Test(DoCommandFlag::Execute)) {
			/* Properly leave the station if we are loading and won't be loading anymore */
			if (v->current_order.IsType(OT_LOADING)) {
				const Vehicle *moving_back = v->GetMovingBack();

				/* not a station || different station --> leave the station */
				if (!IsTileType(moving_back->tile, TileType::Station) || GetStationIndex(moving_back->tile) != GetStationIndex(v->GetMovingFront()->tile)) {
					v->LeaveStation();
				}
			}

			/* We cancel any 'skip signal at dangers' here */
			v->force_proceed = TFP_NONE;
			/* A train standing in a wait of ours before a station waypoint,
			 * turned round by hand, is the player taking it over: the wait is
			 * over and it drives off the way it now faces -- booked, like any
			 * train, never blind. Not "proceed": that is the right to drive on
			 * without a road, and given here it sent a turned-round train
			 * through a junction into whoever held it (rig, new1.sav). See
			 * IsHoldingShortOfStationWaypoint(). */
			if (IsHoldingShortOfStationWaypoint(v)) v->flags.Set(VehicleRailFlag::HoldReleased);
			InvalidateWindowData(WindowClass::VehicleView, v->index);

			if (_settings_game.vehicle.train_acceleration_model != AccelerationModel::Original && v->cur_speed != 0) {
				v->flags.Flip(VehicleRailFlag::Reversing);
			} else {
				v->cur_speed = 0;
				v->SetLastSpeed();
				HideFillingPercent(&v->fill_percent_te_id);
				ReverseTrainDirection(v, "prikaz otoceni (cudlik hrace, nebo automatika hry)");
			}

			/* Unbunching data is no longer valid. */
			v->ResetDepotUnbunching();
		}
	}
	return CommandCost();
}

/**
 * Determine to what force_proceed should be changed.
 * If we are forced to proceed, cancel that order.
 * If we are marked stuck we would want to force the train to
 * proceed to the next signal unless we are stuck just before
 * the next signal. In the other cases we would like to pass
 * the signal at danger and run till the next signal we encounter.
 * @param t The train to determine the new value of force_proceed for.
 * @return The next state of force_proceed.
 */
static TrainForceProceeding DetermineNextTrainForceProceeding(const Train *t)
{
	if (t->vehstatus.Test(VehState::Crashed) || t->force_proceed == TFP_SIGNAL) return TFP_NONE;
	if (!t->flags.Test(VehicleRailFlag::Stuck)) return t->IsChainInDepot() ? TFP_STUCK : TFP_SIGNAL;

	const Train *moving_front = t->GetMovingFront();
	TileIndex next_tile = TileAddByDiagDir(moving_front->tile, TrackdirToExitdir(moving_front->GetVehicleTrackdir()));
	if (next_tile == INVALID_TILE || !IsTileType(next_tile, TileType::Railway) || !HasSignals(next_tile)) return TFP_STUCK;
	TrackBits new_tracks = DiagdirReachesTracks(TrackdirToExitdir(moving_front->GetVehicleTrackdir())) & GetTrackBits(next_tile);
	return new_tracks.Any() && HasSignalOnTrack(next_tile, FindFirstTrack(new_tracks)) ? TFP_SIGNAL : TFP_STUCK;
}

/**
 * Force a train through a red signal
 * @param flags type of operation
 * @param veh_id train to ignore the red signal
 * @return the cost of this operation or an error
 */
CommandCost CmdForceTrainProceed(DoCommandFlags flags, VehicleID veh_id)
{
	Train *t = Train::GetIfValid(veh_id);
	if (t == nullptr) return CMD_ERROR;

	if (!t->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(t->owner);
	if (ret.Failed()) return ret;


	if (flags.Test(DoCommandFlag::Execute)) {
		t->force_proceed = DetermineNextTrainForceProceeding(t);
		InvalidateWindowData(WindowClass::VehicleView, t->index);

		/* Unbunching data is no longer valid. */
		t->ResetDepotUnbunching();
	}

	return CommandCost();
}

/**
 * Try to find a depot nearby.
 * @param v %Train that wants a depot.
 * @param max_distance Maximal search distance.
 * @return Information where the closest train depot is located.
 * @pre The given vehicle must not be crashed!
 */
static FindDepotData FindClosestTrainDepot(Train *v, int max_distance)
{
	assert(!v->vehstatus.Test(VehState::Crashed));

	return YapfTrainFindNearestDepot(v, max_distance);
}

ClosestDepot Train::FindClosestDepot()
{
	FindDepotData tfdd = FindClosestTrainDepot(this, 0);
	if (tfdd.best_length == UINT_MAX) return ClosestDepot();

	return ClosestDepot(tfdd.tile, GetDepotIndex(tfdd.tile), tfdd.reverse);
}

void Train::PlayLeaveStationSound(bool force) const
{
	static const SoundFx sfx[] = {
		SND_04_DEPARTURE_STEAM,
		SND_0A_DEPARTURE_TRAIN,
		SND_0A_DEPARTURE_TRAIN,
		SND_47_DEPARTURE_MONORAIL,
		SND_41_DEPARTURE_MAGLEV
	};

	if (PlayVehicleSound(this, VSE_START, force)) return;

	SndPlayVehicleFx(sfx[to_underlying(RailVehInfo(this->engine_type)->engclass)], this);
}

/**
 * Check if the train is on the last reserved tile and try to extend the path then.
 * @param consist %Train that needs its path extended.
 */
static void CheckNextTrainTile(Train *consist)
{
	/* Don't do any look-ahead if path_backoff_interval is 255. */
	if (_settings_game.pf.path_backoff_interval == 255) return;

	const Train *moving_front = consist->GetMovingFront();

	/* Exit if we are inside a depot. */
	if (moving_front->track == Track::Depot) return;

	/* Nothing to look ahead to for a collector waiting short of a station
	 * waypoint; see IsHoldingShortOfStationWaypoint(). */
	if (IsHoldingShortOfStationWaypoint(consist)) return;

	switch (consist->current_order.GetType()) {
		/* Exit if we reached our destination depot. */
		case OT_GOTO_DEPOT:
			if (moving_front->tile == consist->dest_tile) return;
			break;

		case OT_GOTO_WAYPOINT:
			/* If we reached our waypoint, make sure we see that. */
			if (IsRailWaypointTile(moving_front->tile) && GetStationIndex(moving_front->tile) == consist->current_order.GetDestination()) ProcessOrders(consist);
			break;

		case OT_NOTHING:
		case OT_LEAVESTATION:
		case OT_LOADING:
			/* Exit if the current order doesn't have a destination, but the train has orders. */
			if (consist->GetNumOrders() > 0) return;
			break;

		default:
			break;
	}
	/* Exit if we are on a station tile and are going to stop. */
	if (IsRailStationTile(moving_front->tile) && consist->current_order.ShouldStopAtStation(consist, GetStationIndex(moving_front->tile))) return;

	Trackdir td = moving_front->GetVehicleTrackdir();

	/* On a tile with a red non-pbs signal, don't look ahead. */
	if (HasBlockSignalOnTrackdir(moving_front->tile, td) && GetSignalStateByTrackdir(moving_front->tile, td) == SignalState::Red) return;

	CFollowTrackRail ft(consist);
	if (!ft.Follow(moving_front->tile, td)) return;

	if (!HasReservedTracks(ft.new_tile, TrackdirBitsToTrackBits(ft.new_td_bits))) {
		/* Next tile is not reserved. */
		if (ft.new_td_bits.Count() == 1) {
			if (HasPbsSignalOnTrackdir(ft.new_tile, FindFirstTrackdir(ft.new_td_bits))) {
				/* If the next tile is a PBS signal, try to make a reservation. */
				TrackBits tracks = TrackdirBitsToTrackBits(ft.new_td_bits);
				if (Rail90DegTurnDisallowed(GetTileRailType(ft.old_tile), GetTileRailType(ft.new_tile), Forbid90DegFor(consist))) {
					tracks.Reset(TrackCrossesTracks(TrackdirToTrack(ft.old_td)));
				}
				ChooseTrainTrack(consist, ft.new_tile, ft.exitdir, tracks, false, nullptr, false);
			}
		}
	}
}

/**
 * Does this train stand where it is until somebody comes and fetches it?
 *
 * A casualty waiting for its tow -- broken down, wrecked or sold -- and a rake
 * with no engine on it. Neither moves by itself, which is the one thing block
 * signalling keeps trains apart for; see the full block in
 * CheckTrainStayInDepot().
 *
 * @param t any vehicle of the train
 * @return whether it is such a train
 */
static bool StandsUntilFetched(const Train *t)
{
	const Train *head = t->First();
	return head->IsFreeWagon() || IsWaitingToBeRescued(head);
}

/**
 * Will the train stay in the depot the next tick?
 * @param v %Train to check.
 * @return True if it stays in the depot, false otherwise.
 */
static bool CheckTrainStayInDepot(Train *v)
{
	/* bail out if not all wagons are in the same depot or not in a depot at all */
	for (const Train *u = v; u != nullptr; u = u->Next()) {
		if (u->track != Track::Depot || u->tile != v->tile) return false;
	}

	/* Whatever way into the shed left it facing the wall while led by its
	 * head, or the door while led by its tail, it does not leave like that:
	 * it drove at the back wall, backed up with only its first vehicle out of
	 * hiding, and left the rest of itself in the shed. Said in the record,
	 * because it means some way into a shed still gets this wrong; a save
	 * made before the depot window was mended gets it put right here. See
	 * FaceTrainOutOfDepot(). */
	if (uint turned = FaceTrainOutOfDepot(v); turned != 0) {
		LogAnomaly("Vlak {}: v depu ({},{}) mirilo {} vozidel jinam, nez vlak vyjede (couva {}) - natocena podle vedouciho konce",
				v->unitnumber, TileX(v->tile), TileY(v->tile), turned, v->IsDrivingBackwards() ? "ano" : "ne");
		for (Train *u = v; u != nullptr; u = u->Next()) u->UpdateViewport(false, false);
	}

	/* A rescue engine held in here with a call-out on it says why, the same
	 * way every other way of standing still in this feature says why: the
	 * place that decides is the place that says so. Two gates below can hold
	 * it -- a full block outside the door, and no reservable route to the
	 * casualty -- and the window used to say only "cannot leave" for both. */
	bool on_call = v->vehicle_flags.Test(VehicleFlag::RescueEngine) && v->rescue_target != VehicleID::Invalid();

	/* if the train got no power, then keep it in the depot */
	if (v->gcache.cached_power == 0) {
		v->vehstatus.Set(VehState::Stopped);
		SetWindowDirty(WindowClass::VehicleDepot, v->tile);
		return true;
	}

	/* Check if we should wait here for unbunching. */
	if (v->IsWaitingForUnbunching()) return true;

	SigSegState seg_state;

	if (v->force_proceed == TFP_NONE) {
		/* force proceed was not pressed */
		if (++v->wait_counter < 37) {
			SetWindowClassesDirty(WindowClass::TrainList);
			return true;
		}

		v->wait_counter = 0;

		seg_state = _settings_game.pf.reserve_paths ? SigSegState::Path : UpdateSignalsOnSegment(v->tile, DiagDirection::Invalid, v->owner);
		/* A block is full with anything at all standing in it, and a train
		 * waiting for this engine stands in it until this engine comes: on a
		 * line with no signals the whole line and the shed door are one block,
		 * and the tow sat behind that door, "exit blocked", for as long as the
		 * case lasted -- the player's sold train, four times over, given up on
		 * each time with two engines on call beside it. What the rule is there
		 * to keep apart is trains that move. So a tow on its way out reads the
		 * block again without the ones that cannot -- casualties waiting and
		 * rakes left standing -- and goes if that leaves it empty. It still
		 * goes on the whole road booked or not at all, like every tow (below);
		 * anything able to move in that block keeps it at home as before. */
		if (seg_state == SigSegState::Full && on_call && IsFetchingCasualty(v) && !HasDepotReservation(v->tile) &&
				IsDepotSegmentFreeBut(v->tile, v->owner, StandsUntilFetched)) {
			seg_state = SigSegState::Free;
		}
		if (seg_state == SigSegState::Full || HasDepotReservation(v->tile)) {
			/* Full and no PBS signal in block or depot reserved, can't exit. */
			if (on_call) v->rescue_hold = RescueHold::ExitBlocked;
			SetWindowClassesDirty(WindowClass::TrainList);
			return true;
		}
	} else {
		seg_state = _settings_game.pf.reserve_paths ? SigSegState::Path : UpdateSignalsOnSegment(v->tile, DiagDirection::Invalid, v->owner);
	}

	/* We are leaving a depot, but have to go to the exact same one; re-enter. */
	if (v->current_order.IsType(OT_GOTO_DEPOT) && v->tile == v->dest_tile) {
		/* Service when depot has no reservation. */
		if (!HasDepotReservation(v->tile)) VehicleEnterDepot(v);
		return true;
	}

	/* Only leave when we can reserve a path to our destination.
	 *
	 * For a rescue engine on its way out, whatever the signalling says. An
	 * ordinary train may leave a shed into a block that is merely free, with
	 * nothing booked, because block signalling will stop it further along and
	 * standing at a signal is a thing it is allowed to do. The one train that
	 * is not allowed to do that is this one: it may not stop anywhere short of
	 * the casualty, so leaving on anything less than the whole road booked is
	 * leaving to stand on the open line -- which is exactly where the player
	 * found it, out of the shed, holding one tile of main line, asking every
	 * few ticks for a road that a parked train was sitting on.
	 *
	 * The whole road or the shed. Those are the only two places it belongs. */
	_rescue_road_failure.clear();
	if ((seg_state == SigSegState::Path || IsFetchingCasualty(v)) && !TryPathReserve(v) && v->force_proceed == TFP_NONE) {
		/* No path and no force proceed. */
		if (on_call) {
			v->rescue_hold = RescueHold::NoPath;
			/* A case whose road cannot be booked is not the only case there
			 * is. Held to it, the engine sat in its shed for as long as that
			 * road stayed shut -- with wagons the player had called it for
			 * standing opposite the door, told there was no tow within reach.
			 * After a few refusals it lets this one go and the next look
			 * puts the others first; this one is tried again when it is
			 * alone, or once another case has been seen to. So it waits at
			 * home until the road comes free or the case is gone: it does
			 * not go and clear what stands in the way, a tow fetches only
			 * what it was sent for.
			 *
			 * The record says what stood in the way and where. "Could not
			 * get there" was all it said, and a case the rig found -- an
			 * engine broken down right behind the rake it had just left on
			 * the platform, the rake standing on the one place the tow could
			 * stop -- read from it as a tow that would not go. */
			/* Only a case still out there is let go: one in hand -- a foreign one turned round in a shed on its way to
			 * its owner's (rail_sharing.h) -- waits for the road, it cannot be put down anywhere but where it goes. */
			if (++v->rescue_nopath_tries >= 8 && !IsRescueTargetAttached(v)) {
				const Train *casualty = Train::GetIfValid(v->rescue_target);
				LogAnomaly("Vlak {}: odtah - k pripadu {} ({}) na ({},{}) se osmkrat po sobe nedalo dostat, ceka doma, dokud se cesta neuvolni nebo pripad nezmizi. Duvod: {}",
						v->unitnumber, v->rescue_target.base(),
						casualty == nullptr ? "neexistuje" : casualty->IsFreeWagon() ? "vagonky" :
								casualty->IsSoldForScrap() ? "prodany vlak" : casualty->IsWrecked() ? "vrak" : "porucha",
						casualty == nullptr ? 0 : TileX(casualty->tile), casualty == nullptr ? 0 : TileY(casualty->tile),
						_rescue_road_failure.empty() ? std::string("neznamy - hledani cesty nerekl proc") : _rescue_road_failure);
				v->rescue_skip = v->rescue_target;
				v->rescue_nopath_tries = 0;
				EndRescueErrand(v);
				v->current_order.MakeDummy();
				v->SetDestTile(INVALID_TILE);
				InvalidateWindowData(WindowClass::VehicleView, v->index);
			}
		}
		if (_show_train_orientation) {
			SayOnChange(v, fmt::format("Vlak {}: vyjezd z depa odlozen - cesta se nepodarila zarezervovat", v->unitnumber));
		}
		SetWindowClassesDirty(WindowClass::TrainList);
		MarkTrainAsStuck(v);
		return true;
	}

	if (on_call) v->rescue_hold = RescueHold::None;

	if (_show_train_orientation) {
		PBSTileInfo res = FollowTrainReservation(v);
		TileIndex mouth = TileAddByDiagDir(v->tile, GetRailDepotDirection(v->tile));
		IConsolePrint(CC_INFO, "Vlak {}: vyjizdi z depa ({},{}) - stav segmentu {}, cesta {}, rezervace konci na ({},{}), usti rez {:#x}",
				v->unitnumber, TileX(v->tile), TileY(v->tile), to_underlying(seg_state),
				seg_state == SigSegState::Path ? "zarezervovana" : "bez rezervace (blokove navesti)",
				TileX(res.tile), TileY(res.tile), GetReservedTrackbits(mouth).base());
	}

	SetDepotReservation(v->tile, true);
	if (_settings_client.gui.show_track_reservation) MarkTileDirtyByTile(v->tile);

	VehicleServiceInDepot(v);
	v->LeaveUnbunchingDepot();
	v->PlayLeaveStationSound();
	SetWindowClassesDirty(WindowClass::TrainList);

	/* Whichever end is going to lead is the one that comes out, which is not
	 * always the head of the chain: a train that reversed in leads with its
	 * other end. Giving the track to and unhiding the head regardless is what
	 * used to force every train to be turned round on the way in, so that the
	 * assumption held. Everything below this that is about the train as a whole
	 * -- its speed, its acceleration -- still belongs to the head. See
	 * FEATURE_DESIGN_COUPLING_TOW.md. */
	Train *moving_front = v->GetMovingFront();

	moving_front->track = AxisToTrack(DiagDirToAxis(DirToDiagDir(moving_front->direction)));

	moving_front->vehstatus.Reset(VehState::Hidden);
	v->cur_speed = 0;

	moving_front->UpdateViewport(true, true);
	moving_front->UpdatePosition();
	UpdateSignalsOnSegment(v->tile, DiagDirection::Invalid, v->owner);
	v->UpdateAcceleration();
	InvalidateWindowData(WindowClass::VehicleDepot, v->tile);

	return false;
}

/**
 * Clear the reservation of \a tile that was just left by a wagon on \a track_dir.
 * @param v %Train owning the reservation.
 * @param tile Tile with reservation to clear.
 * @param track_dir Track direction to clear.
 */

static void ClearPathReservation(const Train *v, TileIndex tile, Trackdir track_dir)
{
	/* Rig: given back on this train's behalf, unless a wider walk already
	 * said whose it was. */
	AutoRestoreBackup ground_freer(_ground_freer, _ground_freer == nullptr ? v->First() : _ground_freer);
	AutoRestoreBackup ground_freer_why(_ground_freer_why, _ground_freer_why == nullptr ? "ClearPathReservation" : _ground_freer_why);

	DiagDirection dir = TrackdirToExitdir(track_dir);

	if (IsTileType(tile, TileType::TunnelBridge)) {
		/* Are we just leaving a tunnel/bridge? */
		if (GetTunnelBridgeDirection(tile) == ReverseDiagDir(dir)) {
			TileIndex end = GetOtherTunnelBridgeEnd(tile);

			if (TunnelBridgeIsFree(tile, end, v).Succeeded()) {
				/* Free the reservation only if no other train is on the tiles. */
				SetTunnelBridgeReservation(tile, false);
				SetTunnelBridgeReservation(end, false);
				/* The mouths read as booked until this moment, and the last
				 * vehicle coming out asked them what to show before it. Asked
				 * again now, an empty bore shows green at both ends instead of
				 * staying red until the next train comes. */
				UpdateTunnelBridgeSignals(tile);

				if (_settings_client.gui.show_track_reservation) {
					if (IsBridge(tile)) {
						MarkBridgeDirty(tile);
					} else {
						MarkTileDirtyByTile(tile);
						MarkTileDirtyByTile(end);
					}
				}
			}
		}
	} else if (IsRailStationTile(tile)) {
		TileIndex new_tile = TileAddByDiagDir(tile, dir);
		/* If the new tile is not a further tile of the same station, we
		 * clear the reservation for the whole platform -- but only if no
		 * OTHER train is still standing on it (mirrors the "only if free"
		 * check just above for tunnels/bridges, and the same check used
		 * when a wagon is deleted, see IsRailStationPlatformOccupied()).
		 * Without this, a "free wagon" chain left behind by a decouple
		 * order loses its PBS reservation the instant the rest of the
		 * train it was split from leaves the platform, even though it is
		 * still physically standing there. See
		 * FEATURE_DESIGN_COUPLING_TOW.md.
		 *
		 * "Other" is the operative word: v itself is still passing
		 * through/leaving the platform when this runs (this is called
		 * per-tile as its rear vacates each one), so on a platform longer
		 * than one tile, v's own remaining wagons are still physically on
		 * other platform tiles at this exact moment. Without excluding v,
		 * the occupancy check would see "occupied" (by v itself, mid-
		 * departure) and never clear the reservation behind ANY train on
		 * a multi-tile platform -- not just decoupled ones. */
		if (!IsCompatibleTrainStationTile(new_tile, tile) && !IsRailStationPlatformOccupied(tile, v)) {
			SetRailStationPlatformReservation(tile, ReverseDiagDir(dir), false);
		}
	} else {
		/* Any other tile -- unless another train still stands on that track
		 * of it, the same rule as for a platform and a bore above. Two trains
		 * share a tile out on the line when one stood against the other: a
		 * rescue engine against its casualty, giving the case up and driving
		 * off. Its tail leaving the tile gave back the track the casualty's
		 * last wagon stood on, and the casualty stood on the open line
		 * holding all of itself but that (rig scene porouchanydlouhy). */
		Track track = TrackdirToTrack(track_dir);
		const Train *first = v->First();
		bool other_stands_here = HasVehicleOnTile(tile, [first, track](const Vehicle *u) {
			return u->type == VehicleType::Train && Train::From(u)->First() != first && Train::From(u)->track.Test(track);
		});
		if (!other_stands_here) UnreserveRailTrack(tile, track);
	}
}

/**
 * Free the reserved path in front of a vehicle.
 * @param consist %Train owning the reserved path.
 * @param from_tile Free only what lies beyond this tile of the path, or
 *        INVALID_TILE for everything in front of the train. A road is now
 *        extended from a distance (see CheckNextTrainTile()), and an
 *        extension that comes to nothing must give back only what it laid,
 *        not the road up to the waiting position it was asked from.
 * @param from_td The trackdir of the path on @p from_tile.
 */
void FreeTrainTrackReservation(const Train *consist, TileIndex from_tile, Trackdir from_td)
{
	/* A headless "free wagon" chain left behind by a decouple order (see
	 * FEATURE_DESIGN_COUPLING_TOW.md) can now be found here via
	 * GetTrainForReservation() from track/tunnel/station edit commands --
	 * something that could never happen in vanilla, where every standalone
	 * train on open track was guaranteed to have a front engine. Such a
	 * chain isn't moving and isn't following a path forward; its own
	 * under-body reservation is set once by ReserveTrackUnderConsist() and
	 * isn't this function's concern, so just no-op instead of asserting. */
	if (!consist->IsFrontEngine()) return;

	/* Rig: whatever this walk gives back is given back on this train's behalf. */
	AutoRestoreBackup ground_freer(_ground_freer, consist);
	AutoRestoreBackup ground_freer_why(_ground_freer_why, "FreeTrainTrackReservation");

	const Train *moving_front = consist->GetMovingFront();
	TileIndex tile = moving_front->tile;
	Trackdir td = moving_front->GetVehicleTrackdir();

	/* Some vehicles have no answer to "which way are you pointing" -- vanilla
	 * gives none for anything it counts as wreckage. Walking a reservation from
	 * a non-answer puts the game down at the first place that tries to turn it
	 * into a piece of track, and that is a whole class of crash rather than one
	 * bug: the callers of this are all over the place and none of them can be
	 * expected to have checked. There is also nothing sensible to do with such
	 * a train, so nothing is what is done. */
	if (!IsValidTrackdir(td)) return;
	bool free_tile = tile != moving_front->tile || !(IsRailStationTile(moving_front->tile) || IsTileType(moving_front->tile, TileType::TunnelBridge));
	StationID station_id = IsRailStationTile(moving_front->tile) ? GetStationIndex(moving_front->tile) : StationID::Invalid();

	/* Can't be holding a reservation if we enter a depot. */
	if (IsRailDepotTile(tile) && TrackdirToExitdir(td) != GetRailDepotDirection(tile)) return;
	if (moving_front->track == Track::Depot) {
		/* Front engine is in a depot. We enter if some part is not in the depot. */
		for (const Train *u = consist; u != nullptr; u = u->Next()) {
			if (u->track != Track::Depot || u->tile != consist->tile) return;
		}
	}
	/* Don't free reservation if it's not ours. */
	if (TracksOverlap(GetReservedTrackbits(tile) | TrackdirToTrack(td))) return;

	if (from_tile != INVALID_TILE && from_tile != tile && IsValidTrackdir(from_td)) {
		/* Walk from the given tile of the path instead; it stays booked. A
		 * road ending in a shed has nothing beyond it: the follower would
		 * turn round there and walk the road back towards the train. */
		if (IsRailDepotTile(from_tile)) return;
		tile = from_tile;
		td = from_td;
		free_tile = true;
	}

	CFollowTrackRail ft(consist, GetAllCompatibleRailTypes(consist->railtypes));
	while (ft.Follow(tile, td)) {
		tile = ft.new_tile;
		TrackdirBits bits = ft.new_td_bits & TrackBitsToTrackdirBits(GetReservedTrackbits(tile));
		td = RemoveFirstTrackdir(bits);
		assert(bits.None());

		if (!IsValidTrackdir(td)) break;

		/* A collector books the free tiles of its rake's platform along with
		 * its road (CYapfReserveTrack::TryReservePath(), yapf_rail.cpp), and
		 * they are its to give back. The platform is crossed here in one step
		 * and the walk stops at the rake standing on it, so nothing further
		 * down would ever reach them -- and a platform tile left booked by a
		 * train that has gone elsewhere is a platform nobody can use again.
		 * Only the tiles with nobody on them: the rake's own ground is the
		 * rake's, and so is any other train's. */
		if (ft.is_station && consist->current_order.ShouldGoToCouple()) {
			TileIndexDiff step = TileOffsByDiagDir(ft.exitdir);
			TileIndex t = ft.new_tile - step * ft.tiles_skipped;
			for (int left = ft.tiles_skipped; left >= 0; left--, t += step) {
				if (!IsRailStationTile(t) || !HasStationReservation(t)) break;
				bool occupied = false;
				for (const Vehicle *u : VehiclesOnTile(t)) {
					if (u->type == VehicleType::Train) { occupied = true; break; }
				}
				if (occupied) break;
				SetRailStationReservation(t, false);
				MarkTileDirtyByTile(t);
			}
		}

		/* Ground another train is standing on is that train's, whatever is
		 * booked on it and however it joins on to this one's road. Vanilla
		 * never gets here: a road ends at a signal, and a signal with a
		 * stranger's booking beyond it shows red, which stops the walk. A
		 * rescue engine's road ends nose to nose with the casualty instead, on
		 * a line it booked against the signals -- so from its front the walk
		 * ran straight on through the casualty's footprint, on past the
		 * opposing signals, and took the ground from under a train waiting
		 * behind the casualty. The next train out of the shed booked a road
		 * over that train and hit it (saves/porucha_za_vlakem.sav). */
		/* A shed is the one exception: the trains parked inside it stand on
		 * no road and own no booking, and the shed's single booking bit is
		 * this train's, laid when its road ran on into the shed (a station
		 * stop with no signal beyond books through to the next order). Ending
		 * the walk here left that bit set for good, and a shed booked by
		 * nobody is a shed no train can ever enter again: the feeder that had
		 * just put its wagons down on the platform stood there for the rest
		 * of the game, "waiting for a free path" to a shed with only parked
		 * trains inside. */
		/* Only a train on this piece of track, or on one crossing it: two
		 * parallel pieces on one tile (the two diagonals of a double line)
		 * are two roads. Asked of the whole tile, a train passing on the
		 * other diagonal ended the walk, and what lay beyond stayed booked
		 * to nobody: on the player's junction (Paničky Transport) each of two
		 * trains, refused its road while the other stood alongside, left a
		 * piece of it behind, and each then waited for track nobody held --
		 * one at a green signal. A shed or a tunnel end is still asked
		 * whole: its one bit is no piece of plain track. */
		bool someone_else_here = false;
		if (!IsRailDepotTile(tile)) {
			for (const Vehicle *u : VehiclesOnTile(tile)) {
				if (u->type != VehicleType::Train || Train::From(u)->First() == consist) continue;
				TrackBits on = Train::From(u)->track;
				if (on.Any({Track::Wormhole, Track::Depot}) || TrackOverlapsTracks(on, TrackdirToTrack(td))) {
					someone_else_here = true;
					break;
				}
			}
		}
		if (someone_else_here) break;

		if (IsTileType(tile, TileType::Railway)) {
			if (HasSignalOnTrackdir(tile, td) && !IsPbsSignal(GetSignalType(tile, TrackdirToTrack(td)))) {
				/* Conventional signal along trackdir: remove reservation and stop. */
				UnreserveRailTrack(tile, TrackdirToTrack(td));
				break;
			}
			if (HasPbsSignalOnTrackdir(tile, td)) {
				if (GetSignalStateByTrackdir(tile, td) == SignalState::Red) {
					/* Red PBS signal? Can't be our reservation, would be green then -- unless this is a rescue
					 * engine: it books on past a red path signal to the casualty standing in the block beyond, and
					 * the signal stays red. Stopping here left that block booked by nobody for good, the casualty's
					 * stopping place with it, and a rescue engine the player turned round on its way out could never
					 * book its road again (the player's save obmenaporucha, a tow turned before it had coupled,
					 * 21. 11.: (148,167) and the junction (147,167) held for the rest of the game). The walk still
					 * ends at the casualty itself: ground another train stands on is that train's, above. */
					if (!IsFetchingCasualty(consist)) break;
				} else {
					/* Turn the signal back to red. */
					SetSignalStateByTrackdir(tile, td, SignalState::Red);
					MarkTileDirtyByTile(tile);
				}
			} else if (HasPbsSignalOnTrackdir(tile, ReverseTrackdir(td))) {
				/* Reservation passes an opposing path signal. Mark signal for update to re-establish the proper default state. */
				AddSideToSignalBuffer(tile, TrackdirToExitdir(ReverseTrackdir(td)), consist->owner);
			} else if (HasSignalOnTrackdir(tile, ReverseTrackdir(td)) && IsOnewaySignal(tile, TrackdirToTrack(td)) &&
					!IsFetchingCasualty(consist)) {
				/* A rescue engine books its way past signals that face it (see
				 * IsSafeWaitingPosition), so letting go has to be able to walk
				 * the same way. Stopping here would leave every tile beyond the
				 * first opposing signal booked to a train that is no longer
				 * coming -- track held for good, by nobody. */
				break;
			}
		}

		/* Don't free first station/bridge/tunnel if we are on it. */
		if (free_tile || (!(ft.is_station && GetStationIndex(ft.new_tile) == station_id) && !ft.is_tunnel && !ft.is_bridge)) ClearPathReservation(consist, tile, td);

		free_tile = true;
	}

	UpdateSignalsInBuffer();
}

/**
 * The tracks of a switch a train may take as the player asked from its cab (Vehicle::cab_turn): the one turning most to
 * that side, or the straight one where none turns so; all of them where nothing is asked or there is no choice.
 * @param v the train
 * @param enterdir the way it goes onto the tile
 * @param tracks the tracks it can take there
 */
static TrackBits CabWishedTracks(const Train *v, DiagDirection enterdir, TrackBits tracks)
{
	if (v->cab_turn == Vehicle::CAB_TURN_NONE || tracks.Count() < 2) return tracks;
	const int heading = to_underlying(DiagDirToDir(enterdir));
	Track side = Track::Invalid, straight = Track::Invalid;
	int best = 0;
	for (Track t : tracks) {
		const int d = (to_underlying(TrackdirTravelDirection(TrackEnterdirToTrackdir(t, enterdir))) - heading) & 7;
		if (d == 0) {
			straight = t;
			continue;
		}
		/* Clockwise seen from above is to the right: 1-3 right, 5-7 left; how much, the more the better. */
		const int how = v->cab_turn == 1 ? (d <= 3 ? d : 0) : (d >= 5 ? 8 - d : 0);
		if (how > best) {
			best = how;
			side = t;
		}
	}
	if (side != Track::Invalid) return TrackBits{side};
	if (straight != Track::Invalid) return TrackBits{straight};
	return tracks;
}

/**
 * Perform pathfinding for a train.
 *
 * @param v The train
 * @param tile The tile the train is about to enter
 * @param enterdir Diagonal direction the train is coming from
 * @param tracks Usable tracks on the new tile
 * @param[out] path_found Whether a path has been found or not.
 * @param do_track_reservation Path reservation is requested
 * @param[out] dest State and destination of the requested path
 * @param[out] final_dest Final tile of the best path found
 * @return The best track the train should follow
 */
static Track DoTrainPathfind(const Train *v, TileIndex tile, DiagDirection enterdir, TrackBits tracks, bool &path_found, bool do_track_reservation, PBSTileInfo *dest, TileIndex *final_dest)
{
	if (final_dest != nullptr) *final_dest = INVALID_TILE;
	/* At a switch the way the player asked from the cab (Vehicle::cab_turn): only that track to choose from -- its
	 * branch to that side, or straight on where it has none; the search from there as ever. */
	tracks = CabWishedTracks(v, enterdir, tracks);
	return YapfTrainChooseTrack(v, tile, enterdir, tracks, path_found, do_track_reservation, dest, final_dest);
}

/**
 * Extend a train path as far as possible. Stops on encountering a safe tile,
 * another reservation or a track choice.
 * @param v The train to extend the reservation for.
 * @param new_tracks Optional pointer to the track bits at the end of the reservation.
 * @param enterdir Optional pointer to the enter dir at the end of the reservation.
 * @return Information about the reservation, empty if no path could be found.
 */
static PBSTileInfo ExtendTrainReservation(const Train *v, TrackBits *new_tracks, DiagDirection *enterdir)
{
	PBSTileInfo origin = FollowTrainReservation(v);

	CFollowTrackRail ft(v);

	std::vector<std::pair<TileIndex, Trackdir>> signals_set_to_red;

	TileIndex tile = origin.tile;
	Trackdir  cur_td = origin.trackdir;
	bool rescue_run = IsFetchingCasualty(v->First());

	while (ft.Follow(tile, cur_td)) {
		if (ft.new_td_bits.Count() == 1) {
			/* Possible signal tile. A signal facing a rescue engine is not a
			 * wall to it; going the wrong way up a worked line is how it
			 * reaches a casualty at all. See IsSafeWaitingPosition(). */
			if (!rescue_run && HasOnewaySignalBlockingTrackdir(ft.new_tile, FindFirstTrackdir(ft.new_td_bits))) break;
		}

		if (Rail90DegTurnDisallowed(GetTileRailType(ft.old_tile), GetTileRailType(ft.new_tile), Forbid90DegFor(v))) {
			ft.new_td_bits.Reset(TrackdirCrossesTrackdirs(ft.old_td));
			if (ft.new_td_bits.None()) break;
		}

		/* Station, depot or waypoint are a possible target. */
		bool target_seen = ft.is_station || (IsTileType(ft.new_tile, TileType::Railway) && !IsPlainRail(ft.new_tile));
		if (target_seen || ft.new_td_bits.Count() > 1) {
			/* Choice found or possible target encountered.
			 * On finding a possible target, we need to stop and let the pathfinder handle the
			 * remaining path. This is because we don't know if this target is in one of our
			 * orders, so we might cause pathfinding to fail later on if we find a choice.
			 * This failure would cause a bogus call to TryReserveSafePath which might reserve
			 * a wrong path not leading to our next destination. */
			if (HasReservedTracks(ft.new_tile, TrackdirBitsToTrackBits(TrackdirReachesTrackdirs(ft.old_td)))) break;

			/* If we did skip some tiles, backtrack to the first skipped tile so the pathfinder
			 * actually starts its search at the first unreserved tile. */
			if (ft.tiles_skipped != 0) ft.new_tile -= TileOffsByDiagDir(ft.exitdir) * ft.tiles_skipped;

			/* Choice found, path valid but not okay. Save info about the choice tile as well. */
			if (new_tracks != nullptr) *new_tracks = TrackdirBitsToTrackBits(ft.new_td_bits);
			if (enterdir != nullptr) *enterdir = ft.exitdir;
			return PBSTileInfo(ft.new_tile, ft.old_td, false);
		}

		tile = ft.new_tile;
		cur_td = FindFirstTrackdir(ft.new_td_bits);

		Trackdir rev_td = ReverseTrackdir(cur_td);
		if (IsSafeWaitingPosition(v, tile, cur_td, true, Forbid90DegFor(v))) {
			bool wp_free = IsWaitingPositionFree(v, tile, cur_td, Forbid90DegFor(v));
			if (!(wp_free && TryReserveRailTrack(tile, TrackdirToTrack(cur_td), true, cur_td))) break;
			/* Green path signal opposing the path? Turn to red. */
			if (HasPbsSignalOnTrackdir(tile, rev_td) && GetSignalStateByTrackdir(tile, rev_td) == SignalState::Green) {
				signals_set_to_red.emplace_back(tile, rev_td);
				SetSignalStateByTrackdir(tile, rev_td, SignalState::Red);
				MarkTileDirtyByTile(tile);
			}
			/* Safe position is all good, path valid and okay. */
			return PBSTileInfo(tile, cur_td, true);
		}

		if (!TryReserveRailTrack(tile, TrackdirToTrack(cur_td), true, cur_td)) break;

		/* Green path signal opposing the path? Turn to red. */
		if (HasPbsSignalOnTrackdir(tile, rev_td) && GetSignalStateByTrackdir(tile, rev_td) == SignalState::Green) {
			signals_set_to_red.emplace_back(tile, rev_td);
			SetSignalStateByTrackdir(tile, rev_td, SignalState::Red);
			MarkTileDirtyByTile(tile);
		}
	}

	if (ft.err == CFollowTrackRail::ErrorCode::Owner || ft.err == CFollowTrackRail::ErrorCode::NoWay) {
		/* End of line, path valid and okay. */
		return PBSTileInfo(ft.old_tile, ft.old_td, true);
	}

	/* Sorry, can't reserve path, back out. */
	tile = origin.tile;
	cur_td = origin.trackdir;
	TileIndex stopped = ft.old_tile;
	Trackdir  stopped_td = ft.old_td;
	while (tile != stopped || cur_td != stopped_td) {
		if (!ft.Follow(tile, cur_td)) break;

		if (Rail90DegTurnDisallowed(GetTileRailType(ft.old_tile), GetTileRailType(ft.new_tile), Forbid90DegFor(v))) {
			ft.new_td_bits.Reset(TrackdirCrossesTrackdirs(ft.old_td));
			assert(ft.new_td_bits.Any());
		}
		assert(ft.new_td_bits.Count() == 1);

		tile = ft.new_tile;
		cur_td = FindFirstTrackdir(ft.new_td_bits);

		UnreserveRailTrack(tile, TrackdirToTrack(cur_td));
	}

	/* Re-instate green signals we turned to red. */
	for (auto [sig_tile, td] : signals_set_to_red) {
		SetSignalStateByTrackdir(sig_tile, td, SignalState::Green);
	}

	/* Path invalid. */
	return PBSTileInfo();
}

/**
 * Release a reservation that starts at @p tile but that no train's own
 * reservation connects to, and which #FreeTrainTrackReservation therefore can
 * never reach: that function only ever walks forward from a train's own
 * position, so it cleans up nothing that isn't contiguous with the train.
 *
 * Normally no such reservation can exist -- the pathfinder is only ever asked
 * to reserve onward from a point #ExtendTrainReservation already reserved
 * contiguously from the train. This feature breaks that invariant on purpose
 * in one place (see #ChooseTrainTrack: when the quick, choice-free walk of
 * ExtendTrainReservation is blocked outright by a decoupled wagon chain, the
 * full pathfinder is asked to look for a way around starting from a tile the
 * train hasn't reached yet), so it also has to be able to undo it. Leaving it
 * behind is what showed up in-game as a phantom reserved track sticking out of
 * a station past decoupled wagons, with nothing standing on it. See
 * FEATURE_DESIGN_COUPLING_TOW.md.
 *
 * @param v The train the (failed) reservation was being made for.
 * @param tile First tile of the orphaned reservation.
 * @param enterdir Direction the path would have been entered from.
 */
static void FreeOrphanedReservation(const Train *v, TileIndex tile, DiagDirection enterdir)
{
	TrackBits res = GetReservedTrackbits(tile) & DiagdirReachesTracks(enterdir);
	if (res.None()) return;

	CFollowTrackRail ft(v);
	TileIndex cur_tile = tile;
	Trackdir cur_td = TrackEnterdirToTrackdir(FindFirstTrack(res), enterdir);

	/* Bounded purely as a belt-and-braces guard against a pathological
	 * looping layout; a reservation is always finite in practice. */
	for (uint safety = 0; safety < 1024; safety++) {
		/* Never strip the reservation off a tile a train is standing on.
		 * A stationary consist keeps its own tiles reserved from underneath
		 * itself (Train::ReserveTrackUnderConsist()), and that reservation is
		 * contiguous with whatever the speculative path reserved up to it, so
		 * without this the walk runs straight on under a waiting train and
		 * unreserves it tile by tile. The train stays where it is but becomes
		 * invisible to every signal and pathfinder that asks the map instead
		 * of the vehicle list: the platform reads free, the protecting signal
		 * turns green, and the next train is routed into it and crashes.
		 * Anything reserved from an occupied tile onwards was never ours
		 * anyway, so stopping here loses nothing. */
		if (EnsureNoTrainOnTrackBits(cur_tile, TrackBits{TrackdirToTrack(cur_td)}).Failed()) break;

		UnreserveRailTrack(cur_tile, TrackdirToTrack(cur_td));

		if (!ft.Follow(cur_tile, cur_td)) break;
		/* Stop at any choice: beyond a junction we can no longer tell
		 * which way (if any) the orphaned path actually went. */
		if (ft.new_td_bits.Count() != 1) break;

		cur_tile = ft.new_tile;
		cur_td = FindFirstTrackdir(ft.new_td_bits);

		/* Stop as soon as the path stops being reserved -- anything past
		 * that point was never ours. */
		if (!HasReservedTracks(cur_tile, TrackBits{TrackdirToTrack(cur_td)})) break;
	}
}

/**
 * Try to reserve any path to a safe tile, ignoring the vehicle's destination.
 * Safe tiles are tiles in front of a signal, depots and station tiles at end of line.
 *
 * @param v The vehicle.
 * @param tile The tile the search should start from.
 * @param td The trackdir the search should start from.
 * @param override_railtype Whether all physically compatible railtypes should be followed.
 * @return True if a path to a safe stopping tile could be reserved.
 */
static bool TryReserveSafeTrack(const Train *v, TileIndex tile, Trackdir td, bool override_railtype)
{
	return YapfTrainFindNearestSafeTile(v, tile, td, override_railtype);
}

/** This class will save the current order of a vehicle and restore it on destruction. */
class VehicleOrderSaver {
private:
	Train          *v;
	Order          old_order;
	TileIndex      old_dest_tile;
	StationID      old_last_station_visited;
	VehicleOrderID index;
	bool           suppress_implicit_orders;
	bool           restored;

public:
	VehicleOrderSaver(Train *_v) :
		v(_v),
		old_order(_v->current_order),
		old_dest_tile(_v->dest_tile),
		old_last_station_visited(_v->last_station_visited),
		index(_v->cur_real_order_index),
		suppress_implicit_orders(_v->gv_flags.Test(GroundVehicleFlag::SuppressImplicitOrders)),
		restored(false)
	{
	}

	/**
	 * Restore the saved order to the vehicle.
	 */
	void Restore()
	{
		this->v->current_order = this->old_order;
		this->v->dest_tile = this->old_dest_tile;
		this->v->last_station_visited = this->old_last_station_visited;
		this->v->gv_flags.Set(GroundVehicleFlag::SuppressImplicitOrders, suppress_implicit_orders);
		this->restored = true;
	}

	/**
	 * Restore the saved order to the vehicle, if Restore() has not already been called.
	 */
	~VehicleOrderSaver()
	{
		if (!this->restored) this->Restore();
	}

	/**
	 * Set the current vehicle order to the next order in the order list.
	 * @param skip_first Shall the first (i.e. active) order be skipped?
	 * @return True if a suitable next order could be found.
	 */
	bool SwitchToNextOrder(bool skip_first)
	{
		if (this->v->GetNumOrders() == 0) return false;

		if (skip_first) ++this->index;

		int depth = 0;

		do {
			/* Wrap around. */
			if (this->index >= this->v->GetNumOrders()) this->index = 0;

			Order *order = this->v->GetOrder(this->index);
			assert(order != nullptr);

			switch (order->GetType()) {
				case OT_GOTO_DEPOT:
					/* Skip service in depot orders when the train doesn't need service. */
					if (order->GetDepotOrderType().Test(OrderDepotTypeFlag::Service) && !this->v->NeedsServicing()) break;
					[[fallthrough]];
				case OT_GOTO_WAYPOINT:
					/* A station waypoint with a couple order behind it is where
					 * the train will stand and wait for wagons, not a place its
					 * path continues to; the reservation ends short of it. See
					 * IsHoldingShortOfStationWaypoint(). */
					if (CoupleOrderBehindStationWaypointsFrom(this->v, this->index) != nullptr) return false;
					[[fallthrough]];
				case OT_GOTO_STATION:
					this->v->current_order = *order;
					return UpdateOrderDest(this->v, order, 0, true);
				case OT_CONDITIONAL: {
					VehicleOrderID next = ProcessConditionalOrder(order, this->v);
					if (next != INVALID_VEH_ORDER_ID) {
						depth++;
						this->index = next;
						/* Don't increment next, so no break here. */
						continue;
					}
					break;
				}
				default:
					break;
			}
			/* Don't increment inside the while because otherwise conditional
			 * orders can lead to an infinite loop. */
			++this->index;
			depth++;
		} while (this->index != this->v->cur_real_order_index && depth < this->v->GetNumOrders());

		return false;
	}
};

/* choose a track */
static Track ChooseTrainTrack(Train *consist, TileIndex tile, DiagDirection enterdir, TrackBits tracks, bool force_res, bool *got_reservation, bool mark_stuck)
{
	Track best_track = Track::Invalid;
	bool do_track_reservation = _settings_game.pf.reserve_paths || force_res;
	bool changed_signal = false;
	Trackdir changed_signal_td = Trackdir::Invalid; // the path signal on this tile turned green for the booking, when changed_signal
	TileIndex final_dest = INVALID_TILE;

	assert(tracks == (tracks & TRACK_BIT_ALL));

	/* "Brake, fail to brake and crash": a path signal turned green here for a
	 * booking that then came to nothing goes back to red. It was left green:
	 * the booking is tried from a distance (CheckNextTrainTile()), the road
	 * behind the signal was taken, nothing was booked through it, and the
	 * signal went on showing green to a train that could not pass it. The
	 * driver reads the signals (BrakingCeiling()), saw green, let the brake
	 * off -- and was stopped dead at the signal from 62 (measured, ten wagons
	 * at a path signal with a train on the platform behind it). With the
	 * setting off everything stays as it always was: those signals work and
	 * the player does not want them touched. */
	auto signal_back_to_red = [&]() {
		if (!changed_signal || !IsSignalOverrunOn(consist) || changed_signal_td == Trackdir::Invalid) return;
		SetSignalStateByTrackdir(tile, changed_signal_td, SignalState::Red);
		MarkTileDirtyByTile(tile);
	};

	if (got_reservation != nullptr) *got_reservation = false;

	/* A collector chooses what it is fetching before its road is planned.
	 * The road to a couple order ends on the platform holding the partner
	 * (the destination test narrows the station to that platform), and with
	 * no partner chosen yet every waiting train there passes for one -- so
	 * the search settled for the nearest of them, while the choice, made a
	 * tick later where the train's errand is looked after, took the first
	 * by index. Measured on the polygon: coming from the far side those are
	 * different trains on different platforms every time, the exemptions
	 * then honour only the chosen one, and the train ran into the other at
	 * line speed. From the near side the two happened to coincide, which
	 * is why it worked there. Choosing first makes the road lead to the
	 * choice. Nothing is held here: a train with nothing to fetch drives on
	 * as before, and standing still over it is the hold's business. A
	 * founding run on its way to a station waypoint chooses after the
	 * waypoint (see the flag), as before. */
	if (consist->IsFrontEngine() && consist->couple_target == VehicleID::Invalid() &&
			consist->current_order.IsType(OT_GOTO_STATION) && consist->current_order.ShouldGoToCouple() &&
			!consist->flags.Test(VehicleRailFlag::FoundingViaWaypoint)) {
		FindOrClaimCoupleTarget(consist, consist->current_order, StationWaypointBeforeCurrentOrder(consist));
	}

	/* ExtendTrainReservation() below OVERWRITES `tracks` with the track
	 * bits of whatever choice tile it stopped at, which is a *different*
	 * tile further along the path -- not `tile`. Our caller
	 * (TrainController) asserts that whatever Track we return actually
	 * exists on `tile`, so every "give up, but hand back a usable
	 * placeholder" return below has to use the original set, not the
	 * overwritten one. Vanilla never hit this because its only such return
	 * sits before the overwrite can happen (ExtendTrainReservation leaves
	 * `tracks` untouched when it fails outright); the extra give-up paths
	 * this feature added are all *after* it. See
	 * FEATURE_DESIGN_COUPLING_TOW.md. */
	const TrackBits tracks_on_tile = tracks;

	/* Set when we ask the pathfinder to reserve onward from a tile the
	 * train hasn't reached yet, leaving a reservation that isn't
	 * contiguous with the train. See where it is set, and
	 * FreeOrphanedReservation(). */
	bool speculative_reservation = false;

	/* Don't use tracks here as the setting to forbid 90 deg turns might have been switched between reservation and now. */
	TrackBits res_tracks = GetReservedTrackbits(tile) & DiagdirReachesTracks(enterdir);
	/* Do we have a suitable reserved track?
	 *
	 * This is what keeps a train on the path it reserved: having planned and
	 * reserved a route, at every tile of it the train simply takes the track
	 * that is already reserved instead of asking the pathfinder again. Falling
	 * through to the pathfinder here is not a cautious choice, it is a
	 * different route -- the search runs afresh, returns whatever looks best
	 * from this tile now, and the train drives off its own reserved path and
	 * onto a track nothing has secured for it. Which is how a train that had
	 * correctly reserved its way out of a station drove straight on into a
	 * one-way line and hit an oncoming one.
	 *
	 * So no condition belongs here. Refusing to enter a tile is a separate
	 * matter from choosing a track and is handled where the train physically
	 * enters one (see the free-wagon check in TrainController), which is the
	 * only place that can refuse without sending the train somewhere else
	 * instead. */
	if (res_tracks.Any()) return FindFirstTrack(res_tracks);

	/* At a switch the way the player asked from the cab (Vehicle::cab_turn, CabWishedTracks()): that track and no
	 * other, whatever the search would say beyond it (a siding the player drives into on purpose). */
	tracks = CabWishedTracks(consist, enterdir, tracks);

	/* Quick return in case only one possible track is available */
	if (tracks.Count() == 1) {
		Track track = FindFirstTrack(tracks);
		/* We need to check for signals only here, as a junction tile can't have signals. */
		if (IsValidTrack(track) && HasPbsSignalOnTrackdir(tile, TrackEnterdirToTrackdir(track, enterdir))) {
			do_track_reservation = true;
			changed_signal = true;
			changed_signal_td = TrackEnterdirToTrackdir(track, enterdir);
			SetSignalStateByTrackdir(tile, TrackEnterdirToTrackdir(track, enterdir), SignalState::Green);
		} else if (!do_track_reservation) {
			return track;
		}
		best_track = track;
	}

	const Train *moving_front = consist->GetMovingFront();

	PBSTileInfo   res_dest(tile, Trackdir::Invalid, false);
	DiagDirection dest_enterdir = enterdir;
	/* Where the train's road ended before this call. Vanilla only ever asked
	 * from the road's end with the train standing on it, so "free the road in
	 * front of the train" on a failed attempt gave back nothing that was good.
	 * Asked from a distance (see CheckNextTrainTile()), the road up to the
	 * waiting position before the signal is good and stays: measured on the
	 * player's save, a train braking for a red beyond which another stood
	 * had its four tiles of road dropped by every refused attempt and laid
	 * again twenty ticks later, and its speed went up and down with it. */
	PBSTileInfo road_before(INVALID_TILE, Trackdir::Invalid, false);
	if (do_track_reservation) {
		road_before = FollowTrainReservation(consist);
		res_dest = ExtendTrainReservation(consist, &tracks, &dest_enterdir);
		if (res_dest.tile == INVALID_TILE) {
			/* ExtendTrainReservation() only walks a single, choice-free
			 * track run and gives up outright the moment it can't
			 * reserve the very next tile -- by design, since in vanilla
			 * a blocked straight run with no junction in between
			 * genuinely has no alternative route. That assumption
			 * breaks for a headless "free wagon" chain (left behind by
			 * a decouple order) sitting directly ahead with no junction
			 * in between: there is often still a way around, via an
			 * earlier junction this quick walk never got the chance to
			 * consider. Retry from our actual current position with the
			 * full pathfinder (handled uniformly below, same as the
			 * "found a target, but it wasn't safe" case) instead of
			 * giving up immediately -- if that also fails, we still end
			 * up correctly marked stuck a few lines down. See
			 * FEATURE_DESIGN_COUPLING_TOW.md.
			 *
			 * This makes the pathfind below start from a tile the train
			 * has NOT reached yet, with nothing of ours reserved leading
			 * up to it -- so whatever it reserves is not contiguous with
			 * the train and FreeTrainTrackReservation() can't clean it up
			 * if we end up giving up. Remember that, so the give-up path
			 * can release it explicitly instead of leaving a phantom
			 * reserved track behind. */
			res_dest = PBSTileInfo(tile, Trackdir::Invalid, false);
			dest_enterdir = enterdir;
			speculative_reservation = true;
		} else if (res_dest.okay) {
			/* Got a valid reservation that ends at a safe target, quick exit. */
			if (got_reservation != nullptr) *got_reservation = true;
			if (changed_signal) MarkTileDirtyByTile(tile);
			TryReserveRailTrack(moving_front->tile, TrackdirToTrack(moving_front->GetVehicleTrackdir()));
			return best_track;
		}

		/* Check if the train needs service here, so it has a chance to always find a depot.
		 * Also check if the current order is a service order so we don't reserve a path to
		 * the destination but instead to the next one if service isn't needed. */
		CheckIfTrainNeedsService(consist);
		if (consist->current_order.IsType(OT_DUMMY) || consist->current_order.IsType(OT_CONDITIONAL) || consist->current_order.IsType(OT_GOTO_DEPOT)) ProcessOrders(consist);
	}

	/* Save the current train order. The destructor will restore the old order on function exit. */
	VehicleOrderSaver orders(consist);

	/* If the current tile is the destination of the current order and
	 * a reservation was requested, advance to the next order.
	 * Don't advance on a depot order as depots are always safe end points
	 * for a path and no look-ahead is necessary. This also avoids a
	 * problem with depot orders not part of the order list when the
	 * order list itself is empty. */
	if (consist->current_order.IsType(OT_LEAVESTATION)) {
		orders.SwitchToNextOrder(false);
	} else if (consist->current_order.IsType(OT_LOADING) || (!consist->current_order.IsType(OT_GOTO_DEPOT) && (
			consist->current_order.IsType(OT_GOTO_STATION) ?
			IsRailStationTile(moving_front->tile) && consist->current_order.GetDestination() == GetStationIndex(moving_front->tile) &&
			/* A couple order is reached on the platform its partner stands
			 * on and nowhere else. The road to that platform can run through
			 * another platform of the same station, and looking ahead from
			 * there as if the order were done sent the collector off after its
			 * next order -- to a depot at the other end of the line -- with the
			 * rake one platform over. */
			(!consist->current_order.ShouldGoToCouple() || IsCouplePartnerOnPlatform(consist, moving_front->tile)) :
			moving_front->tile == consist->dest_tile))) {
		orders.SwitchToNextOrder(true);
	}

	if (res_dest.tile != INVALID_TILE && !res_dest.okay) {
		/* A "go to couple" order deliberately goes through the ordinary
		 * station pathfinder below, exactly like any other "go to station"
		 * order. What makes it find the partner rather than the first free
		 * platform is that the destination test itself is narrowed to the
		 * platform the partner stands on (see couple_at_dest_station in
		 * CYapfDestinationTileOrStationRailT, yapf_destrail.hpp) -- so the
		 * whole journey, across junctions and signals and however far away
		 * the station is, is planned by the one search that is actually
		 * built for travelling to a station. An earlier attempt to instead
		 * divert go-to-couple into a dedicated "stop next to a partner"
		 * search here was a dead end: that search looks for a tile
		 * immediately adjacent to the partner, which is a local
		 * nearest-safe-tile query and cannot navigate to a station on the
		 * other side of the map, so the train simply never set off. See
		 * FEATURE_DESIGN_COUPLING_TOW.md. */

		/* Pathfinders are able to tell that route was only 'guessed'. */
		bool      path_found = true;
		TileIndex new_tile = res_dest.tile;

		Track next_track = DoTrainPathfind(consist, new_tile, dest_enterdir, tracks, path_found, do_track_reservation, &res_dest, &final_dest);
		if (new_tile == tile) best_track = next_track;

		/* What the search actually came back with. "No route" is three
		 * different answers wearing one coat: the destination was never
		 * reached, or it was and the road to it could not be booked. Without
		 * telling them apart, a rescue engine that will not leave its shed is
		 * a guessing game -- and it has been guessed wrong twice already. */
		if (_show_train_orientation) {
			SayOnChange(consist, fmt::format("Vlak {}: hledani z ({},{}) [zadano na ({},{}), celo ({},{})] na cil ({},{}) - {}, konec {}",
					consist->unitnumber, TileX(new_tile), TileY(new_tile),
					TileX(tile), TileY(tile), TileX(moving_front->tile), TileY(moving_front->tile),
					TileX(consist->dest_tile), TileY(consist->dest_tile),
					path_found ? "cil nalezen" : "CIL NENALEZEN",
					res_dest.tile == INVALID_TILE ? "nikde" :
							fmt::format("({},{}) {}, bezpecne {}, volno {}",
									TileX(res_dest.tile), TileY(res_dest.tile), res_dest.okay ? "ok" : "nezamluveno",
									res_dest.trackdir == Trackdir::Invalid ? "?" :
											(IsSafeWaitingPosition(consist, res_dest.tile, res_dest.trackdir, true, Forbid90DegFor(consist)) ? "ano" : "NE"),
									res_dest.trackdir == Trackdir::Invalid ? "?" :
											(IsWaitingPositionFree(consist, res_dest.tile, res_dest.trackdir, Forbid90DegFor(consist)) ? "ano" : "NE"))));
		}

		consist->HandlePathfindingResult(path_found);
	}

	/* No track reservation requested -> finished. */
	if (!do_track_reservation) return best_track;

	/* A path was found, but could not be reserved. */
	if (res_dest.tile != INVALID_TILE && !res_dest.okay) {
		if (mark_stuck) MarkTrainAsStuck(consist);
		FreeTrainTrackReservation(consist, road_before.tile, road_before.trackdir);
		signal_back_to_red();
		if (speculative_reservation) FreeOrphanedReservation(consist, tile, enterdir);
		/* Use tracks_on_tile, not best_track and not the (by now
		 * overwritten) `tracks`: best_track can still be Track::Invalid
		 * here, and `tracks` may describe a different tile entirely --
		 * both fail our caller's "did we get a usable track" assert.
		 *
		 * A train the player has sent through the signal ahead drives the
		 * road the search found, booked or not -- that is what the button
		 * means, and vanilla's placeholder was that road's first step. Only
		 * when the search was made from this very tile; otherwise the first
		 * track here, as before. */
		if (consist->force_proceed != TFP_NONE && best_track != Track::Invalid && tracks_on_tile.Test(best_track)) return best_track;
		return FindFirstTrack(tracks_on_tile);
	}

	/* No possible reservation target found, we are probably lost. */
	if (res_dest.tile == INVALID_TILE) {
		/* Try to find any safe destination -- but never for a train still
		 * standing in a depot. This fallback exists so a train already out on
		 * the line has somewhere safe to stand while its route is blocked; a
		 * train in a depot already stands in the safest place there is. Letting
		 * it out here sent it onto whatever stub the search could call "safe",
		 * including a curve ending against the back of a one-way signal right
		 * outside the door: the train drove out, met the impassable signal,
		 * reversed on the spot, re-entered the depot, and did it all again --
		 * the depot-mouth bouncing, with its blinking reservation, that ends in
		 * a collision when the stub crosses a junction other trains use. It
		 * stays in the shed and asks again next tick, like any other train
		 * whose way out is momentarily blocked. */
		if (moving_front->track == Track::Depot) {
			/* Which of the three ways a reservation can come to nothing this
			 * was. "No route" covers all three and tells them apart for nobody;
			 * a rescue engine that will not leave its shed has been three
			 * different faults so far and each time the first job was working
			 * out which. */
			if (_show_train_orientation) {
				SayOnChange(consist, fmt::format("Vlak {}: rezervace - hledani nenaslo zadny cil (jsem v depu, zustavam)", consist->unitnumber));
			}
			FreeTrainTrackReservation(consist, road_before.tile, road_before.trackdir);
			if (speculative_reservation) FreeOrphanedReservation(consist, tile, enterdir);
			if (mark_stuck) MarkTrainAsStuck(consist);
			return FindFirstTrack(tracks_on_tile);
		}
		/* Try to find any safe destination. */
		PBSTileInfo origin = FollowTrainReservation(consist);
		bool safe_found = TryReserveSafeTrack(consist, origin.tile, origin.trackdir, false);
		if (_show_train_orientation) {
			SayOnChange(consist, fmt::format("Vlak {}: bez cile - hledam jakekoli bezpecne misto od ({},{}) td {}: {} (na ({},{}) zabrano {:#x})",
					consist->unitnumber, TileX(origin.tile), TileY(origin.tile), to_underlying(origin.trackdir),
					safe_found ? "nalezeno" : "NIC", TileX(tile), TileY(tile), GetReservedTrackbits(tile).base()));
		}
		if (safe_found) {
			TrackBits res = GetReservedTrackbits(tile) & DiagdirReachesTracks(enterdir);
			best_track = FindFirstTrack(res);
			TryReserveRailTrack(moving_front->tile, TrackdirToTrack(moving_front->GetVehicleTrackdir()));
			if (got_reservation != nullptr) *got_reservation = true;
			if (changed_signal) MarkTileDirtyByTile(tile);
			return best_track;
		}
		FreeTrainTrackReservation(consist, road_before.tile, road_before.trackdir);
		if (speculative_reservation) FreeOrphanedReservation(consist, tile, enterdir);
		if (mark_stuck) MarkTrainAsStuck(consist);
		signal_back_to_red();
		/* See the tracks_on_tile comments above. */
		return FindFirstTrack(tracks_on_tile);
	}

	if (got_reservation != nullptr) *got_reservation = true;

	/* Reservation target found and free, check if it is safe. */
	while (!IsSafeWaitingPosition(consist, res_dest.tile, res_dest.trackdir, true, Forbid90DegFor(consist))) {
		/* Extend reservation until we have found a safe position. */
		DiagDirection exitdir = TrackdirToExitdir(res_dest.trackdir);
		TileIndex next_tile = TileAddByDiagDir(res_dest.tile, exitdir);
		TrackBits reachable = TrackdirBitsToTrackBits(GetTileTrackStatus(next_tile, TransportType::Rail, RoadTramType::Invalid).trackdirs) & DiagdirReachesTracks(exitdir);
		if (Rail90DegTurnDisallowed(GetTileRailType(res_dest.tile), GetTileRailType(next_tile), Forbid90DegFor(consist))) {
			reachable.Reset(TrackCrossesTracks(TrackdirToTrack(res_dest.trackdir)));
		}

		/* Get next order with destination. */
		if (orders.SwitchToNextOrder(true)) {
			PBSTileInfo cur_dest;
			bool path_found;
			DoTrainPathfind(consist, next_tile, exitdir, reachable, path_found, true, &cur_dest, nullptr);
			if (cur_dest.tile != INVALID_TILE) {
				res_dest = cur_dest;
				if (res_dest.okay) continue;
				/* Path found, but could not be reserved. */
				FreeTrainTrackReservation(consist, road_before.tile, road_before.trackdir);
				if (mark_stuck) MarkTrainAsStuck(consist);
				if (got_reservation != nullptr) *got_reservation = false;
				signal_back_to_red();
				changed_signal = false;
				break;
			}
		}
		/* No order or no safe position found, try any position. */
		if (!TryReserveSafeTrack(consist, res_dest.tile, res_dest.trackdir, true)) {
			FreeTrainTrackReservation(consist, road_before.tile, road_before.trackdir);
			if (mark_stuck) MarkTrainAsStuck(consist);
			if (got_reservation != nullptr) *got_reservation = false;
			signal_back_to_red();
			changed_signal = false;
		}
		break;
	}

	TryReserveRailTrack(moving_front->tile, TrackdirToTrack(moving_front->GetVehicleTrackdir()));

	if (changed_signal) MarkTileDirtyByTile(tile);

	orders.Restore();
	if (consist->current_order.IsType(OT_GOTO_DEPOT) &&
			consist->current_order.GetDepotActionType().Test(OrderDepotActionFlag::NearestDepot) &&
			final_dest != INVALID_TILE && IsRailDepotTile(final_dest)) {
		consist->current_order.SetDestination(GetDepotIndex(final_dest));
		consist->dest_tile = final_dest;
		SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
	}

	return best_track;
}

/**
 * Try to reserve a path to a safe position.
 *
 * @param consist The vehicle
 * @param mark_as_stuck Should the train be marked as stuck on a failed reservation?
 * @param first_tile_okay True if no path should be reserved if the current tile is a safe position.
 * @return True if a path could be reserved.
 */
bool TryPathReserve(Train *consist, bool mark_as_stuck, bool first_tile_okay)
{
	/* See the matching comment in FreeTrainTrackReservation(): a headless
	 * "free wagon" chain can reach here the same way (e.g. via
	 * GetTrainForReservation() when nearby track is edited). It isn't
	 * driving anywhere, so there's no path ahead of it to reserve --
	 * treat that as trivial success rather than asserting or marking it
	 * stuck. See FEATURE_DESIGN_COUPLING_TOW.md. */
	if (!consist->IsFrontEngine()) return true;

	/* And a train waiting to be fetched is not driving anywhere either. It is
	 * standing on a platform until an engine comes for it, and the orders that
	 * take it away are that engine's, not its own, so there is no route ahead
	 * of it to find and nothing it may hold against anybody.
	 *
	 * This has to be answered here and not in the train's own tick, because
	 * most of the asking is done from outside it. Demolishing a piece of line
	 * frees the reservation of whichever train was holding the removed track
	 * and then asks that train to find itself a new way -- and so do removing a
	 * depot, a station, a tunnel, a bridge. That is why it was always the first
	 * waiting train behind the demolition, on every platform alike: nothing to
	 * do with which end its engine is on, it was simply told to.
	 *
	 * It does take back the ground it is standing on, which the caller has
	 * usually just released, and reports success: there was nothing to fail
	 * at. See rail_cmd.cpp, tunnelbridge_cmd.cpp and station_cmd.cpp for the
	 * places that ask. */
	if (IsWaitingToBeCoupled(consist)) {
		consist->ReserveTrackUnderConsist();
		return true;
	}

	/* And a collector short of a station waypoint has nowhere to go yet: the
	 * wagons it is for have not been found. No path is looked for and none is
	 * booked; it keeps the ground under itself and stands where it is. See
	 * IsHoldingShortOfStationWaypoint(). Reported as "no path" so the callers
	 * bring it to a stand the ordinary way; the hold clears the stuck mark. */
	if (IsHoldingShortOfStationWaypoint(consist)) {
		consist->ReserveTrackUnderConsist();
		return false;
	}

	/* And nothing that cannot say which way it is pointing gets a path found
	 * for it; see the matching note in FreeTrainTrackReservation(). */
	if (!IsValidTrackdir(consist->GetMovingFront()->GetVehicleTrackdir())) {
		if (_show_train_orientation && (consist->wait_counter % (16 * _settings_game.pf.path_backoff_interval)) == 0) {
			IConsolePrint(CC_INFO, "Vlak {}: cesta neni - celo neumi rict smer (kolej {:#x}, smer {})", consist->unitnumber,
					consist->GetMovingFront()->track.base(), to_underlying(consist->GetMovingFront()->direction));
		}
		return false;
	}

	const Train *moving_front = consist->GetMovingFront();

	/* Its front inside a shed with the rest still outside is a train on its
	 * way in, not out -- a casualty pushed the rest of the way in by the tow
	 * that coupled to its tail (see CmdCoupleTrains()). It has nothing to
	 * book: the shed is where it is going and it is already there. Read as a
	 * train leaving, the shed's own reservation looked like somebody else's
	 * and the push stood stuck at the door. */
	if (moving_front->track == Track::Depot && !IsWholeTrainInsideDepot(consist)) {
		if (consist->flags.Test(VehicleRailFlag::Stuck)) {
			consist->flags.Reset(VehicleRailFlag::Stuck);
			consist->wait_counter = 0;
			SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
		}
		return true;
	}

	/* We have to handle depots specially as the track follower won't look
	 * at the depot tile itself but starts from the next tile. If we are still
	 * inside the depot, a depot reservation can never be ours. */
	if (moving_front->track == Track::Depot) {
		if (HasDepotReservation(moving_front->tile)) {
			if (mark_as_stuck) MarkTrainAsStuck(consist);
			return false;
		} else {
			/* Depot not reserved, but the next tile might be. */
			TileIndex next_tile = TileAddByDiagDir(moving_front->tile, GetRailDepotDirection(moving_front->tile));
			if (HasReservedTracks(next_tile, DiagdirReachesTracks(GetRailDepotDirection(moving_front->tile)))) return false;
		}
	}

	Vehicle *other_train = nullptr;
	PBSTileInfo origin = FollowTrainReservation(consist, &other_train);
	/* The path we are driving on is already blocked by some other train.
	 * This can only happen in certain situations when mixing path and
	 * block signals or when changing tracks and/or signals.
	 * Exit here as doing any further reservations will probably just
	 * make matters worse. */
	/* Its own vehicles are never in its way. The walk out of a depot starts
	 * on the tile beyond the door, and a train being pushed into a shed tail
	 * first -- a casualty that broke down half inside, see CmdCoupleTrains()
	 * -- has its own wagons standing there: read as "a real train ahead",
	 * they held the push stuck at the door for good. */
	if (other_train != nullptr && Train::From(other_train)->First() != consist) {
		/* Blocked by the very train we were sent to fetch is not being blocked
		 * at all -- it is arriving. A casualty has an engine at its head, so
		 * "blocked by a real train, nothing to do but wait" is exactly what
		 * this reads as, and waiting is the one thing that cannot work: what
		 * is in the way is broken down and is never going to move. The engine
		 * was marked stuck at the last signal before it and stood there for
		 * good. Give the search below the same fresh chance a headless rake
		 * gets; it stops the path short of the casualty and coupling takes
		 * over from there. See FEATURE_DESIGN_COUPLING_TOW.md. */
		/* "The very train we were sent to fetch" has to mean that one and no
		 * other. Asking whether the train in the way would make a fine partner
		 * is a different question with a much wider answer: two engines both
		 * parked waiting to be fetched each pass that test on the other, so an
		 * engine that had come to a stand somewhere quite innocent counted as
		 * an arrival, the search was let past it, and a train drove down the
		 * line at a stranger. What this train is going for is written down --
		 * it is claimed, by name -- so read the name. */
		const Train *ahead = Train::From(other_train)->First();
		const Train *head = consist->First();
		bool is_our_errand = ahead->index == head->couple_target || ahead->index == head->rescue_target;

		/* "In the way" has to mean in front. The platform search that found
		 * this train scans the whole platform, both ways, so an engine that
		 * has just put a train down finds that very train standing BEHIND it
		 * and reads it as a blocker ahead -- and then stands there for the
		 * rest of the game, asking for a path and being told its own wagons
		 * are in the way. Measured against the direction the front is
		 * walking: what lies behind it is not blocking anything, and the
		 * fresh pathfind below decides from the real ground instead. */
		{
			TileIndexDiffC ahead_of_me = TileIndexDiffCByDiagDir(TrackdirToExitdir(moving_front->GetVehicleTrackdir()));
			int dx = (int)TileX(other_train->tile) - (int)TileX(moving_front->tile);
			int dy = (int)TileY(other_train->tile) - (int)TileY(moving_front->tile);
			if (ahead_of_me.x * dx + ahead_of_me.y * dy <= 0) is_our_errand = true;
		}

		if (ahead->IsFrontEngine() && !is_our_errand) {
			/* Genuinely blocked by a real, driving train -- nothing
			 * useful to do but wait, exactly as before. */
			if (_show_train_orientation) {
				SayOnChange(consist, fmt::format("Vlak {}: cesta neni - v ceste stoji vlak {} (vozidlo {}) na ({},{}); ja na ({},{}), smer chuze {}, konec rezervace ({},{})",
						consist->unitnumber, ahead->unitnumber, other_train->index.base(), TileX(other_train->tile), TileY(other_train->tile),
						TileX(consist->GetMovingFront()->tile), TileY(consist->GetMovingFront()->tile),
						to_underlying(consist->GetMovingFront()->GetVehicleTrackdir()), TileX(origin.tile), TileY(origin.tile)));
			}
			if (mark_as_stuck) MarkTrainAsStuck(consist);
			return false;
		}
		/* Blocked only by a headless "free wagon" chain left behind by
		 * a decouple order: unlike a real train, there is often a way
		 * around. Give the full pathfinder in ChooseTrainTrack() a
		 * fresh chance to find one from our actual current position
		 * (not the stale `origin` above, which can extend right into
		 * the wagon's own tiles, since reservation is a plain per-tile
		 * boolean with no owner and the wagon's reservation reads as
		 * contiguous with ours) -- it now treats a headless wagon's
		 * tile as effectively impassable during the search itself,
		 * instead of giving up immediately the way this function
		 * otherwise would. Mirrors the "reservation found, try to
		 * extend it" call a few lines below. See
		 * FEATURE_DESIGN_COUPLING_TOW.md. */
		DiagDirection exitdir = TrackdirToExitdir(moving_front->GetVehicleTrackdir());
		TileIndex new_tile = TileAddByDiagDir(moving_front->tile, exitdir);
		TrackBits reachable = TrackdirBitsToTrackBits(GetTileTrackStatus(new_tile, TransportType::Rail, RoadTramType::Invalid).trackdirs & DiagdirReachesTrackdirs(exitdir));
		if (Rail90DegTurnDisallowed(GetTileRailType(moving_front->tile), GetTileRailType(new_tile), Forbid90DegFor(consist))) {
			reachable.Reset(TrackCrossesTracks(TrackdirToTrack(moving_front->GetVehicleTrackdir())));
		}

		bool res_made = false;
		ChooseTrainTrack(consist, new_tile, exitdir, reachable, true, &res_made, mark_as_stuck);
		if (!res_made) {
			/* Driven by hand up to those wagons: on sight, nothing booked and nothing to wait for (WagonsOnSight()). */
			if (WagonsOnSight(consist) == nullptr) return false;
			if (consist->flags.Test(VehicleRailFlag::Stuck)) SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
			consist->flags.Reset(VehicleRailFlag::Stuck);
			return true;
		}

		if (consist->flags.Test(VehicleRailFlag::Stuck)) {
			consist->wait_counter = 0;
			SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
		}
		consist->flags.Reset(VehicleRailFlag::Stuck);
		return true;
	}
	/* If we have a reserved path and the path ends at a safe tile, we are finished already. */
	if (origin.okay && (moving_front->tile != origin.tile || first_tile_okay)) {
		/* Can't be stuck then. */
		if (consist->flags.Test(VehicleRailFlag::Stuck)) SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
		consist->flags.Reset(VehicleRailFlag::Stuck);
		return true;
	}

	/* If we are in a depot, tentatively reserve the depot. */
	if (moving_front->track == Track::Depot) {
		SetDepotReservation(moving_front->tile, true);
		if (_settings_client.gui.show_track_reservation) MarkTileDirtyByTile(moving_front->tile);
	}

	DiagDirection exitdir = TrackdirToExitdir(origin.trackdir);
	TileIndex new_tile = TileAddByDiagDir(origin.tile, exitdir);
	TrackBits reachable = TrackdirBitsToTrackBits(GetTileTrackStatus(new_tile, TransportType::Rail, RoadTramType::Invalid).trackdirs & DiagdirReachesTrackdirs(exitdir));

	if (Rail90DegTurnDisallowed(GetTileRailType(origin.tile), GetTileRailType(new_tile), Forbid90DegFor(consist))) reachable.Reset(TrackCrossesTracks(TrackdirToTrack(origin.trackdir)));

	bool res_made = false;
	ChooseTrainTrack(consist, new_tile, exitdir, reachable, true, &res_made, mark_as_stuck);

	if (!res_made) {
		/* Driven by hand up to wagons a tile or two on (WagonsOnSight()): the same, nothing booked and not stuck. */
		if (WagonsOnSight(consist) != nullptr) {
			if (consist->flags.Test(VehicleRailFlag::Stuck)) SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
			consist->flags.Reset(VehicleRailFlag::Stuck);
			return true;
		}
		if (_show_train_orientation) {
			SayOnChange(consist, fmt::format("Vlak {}: cesta neni - hledani/rezervace selhaly (od ({},{}) smerem {} na ({},{}))",
					consist->unitnumber, TileX(origin.tile), TileY(origin.tile), to_underlying(origin.trackdir), TileX(new_tile), TileY(new_tile)));
		}
		/* Free the depot reservation as well. */
		if (moving_front->track == Track::Depot) SetDepotReservation(moving_front->tile, false);
		return false;
	}

	if (consist->flags.Test(VehicleRailFlag::Stuck)) {
		consist->wait_counter = 0;
		SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
	}
	consist->flags.Reset(VehicleRailFlag::Stuck);
	return true;
}

/**
 * Can the train reverse?
 * @param consist The train to check.
 * @return \c true iff the train can be reversed.
 */
static bool CheckReverseTrain(const Train *consist)
{
	const Train *moving_front = consist->GetMovingFront();
	if (_settings_game.difficulty.train_flip_reverse_allowed == TrainFlipReversingAllowed::EndOfLineOnly ||
			moving_front->track == Track::Depot || moving_front->track == Track::Wormhole ||
			!IsDiagonalDirection(moving_front->GetMovingDirection())) {
		return false;
	}

	/* Checking the leading end alone is not enough any more. A train used to
	 * be turned round on its way into a depot so that it always came out
	 * leading with its head, and the head is what that check looks at; now
	 * that a train keeps the way round it went in, the end coming out first
	 * may be the far end of the chain while the head is still inside. Turning
	 * a train round in that state tears the consist apart, so wait until all
	 * of it is out. Which way round a train leaves a depot is the player's
	 * choice here, made with the order flag or the reverse button, and not
	 * something to be second-guessed on the way out. */
	if (IsAnyPartInsideDepot(consist)) return false;

	assert(moving_front->track.Any());

	/* With turning round locked to "nowhere", the infinite penalty in
	 * YapfTrainCheckReverse() makes this a permission rather than a
	 * preference: the only thing that can outweigh it is there being no
	 * forward route at all. A train sent to couple leans on exactly that --
	 * an engine that has to back onto its rake flips here because nothing
	 * ahead of it leads to the rake -- so this must stay answerable with yes.
	 * Blocking it whenever any rail continued ahead was tried, and it took
	 * the approach reversal down with it: engines stopped being able to
	 * reach their wagons at all. The departure side of the same question --
	 * a freshly coupled train must not be turned round by it -- is handled
	 * where the couple order is concluded, by concluding it completely, so
	 * the question is never asked there. See CmdCoupleTrains(). */
	bool reverse = YapfTrainCheckReverse(consist);
	if (_show_train_orientation && consist->flags.Test(VehicleRailFlag::AutomaticDeparture)) {
		IConsolePrint(CC_INFO, "Vlak {}: automaticky - oba konce vedou {}, pathfinder: {}", consist->unitnumber,
				consist->Last()->CanLeadTrain() ? "ano, smi si vybrat" : "ne, masinka napred plati",
				reverse ? "kratsi je zpatky, otacim" : "dopredu");
	}
	return reverse;
}

/**
 * Get the location of the next station to visit.
 * @param station Next station to visit.
 * @return Location of the new station.
 */
TileIndex Train::GetOrderStationLocation(StationID station)
{
	if (station == this->last_station_visited) this->last_station_visited = StationID::Invalid();

	const Station *st = Station::Get(station);
	if (!st->facilities.Test(StationFacility::Train)) {
		/* The destination station has no trainstation tiles. */
		this->IncrementRealOrderIndex();
		return TileIndex{};
	}

	return st->xy;
}

/** Goods at the consist have changed, update the graphics, cargo, and acceleration. */
void Train::MarkDirty()
{
	Train *v = this;
	do {
		v->colourmap = PAL_NONE;
		v->UpdateViewport(true, false);
	} while ((v = v->Next()) != nullptr);

	/* need to update acceleration and cached values since the goods on the train changed. */
	this->ConsistChanged({});
	this->UpdateAcceleration();
}

/**
 * This function looks at the vehicle and updates its speed (cur_speed
 * and subspeed) variables. Furthermore, it returns the distance that
 * the train can drive this tick. #Vehicle::GetAdvanceDistance() determines
 * the distance to drive before moving a step on the map.
 * @return distance to drive.
 */
int Train::UpdateSpeed()
{
	/* Driven from its cab (cab_driven): its controls move it, not the game. */
	if (this->cab_driven && !this->vehstatus.Test(VehState::Stopped)) return this->DoUpdateSpeed(this->CabAcceleration(), 0, this->GetCurrentMaxSpeed());

	switch (_settings_game.vehicle.train_acceleration_model) {
		default: NOT_REACHED();
		case AccelerationModel::Original:
			return this->DoUpdateSpeed(this->acceleration * (this->GetAccelerationStatus() == AS_BRAKE ? -4 : 2), 0, this->GetCurrentMaxSpeed());

		case AccelerationModel::Realistic: {
			int accel = this->GetAcceleration();
			/* On the player's stop, with the setting on, the train brakes the
			 * way the player sees trains brake -- by its braking curve
			 * (BrakeDecelNow()) -- and weaker than that by the player's
			 * choice, 30 % or 10 %. Not the game's own
			 * brake made weaker: that one is the engine's pulling force turned
			 * round and stops even a heavy train inside a tile or two (measured:
			 * 410 t from 100 km/h in one tile), so a train stopped by hand could
			 * never run past anything and the setting would say nothing.
			 *
			 * The rate is in the 1/256ths of a speed unit a tick this takes. */
			if (this->GetAccelerationStatus() == AS_BRAKE && IsBrakingOnPlayersStop(this)) {
				int keep = DriverStopBrakeKeep(this);
				accel = -std::max<int>(1, static_cast<int>(BrakeDecelNow(this) * keep / 100));
			}
			int max_speed = this->GetCurrentMaxSpeed();
			int distance;
			if (IsSignalOverrunOn(this) && this->cur_speed > max_speed &&
					this->driver_ceiling <= max_speed && this->GetAccelerationStatus() != AS_BRAKE) {
				/* "Brake, fail to brake and crash": the driver has something
				 * ahead to stop for and is over the speed that stops him there
				 * gently. The game's answer was to take a tenth of the speed
				 * off every tick until he was not, which stops a heavy train
				 * inside two tiles for anything that turns up in front of it --
				 * the player's case, a branch taken away under a loaded train
				 * at the last moment and a standing engine straight ahead. With
				 * the setting a train brakes as a train brakes, by its braking
				 * curve at the speed it is doing (BrakeDecelNow(), as for the
				 * stop above), and what it cannot stop
				 * short of it reaches. Only for the driver's ceiling: a curve,
				 * a bridge or a shed door slows a train as it always did. */
				int rate = static_cast<int>(BrakeDecelNow(this));
				distance = this->DoUpdateSpeed(-rate, std::min<int>(max_speed, this->cur_speed), this->cur_speed);
			} else {
				distance = this->DoUpdateSpeed(accel, this->GetAccelerationStatus() == AS_BRAKE ? 0 : 2, max_speed);
			}
			/* A train that ran past a red and has come to a stand without
			 * hitting anything got away with it: whatever it does next is not
			 * that overrun's doing. */
			if (this->cur_speed == 0 && this->overran_red) {
				this->overran_red = false;
				this->overran_on_stop = false;
			}
			return distance;
		}
	}
}

/**
 * How a train driven from its cab (cab_driven; the player, 31. 10.: "the realistic controls and the simulation of the
 * driving") gains or loses speed this tick, in 1/256ths of a speed unit a tick (what DoUpdateSpeed() takes). The pull
 * of its engines by the throttle, as the game counts a pull (GetAcceleration(): the power at the speed, no more than the
 * tractive effort), less what holds it back: the way's resistance as the game counts it (up a hill more, down a hill
 * it pushes) and the brakes, as forces too (the train's brake, the electric brake, the engines' own brake, the
 * emergency brake and the power off). Standing, it moves off only when the pull is more than the resistance and the
 * brakes.
 */
int Train::CabAcceleration() const
{
	const int64_t speed = this->GetCurrentSpeed();
	const int64_t mass = std::max<int64_t>(1, this->gcache.cached_weight);
	const int64_t power = static_cast<int64_t>(this->gcache.cached_power) * 746;
	const int64_t max_te = this->gcache.cached_max_te;
	/* The engines pulling with a share of what they can, of 255, newtons. */
	auto pull = [&](int64_t share) {
		const int64_t te = max_te * share / 255;
		if (speed <= 0) return te;
		return std::min<int64_t>(te, power * share / 255 * 18 / (speed * 5));
	};
	int64_t resistance = this->gcache.cached_axle_resistance + mass * this->GetRollingFriction();
	resistance += static_cast<int64_t>(this->GetAirDragArea()) * this->gcache.cached_air_drag * speed * speed / 1000;
	resistance += this->GetSlopeResistance();

	int64_t force = 0;
	if (!this->cab_emergency && this->cab_reverser != 0 && !this->cab_pantograph_down && this->cab_power > 0) force = pull(this->cab_power);
	int64_t accel = (force - resistance) / (mass * 4);

	/* The brakes as forces, as the pull is (the game's units: a newton on a tonne is a quarter of a unit): the train's
	 * brake at full service 0.9 m/s2 of the whole train, the emergency brake 1.3 m/s2 and the power off, the engines'
	 * own brake 0.9 m/s2 of their weight only, the electric brake the motors pulling the other way at three quarters of
	 * their pull, fading out at a walking pace; all together no harder than the emergency brake. No delay of the air
	 * (the player, 31. 10.: "it is a few metres"). */
	constexpr int64_t SERVICE = 900, EMERGENCY = 1300; // newtons a tonne: m/s2 times 1000
	int64_t brake;
	if (this->cab_emergency) {
		brake = EMERGENCY * mass / (mass * 4);
	} else {
		int64_t newtons = SERVICE * mass * this->cab_brake / 255;
		if (this->cab_dynamic > 0 && speed > 0) {
			constexpr int64_t DYNAMIC_FULL = 20, DYNAMIC_NONE = 5; // speed units: full from 32 km/h, none below 8
			int64_t dynamic = pull(this->cab_dynamic) * 3 / 4;
			if (speed < DYNAMIC_FULL) dynamic = speed <= DYNAMIC_NONE ? 0 : dynamic * (speed - DYNAMIC_NONE) / (DYNAMIC_FULL - DYNAMIC_NONE);
			newtons += dynamic;
		}
		if (this->cab_engine_brake > 0) {
			int64_t engines = 0;
			for (const Train *u = this; u != nullptr; u = u->Next()) {
				if (u->IsEngine()) engines += u->GetWeight();
			}
			newtons += SERVICE * engines * this->cab_engine_brake / 255;
		}
		brake = std::min(newtons, EMERGENCY * mass) / (mass * 4);
	}
	if (speed == 0) return accel > brake ? ClampTo<int32_t>(accel - brake) : 0;
	return ClampTo<int32_t>(accel - brake);
}

/**
 * Trains enters a station, send out a news item if it is the first train, and start loading.
 * @param consist Train that entered the station.
 * @param station Station visited.
 */
static void TrainEnterStation(Train *consist, StationID station)
{
	if (_show_train_orientation) {
		IConsolePrint(CC_INFO, "Vlak {}: vjel do stanice {} ({},{})", consist->unitnumber, station, TileX(consist->tile), TileY(consist->tile));
	}

	consist->last_station_visited = station;

	/* check if a train ever visited this station before */
	Station *st = Station::Get(station);
	if (!st->had_vehicle_of_type.Test(StationVehicleType::Train)) {
		st->had_vehicle_of_type.Set(StationVehicleType::Train);
		AddVehicleNewsItem(
			GetEncodedString(STR_NEWS_FIRST_TRAIN_ARRIVAL, st->index),
			consist->owner == _local_company ? NewsType::ArrivalCompany : NewsType::ArrivalOther,
			consist->index,
			st->index
		);
		AI::NewEvent(consist->owner, new ScriptEventStationFirstVehicle(st->index, consist->index));
		Game::NewEvent(new ScriptEventStationFirstVehicle(st->index, consist->index));
	}

	consist->force_proceed = TFP_NONE;
	InvalidateWindowData(WindowClass::VehicleView, consist->index);

	consist->BeginLoading();

	/* The platform the triggers fire on: the leading end's tile, unless that
	 * end stands a few pixels past the platform's mouth (a rake grown by a
	 * feeder pushing on from outside), in which case the first part that is
	 * on the platform names it. */
	TileIndex tile = consist->GetMovingFront()->tile;
	if (!IsRailStationTileOfStation(tile, station)) {
		for (const Train *u = consist; u != nullptr; u = u->Next()) {
			if (IsRailStationTileOfStation(u->tile, station)) {
				tile = u->tile;
				break;
			}
		}
	}
	TriggerStationRandomisation(st, tile, StationRandomTrigger::VehicleArrives);
	TriggerStationAnimation(st, tile, StationAnimationTrigger::VehicleArrives);
}

/**
 * Check if the vehicle is compatible with the specified tile.
 * @param v The train to check.
 * @param tile The tile to check.
 * @param check_railtype Should we check the railtype for compatibility?
 * @return \c true iff the tile is compatible with the train.
 */
static inline bool CheckCompatibleRail(const Train *v, TileIndex tile, bool check_railtype, TileIndex from_tile)
{
	/* The owner's own, or another's that lets it, or on along the tracks it is on without leave: its way out (rail_sharing.h). */
	return RailSharingMayEnter(v, v->owner, from_tile, tile) &&
			(!check_railtype || !v->IsFrontEngine() || v->compatible_railtypes.Test(GetRailType(tile)));
}

/** Data structure for storing engine speed changes of an acceleration type. */
struct AccelerationSlowdownParams {
	uint8_t small_turn; ///< Speed change due to a small turn.
	uint8_t large_turn; ///< Speed change due to a large turn.
	uint8_t z_up;       ///< Fraction to remove when moving up.
	uint8_t z_down;     ///< Fraction to add when moving down.
};

/** Speed update fractions for each acceleration type. */
static const AccelerationSlowdownParams _accel_slowdown[] = {
	/* normal accel */
	{256 / 4, 256 / 2, 256 / 4, 2}, ///< normal
	{256 / 4, 256 / 2, 256 / 4, 2}, ///< monorail
	{0,       256 / 2, 256 / 4, 2}, ///< maglev
};

/**
 * Modify the speed of the vehicle due to a change in altitude.
 * @param consist %Train to update.
 * @param z_diff Z difference new - old.
 */
static inline void AffectSpeedByZChange(Train *consist, int z_diff)
{
	if (z_diff == 0 || _settings_game.vehicle.train_acceleration_model != AccelerationModel::Original) return;

	const AccelerationSlowdownParams *asp = &_accel_slowdown[static_cast<int>(consist->GetAccelerationType())];

	if (z_diff > 0) {
		consist->cur_speed -= (consist->cur_speed * asp->z_up >> 8);
	} else {
		uint16_t spd = consist->cur_speed + asp->z_down;
		if (spd <= consist->gcache.cached_max_track_speed) consist->cur_speed = spd;
	}
}

static bool TrainMovedChangeSignals(TileIndex tile, DiagDirection dir)
{
	if (IsTileType(tile, TileType::Railway) &&
			GetRailTileType(tile) == RailTileType::Signals) {
		TrackdirBits tracks = TrackBitsToTrackdirBits(GetTrackBits(tile)) & DiagdirReachesTrackdirs(dir);
		Trackdir trackdir = FindFirstTrackdir(tracks);
		if (UpdateSignalsOnSegment(tile,  TrackdirToExitdir(trackdir), GetTileOwner(tile)) == SigSegState::Path && HasSignalOnTrackdir(tile, trackdir)) {
			/* A PBS block with a non-PBS signal facing us? */
			if (!IsPbsSignal(GetSignalType(tile, TrackdirToTrack(trackdir)))) return true;
		}
	}
	return false;
}

/** Tries to reserve track under whole train consist. */
void Train::ReserveTrackUnderConsist() const
{
	for (const Train *u = this; u != nullptr; u = u->Next()) {
		switch (u->track.base()) {
			case TrackBits{Track::Wormhole}.base():
				TryReserveRailTrack(u->tile, DiagDirToDiagTrack(GetTunnelBridgeDirection(u->tile)));
				break;
			case TrackBits{Track::Depot}.base():
				break;
			default:
				/* Diagnostic: TrackBitsToTrack() is shared by several call
				 * sites, so its own assert cannot say which one tripped.
				 * Assert here too, to name this one. */
				assert(u->track.Count() == 1 && !u->track.Any({Track::Wormhole, Track::Depot}));
				TryReserveRailTrack(u->tile, TrackBitsToTrack(u->track));
				break;
		}
	}
}

/**
 * The train vehicle crashed!
 * Update its status and other parts around it.
 * @param flooded Crash was caused by flooding.
 * @return Number of people killed.
 */
/**
 * How long one puff of wreck smoke lasts, and how often a wreck lying on the
 * line makes a new one. The life is longer than the gap, so the plume is
 * unbroken while the wreck is there and gone shortly after it is cleared.
 *
 * A puff is created with its counter at zero, and zero does not mean "no
 * time": the first decrement takes a 16-bit counter below zero and wraps it,
 * so an unset puff hangs over the ground for 65535 ticks -- the best part of
 * three years, which is what the player saw. The breakdown smoke in
 * TrainAwaitsRescue() sets it for the same reason.
 */
static const uint16_t WRECK_SMOKE_LIFE = 0x140;
static const uint WRECK_SMOKE_PERIOD = 0xFF;

/**
 * Make the mess a crash leaves on the ground.
 *
 * Vanilla spends a wreck's whole life doing this: it shakes for a while, puffs
 * small explosions at random for two hundred ticks and then sheds a wagon every
 * so often until there is nothing left. None of that can happen here, because
 * here a crashed train stands still and waits to be fetched, so all of it has
 * to happen at once instead -- otherwise a crash is a train that quietly turns
 * grey and nothing else, which reads as a bug rather than as a disaster.
 *
 * A bang at each end, and smoke over the ground around it: one plume for each
 * vehicle, so a long train makes a long mess, thrown up to three tiles clear of
 * the train itself. This is the moment of the bang only; what goes on smoking
 * afterwards is the wreck itself, see HandleCrashedTrain().
 *
 * @param v The train that has just crashed, its head.
 */
/**
 * Put a puff of smoke over each vehicle of a wreck: one plume per vehicle, so
 * a long train makes a long mess.
 *
 * @param v The wreck, its head.
 */
static void SmokeOverWreck(Train *v)
{
	for (Train *u = v; u != nullptr; u = u->Next()) {
		if (u->vehstatus.Test(VehState::Hidden)) continue;

		EffectVehicle *smoke = CreateEffectVehicleRel(u, 4, 4, 5, EV_BREAKDOWN_SMOKE);
		if (smoke != nullptr) smoke->animation_state = WRECK_SMOKE_LIFE;
	}
}

static void ScatterWreckage(Train *v)
{
	if (!v->vehstatus.Test(VehState::Hidden)) CreateEffectVehicleRel(v, 4, 4, 8, EV_EXPLOSION_LARGE);

	Train *last = v->Last();
	if (last != v && !last->vehstatus.Test(VehState::Hidden)) CreateEffectVehicleRel(last, 4, 4, 8, EV_EXPLOSION_LARGE);

	/* Three tiles out on the open line, but only one at a station: a platform
	 * is a small place with a lot on it, and smoke thrown three tiles from a
	 * train standing at one covers the whole station and everything working in
	 * it. Asked of each vehicle where it stands, so a train lying half out of a
	 * station makes its mess accordingly. */
	for (Train *u = v; u != nullptr; u = u->Next()) {
		if (u->vehstatus.Test(VehState::Hidden)) continue;

		int scatter = static_cast<int>(TILE_SIZE) * (IsRailStationTile(u->tile) ? 1 : 3);
		EffectVehicle *smoke = CreateEffectVehicleRel(u,
				static_cast<int8_t>(RandomRange(2 * scatter + 1) - scatter),
				static_cast<int8_t>(RandomRange(2 * scatter + 1) - scatter),
				static_cast<int8_t>(RandomRange(8) + 5),
				EV_BREAKDOWN_SMOKE);
		if (smoke != nullptr) smoke->animation_state = WRECK_SMOKE_LIFE;
	}
}

uint Train::Crash(bool flooded)
{
	uint victims = 0;
	if (this->IsFrontEngine()) {
		victims += 2; // driver

		/* Remove the reserved path in front of the train, and all the tracks it
		 * is standing on.
		 *
		 * Vanilla skips the path for a stuck train, on the grounds that a stuck
		 * train has no path to give back. That holds while being stuck is a
		 * moment's hesitation at a signal. It stops holding here, where a train
		 * that cannot find a route stays stuck for good and is left standing
		 * with whatever it had reserved -- and if it then crashes, that
		 * reservation outlives it. What is left is a stretch of track marked
		 * taken with nothing on it and nothing coming to release it, which is
		 * what a player sees as trains queueing between signals for no reason
		 * at all. Give it back whatever the train's state was. */
		FreeTrainTrackReservation(this);
		for (const Train *v = this; v != nullptr; v = v->Next()) {
			ClearPathReservation(v, v->tile, v->GetVehicleTrackdir());
			if (IsTileType(v->tile, TileType::TunnelBridge)) {
				/* ClearPathReservation will not free the wormhole exit
				 * if the train has just entered the wormhole. */
				SetTunnelBridgeReservation(GetOtherTunnelBridgeEnd(v->tile), false);
			}
		}

		/* we may need to update crossing we were approaching,
		 * but must be updated after the train has been marked crashed */
		TileIndex crossing = TrainApproachingCrossingTile(this->GetMovingFront());
		if (crossing != INVALID_TILE) UpdateLevelCrossing(crossing);

		/* Remove the loading indicators (if any) */
		HideFillingPercent(&this->fill_percent_te_id);

		/* Whatever rode on the wagons is destroyed with them. See road_on_rail.h. */
		DestroyCarriedRoadVehicles(this);

		/* And it starts waiting to be fetched now, not later. The wait was being
		 * started from the place where a wreck begins losing its wagons one at a
		 * time, which is a long way off; until then nothing counted a wreck as
		 * something to send an engine to, so nothing was ever sent to one. A
		 * broken-down train starts its wait the moment it breaks down and this is
		 * the same moment for a wreck. */
		if (!this->vehicle_flags.Test(VehicleFlag::RescueEngine) && this->rescue_deadline == TimerGameEconomy::Date{}) {
			this->rescue_deadline = TimerGameEconomy::date + RescueDeadlineDays();
			this->flags.Reset(VehicleRailFlag::RescueGivenUp);
			this->current_order.SetWaitForCouple(true);
			this->current_order.SetGoToCouple(false);
		}
	}

	/* What stood here was Vehicle::Crash(), which marks every vehicle of the
	 * train VehState::Crashed. That one flag is the whole of what vanilla means
	 * by a wreck, and it takes everything else with it: from the moment it is
	 * set the train has no direction, no path and no future. It shakes, it
	 * sheds a wagon at a time and then it is gone, and nothing can be done with
	 * it in the meantime -- which is exactly the trouble, because the one thing
	 * we want done with it is to have it towed away.
	 *
	 * It was also the source of a whole family of crashes of the game itself.
	 * Ask a vehicle marked that way which way it is pointing and the answer is
	 * "nowhere", and every piece of track code that then tries to turn that
	 * answer into a piece of track falls over on the spot. That never happened
	 * in vanilla because nothing ever asks -- a wreck is finished with. Here a
	 * rescue engine couples one onto itself and drives away with it, so a great
	 * deal asks.
	 *
	 * So a crash is a state an ordinary train is in, not the end of one. It
	 * stops where it stands, it goes grey, it says it has crashed, the player
	 * cannot drive it, and it waits to be fetched. Everything else about it is
	 * still an ordinary train, which is what makes towing it possible at all
	 * and what makes the game stop falling over. */
	/* Turned off, a crash is what it is in the unmodified game: wreckage that
	 * shakes itself to pieces and is gone. Nothing is going to come for it, so
	 * there is nothing for it to wait as. */
	if (!_settings_game.vehicle.train_rescue_towing) {
		victims += this->GroundVehicleBase::Crash(flooded);
		this->crash_anim_pos = flooded ? 4000 : 1; // max 4440, disappear pretty fast when flooded
		return victims;
	}

	uint pass = 0;
	for (Train *u = this; u != nullptr; u = u->Next()) {
		/* Reserved cargo is not handed back, so count what is aboard rather
		 * than what is settled. */
		if (IsCargoInClass(u->cargo_type, CargoClass::Passengers)) pass += u->cargo.TotalCount();
		u->vehicle_flags.Set(VehicleFlag::Wreck);
		u->MarkAllViewportsDirty();
	}

	this->vehstatus.Set(VehState::Stopped);
	this->cur_speed = 0;
	this->subspeed = 0;

	SetWindowClassesDirty(WindowClass::TrainList);
	SetWindowWidgetDirty(WindowClass::VehicleView, this->index, WID_VV_START_STOP);
	SetWindowDirty(WindowClass::VehicleDetails, this->index);
	InvalidateWindowData(WindowClass::VehicleView, this->index);

	delete this->cargo_payment;
	assert(this->cargo_payment == nullptr); // cleared by ~CargoPayment

	ScatterWreckage(this);

	/* Flooding used to be the quick way out -- the train was made to vanish
	 * almost at once. It has nowhere quick to go now, so it waits like any
	 * other wreck; the water is not going to move it either. */
	(void)flooded;

	victims += RandomRange(pass + 1); // Randomise deceased passengers.
	return victims;
}

/**
 * Marks train as crashed and creates an AI event.
 * Doesn't do anything if the train is crashed already.
 * @param v first vehicle of chain
 * @return number of victims (including 2 drivers; zero if train was already crashed)
 */
uint TrainCrashed(Train *v)
{
	uint victims = 0;

	/* do not crash train twice */
	if (!v->IsWrecked()) {
		victims = v->Crash();
		TileIndex tile = v->GetMovingFront()->tile;
		if (_show_train_orientation) {
			IConsolePrint(CC_ERROR, "Vlak {}: HAVAROVAL na ({},{})", v->unitnumber, TileX(tile), TileY(tile));
		}
		AI::NewEvent(v->owner, new ScriptEventVehicleCrashed(v->index, tile, ScriptEventVehicleCrashed::CRASH_TRAIN, victims, v->owner));
		Game::NewEvent(new ScriptEventVehicleCrashed(v->index, tile, ScriptEventVehicleCrashed::CRASH_TRAIN, victims, v->owner));
	}

	/* Try to re-reserve track under already crashed train too.
	 * Crash() clears the reservation! */
	v->ReserveTrackUnderConsist();

	return victims;
}

/**
 * A train that ran past a red failing to brake has crashed into another:
 * "brake, fail to brake and crash" (vehicle.train_braking).
 *
 * A helicopter comes to the wreck and waits by it until the tow has it. When
 * it was the player's stop that failed to bring the train to a stand in time,
 * the crash is the player's and the papers say so -- once now, and once more
 * when a tow sets out for the wreck (see TryDispatchRescueEngine()).
 *
 * @param t the train that failed to brake, head of its consist, now a wreck
 * @param where where it happened
 */
static void NoteFailedToBrakeCrash(Train *t, TileIndex where)
{
	bool on_stop = t->overran_on_stop;
	t->overran_red = false;
	t->overran_on_stop = false;

	if (_show_train_orientation) {
		IConsolePrint(CC_WARNING, "Vlak {}: nedobrzdil a naboural na ({},{}){}", t->unitnumber, TileX(where), TileY(where),
				on_stop ? " - po stopce, noviny" : "");
	}
	SpawnRescueHelicopter(where, t->index);

	if (on_stop) {
		t->stop_crash_news = true;
		AddTileNewsItem(GetEncodedString(STR_NEWS_TRAIN_STOP_CRASH, t->owner), NewsType::Accident, where);
	}
}

/**
 * Collision test function.
 * @param v The %Train vehicle we may have collided with.
 * @param moving_front The %Train vehicle being examined.
 * @return Number of victims.
 */
static uint CheckTrainCollision(Vehicle *v, Train *moving_front)
{
	/* Make sure we are a train, and are not in a depot. */
	if (v->type != VehicleType::Train) return 0;

	/* We can't crash into trains in a depot. */
	if (Train::From(v)->track == Track::Depot) return 0;

	/* Do not crash into trains of another company -- but the tow called for one of them meets it here, as its own
	 * company's tow meets its casualty (rail_sharing.h). */
	if (v->owner != moving_front->First()->owner && !RailSharingTowPair(Train::From(v)->First(), moving_front->First())) return 0;

	/* Do not collide with our own wagons */
	if (v->First() == moving_front->First()) return 0;

	int x_diff = v->x_pos - moving_front->x_pos;
	int y_diff = v->y_pos - moving_front->y_pos;

	/* Do fast calculation to check whether trains are not in close vicinity
	 * and quickly reject trains distant enough for any collision.
	 * Differences are shifted by 7, mapping range [-7 .. 8] into [0 .. 15]
	 * Differences are then ORed and then we check for any higher bits */
	uint hash = (y_diff + 7) | (x_diff + 7);
	if (hash & ~15) return 0;

	/* Slower check using multiplication */
	int min_diff = (Train::From(v)->gcache.cached_veh_length + 1) / 2 + (moving_front->gcache.cached_veh_length + 1) / 2 - 1;
	if (x_diff * x_diff + y_diff * y_diff > min_diff * min_diff) return 0;

	/* Happens when there is a train under bridge next to bridge head */
	if (abs(v->z_pos - moving_front->z_pos) > 5) return 0;

	/* Reaching the consist we were deliberately sent to pick up is not a
	 * collision -- it is the whole point of the order. Coupling happens by
	 * touching, so the two necessarily end up within the proximity this
	 * function otherwise treats as a crash. Stop dead instead; TrainLocoHandler()
	 * performs the actual coupling on the next tick, once nothing is iterating
	 * over these vehicles any more (splicing two consists here, mid-collision-scan,
	 * would pull the list apart under the caller's feet).
	 *
	 * The question asked is the same one the coupling itself asks: are these two
	 * a pair that may couple, right now. Anything narrower and the two can
	 * disagree -- the crash is called off and then nothing couples, so the train
	 * quietly drives on through what it came for. Anything wider and trains that
	 * have no business with each other stop being able to crash at all. See
	 * FEATURE_DESIGN_COUPLING_TOW.md. */
	Train *first = moving_front->First();
	Train *other = Train::From(v)->First();
	if (other->cur_speed == 0 && (IsValidCouplePartner(first, other) || IsValidCouplePartner(other, first))) {
		if (_show_train_orientation && first->cur_speed != 0) {
			IConsolePrint(CC_INFO, "Vlak {}: dobrzdil u partnera {} - clanky {} ({},{}) a {} ({},{}), vzdalenost² {}",
					first->unitnumber, other->unitnumber, moving_front->index, moving_front->x_pos, moving_front->y_pos,
					Train::From(v)->index, v->x_pos, v->y_pos, x_diff * x_diff + y_diff * y_diff);
		}
		first->cur_speed = 0;
		first->subspeed = 0;
		return 0;
	}

	/* A rescue engine never makes a wreck of a train that has stopped for
	 * good -- broken down, or a wreck already -- whether it is the one it was
	 * sent for or not. Driving at one, it stops against it the way it stops
	 * against its own casualty; pulling away from one is no collision at all.
	 * The player lost two engines to one breakdown: the first gave the case
	 * up while standing against it and drove on into it, and the second, sent
	 * for the two wrecks, drove into the first. Any other train still crashes
	 * into a breakdown it runs into. */
	auto stopped_for_good = [](const Train *t) { return t->cur_speed == 0 && (t->breakdown_ctr == 1 || t->IsWrecked()); };
	if (first->vehicle_flags.Test(VehicleFlag::RescueEngine) && stopped_for_good(other)) {
		TileIndexDiffC ahead = TileIndexDiffCByDir(moving_front->GetMovingDirection());
		if (ahead.x * x_diff + ahead.y * y_diff > 0) {
			if (_show_train_orientation && first->cur_speed != 0) {
				IConsolePrint(CC_INFO, "Vlak {}: odtahovka zastavila o {} {} - nebouracet", first->unitnumber,
						other->IsWrecked() ? "vrak" : "poruchu", other->unitnumber);
			}
			first->cur_speed = 0;
			first->subspeed = 0;
		}
		return 0;
	}

	/* The two halves of a coupling that has just come apart stand a
	 * coupling's width apart -- and after a coupling that concluded a shade
	 * too close, or one carried in an older save, closer than the distance
	 * this function calls a collision. Which two they are is written down:
	 * the half that was put down carries a claim naming the head that put
	 * it down (see TryDecoupleAtStation()). One of them pulling clear of
	 * the other is separation, not collision -- told apart by where it is
	 * going. Moving away from the other is never a crash; moving at it
	 * still is, claim or no claim. */
	if (other->couple_claim == first->index || first->couple_claim == other->index) {
		TileIndexDiffC away = TileIndexDiffCByDir(moving_front->GetMovingDirection());
		if (away.x * x_diff + away.y * y_diff <= 0) return 0;
	}

	if (_show_train_orientation) {
		const Train *tv = Train::From(v);
		IConsolePrint(CC_ERROR, "Srazka: jedouci vlak {} clanek {} na ({},{}) rychlost {} smer {} kolej 0x{:X} narazil do vlaku {} clanku {} na ({},{}) smer {} kolej 0x{:X}",
				first->unitnumber, moving_front->index, moving_front->x_pos, moving_front->y_pos,
				first->cur_speed, (int)moving_front->direction, (uint)moving_front->track.base(),
				other->unitnumber, tv->index, tv->x_pos, tv->y_pos, (int)tv->direction, (uint)tv->track.base());
	}

	/* One of the two ran past a red failing to brake: asked before the crash,
	 * which brings both to a stand. See NoteFailedToBrakeCrash(). */
	Train *overran = first->overran_red ? first : (other->overran_red ? other : nullptr);

	/* Crash both trains. Two statements required to guarantee execution
	 * order because RandomRange() is involved. */
	uint num_victims = TrainCrashed(moving_front->First());
	num_victims += TrainCrashed(Train::From(v)->First());
	if (overran != nullptr) NoteFailedToBrakeCrash(overran, moving_front->tile);
	return num_victims;
}

/**
 * Checks whether the specified train has a collision with another vehicle. If
 * so, destroys this vehicle, and the other vehicle if its subtype has TS_Front.
 * Reports the incident in a flashy news item, modifies station ratings and
 * plays a sound.
 * @param moving_front %Train to test.
 * @return \c true iff there has been a collision.
 */
static bool CheckTrainCollision(Train *moving_front)
{
	/* can't collide in depot */
	if (moving_front->track == Track::Depot) return false;

	assert(moving_front->track == Track::Wormhole || TileVirtXY(moving_front->x_pos, moving_front->y_pos) == moving_front->tile);

	uint num_victims = 0;

	/* find colliding vehicles */
	if (moving_front->track == Track::Wormhole) {
		for (Vehicle *u : VehiclesOnTile(moving_front->tile)) {
			num_victims += CheckTrainCollision(u, moving_front);
		}
		/* A vehicle that says it is inside a bore has to be standing on a
		 * bore's mouth; the two are written together wherever one goes in (see
		 * the tunnel's own enter code). Asking for the far end of something
		 * that is not a bore at all brings the game down on an assert naming a
		 * line in a header and nothing else, which is what the player was sent
		 * -- twice, from a machine that cannot produce a stack trace. Asked
		 * here, where the vehicle and the tile can still be named, and the
		 * search simply skips the far end it has not got. Whatever put the
		 * vehicle into that state is a fault and stays one; this is so the next
		 * report says which vehicle and where instead of a line number. */
		if (IsTileType(moving_front->tile, TileType::TunnelBridge)) {
			for (Vehicle *u : VehiclesOnTile(GetOtherTunnelBridgeEnd(moving_front->tile))) {
				num_victims += CheckTrainCollision(u, moving_front);
			}
		} else {
			LogAnomaly("Vlak {}: clanek {} rika, ze je v roure, ale ({},{}) zadna roura neni - druhy konec se nehleda",
					moving_front->First()->unitnumber, moving_front->index.base(),
					TileX(moving_front->tile), TileY(moving_front->tile));
			CrashLog::SetNote(fmt::format("clanek {} ma kolej roura na ({},{}), ktera rourou neni", moving_front->index.base(),
					TileX(moving_front->tile), TileY(moving_front->tile)));
		}
	} else {
		for (Vehicle *u : VehiclesNearTileXY(moving_front->x_pos, moving_front->y_pos, 7)) {
			num_victims += CheckTrainCollision(u, moving_front);
		}
	}

	/* any dead -> no crash */
	if (num_victims == 0) return false;

	AddTileNewsItem(GetEncodedString(STR_NEWS_TRAIN_CRASH, num_victims), NewsType::Accident, moving_front->tile);

	ModifyStationRatingAround(moving_front->tile, moving_front->First()->owner, -160, 30);
	if (_settings_client.sound.disaster) SndPlayVehicleFx(SND_13_TRAIN_COLLISION, moving_front);
	return true;
}

/**
 * Move a vehicle chain one movement stop forwards.
 * @param v First vehicle to move.
 * @param nomove Stop moving this and all following vehicles.
 * @param reverse Set to false to not execute the vehicle reversing. This does not change any other logic.
 * @return True if the vehicle could be moved forward, false otherwise.
 */
/*
 * The pump in the pipe and the spark on the cables (the game's own conduits, IsOwnConduitRailType()): trains with
 * none of the railway's rules, driven by their own code below and by none of the rest of this file. They book no
 * track, read no signal, wait for nobody and meet nobody -- a pump runs through a pump and a spark through a spark,
 * so one pipe carries the full ones out and the empty ones back, and any number of them stand on one platform. The
 * way at a fork is the pathfinder's, asked as any train asks it; orders, loading and the depot are the game's.
 */

/**
 * Whether a train is one of the game's own conduits' -- the pump or the spark.
 * @param v any part of it
 */
static bool IsConduitTrain(const Train *v)
{
	const auto rt = v->First()->railtypes.GetNthSetBit(0);
	return rt.has_value() && IsOwnConduitRailType(*rt);
}

/** A conduit's train turned to run the other way, where it stands. */
static void ConduitReverse(Train *consist)
{
	consist->flags.Reset(VehicleRailFlag::Reversing);
	consist->flags.Reset(VehicleRailFlag::Stuck);
	if (IsWholeTrainInsideDepot(consist)) return; // it leaves by the door whichever way it was told to face

	Train *moving_front = consist->GetMovingFront();
	AdvanceWagonsBeforeSwap(moving_front);
	ReverseTrainSwapVehicles(consist);
	AdvanceWagonsAfterSwap(moving_front);

	consist->flags.Flip(VehicleRailFlag::Reversed);
	consist->ConsistChanged(CCF_TRACK);
	for (Train *u = consist; u != nullptr; u = u->Next()) u->UpdateViewport(false, false);
	if (IsRailDepotTile(consist->tile)) InvalidateWindowData(WindowClass::VehicleDepot, consist->tile);
}

/**
 * A conduit's train moved a step: every vehicle from the given one on.
 * @param v the first of them to move
 * @param nomove the one to stop before
 * @param reverse whether it may turn around where the conduit ends
 * @return whether it moved
 */
static bool ConduitController(Train *v, Vehicle *nomove, bool reverse)
{
	Train *first = v->First();
	bool direction_changed = false;

	for (Train *prev = v->GetMovingPrev(); v != nomove; prev = v, v = v->GetMovingNext()) {
		GetNewVehiclePosResult gp = GetNewVehiclePos(v);
		bool blocked = false;

		if (v->track == Track::Wormhole) {
			/* Inside a bridge or a tunnel: on, until its far end takes it out. */
			if (!IsTileType(gp.new_tile, TileType::TunnelBridge) || !VehicleEnterTile(v, gp.new_tile, gp.x, gp.y).Test(VehicleEnterTileState::EnteredWormhole)) {
				v->x_pos = gp.x;
				v->y_pos = gp.y;
				v->UpdatePosition();
				if (!v->vehstatus.Test(VehState::Hidden)) v->Vehicle::UpdateViewport(true);
				continue;
			}
		} else if (gp.old_tile == gp.new_tile) {
			if (v->track == Track::Depot) {
				gp.x = v->x_pos;
				gp.y = v->y_pos;
			} else {
				const auto vets = VehicleEnterTile(v, gp.new_tile, gp.x, gp.y);
				if (vets.Test(VehicleEnterTileState::CannotEnter)) {
					blocked = true;
				} else if (vets.Test(VehicleEnterTileState::EnteredStation)) {
					TrainEnterStation(first, GetStationIndex(gp.new_tile));
				}
			}
		} else {
			/* A new tile: what of it leads on from here. */
			const DiagDirection enterdir = DiagdirBetweenTiles(gp.old_tile, gp.new_tile);
			const TrackStatus ts = GetTileTrackStatus(gp.new_tile, TransportType::Rail, RoadTramType::Invalid, ReverseDiagDir(enterdir));
			TrackBits bits = TrackdirBitsToTrackBits(ts.trackdirs & DiagdirReachesTrackdirs(enterdir));
			if (prev == nullptr && Rail90DegTurnDisallowed(GetTileRailType(gp.old_tile), GetTileRailType(gp.new_tile), Forbid90DegFor(first))) {
				bits.Reset(TrackCrossesTracks(FindFirstTrack(v->track)));
			}

			TrackBits chosen_track{};
			if (bits.None() || !CheckCompatibleRail(first, gp.new_tile, v->IsMovingFront(), gp.old_tile)) {
				blocked = true;
			} else if (prev == nullptr) {
				/* The way at a fork: the pathfinder's, with nothing booked. */
				if (bits.Count() == 1) {
					chosen_track = bits;
				} else {
					bool path_found = true;
					chosen_track = TrackBits{YapfTrainChooseTrack(first, gp.new_tile, enterdir, bits, path_found, false, nullptr, nullptr)};
					first->HandlePathfindingResult(path_found);
					if (!chosen_track.Any(bits)) chosen_track = TrackBits{FindFirstTrack(bits)};
				}
			} else if (prev->tile == gp.new_tile) {
				chosen_track = prev->track.Any({Track::Wormhole, Track::Depot}) ? bits : prev->track & bits;
			} else {
				static const DiagDirectionIndexArray<DiagDirectionIndexArray<TrackBits>> _connecting_track{{{
					{{{Track::X,     Track::Lower, {},           Track::Left }}},
					{{{Track::Upper, Track::Y,     Track::Left,  {}          }}},
					{{{{},           Track::Right, Track::X,     Track::Upper}}},
					{{{Track::Right, {},           Track::Lower, Track::Y    }}}
				}}};
				const DiagDirection exitdir = DiagdirBetweenTiles(gp.new_tile, prev->tile);
				chosen_track = IsValidDiagDirection(exitdir) ? _connecting_track[enterdir][exitdir] & bits : TrackBits{};
			}
			if (!blocked && chosen_track.Count() != 1) {
				/* A vehicle behind that lost the one before it: any way on rather than none. */
				chosen_track = bits.Any() ? TrackBits{FindFirstTrack(bits)} : TrackBits{};
				if (chosen_track.None()) blocked = true;
			}

			if (!blocked) {
				const Direction chosen_dir = VehicleEnterTileCoordinates(gp, enterdir, TrackBitsToTrack(chosen_track));
				const auto vets = VehicleEnterTile(v, gp.new_tile, gp.x, gp.y);
				if (vets.Test(VehicleEnterTileState::CannotEnter)) {
					blocked = true;
				} else {
					if (!vets.Test(VehicleEnterTileState::EnteredWormhole)) {
						v->tile = gp.new_tile;
						if (GetTileRailType(gp.new_tile) != GetTileRailType(gp.old_tile)) first->ConsistChanged(CCF_TRACK);
						v->track = chosen_track;
					}
					if (chosen_dir != v->GetMovingDirection()) {
						direction_changed = true;
						v->SetMovingDirection(chosen_dir);
					}
					if (vets.Test(VehicleEnterTileState::EnteredStation)) TrainEnterStation(first, GetStationIndex(gp.new_tile));
				}
			}
		}

		if (blocked) {
			/* The conduit ends here: back the way it came. Only its front can find that out. */
			if (prev == nullptr && reverse) {
				first->cur_speed = 0;
				first->subspeed = 0;
				ConduitReverse(first);
			}
			return false;
		}

		v->UpdateDeltaXY();
		v->x_pos = gp.x;
		v->y_pos = gp.y;
		v->UpdatePosition();
		const int old_z = v->UpdateInclination(gp.new_tile != gp.old_tile, false);
		if (prev == nullptr) AffectSpeedByZChange(first, v->z_pos - old_z);
	}

	if (direction_changed) first->tcache.cached_max_curve_speed = first->GetCurveSpeedLimit();
	return true;
}

/**
 * A conduit's train in its depot: out at once, or in for good when the depot is where it was sent.
 * @return whether it stays in
 */
static bool ConduitStayInDepot(Train *v)
{
	for (const Train *u = v; u != nullptr; u = u->Next()) {
		if (u->track != Track::Depot || u->tile != v->tile) return false;
	}
	if (FaceTrainOutOfDepot(v) != 0) {
		for (Train *u = v; u != nullptr; u = u->Next()) u->UpdateViewport(false, false);
	}

	if (v->gcache.cached_power == 0) {
		v->vehstatus.Set(VehState::Stopped);
		SetWindowDirty(WindowClass::VehicleDepot, v->tile);
		return true;
	}
	if (v->IsWaitingForUnbunching()) return true;

	if (v->current_order.IsType(OT_GOTO_DEPOT) && v->tile == v->dest_tile) {
		VehicleEnterDepot(v);
		return true;
	}

	VehicleServiceInDepot(v);
	v->LeaveUnbunchingDepot();
	v->PlayLeaveStationSound();
	SetWindowClassesDirty(WindowClass::TrainList);

	Train *moving_front = v->GetMovingFront();
	moving_front->track = AxisToTrack(DiagDirToAxis(DirToDiagDir(moving_front->direction)));
	moving_front->vehstatus.Reset(VehState::Hidden);
	v->cur_speed = 0;
	moving_front->UpdateViewport(true, true);
	moving_front->UpdatePosition();
	v->UpdateAcceleration();
	InvalidateWindowData(WindowClass::VehicleDepot, v->tile);
	return false;
}

int Train::ConduitUpdateSpeed()
{
	const bool realistic = _settings_game.vehicle.train_acceleration_model == AccelerationModel::Realistic;
	int max_speed = realistic ? this->tcache.cached_max_curve_speed : this->gcache.cached_max_track_speed;
	if (realistic) {
		for (const Train *u = this; u != nullptr; u = u->Next()) {
			if (u->track == Track::Depot) {
				max_speed = std::min(max_speed, 61);
				break;
			}
		}
	}
	max_speed = std::min<int>(max_speed, this->current_order.GetMaxSpeed());
	max_speed = std::min<int>(max_speed, this->gcache.cached_max_track_speed);

	const bool braking = this->GetAccelerationStatus() == AS_BRAKE;
	if (!realistic) return this->DoUpdateSpeed(this->acceleration * (braking ? -4 : 2), 0, max_speed);
	return this->DoUpdateSpeed(this->GetAcceleration(), braking ? 0 : 2, max_speed);
}

/**
 * A tick of a conduit's train (see above): the whole of what drives it.
 * @param consist its head
 * @param mode the second half of a tick of a fast one
 * @return whether it is still there
 */
static bool ConduitLocoHandler(Train *consist, bool mode)
{
	if (consist->vehstatus.Test(VehState::Crashed)) return mode ? true : HandleCrashedTrain(consist);

	consist->flags.Reset(VehicleRailFlag::Stuck);
	consist->force_proceed = TFP_NONE;

	if (consist->HandleBreakdown()) return true;

	if (consist->flags.Test(VehicleRailFlag::Reversing) && consist->cur_speed == 0) ConduitReverse(consist);

	if (consist->vehstatus.Test(VehState::Stopped) && consist->cur_speed == 0) return true;

	/* A new order, and the shorter way to it lies behind: around on the spot, whatever the setting of the railway's
	 * trains says of turning -- it is how the empty one goes home down the pipe it came by. */
	if (ProcessOrders(consist)) {
		const Train *front = consist->GetMovingFront();
		if (!front->track.Any({Track::Depot, Track::Wormhole}) && IsDiagonalDirection(front->GetMovingDirection()) &&
				!IsAnyPartInsideDepot(consist) && YapfTrainCheckReverse(consist)) {
			consist->cur_speed = 0;
			consist->subspeed = 0;
			ConduitReverse(consist);
			return true;
		}
	}

	consist->HandleLoading(mode);
	if (consist->current_order.IsType(OT_LOADING)) return true;

	if (ConduitStayInDepot(consist)) return true;

	if (!mode) consist->ShowVisualEffect();

	if (consist->current_order.IsType(OT_LEAVESTATION)) {
		consist->current_order.Free();
		SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
		return true;
	}

	int j = consist->ConduitUpdateSpeed();

	if (consist->cur_speed == 0 && consist->vehstatus.Test(VehState::Stopped)) SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);

	Train *moving_front = consist->GetMovingFront();
	int adv_spd = moving_front->GetAdvanceDistance();
	if (j < adv_spd) {
		if (consist->cur_speed == 0) consist->SetLastSpeed();
	} else {
		for (;;) {
			j -= adv_spd;
			ConduitController(moving_front, nullptr, true);
			moving_front = consist->GetMovingFront();
			adv_spd = moving_front->GetAdvanceDistance();
			if (j < adv_spd || consist->cur_speed == 0) break;

			const OrderType order_type = consist->current_order.GetType();
			if ((order_type == OT_GOTO_WAYPOINT || order_type == OT_GOTO_STATION) &&
					consist->current_order.GetNonStopType().Test(OrderNonStopFlag::GoVia) &&
					IsTileType(moving_front->tile, TileType::Station) &&
					consist->current_order.GetDestination() == GetStationIndex(moving_front->tile)) {
				ProcessOrders(consist);
			}
		}
		consist->SetLastSpeed();
	}

	for (Train *u = consist; u != nullptr; u = u->Next()) {
		if (!u->vehstatus.Test(VehState::Hidden)) u->UpdateViewport(false, false);
	}

	if (consist->progress == 0) consist->progress = j;
	return true;
}

bool TrainController(Train *v, Vehicle *nomove, bool reverse)
{
	if (IsConduitTrain(v)) return ConduitController(v, nomove, reverse);

	Train *first = v->First();
	Train *prev;
	bool direction_changed = false; // has direction of any part changed?

	/* For every vehicle after and including the given vehicle */
	for (prev = v->GetMovingPrev(); v != nomove; prev = v, v = v->GetMovingNext()) {
		DiagDirection enterdir = DiagDirection::Begin;
		bool update_signals_crossing = false; // will we update signals or crossing state?

		GetNewVehiclePosResult gp = GetNewVehiclePos(v);
		if (v->track != Track::Wormhole) {
			/* Not inside tunnel */
			if (gp.old_tile == gp.new_tile) {
				/* Staying in the old tile */
				if (v->track == Track::Depot) {
					/* Inside depot */
					gp.x = v->x_pos;
					gp.y = v->y_pos;
				} else {
					/* Not inside depot */

					/* Reverse when we are at the end of the track already, do not move to the new position */
					if (v->IsMovingFront() && !TrainCheckIfLineEnds(v, reverse)) return false;

					auto vets = VehicleEnterTile(v, gp.new_tile, gp.x, gp.y);
					if (vets.Test(VehicleEnterTileState::CannotEnter)) {
						goto invalid_rail;
					}
					if (vets.Test(VehicleEnterTileState::EnteredStation)) {
						/* The new position is the end of the platform */
						TrainEnterStation(first, GetStationIndex(gp.new_tile));
					}
				}
			} else {
				/* A new tile is about to be entered. */

				/* Determine what direction we're entering the new tile from */
				enterdir = DiagdirBetweenTiles(gp.old_tile, gp.new_tile);
				assert(IsValidDiagDirection(enterdir));

				/* A station waypoint concluded short of itself (the hold before
				 * it found the rake) still gets its horn -- as the train passes
				 * it, not as the order was concluded a stub away. */
				if (v->IsMovingFront() && first->honk_waypoint != StationID::Invalid() &&
						IsRailWaypointTile(gp.new_tile) && GetStationIndex(gp.new_tile) == first->honk_waypoint) {
					first->honk_waypoint = StationID::Invalid();
					first->PlayLeaveStationSound(true);
					if (_show_train_orientation) {
						IConsolePrint(CC_INFO, "Vlak {}: houka na smerovani ({},{})", first->unitnumber, TileX(gp.new_tile), TileY(gp.new_tile));
					}
				}

				/* Get the status of the tracks in the new tile and mask
				 * away the bits that aren't reachable. */
				TrackStatus ts = GetTileTrackStatus(gp.new_tile, TransportType::Rail, RoadTramType::Invalid, ReverseDiagDir(enterdir));
				TrackdirBits reachable_trackdirs = DiagdirReachesTrackdirs(enterdir);

				TrackdirBits trackdirbits = ts.trackdirs & reachable_trackdirs;
				TrackBits red_signals = TrackdirBitsToTrackBits(ts.signals & reachable_trackdirs);

				TrackBits bits = TrackdirBitsToTrackBits(trackdirbits);
				if (Rail90DegTurnDisallowed(GetTileRailType(gp.old_tile), GetTileRailType(gp.new_tile), Forbid90DegFor(first)) && prev == nullptr) {
					/* We allow wagons to make 90 deg turns, because forbid_90_deg
					 * can be switched on halfway a turn */
					bits.Reset(TrackCrossesTracks(FindFirstTrack(v->track)));
				}

				if (bits.None()) {
					if (_show_train_orientation) {
						IConsolePrint(CC_INFO, "  krok duvod: zadna navazujici kolej na ({},{})", TileX(gp.new_tile), TileY(gp.new_tile));
					}
					goto invalid_rail;
				}

				/* Check if the new tile constrains tracks that are compatible
				 * with the current train, if not, bail out. */
				if (!CheckCompatibleRail(v->First(), gp.new_tile, v->IsMovingFront(), gp.old_tile)) {
					if (_show_train_orientation) {
						IConsolePrint(CC_INFO, "  krok duvod: cizi kolej na ({},{})", TileX(gp.new_tile), TileY(gp.new_tile));
					}
					goto invalid_rail;
				}

				TrackBits chosen_track;
				if (v->IsMovingFront()) {
					/* Currently the locomotive is active. Determine which one of the
					 * available tracks to choose */
					bool was_stuck = first->flags.Test(VehicleRailFlag::Stuck);
					bool overrun_here = false; // runs past a red on this tile; see RunsPastRedSignal()
					/* What it was doing before a failed booking stops it dead. */
					int speed_before = first->cur_speed;
					uint8_t subspeed_before = first->subspeed;
					chosen_track = ChooseTrainTrack(first, gp.new_tile, enterdir, bits, false, nullptr, true);
					/* The way asked from the cab taken at this switch (CabWishedTracks()): asked no more. */
					if (bits.Count() > 1 && first->cab_turn != Vehicle::CAB_TURN_NONE) {
						first->cab_turn = Vehicle::CAB_TURN_NONE;
						SetWindowDirty(WindowClass::FirstPerson, 0);
					}
					assert(chosen_track.Any(bits | GetReservedTrackbits(gp.new_tile)));
					/* A tile entered with nothing booked on it. Ordinary between
					 * block signals, and a shed is booked by its own bit; in a
					 * path-signal block it is the first step toward a collision,
					 * which is what this line exists to catch (save new1). */
					if (_show_train_orientation && !IsRailDepotTile(gp.new_tile) && !HasReservedTracks(gp.new_tile, chosen_track)) {
						IConsolePrint(CC_INFO, "  krok BEZ ZABORU: vlak {} vjizdi na ({},{}) kolej {:#x}, zabrano {:#x}, zasekly pred {} po {}, force {}",
								first->unitnumber, TileX(gp.new_tile), TileY(gp.new_tile), chosen_track.base(), GetReservedTrackbits(gp.new_tile).base(),
								was_stuck ? "ano" : "ne", first->flags.Test(VehicleRailFlag::Stuck) ? "ano" : "ne", to_underlying(first->force_proceed));
					}

					/* When ChooseTrainTrack() cannot find or reserve a path it
					 * marks the train stuck and hands back a track only so that
					 * something valid comes out of it -- a placeholder, not a
					 * decision. Vanilla gets away with driving on regardless
					 * because the track it hands back is the one guarded by the
					 * signal that stopped it, so the red-signal check just below
					 * halts the train anyway. That does not hold once the
					 * placeholder is picked from the tile rather than from a
					 * failed path: it can be any track on the tile, including
					 * one that is clear and green, or one belonging to a
					 * one-way line pointing the other way. The train then
					 * drives somewhere it never chose and nothing has reserved
					 * -- straight into an occupied platform, in the case that
					 * showed this up. Being stuck means staying put, so stay
					 * put and let the retry in TrainLocoHandler sort it out. */
					/* Not for a train the player has sent through the signal
					 * ahead: being stuck is exactly what the button overrides,
					 * and it drives on at vanilla's well-understood risk of
					 * running into whatever holds the road. Held here, the
					 * button did nothing at all -- the train sat in front of the
					 * red revving and never moved. */
					/* "Brake, fail to brake and crash": a path signal that could
					 * not be booked through is a red like any other, and a
					 * train the player stopped that reaches it still going fast
					 * runs past (RunsPastRedSignal()). Past it, one that has
					 * already overrun and is still fast rolls on over whatever
					 * track has no booking for it. Only where the tile leaves
					 * one way on: the track handed back with a failed booking is
					 * a placeholder, and at a junction it would be a way the
					 * train never chose -- there the old dead stop stays. */
					bool rolls_on = false;
					if (!was_stuck && first->flags.Test(VehicleRailFlag::Stuck) && first->force_proceed == TFP_NONE &&
							bits.Count() == 1 && IsSignalOverrunOn(first)) {
						Trackdir td_here = FindFirstTrackdir(trackdirbits);
						/* The booking through it has just failed, which is what
						 * red means to a path signal -- its own state is not
						 * asked: at this moment it can still read green. */
						bool red_path_signal = IsTileType(gp.new_tile, TileType::Railway) && HasSignalOnTrackdir(gp.new_tile, td_here) &&
								IsPbsSignal(GetSignalType(gp.new_tile, TrackdirToTrack(td_here)));
						if (_show_train_orientation) {
							IConsolePrint(CC_INFO, "  krok: nezamluveno na ({},{}), cestne navestidlo {}, rychlost pred {}, stopka {}, projel uz {}",
									TileX(gp.new_tile), TileY(gp.new_tile), red_path_signal ? "ano" : "ne", speed_before,
									first->vehstatus.Test(VehState::Stopped) ? "ano" : "ne", first->overran_red ? "ano" : "ne");
						}
						if (red_path_signal) {
							rolls_on = RunsPastRedSignal(first, true, gp.new_tile, speed_before);
						} else if (first->overran_red && speed_before > OVERRUN_SPEED) {
							rolls_on = true;
						}
						if (rolls_on) {
							first->flags.Reset(VehicleRailFlag::Stuck);
							first->cur_speed = speed_before;
							first->subspeed = subspeed_before;
							overrun_here = true;
						}
					}
					/* Driven by hand up to wagons on its line (WagonsOnSight()): no road was booked onto this tile and
					 * none is needed. The failed booking has brought it to a stand; it goes on from there, at a crawl,
					 * this tick or the next. */
					const Train *on_sight = WagonsOnSight(first);
					if (on_sight != nullptr && !was_stuck && first->flags.Test(VehicleRailFlag::Stuck)) first->flags.Reset(VehicleRailFlag::Stuck);

					if (!rolls_on && !was_stuck && first->flags.Test(VehicleRailFlag::Stuck) && first->force_proceed == TFP_NONE) {
						first->cur_speed = 0;
						first->subspeed = 0;
						first->wait_counter = 0;
						return false;
					}

					/* Never physically enter a tile held by a headless "free
					 * wagon" chain left behind by a decouple order, even
					 * under Force Proceed. Force Proceed is meant to bypass
					 * being stuck on an overly-cautious PBS signal, at the
					 * well-understood vanilla risk of running into another
					 * train that happens to be genuinely in the way -- but a
					 * player has no way to anticipate which direction a
					 * train will approach a station from (it may route via
					 * a depot, or a less congested line, and arrive from an
					 * unexpected side), so a collision with wagons left
					 * behind by an earlier, unrelated decouple order would
					 * be baffling rather than an accepted risk.
					 *
					 * A depot tile is the one exception: chains stored in a
					 * shed stand on parallel tracks and nothing collides in
					 * there, so a rake stored in a depot must not bar the
					 * door -- an engine sent to fetch it has to be able to
					 * drive in. Without this, the guard stopped every train
					 * on the doorstep of any depot holding stored wagons.
					 * See FEATURE_DESIGN_COUPLING_TOW.md. */
					/* And a rescue engine on its way out never drives at a train
					 * that is not what it came for. Its road may end against
					 * the casualty, and the casualty's tile can hold another
					 * wreck as well -- one train sent through a red into
					 * another leaves both lying there. Reaching the casualty
					 * means touching it, which the collision check lets pass;
					 * touching the other one first is a crash, and the tow
					 * became the third wreck on the pile. */
					if (!IsRailDepotTile(gp.new_tile) && IsFetchingCasualty(first) && IsRescueTargetOnTile(first, gp.new_tile) &&
							!RescueRoadTracksOnTile(first, gp.new_tile).Any(chosen_track)) {
						if (_show_train_orientation) {
							IConsolePrint(CC_INFO, "  krok duvod: odtah - na ({},{}) k poruse jen po jeji koleji, a bez cizich vlaku", TileX(gp.new_tile), TileY(gp.new_tile));
						}
						MarkTrainAsStuck(first);
						goto invalid_rail;
					}

					if (!IsRailDepotTile(gp.new_tile)) for (const Vehicle *u : VehiclesOnTile(gp.new_tile)) {
						if (u->type != VehicleType::Train) continue;
						const Train *t = Train::From(u)->First();
						if (t == first || t->IsFrontEngine()) continue;
						/* The wagons its player drives it up to are what it came onto this tile for (WagonsOnSight()). */
						if (t == on_sight) continue;
						if (_show_train_orientation) {
							IConsolePrint(CC_INFO, "  krok duvod: volne vagony na ({},{})", TileX(gp.new_tile), TileY(gp.new_tile));
						}
						MarkTrainAsStuck(first);
						/* Reuse the same halt mechanism as every other
						 * "can't enter this tile" case in this function
						 * (goto invalid_rail below), instead of a bare
						 * `return false`: that path also zeroes cur_speed/
						 * subspeed, which matters here because Force
						 * Proceed keeps resetting VehicleRailFlag::Stuck
						 * every tick (see TrainLocoHandler) and the outer
						 * per-tick movement loop in TrainLocoHandler keeps
						 * calling TrainController based on cur_speed alone,
						 * ignoring TrainController's return value -- a bare
						 * `return false` that left speed untouched let the
						 * train's existing momentum carry it into the
						 * wagons on a later sub-step within the very same
						 * tick. */
						goto invalid_rail;
					}

					if (first->force_proceed != TFP_NONE && IsPlainRailTile(gp.new_tile) && HasSignals(gp.new_tile)) {
						/* For each signal we find decrease the counter by one.
						 * We start at two, so the first signal we pass decreases
						 * this to one, then if we reach the next signal it is
						 * decreased to zero and we won't pass that new signal. */
						Trackdir dir = FindFirstTrackdir(trackdirbits);
						if (HasSignalOnTrackdir(gp.new_tile, dir) ||
								(HasSignalOnTrackdir(gp.new_tile, ReverseTrackdir(dir)) &&
								GetSignalType(gp.new_tile, TrackdirToTrack(dir)) != SignalType::Path)) {
							/* However, we do not want to be stopped by PBS signals
							 * entered via the back. */
							first->force_proceed = (first->force_proceed == TFP_SIGNAL) ? TFP_STUCK : TFP_NONE;
							InvalidateWindowData(WindowClass::VehicleView, first->index);
						}
					}

					/* A rescue engine booked the whole road to its casualty
					 * before it set off, signals facing it and all (see
					 * IsSafeWaitingPosition()). A signal on track that is
					 * already its own therefore tells it nothing it does not
					 * know: what the signal is there to protect against is
					 * exactly what the booking has already settled. Booked
					 * track only -- a red on track it does not hold stops it
					 * like anybody else, so this never turns into a licence to
					 * drive through reds in general. */
					bool rescue_on_booked_track = IsFetchingCasualty(first) && HasReservedTracks(gp.new_tile, chosen_track);
					/* The same for a train driven by hand up to wagons on its line: a signal on the stretch between them
					 * guards nothing but those wagons (WagonsOnSight()). */
					if (on_sight != nullptr) rescue_on_booked_track = true;

					/* "Brake, fail to brake and crash": a train that reaches the
					 * red still going fast runs past it instead of being stopped
					 * dead. See RunsPastRedSignal(). */
					if (!overrun_here && red_signals.Any(chosen_track) && first->force_proceed == TFP_NONE && !rescue_on_booked_track &&
							!first->flags.Test(VehicleRailFlag::Stuck)) {
						bool path_signal = IsTileType(gp.new_tile, TileType::Railway) &&
								IsPbsSignal(GetSignalType(gp.new_tile, FindFirstTrack(chosen_track)));
						overrun_here = RunsPastRedSignal(first, path_signal, gp.new_tile, first->cur_speed);
						if (_show_train_orientation && IsSignalOverrunOn(first) && !overrun_here && first->cur_speed > 5) {
							IConsolePrint(CC_INFO, "  krok: cervena na ({},{}), {}, rychlost {} - zastavuje na miste", TileX(gp.new_tile), TileY(gp.new_tile),
									path_signal ? "cestna" : "blokova", first->cur_speed);
						}
					}

					/* Check if it's a red signal and that force proceed is not clicked. */
					if (!overrun_here && red_signals.Any(chosen_track) && first->force_proceed == TFP_NONE && !rescue_on_booked_track) {
						/* In front of a red signal */
						Trackdir i = FindFirstTrackdir(trackdirbits);

						/* Don't handle stuck trains here. */
						if (first->flags.Test(VehicleRailFlag::Stuck)) return false;

						if (!HasSignalOnTrackdir(gp.new_tile, ReverseTrackdir(i))) {
							first->cur_speed = 0;
							first->subspeed = 0;
							first->progress = 255; // make sure that every bit of acceleration will hit the signal again, so speed stays 0.
							if (!_settings_game.pf.reverse_at_signals || ++first->wait_counter < _settings_game.pf.wait_oneway_signal * Ticks::DAY_TICKS * 2) return false;
						} else if (HasSignalOnTrackdir(gp.new_tile, i)) {
							first->cur_speed = 0;
							first->subspeed = 0;
							first->progress = 255; // make sure that every bit of acceleration will hit the signal again, so speed stays 0.
							if (!_settings_game.pf.reverse_at_signals || ++first->wait_counter < _settings_game.pf.wait_twoway_signal * Ticks::DAY_TICKS * 2) {
								DiagDirection exitdir = TrackdirToExitdir(i);
								TileIndex o_tile = TileAddByDiagDir(gp.new_tile, exitdir);

								exitdir = ReverseDiagDir(exitdir);

								/* check if a train is waiting on the other side */
								if (!HasVehicleOnTile(o_tile, [&exitdir](const Vehicle *u) {
										if (u->type != VehicleType::Train || u->vehstatus.Test(VehState::Crashed)) return false;
										const Train *t = Train::From(u);

										/* not front engine of a train, inside wormhole or depot, crashed */
										if (!t->IsFrontEngine() || t->track.Any({Track::Wormhole, Track::Depot})) return false;

										if (t->cur_speed > 5 || VehicleExitDir(t->direction, t->track) != exitdir) return false;

										return true;
									})) return false;
							}
						}

						/* If we would reverse but are currently in a PBS block and
						 * reversing of stuck trains is disabled, don't reverse.
						 * This does not apply if the reason for reversing is a one-way
						 * signal blocking us, because a train would then be stuck forever. */
						if (!_settings_game.pf.reverse_at_signals && !HasOnewaySignalBlockingTrackdir(gp.new_tile, i) &&
								UpdateSignalsOnSegment(v->tile, enterdir, v->owner) == SigSegState::Path) {
							first->wait_counter = 0;
							return false;
						}
						if (_show_train_orientation) {
							IConsolePrint(CC_INFO, "  krok duvod: cervena na ({},{})", TileX(gp.new_tile), TileY(gp.new_tile));
						}
						goto reverse_train_direction;
					} else {
						/* Diagnostic: see the matching note in ReserveTrackUnderConsist(). */
						if (chosen_track.Count() != 1 || chosen_track.Any({Track::Wormhole, Track::Depot})) {
							std::string what = fmt::format("krok ROZBITY pred rezervaci: {} na ({},{}), enterdir {}, chosen {:#x}",
									v->IsEngine() ? "masinka" : "vagon", TileX(gp.new_tile), TileY(gp.new_tile),
									to_underlying(enterdir), chosen_track.base());
							CrashLog::SetNote(what);
							LogAnomaly("{}", what);
						}
						assert(chosen_track.Count() == 1 && !chosen_track.Any({Track::Wormhole, Track::Depot}));
						TryReserveRailTrack(gp.new_tile, TrackBitsToTrack(chosen_track), false);
					}
				} else {
					/* The wagon is active, simply follow the prev vehicle. */
					if (prev->tile == gp.new_tile) {
						/* Choose the same track as prev */
						if (prev->track == Track::Wormhole) {
							/* Vehicles entering tunnels enter the wormhole earlier than for bridges.
							 * However, just choose the track into the wormhole. */
							assert(IsTunnel(prev->tile));
							chosen_track = bits;
						} else if (prev->track == Track::Depot) {
							/* The vehicle ahead has already gone in through the door
							 * and is hidden inside: "the same track as prev" is
							 * the depot's marker, which is not a track on this
							 * tile at all, and masking it against the tile leaves
							 * nothing -- the assert below, and the game down with
							 * it. The same case as the tunnel above: the vehicle
							 * ahead has left this tile's world early, and the
							 * follower simply takes the one track that leads in
							 * after it. Inside, vehicles have no extent, so the
							 * gap that put it here closes by itself.
							 *
							 * Ordinarily the follower is on the tile before the
							 * vehicle ahead is hidden, because vehicles ride
							 * closer together than the door is deep. This is
							 * reached only by a train with a hole in it -- one
							 * torn by a coupling that did not close up, or by
							 * the rig on purpose (testmezera). The hole is
							 * still a fault and is still named where it is made
							 * (CloseUpCoupledConsist()); this stops it being a
							 * crash in the first depot doorway after. */
							chosen_track = bits;
						} else {
							chosen_track = prev->track;
						}
					} else {
						/* Choose the track that leads to the tile where prev is.
						 * This case is active if 'prev' is already on the second next tile, when 'v' just enters the next tile.
						 * I.e. when the tile between them has only space for a single vehicle like
						 *  1) horizontal/vertical track tiles and
						 *  2) some orientations of tunnel entries, where the vehicle is already inside the wormhole at 8/16 from the tile edge.
						 *     Is also the train just reversing, the wagon inside the tunnel is 'on' the tile of the opposite tunnel entry.
						 */
						static const DiagDirectionIndexArray<DiagDirectionIndexArray<TrackBits>> _connecting_track{{{
							{{{Track::X,     Track::Lower, {},           Track::Left }}},
							{{{Track::Upper, Track::Y,     Track::Left,  {}          }}},
							{{{{},           Track::Right, Track::X,     Track::Upper}}},
							{{{Track::Right, {},           Track::Lower, Track::Y    }}}
						}}};
						DiagDirection exitdir = DiagdirBetweenTiles(gp.new_tile, prev->tile);
						if (!IsValidDiagDirection(exitdir) && _show_train_orientation) {
							/* The vehicle ahead is not on a neighbouring tile at all:
							 * the consist has come apart on the map. Named before the
							 * assert below, which says nothing about who or where. */
							IConsolePrint(CC_ERROR, "Vlak {}: krok ROZBITY - clanek {} ({}) vjizdi na ({},{}) z ({},{}), ale clanek pred nim {} stoji na ({},{}) kolej {:#x}",
									first->unitnumber, v->index.base(), v->IsEngine() ? "masinka" : "vagon",
									TileX(gp.new_tile), TileY(gp.new_tile), TileX(gp.old_tile), TileY(gp.old_tile),
									prev->index.base(), TileX(prev->tile), TileY(prev->tile), prev->track.base());
						}
						assert(IsValidDiagDirection(exitdir));
						chosen_track = _connecting_track[enterdir][exitdir];
					}
					chosen_track &= bits;
				}

				/* Update XY to reflect the entrance to the new tile, and select the direction to use */
				/* Diagnostic: see the matching note in ReserveTrackUnderConsist().
				 *
				 * Said out loud whatever the console is set to, and written into
				 * the crash report as well, because the assert on the next line
				 * is where this ends and a report that only says which line it
				 * was tells nobody anything: the whole question is which vehicle,
				 * coming from where, picked what. Two of these have now been
				 * reported from a machine that cannot produce a stack trace, and
				 * both times the answer was in a console the player had no reason
				 * to have switched on. It goes in the record as well as the crash
				 * report, because most of the time it no longer ends in a crash:
				 * the game copes and the player never knows it happened. */
				if (chosen_track.Count() != 1 || chosen_track.Any({Track::Wormhole, Track::Depot})) {
					/* Which of the two neighbours the piece ahead of it actually
					 * is, and which end of the chain the consist is driving
					 * from. Three of these have now been reported and all three
					 * read the same: a vehicle going one way while it faces the
					 * other, with the piece it follows behind it instead of in
					 * front. That is the movement order of the consist
					 * disagreeing with where its vehicles stand, and which way
					 * round it is disagreeing is the whole question -- so the
					 * chain says so itself here. */
					uint index = 0;
					for (const Train *u = first; u != nullptr && u != v; u = u->Next()) index++;
					std::string what = fmt::format("krok ROZBITY: {} z ({},{}) na ({},{}), enterdir {}, chosen {:#x}, smer {}, prev {} na ({},{}) kolej {:#x}"
							" | souprava {} {}, couva {}, clanek {} z {}, prev je {}",
							v->IsEngine() ? "masinka" : "vagon", TileX(gp.old_tile), TileY(gp.old_tile), TileX(gp.new_tile), TileY(gp.new_tile),
							to_underlying(enterdir), chosen_track.base(), to_underlying(v->direction),
							prev == nullptr ? "nikdo" : (prev->IsEngine() ? "masinka" : "vagon"),
							prev == nullptr ? 0 : TileX(prev->tile), prev == nullptr ? 0 : TileY(prev->tile),
							prev == nullptr ? 0 : prev->track.base(),
							first->IsFrontEngine() ? "vlak" : (first->IsFreeWagon() ? "rada" : "?"),
							first->IsFrontEngine() ? first->unitnumber : (UnitID)0,
							first->vehicle_flags.Test(VehicleFlag::DrivingBackwards) ? "ano" : "ne",
							index, CountVehiclesInChain(first),
							prev == nullptr ? "nikdo" : (prev == v->Next() ? "dalsi v retezu" : (prev == v->Previous() ? "predchozi v retezu" : "nesoused")));
					CrashLog::SetNote(what);
					LogAnomaly("{}", what);

					/* And the whole consist with it, once per train per tick:
					 * the same tick produces a hundred of these lines and one
					 * dump is enough to read the state from. TEMPORARY, see
					 * LogConsistState(). */
					static TimerGameTick::TickCounter dumped_tick = 0;
					static VehicleID dumped_train = VehicleID::Invalid();
					if (dumped_tick != TimerGameTick::counter || dumped_train != first->index) {
						dumped_tick = TimerGameTick::counter;
						dumped_train = first->index;
						LogConsistState(first, "pri rozbitem kroku");
					}

					/* And then carry on, if there is any track here to carry on
					 * along. A follower works out its track from where the
					 * vehicle ahead of it is, and comes out with nothing when
					 * that vehicle is not where it should be -- behind it
					 * instead of in front of it, which is the consist come
					 * apart. That is a fault and is said so above; what it must
					 * not be is the end of the player's game. The tile's own
					 * track is not the right answer, only a real one: the piece
					 * stays on the rails, the train can be picked up, and the
					 * record has the whole of it for reading afterwards.
					 *
					 * Nothing can be done when the tile has no track at all --
					 * there is nowhere to put the vehicle -- and that is a
					 * different fault, so it still ends here. */
					TrackBits usable = bits;
					usable.Reset(Track::Wormhole);
					usable.Reset(Track::Depot);
					/* And only a track this vehicle can actually get onto from
					 * the side it is coming in on. Any track on the tile is not
					 * good enough: entering a tile by a track that does not lead
					 * in from that side is refused a few lines further down, and
					 * a refused entry with a vehicle ahead of it is the fatal
					 * "Disconnecting train" -- which is the very thing this
					 * recovery exists to avoid. It picked the tile's first track
					 * and handed the player exactly that crash; the whole point
					 * is to keep the piece on the rails, and a track it cannot
					 * reach is not keeping it on the rails. */
					usable &= DiagdirReachesTracks(enterdir);
					if (usable.Any()) {
						chosen_track = TrackBits{FindFirstTrack(usable)};
						LogAnomaly("krok ROZBITY: pokracuje se po koleji {:#x} na ({},{})", chosen_track.base(), TileX(gp.new_tile), TileY(gp.new_tile));
					}
				}
				assert(chosen_track.Count() == 1 && !chosen_track.Any({Track::Wormhole, Track::Depot}));
				Direction chosen_dir = VehicleEnterTileCoordinates(gp, enterdir, TrackBitsToTrack(chosen_track));

				/* Call the landscape function and tell it that the vehicle entered the tile */
				auto vets = VehicleEnterTile(v, gp.new_tile, gp.x, gp.y);
				if (vets.Test(VehicleEnterTileState::CannotEnter)) {
					goto invalid_rail;
				}

				if (!vets.Test(VehicleEnterTileState::EnteredWormhole)) {
					Track track = FindFirstTrack(chosen_track);
					Trackdir tdir = TrackDirectionToTrackdir(track, chosen_dir);
					if (v->IsMovingFront() && HasPbsSignalOnTrackdir(gp.new_tile, tdir)) {
						SetSignalStateByTrackdir(gp.new_tile, tdir, SignalState::Red);
						MarkTileDirtyByTile(gp.new_tile);
					}

					/* Clear any track reservation when the last vehicle leaves the tile */
					if (v->GetMovingNext() == nullptr) ClearPathReservation(v, v->tile, v->GetVehicleTrackdir());

					v->tile = gp.new_tile;

					if (GetTileRailType(gp.new_tile) != GetTileRailType(gp.old_tile)) {
						first->ConsistChanged(CCF_TRACK);
					}

					v->track = chosen_track;
					assert(v->track.Any());
				}

				/* We need to update signal status, but after the vehicle position hash
				 * has been updated by UpdateInclination() */
				update_signals_crossing = true;

				if (chosen_dir != v->GetMovingDirection()) {
					if (prev == nullptr && _settings_game.vehicle.train_acceleration_model == AccelerationModel::Original) {
						const AccelerationSlowdownParams *asp = &_accel_slowdown[static_cast<int>(v->GetAccelerationType())];
						DirDiff diff = DirDifference(v->direction, chosen_dir);
						v->cur_speed -= (diff == DirDiff::Right45 || diff == DirDiff::Left45 ? asp->small_turn : asp->large_turn) * v->cur_speed >> 8;
					}
					direction_changed = true;
					v->SetMovingDirection(chosen_dir);
				}

				if (v->IsMovingFront()) {
					first->wait_counter = 0;

					/* A signal facing the train on the tile it is entering is
					 * passed; otherwise one more tile since the last one. */
					Trackdir entered_td = v->GetVehicleTrackdir();
					if (IsTileType(gp.new_tile, TileType::Railway) && entered_td != Trackdir::Invalid && HasSignalOnTrackdir(gp.new_tile, entered_td)) {
						first->tiles_past_signal = 0;
					} else if (first->tiles_past_signal != UINT8_MAX) {
						first->tiles_past_signal++;
					}

					/* If we are approaching a crossing that is reserved, play the sound now. */
					TileIndex crossing = TrainApproachingCrossingTile(v); // We know we are the moving front, so we can check v.
					if (crossing != INVALID_TILE && HasCrossingReservation(crossing) && _settings_client.sound.ambient) SndPlayTileFx(SND_0E_LEVEL_CROSSING, crossing);

					/* Always try to extend the reservation when entering a tile. */
					CheckNextTrainTile(first);
				}

				if (vets.Test(VehicleEnterTileState::EnteredStation)) {
					/* The new position is the location where we want to stop */
					TrainEnterStation(first, GetStationIndex(gp.new_tile));
				}
			}
		} else {
			if (IsTileType(gp.new_tile, TileType::TunnelBridge) && VehicleEnterTile(v, gp.new_tile, gp.x, gp.y).Test(VehicleEnterTileState::EnteredWormhole)) {
				/* Perform look-ahead on tunnel exit. */
				if (v->IsMovingFront()) {
					/* The bore is counted whole at its mouth, the tiles the
					 * driver will go through without anything to read. A
					 * signalled one carries its signal at the mouth. */
					if (IsTunnelBridgeSignalled(gp.new_tile)) {
						first->tiles_past_signal = 0;
					} else {
						first->tiles_past_signal = static_cast<uint8_t>(std::min<uint>(first->tiles_past_signal + GetTunnelBridgeLength(gp.new_tile, GetOtherTunnelBridgeEnd(gp.new_tile)) + 1, UINT8_MAX));
					}
					TryReserveRailTrack(gp.new_tile, DiagDirToDiagTrack(GetTunnelBridgeDirection(gp.new_tile)));
					CheckNextTrainTile(first);
				}
				/* Prevent v->UpdateInclination() being called with wrong parameters.
				 * This could happen if the train was reversed inside the tunnel/bridge. */
				if (gp.old_tile == gp.new_tile) {
					gp.old_tile = GetOtherTunnelBridgeEnd(gp.old_tile);
				}
			} else {
				v->x_pos = gp.x;
				v->y_pos = gp.y;
				v->UpdatePosition();
				if (!v->vehstatus.Test(VehState::Hidden)) v->Vehicle::UpdateViewport(true);
				/* The signal on the mouth behind this train turns green as
				 * soon as it is far enough in for the next one to follow it.
				 * Nothing else would ask -- going in and coming out are the
				 * other two moments -- so it is asked once a tile as this one
				 * gets on. */
				if (v->IsMovingFront() && gp.new_tile != gp.old_tile) UpdateTunnelBridgeSignals(v->tile);
				continue;
			}
		}

		/* update image of train, as well as delta XY */
		v->UpdateDeltaXY();

		v->x_pos = gp.x;
		v->y_pos = gp.y;
		v->UpdatePosition();

		/* update the Z position of the vehicle */
		int old_z = v->UpdateInclination(gp.new_tile != gp.old_tile, false);

		if (prev == nullptr) {
			/* This is the first vehicle in the train */
			AffectSpeedByZChange(first, v->z_pos - old_z);
		}

		if (update_signals_crossing) {
			if (v->IsMovingFront()) {
				if (TrainMovedChangeSignals(gp.new_tile, enterdir)) {
					/* We are entering a block with PBS signals right now, but
					 * not through a PBS signal. This means we don't have a
					 * reservation right now. As a conventional signal will only
					 * ever be green if no other train is in the block, getting
					 * a path should always be possible. If the player built
					 * such a strange network that it is not possible, the train
					 * will be marked as stuck and the player has to deal with
					 * the problem. */
					if ((!HasReservedTracks(gp.new_tile, v->track) &&
							!TryReserveRailTrack(gp.new_tile, FindFirstTrack(v->track))) ||
							!TryPathReserve(first)) {
						MarkTrainAsStuck(first);
					}
				}
			}

			/* Signals can only change when the first
			 * (above) or the last vehicle moves. */
			if (v->GetMovingNext() == nullptr) {
				TrainMovedChangeSignals(gp.old_tile, ReverseDiagDir(enterdir));
				if (IsLevelCrossingTile(gp.old_tile)) UpdateLevelCrossing(gp.old_tile);
			}
		}

		/* Do not check on every tick to save some computing time. */
		if (v->IsMovingFront() && first->tick_counter % _settings_game.pf.path_backoff_interval == 0) CheckNextTrainTile(first);
	}

	if (direction_changed) first->tcache.cached_max_curve_speed = first->GetCurveSpeedLimit();

	return true;

invalid_rail:
	/* We've reached end of line?? */
	if (prev != nullptr) {
		/* Pulling a fresh coupling shut (CloseUpCoupledConsist()) asks to move vehicles of a train put together a moment
		 * ago: a follower that finds no track to the vehicle ahead there refuses the step -- the close-up stops and
		 * says so -- rather than ending the game. The cause of such a train is a fault of the coupling and is fixed
		 * there; this only keeps the player's game alive if another one is found. */
		if (_closing_up_coupled) {
			LogAnomaly("SPOJENI: dotazeni narazilo na konec koleje u clanku na ({},{}) kolej {:#x} smer {} - krok odmitnut",
					v->x_pos, v->y_pos, v->track.base(), to_underlying(v->direction));
			return false;
		}
		FatalError("Disconnecting train");
	}

reverse_train_direction:
	if (reverse) {
		first->wait_counter = 0;
		first->cur_speed = 0;
		first->subspeed = 0;
		if (_show_train_orientation) {
			IConsolePrint(CC_INFO, "  krok: {} na ({},{}), kolej {}, smer {}, couva {}",
					v->IsEngine() ? "masinka" : "vagon", TileX(v->tile), TileY(v->tile),
					v->track.base(), to_underlying(v->direction),
					first->vehicle_flags.Test(VehicleFlag::DrivingBackwards) ? "ano" : "ne");
		}
		ReverseTrainDirection(first, "konec koleje (pri jizde)");
	}

	return false;
}

static bool IsRailStationPlatformOccupied(TileIndex tile, const Train *ignore)
{
	TileIndexDiff delta = TileOffsByAxis(GetRailStationAxis(tile));
	const Train *ignore_first = ignore != nullptr ? ignore->First() : nullptr;

	auto is_other_train = [ignore_first](const Vehicle *u) {
		return u->type == VehicleType::Train && Train::From(u)->First() != ignore_first;
	};

	for (TileIndex t = tile; IsCompatibleTrainStationTile(t, tile); t -= delta) {
		if (HasVehicleOnTile(t, is_other_train)) return true;
	}
	for (TileIndex t = tile + delta; IsCompatibleTrainStationTile(t, tile); t += delta) {
		if (HasVehicleOnTile(t, is_other_train)) return true;
	}

	return false;
}

/**
 * Take a whole train off the line where it stands -- a sold train or a wreck nobody fetched, a foreign train gone after
 * its leave ran out (rail_sharing.cpp) -- and give back the ground it held: the road booked ahead of it, the track under
 * each of its vehicles, and a platform it stood on whole.
 *
 * ClearPathReservation() is not this: it is what a train driving on gives back behind its tail, and on a platform it
 * gives the platform back only as the train leaves its end. A sold train gone from the middle of a platform left the
 * whole platform booked for good, and the next train stood at the signal before it with nothing there (the player's
 * server, 26. 12.: "prodany vlak drži reservaci na nádraži wrenington"; rig: sold on a platform, gone, still booked
 * months later). So the ground is given back after the train is gone, each piece unless another train stands on it.
 * @param head the train's first vehicle; deleted here
 */
void TakeTrainOffTheLine(Train *head)
{
	assert(head->Previous() == nullptr);
	const Owner owner = head->owner;
	std::vector<std::pair<TileIndex, TrackBits>> held;
	for (const Train *u = head; u != nullptr; u = u->Next()) held.emplace_back(u->tile, u->track);
	if (head->IsFrontEngine()) FreeTrainTrackReservation(head);
	delete head;

	for (const auto &[tile, bits] : held) {
		if (!IsValidTile(tile) || bits == Track::Depot) continue;
		if (bits == Track::Wormhole) {
			if (!IsTileType(tile, TileType::TunnelBridge)) continue;
			const TileIndex end = GetOtherTunnelBridgeEnd(tile);
			if (TunnelBridgeIsFree(tile, end).Succeeded()) {
				SetTunnelBridgeReservation(tile, false);
				SetTunnelBridgeReservation(end, false);
				UpdateTunnelBridgeSignals(tile);
				MarkTileDirtyByTile(tile);
				MarkTileDirtyByTile(end);
			}
			continue;
		}
		if (bits.Count() != 1) continue;
		const Track track = TrackBitsToTrack(bits);
		const bool other_stands = HasVehicleOnTile(tile, [track](const Vehicle *o) {
			return o->type == VehicleType::Train && Train::From(o)->track.Test(track);
		});
		if (!other_stands && HasReservedTracks(tile, bits)) UnreserveRailTrack(tile, track);
		if (IsLevelCrossingTile(tile)) UpdateLevelCrossing(tile);
		if (IsRailStationTile(tile) && !IsRailStationPlatformOccupied(tile)) {
			const DiagDirection dir = AxisToDiagDir(GetRailStationAxis(tile));
			SetRailStationPlatformReservation(tile, dir, false);
			SetRailStationPlatformReservation(tile, ReverseDiagDir(dir), false);
		}
		if (_settings_client.gui.show_track_reservation) MarkTileDirtyByTile(tile);
		SetSignalsOnBothDir(tile, track, owner);
	}
	UpdateSignalsInBuffer();
}

/**
 * Deletes/Clears the last wagon of a crashed train. It takes the engine of the
 * train, then goes to the last wagon and deletes that. Each call to this function
 * will remove the last wagon of a crashed train. If this wagon was on a crossing,
 * or inside a tunnel/bridge, recalculate the signals as they might need updating
 * @param v the Vehicle of which last wagon is to be removed
 */
static void DeleteLastWagon(Train *v)
{
	Train *first = v->First();

	/* Go to the last wagon and delete the link pointing there
	 * new_last is then the one-before-last wagon, and v the last
	 * one which will physically be removed */
	Train *new_last = v;
	for (; v->Next() != nullptr; v = v->Next()) new_last = v;
	new_last->SetNext(nullptr);

	if (first != v) {
		/* Recalculate cached train properties */
		first->ConsistChanged(CCF_ARRANGE);
		/* Update the depot window in case a part of the consist is in a depot. */
		SetWindowDirty(WindowClass::VehicleDepot, first->tile);
		SetWindowDirty(WindowClass::VehicleDepot, v->tile);
	}

	/* 'v' shouldn't be accessed after it has been deleted */
	TrackBits trackbits = v->track;
	TileIndex tile = v->tile;
	Owner owner = v->owner;

	delete v;
	v = nullptr; // make sure nobody will try to read 'v' anymore

	if (trackbits == Track::Wormhole) {
		/* Vehicle is inside a wormhole, v->track contains no useful value then. */
		trackbits = DiagDirToDiagTrack(GetTunnelBridgeDirection(tile));
	} else if (trackbits == Track::Depot) {
		/* Nor inside a depot: "in a depot" is all that field says there, and
		 * asking it which single track that is brings the game down. A depot
		 * tile has exactly one, the one leading out of the door, so say so --
		 * the same answer the tunnel case above gives, for the same reason.
		 *
		 * Vanilla never had to: a wreck could not get into a depot, and the
		 * only way one can now is that something went and fetched it. The loop
		 * below already knew depots were possible here and stepped around them;
		 * this call is above it and did not. */
		trackbits = DiagDirToDiagTrack(GetRailDepotDirection(tile));
	}

	/* Diagnostic: TrackBitsToTrack() is shared by several call sites, so its own
	 * assert cannot say which one tripped. Assert here too, to name this one. */
	assert(trackbits.Count() == 1 && !trackbits.Any({Track::Wormhole, Track::Depot}));
	Track track = TrackBitsToTrack(trackbits);
	if (HasReservedTracks(tile, trackbits)) {
		UnreserveRailTrack(tile, track);

		/* If there are still crashed vehicles on the tile, give the track reservation to them */
		TrackBits remaining_trackbits{};
		for (const Vehicle *u : VehiclesOnTile(tile)) {
			if (u->type != VehicleType::Train || !u->vehstatus.Test(VehState::Crashed)) continue;
			TrackBits train_tbits = Train::From(u)->track;
			if (train_tbits == Track::Wormhole) {
				/* Vehicle is inside a wormhole, u->track contains no useful value then. */
				remaining_trackbits.Set(DiagDirToDiagTrack(GetTunnelBridgeDirection(u->tile)));
			} else if (train_tbits != Track::Depot) {
				remaining_trackbits.Set(train_tbits);
			}
		}

		/* It is important that these two are the first in the loop, as reservation cannot deal with every trackbit combination */
		assert(Track::Begin == Track::X && to_underlying(Track::Y) == to_underlying(Track::Begin) + 1);
		for (Track t : remaining_trackbits) TryReserveRailTrack(tile, t);
	}

	/* check if the wagon was on a road/rail-crossing */
	if (IsLevelCrossingTile(tile)) UpdateLevelCrossing(tile);

	if (IsRailStationTile(tile)) {
		bool occupied = IsRailStationPlatformOccupied(tile);
		DiagDirection dir = AxisToDiagDir(GetRailStationAxis(tile));
		SetRailStationPlatformReservation(tile, dir, occupied);
		SetRailStationPlatformReservation(tile, ReverseDiagDir(dir), occupied);
	}

	/* Update signals */
	if (IsTileType(tile, TileType::TunnelBridge) || IsRailDepotTile(tile)) {
		UpdateSignalsOnSegment(tile, DiagDirection::Invalid, owner);
	} else {
		SetSignalsOnBothDir(tile, track, owner);
	}
}

/**
 * Clear a wreck off the line at once, wagon by wagon from the back, the way a
 * wreck nobody fetches clears itself over time (HandleCrashedTrain()). For the
 * rig, which stages a player's save from before a crash.
 * @param t the wreck, head of its consist
 */
void ClearWreck(Train *t)
{
	assert(t->IsWrecked());
	bool more;
	do {
		more = t->Next() != nullptr;
		DeleteLastWagon(t);
	} while (more);
}

/**
 * Rotate all vehicles of a (crashed) train chain randomly to animate the crash.
 * @param v First crashed vehicle.
 */
static void ChangeTrainDirRandomly(Train *v)
{
	static const DirDiff delta[] = {
		DirDiff::Left45, DirDiff::Same, DirDiff::Same, DirDiff::Right45
	};

	do {
		/* We don't need to twist around vehicles if they're not visible */
		if (!v->vehstatus.Test(VehState::Hidden)) {
			v->direction = ChangeDir(v->direction, delta[GB(Random(), 0, 2)]);
			/* Refrain from updating the z position of the vehicle when on
			 * a bridge, because UpdateInclination() will put the vehicle under
			 * the bridge in that case */
			if (v->track != Track::Wormhole) {
				v->UpdatePosition();
				v->UpdateInclination(false, true);
			} else {
				v->UpdateViewport(false, true);
			}
		}
	} while ((v = v->Next()) != nullptr);
}

/**
 * Handle a crashed train.
 * @param v First train vehicle.
 * @return %Vehicle chain still exists.
 */
static bool HandleCrashedTrain(Train *v)
{
	int state = ++v->crash_anim_pos;

	if (state == 4 && !v->vehstatus.Test(VehState::Hidden)) {
		CreateEffectVehicleRel(v, 4, 4, 8, EV_EXPLOSION_LARGE);
	}

	uint32_t r;
	if (state <= 200 && Chance16R(1, 7, r)) {
		int index = (r * 10 >> 16);

		Vehicle *u = v;
		do {
			if (--index < 0) {
				r = Random();

				CreateEffectVehicleRel(u,
					GB(r,  8, 3) + 2,
					GB(r, 16, 3) + 2,
					GB(r,  0, 3) + 5,
					EV_EXPLOSION_SMALL);
				break;
			}
		} while ((u = u->Next()) != nullptr);
	}

	if (state <= 240 && !(v->tick_counter & 3)) ChangeTrainDirRandomly(v);

	if (state >= 4440 && !(v->tick_counter & 0x1F)) {
		/* Wagons vanishing one by one is what clears a wreck off the line when
		 * nothing else will. A wreck that is going to be fetched should arrive
		 * at the depot whole, though -- a player who set up a rescue engine
		 * should get the whole train towed away, not whatever is left of it by
		 * the time help arrives. So hold the counter here while the wait is
		 * still on, and let it run once the wait is given up. Same deadline as
		 * a breakdown, and given up in the same way. See
		 * FEATURE_DESIGN_COUPLING_TOW.md. */
		if (TrainAwaitsRescue(v)) {
			v->crash_anim_pos = state - 1;
			return true;
		}

		bool ret = v->Next() != nullptr;
		DeleteLastWagon(v);
		return ret;
	}

	return true;
}

/** Maximum speeds for train that is broken down or approaching line end */
static const uint16_t _breakdown_speeds[16] = {
	225, 210, 195, 180, 165, 150, 135, 120, 105, 90, 75, 60, 45, 30, 15, 15
};


/**
 * Train is approaching line end, slow down and possibly reverse
 *
 * @param moving_front moving front vehicle
 * @param signal not line end, just a red signal
 * @param reverse Set to false to not execute the vehicle reversing. This does not change any other logic.
 * @return true iff we did NOT have to reverse
 */
static bool TrainApproachingLineEnd(Train *moving_front, bool signal, bool reverse)
{
	/* Calc position within the current tile */
	uint x = moving_front->x_pos & 0xF;
	uint y = moving_front->y_pos & 0xF;

	Direction vdir = moving_front->GetMovingDirection();

	/* for diagonal directions, 'x' will be 0..15 -
	 * for other directions, it will be 1, 3, 5, ..., 15 */
	switch (vdir) {
		case Direction::N : x = ~x + ~y + 25; break;
		case Direction::NW: x = y;            [[fallthrough]];
		case Direction::NE: x = ~x + 16;      break;
		case Direction::E : x = ~x + y + 9;   break;
		case Direction::SE: x = y;            break;
		case Direction::S : x = x + y - 7;    break;
		case Direction::W : x = ~y + x + 9;   break;
		default: break;
	}

	Train *consist = moving_front->First();

	/* Do not reverse when approaching red signal. Make sure the vehicle's front
	 * does not cross the tile boundary when we do reverse, but as the vehicle's
	 * location is based on their center, use half a vehicle's length as offset.
	 * Multiply the half-length by two for straight directions to compensate that
	 * we only get odd x offsets there. */
	uint8_t rounding = moving_front->IsDrivingBackwards() ? 0 : 1;
	if (!signal && x + (moving_front->gcache.cached_veh_length + rounding) / 2 * (IsDiagonalDirection(vdir) ? 1 : 2) >= TILE_SIZE) {
		/* we are too near the tile end, reverse now */
		consist->cur_speed = 0;
		if (_show_train_orientation) {
			IConsolePrint(CC_INFO, "  celo: {} na ({},{}), kolej {}, smer {}, smer jizdy {}, couva {}",
					moving_front->IsEngine() ? "masinka" : "vagon", TileX(moving_front->tile), TileY(moving_front->tile),
					moving_front->track.base(), to_underlying(moving_front->direction), to_underlying(vdir),
					consist->vehicle_flags.Test(VehicleFlag::DrivingBackwards) ? "ano" : "ne");
		}
		if (reverse) ReverseTrainDirection(consist, "konec koleje (dojezd)");
		return false;
	}

	/* "Brake, fail to brake and crash": on the last tile before a red signal
	 * the game has always cut the train's speed down a table, whatever it was
	 * doing -- a brake nobody applied, which stops any train at any red. With
	 * the setting on it is left out for a red signal: the train comes up to
	 * it at what its own braking made of its speed, and what happens at the
	 * signal is RunsPastRedSignal()'s to say. A driven train has braked for
	 * the red long before this tile and arrives at a crawl either way. The end
	 * of the line keeps it: there is nothing past that to run into. */
	if (signal && IsSignalOverrunOn(moving_front) &&
			_settings_game.vehicle.train_acceleration_model == AccelerationModel::Realistic) {
		return true;
	}

	/* slow down */
	consist->vehstatus.Set(VehState::TrainSlowing);
	uint16_t break_speed = _breakdown_speeds[x & 0xF];
	if (break_speed < consist->cur_speed) consist->cur_speed = break_speed;

	return true;
}


/**
 * Determines whether train would like to leave the tile.
 * @param moving_front The moving front vehicle of the train.
 * @return true iff vehicle is NOT entering or inside a depot or tunnel/bridge.
 */
static bool TrainCanLeaveTile(const Train *moving_front)
{
	/* Exit if inside a tunnel/bridge or a depot */
	if (moving_front->track == Track::Wormhole || moving_front->track == Track::Depot) return false;

	TileIndex tile = moving_front->tile;

	/* entering a tunnel/bridge? */
	if (IsTileType(tile, TileType::TunnelBridge)) {
		DiagDirection dir = GetTunnelBridgeDirection(tile);
		if (DiagDirToDir(dir) == moving_front->GetMovingDirection()) return false;
	}

	/* entering a depot? */
	if (IsRailDepotTile(tile)) {
		DiagDirection dir = ReverseDiagDir(GetRailDepotDirection(tile));
		if (DiagDirToDir(dir) == moving_front->GetMovingDirection()) return false;
	}

	return true;
}


/**
 * Determines whether train is approaching a rail-road crossing
 *   (thus making it barred)
 * @param moving_front moving front of train
 * @return TileIndex of crossing the train is approaching, else INVALID_TILE
 * @pre v in non-crashed front engine
 */
static TileIndex TrainApproachingCrossingTile(const Train *moving_front)
{
	assert(moving_front->IsMovingFront());
	assert(!moving_front->First()->vehstatus.Test(VehState::Crashed));

	if (!TrainCanLeaveTile(moving_front)) return INVALID_TILE;

	DiagDirection dir = VehicleExitDir(moving_front->GetMovingDirection(), moving_front->track);
	TileIndex tile = moving_front->tile + TileOffsByDiagDir(dir);

	/* not a crossing || wrong axis || unusable rail (wrong type or owner) */
	if (!IsLevelCrossingTile(tile) || DiagDirToAxis(dir) == GetCrossingRoadAxis(tile) ||
			!CheckCompatibleRail(moving_front->First(), tile, true, moving_front->tile)) {
		return INVALID_TILE;
	}

	return tile;
}


/**
 * Checks for line end. Also, bars crossing at next tile if needed
 *
 * @param moving_front moving vehicle front we are checking
 * @param reverse Set to false to not execute the vehicle reversing. This does not change any other logic.
 * @return true iff we did NOT have to reverse
 */
static bool TrainCheckIfLineEnds(Train *moving_front, bool reverse)
{
	/* First, handle broken down train */

	Train *consist = moving_front->First();
	int t = consist->breakdown_ctr;
	if (t > 1) {
		consist->vehstatus.Set(VehState::TrainSlowing);

		uint16_t break_speed = _breakdown_speeds[GB(~t, 4, 4)];
		if (break_speed < consist->cur_speed) consist->cur_speed = break_speed;
	} else {
		consist->vehstatus.Reset(VehState::TrainSlowing);
	}

	if (!TrainCanLeaveTile(moving_front)) return true;

	/* Determine the non-diagonal direction in which we will exit this tile */
	DiagDirection dir = VehicleExitDir(moving_front->GetMovingDirection(), moving_front->track);
	/* Calculate next tile */
	TileIndex tile = moving_front->tile + TileOffsByDiagDir(dir);

	/* Determine the track status on the next tile */
	TrackStatus ts = GetTileTrackStatus(tile, TransportType::Rail, RoadTramType::Invalid, ReverseDiagDir(dir));
	TrackdirBits reachable_trackdirs = DiagdirReachesTrackdirs(dir);

	TrackdirBits trackdirbits = ts.trackdirs & reachable_trackdirs;
	TrackdirBits red_signals = ts.signals & reachable_trackdirs;

	/* We are sure the train is not entering a depot, it is detected above */

	/* mask unreachable track bits if we are forbidden to do 90deg turns */
	TrackBits bits = TrackdirBitsToTrackBits(trackdirbits);
	if (Rail90DegTurnDisallowed(GetTileRailType(moving_front->tile), GetTileRailType(tile), Forbid90DegFor(moving_front))) {
		bits.Reset(TrackCrossesTracks(FindFirstTrack(moving_front->track)));
	}

	/* no suitable trackbits at all || unusable rail (wrong type or owner) */
	if (bits.None() || !CheckCompatibleRail(consist, tile, true, moving_front->tile)) {
		return TrainApproachingLineEnd(moving_front, false, reverse);
	}

	/* approaching red signal; not one driven from its cab, which runs past at the speed it is driven (the player, 31. 10.:
	 * "the train is driven by the player, so the game does not drive it: it runs past" -- it was brought down to 15 km/h
	 * before every red); nor one going on sight up to wagons on its line, with a signal between (WagonsOnSight()) */
	if (trackdirbits.Any(red_signals) && !consist->cab_driven && WagonsOnSight(consist) == nullptr) return TrainApproachingLineEnd(moving_front, true, reverse);

	/* approaching a rail/road crossing? then make it red */
	if (IsLevelCrossingTile(tile)) MaybeBarCrossingWithSound(tile);

	return true;
}

/**
 * Per-tick handler of each front engine.
 * @param consist The front engine we are working with.
 * @param mode Set to \c True if we want the train to keep existing, \c False if we want to consider deleting it (it has been crashed).
 * @return \c true if we want the train to keep existing, \c False if we want to delete it (it has been crashed).
 */
static bool TrainLocoHandler(Train *consist, bool mode)
{
	/* The pump and the spark: their own code, none of the railway's rules. */
	if (IsConduitTrain(consist)) return ConduitLocoHandler(consist, mode);

	/* train has crashed? */
	if (consist->vehstatus.Test(VehState::Crashed)) {
		return mode ? true : HandleCrashedTrain(consist); // 'this' can be deleted here
	}

	/* Driven from its cab: past every red (the player, 31. 10.: "the train is driven by the player, so the game does
	 * not drive it: it runs past"); and stopped by the player on a platform of the station its order is for, it
	 * arrives there as a train the game stops would (TrainEnterStation()). */
	if (consist->cab_driven && !mode) {
		consist->force_proceed = TFP_SIGNAL;
		const Train *at = consist->GetMovingFront();
		if (consist->cur_speed == 0 && !consist->current_order.IsType(OT_LOADING) && IsRailStationTile(at->tile) &&
				consist->current_order.ShouldStopAtStation(consist, GetStationIndex(at->tile))) {
			TrainEnterStation(consist, GetStationIndex(at->tile));
		}
	}

	if (consist->force_proceed != TFP_NONE) {
		consist->flags.Reset(VehicleRailFlag::Stuck);
		SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
	}

	/* A wait before a station waypoint that the player ended by hand stays
	 * ended for as long as that waypoint order is the current one; the next
	 * order starts with a clean slate. See IsHoldingShortOfStationWaypoint(). */
	if (!consist->current_order.IsType(OT_GOTO_WAYPOINT)) consist->flags.Reset(VehicleRailFlag::HoldReleased);

	/* train is broken down? */
	if (consist->HandleBreakdown()) return true;

	/* A train on a couple order that has come to a stop against its
	 * partner couples with it now. This is the moment the two consists are
	 * physically touching but nothing is iterating over either of them, so
	 * it is safe to splice them (CheckTrainCollision deliberately only
	 * stops the train and defers to here -- see the matching comment
	 * there). Covers a train that drove here under a "go to couple" order
	 * as well as one already parked on "wait to couple" that a partner has
	 * since been pushed up against. See FEATURE_DESIGN_COUPLING_TOW.md. */
	/* Asked of a live errand, not of the claim: see IsOnALiveCouplingErrand().
	 * A claim that has been called off must not be able to pin a train, or the
	 * hold outlives the job and the train stands there disobeying its orders. */
	if (consist->cur_speed == 0 && IsOnALiveCouplingErrand(consist) &&
			GetTrainCouplePartner(consist) != nullptr) {
		/* Commands check ownership against the company that is "current" right
		 * now, which during a vehicle tick is simply whatever ran last -- not
		 * necessarily the owner of the train being ticked. Without restoring
		 * it, CmdCoupleTrains() fails its very first check and does nothing,
		 * silently, on every single tick. Autoreplace and order refits back it
		 * up in exactly the same way for exactly this reason (see
		 * CallVehicleTicks and ProcessOrders in vehicle.cpp). */
		AutoRestoreBackup cur_company(_current_company, consist->owner);

		/* Only claim the tick if the coupling really happened. Returning
		 * unconditionally would leave a train that cannot couple for some
		 * other reason frozen here for good, doing nothing else ever again. */
		CommandCost coupled = CmdCoupleTrains(DoCommandFlag::Execute, consist->index);
		if (coupled.Succeeded()) {
			consist->couple_refuse_tries = 0;
			return true;
		}

		/* Refused with the partner right against it: stay put. The collision
		 * check lets these two overlap rather than crash, and a train that
		 * went on driving after a refusal inched through its partner a step
		 * a tick -- a tow crept the length of a casualty this way and the
		 * game came down when it coupled at the far end. It stands here and
		 * asks again; the reason is on the console. */
		const Train *partner = GetTrainCouplePartner(consist);
		if (partner != nullptr && AreConsistsTouching(consist, partner)) {
			/* And it goes in the record, because from outside this looks like
			 * a train that has simply stopped: it is standing on its own
			 * orders, against a partner, with nothing in the game saying why.
			 * The record's own repeat limit keeps a refusal that lasts from
			 * filling the file; a coupling refused for one tick and made on
			 * the next writes one line and is worth that much. */
			StringID why = coupled.GetErrorMessage();
			LogAnomaly("Vlak {}: stoji u partnera {} na ({},{}) a spojeni se odmita - {}",
					consist->unitnumber, partner->unitnumber, TileX(consist->tile), TileY(consist->tile),
					why == INVALID_STRING_ID ? std::string("bez duvodu") : GetString(why));
			consist->cur_speed = 0;
			consist->subspeed = 0;

			/* And an engine sent for a case it turns out it cannot take gives
			 * up on it. Some refusals pass -- the ends are not lined up yet and
			 * the tow is still straightening the casualty -- so it is given a
			 * long spell to come right in. Others never will: a casualty that
			 * would make the joined train longer than the game allows is
			 * refused on the first tick and on every tick after it, and the
			 * engine stood against it asking for the rest of the game, saying
			 * nothing the player could see. Standing there it is also of no use
			 * to anybody else.
			 *
			 * Only a rescue engine gives up. An ordinary collector refused at a
			 * platform is the player's own arrangement and stays his to sort
			 * out. */
			if (consist->vehicle_flags.Test(VehicleFlag::RescueEngine) && IsOnRescueRun(consist) &&
					++consist->couple_refuse_tries > COUPLE_REFUSALS_BEFORE_GIVING_UP) {
				Train *casualty = Train::GetIfValid(consist->rescue_target);
				/* Said in full, because this is the one place where something
				 * of the player's is about to be thrown away and he is not
				 * standing over it watching. The reason the coupling was
				 * refused is the whole of the answer to "why did my train
				 * vanish", so it is written out in words and not left as a
				 * number to be looked up. */
				LogAnomaly("Vlak {}: odtah - spojeni s pripadem {} odmitnuto {}x za sebou, vzdavam to. Duvod: {}",
						consist->unitnumber, consist->rescue_target.base(), COUPLE_REFUSALS_BEFORE_GIVING_UP,
						why == INVALID_STRING_ID ? std::string("neznamy - spojeni se neodmitlo s duvodem") : GetString(why));

				/* A train the player sold is not going anywhere on its own and
				 * nobody else is coming for it either -- the next engine sent
				 * would be refused by the same rule. Left standing it is a
				 * train on the line that is not the player's any more and never
				 * will be moved, so it goes: the player has been paid, and the
				 * line is his again. It is handed to the ordinary expiry rather
				 * than deleted from here, so it disappears where every other
				 * casualty that nobody came for disappears (Train::Tick). */
				if (casualty != nullptr && casualty->IsSoldForScrap()) {
					casualty->rescue_deadline = TimerGameEconomy::date;
					LogAnomaly("Vlak {}: prodany vlak na ({},{}) zmizi - odtah ho nepripojil ze stejneho duvodu, ze ktereho ho nepripoji nikdo dalsi, a rozjet uz se neda. Zaplaceno nebude, protoze prodej se nikdy neuskutecnil",
							casualty->unitnumber, TileX(casualty->tile), TileY(casualty->tile));
				} else if (casualty != nullptr) {
					/* Anything else waits out its deadline with nobody sent: a
					 * breakdown mends itself then, a wreck clears itself away.
					 * Sent again, the next engine drove out, was refused by the
					 * same rule and came home -- two engines took turns at one
					 * breakdown for as long as it lasted. */
					casualty->flags.Set(VehicleRailFlag::RescueGivenUp);
				}

				consist->couple_refuse_tries = 0;
				EndRescueErrand(consist);
				consist->rescue_hold = RescueHold::CannotCouple;
				FreeTrainTrackReservation(consist);
				TurnTowAwayFrom(consist, partner);
				consist->ReserveTrackUnderConsist();
				SendTowHome(consist);
				InvalidateWindowData(WindowClass::VehicleView, consist->index);
				if (consist->cur_speed == 0) TryPathReserve(consist, true, false);
			}
			return true;
		}
	}

	/* Everything a rescue engine does while standing in a depot happens here,
	 * and here on purpose: a moment in the tick when nothing is walking along
	 * the consist, so taking one apart is safe. Doing it as the train came
	 * through the depot door would be doing it from inside the very loop that
	 * is stepping over its vehicles. Putting a casualty down is exactly that
	 * kind of surgery, which is why coupling waits for this moment too. */
	/* Wholly inside, not merely nosed in. IsInDepot() asks the head and the
	 * head only, so a tow that had just put its nose through the doors was
	 * already putting its case down -- splitting it off and, for a sold train,
	 * scrapping it -- while most of it still stood out on the line. Vehicles
	 * were deleted off track they were standing on, and what was left behind
	 * was a consist whose vehicles disagreed with the ground they were on; the
	 * player's game went down an assert deep in the tunnel code, asking for the
	 * far end of a bore that a vehicle only thought it was in.
	 *
	 * A depot swallows a train however long it is, so waiting costs nothing: a
	 * tick or two later the whole train is in and the job is done then. Every
	 * other piece of consist surgery in a shed asks the same question this way
	 * (see the decoupling above). */
	if (consist->vehicle_flags.Test(VehicleFlag::RescueEngine) && IsWholeTrainInsideDepot(consist) && consist->cur_speed == 0) {
		/* Only the tick that actually does something is claimed. An engine that
		 * has just been given a call-out is standing here with the job on it
		 * and nothing to hand over; claiming its tick would stop it ever
		 * reaching the code that lets a train out of a depot, and it would
		 * stand in the doorway with its call-out for good. */
		if (consist->rescue_target != VehicleID::Invalid()) {
			if (HandleRescueEngineInDepot(consist)) return true;
		} else {
			/* Home again after a job put down elsewhere: the go-home order has
			 * done its work and the engine is back on call. It was straightened
			 * out as it drove in (VehicleEnterDepot()), once; not here, every
			 * tick, which undid the player's reverse button -- see
			 * StraightenTowInDepot(). */
			TryDispatchRescueEngine(consist);

			/* Nothing to go to, so it does not go. Being on call is standing
			 * in a depot with the brake off waiting for something to happen,
			 * and a train standing in a depot with the brake off is otherwise
			 * a train about to leave: the code further down lets it out, and
			 * out it went, with no orders and nowhere to be. What used to keep
			 * it in was this block claiming the tick whatever happened, which
			 * had to stop because it also kept in the engine that had just
			 * been given a job. So the two are told apart here instead. */
			/* ... unless home is elsewhere and the order to get there is waiting
			 * for the depot-leaving code below, which this must not stand in
			 * front of. A job put down in the nearest depot used to be put down
			 * at home every time, so a tow standing in somebody else's shed with
			 * a way home in hand never came up. */
			if (consist->rescue_target == VehicleID::Invalid() && !consist->current_order.IsType(OT_GOTO_DEPOT)) return true;
		}
	}

	/* Work a depot order left behind: putting wagons down in the shed, or
	 * coupling to the stored rake this engine came for. Both are consist
	 * surgery, so both happen here, at the same safe moment the rescue errand
	 * uses -- nothing is walking along the consist. Placed before the stopped
	 * check on purpose: an order to stop in the depot and decouple there does
	 * both, in that order. */
	/* A station decouple happens on arrival, at this same safe moment: the
	 * train has come to a stand loading at the station its order names, and
	 * the wagons it is leaving are split off before any of the load that is
	 * theirs is waited for. They load on their own once put down -- that is
	 * established machinery -- so the engine sits through none of it; what
	 * the kept part itself is to load or unload here, it still does through
	 * the rest of its own stop, and a light engine has nothing and goes.
	 * Read off the real order, never the loading state, so a stop en route
	 * (non-stop off) can never trip it; and safe to ask every loading tick,
	 * because a train already at its kept length splits into nothing. */
	if (consist->cur_speed == 0 && consist->IsFrontEngine() && consist->current_order.IsType(OT_LOADING) &&
			consist->current_order.ShouldDecoupleOnDeparture()) {
		const Order *real_order = consist->GetOrder(consist->cur_real_order_index);
		bool order_names_here = real_order != nullptr && real_order->IsType(OT_GOTO_STATION) &&
				real_order->GetDestination().ToStationID() == consist->last_station_visited;
		if (order_names_here && TryDecoupleAtStation(consist, consist->current_order.GetDecoupleCount(),
						consist->current_order.ShouldDecoupleWholeTrain(),
						real_order->GetLoadType(), real_order->GetUnloadType(),
						real_order->GetTimetabledWait(), real_order->GetDecoupleCargoDest(),
						real_order->ShouldSellDecoupled())) {
			/* The order's timetabled stay was just handed to the rake -- the
			 * point of the stay is that the wagons stand out a spell, not
			 * that the engine sits coupled to them watching it pass. The
			 * engine leaves when its own cargo work here is done. */
			consist->current_order.SetWaitTimetabled(false);
			return true;
		}
		if (_show_train_orientation) {
			/* A decouple that silently does not happen leaves nothing in the log
			 * to say it was even considered; both refusals are named so the
			 * console can tell them apart. */
			std::string chain;
			for (const Train *u = consist; u != nullptr; u = u->Next()) {
				chain += fmt::format(" {}{}", u->index.base(), u->IsEngine() ? "M" : (u->IsRearDualheaded() ? "z" : (u->IsWagon() ? "v" : "?")));
			}
			SayOnChange(consist, order_names_here
					? fmt::format("Vlak {}: odpojeni na stanici neprovedeno - neni co odpojit (nebo deleni nejde); seznam:{}", consist->unitnumber, chain)
					: fmt::format("Vlak {}: brana odpojeni - stoji u nakladky s priznakem, ale skutecny rozkaz {} sem nemiri (naposledy stanice {})",
							consist->unitnumber, consist->cur_real_order_index, consist->last_station_visited));
		}
	}

	/* A rescue engine with the casualty already hanging off it and no depot to
	 * take it to is asked again, and goes on being asked until it takes.
	 *
	 * The order is given the moment the coupling happens, and at that moment it
	 * can perfectly well fail: the pathfinder is standing on a stretch of line
	 * from which, right then, no depot can be reached -- the road home is held
	 * by the traffic that piled up behind the breakdown, or the only way back is
	 * through a one-way signal it is no longer allowed to defy now that it is an
	 * ordinary train again. Asked once and refused, the engine would stand there
	 * for good: it has no orders of its own (a rescue engine cannot have any),
	 * so nothing else would ever move it, and the casualty, now coupled up, is
	 * no longer waiting for anybody, so no second engine would be sent either.
	 * The player watched exactly that: it drove out nicely, coupled up, and then
	 * simply stood there with the breakdown on the line behind it.
	 *
	 * Asked every 64th tick rather than every tick because a refusal costs a
	 * full pathfinder run, and the thing being waited for -- a road clearing --
	 * takes far longer than a tick anyway. */
	if (IsOnRescueRun(consist) && IsRescueTargetAttached(consist) &&
			!consist->current_order.IsType(OT_GOTO_DEPOT) && (consist->tick_counter & 0x3F) == 0) {
		bool took = SendTowToDepot(consist).Succeeded();

		/* And the window says so meanwhile, because from the outside an engine
		 * that has coupled up and cannot go anywhere looks exactly like one
		 * that is about to set off, and "it just stands there" is otherwise all
		 * the player can tell anyone about it. */
		consist->rescue_hold = took ? RescueHold::None : RescueHold::NoDepot;
		InvalidateWindowData(WindowClass::VehicleView, consist->index);

		if (_show_train_orientation) {
			SayOnChange(consist, took
					? fmt::format("Vlak {}: odtah - depo je uz v dosahu, jedeme", consist->unitnumber)
					: fmt::format("Vlak {}: odtah stoji s poruchou - zadne depo v dosahu, zkousim dal", consist->unitnumber));
		}
	}

	/* A rake that is not there any more is not something to go for. Letting
	 * the name of it stand is not harmlessly stale: vehicle numbers are handed
	 * out again once a vehicle is gone, so the name eventually belongs to some
	 * other vehicle entirely and this train goes on reading itself as being on
	 * an errand for that one. The rig caught it -- wagons sold while a
	 * collector was on its way to fetch them left it carrying their number for
	 * the rest of the game. */
	if (consist->couple_target != VehicleID::Invalid() && Train::GetIfValid(consist->couple_target) == nullptr) {
		if (_show_train_orientation) {
			IConsolePrint(CC_INFO, "Vlak {}: vagonky, pro ktere jel, uz neexistuji - cil zrusen", consist->unitnumber);
		}
		consist->couple_target = VehicleID::Invalid();
	}

	/* A rescue engine whose case is gone -- the wreck it was sent for gave up
	 * waiting and cleared itself off the line, or was sold -- has nothing to
	 * fetch any more. Left with the errand on it, it drove on to where the
	 * case had been; on the player's line that was a platform with wagons
	 * standing behind the wreck, and the engine, its name for the case rubbed
	 * out just above, took the first rake it found there and carried it off.
	 * So the errand ends the moment the case is gone, and the engine goes
	 * home. The road it booked to the case ran against the signals, and can
	 * only be given back the same way, which means while it still reads as
	 * fetching -- before the errand is rubbed out. It keeps its own ground and
	 * asks for a way home from where it is; whether that means turning round
	 * is the path search's to decide, as for any other train. In a shed the
	 * errand is settled by HandleRescueEngineInDepot() instead. */
	if (consist->rescue_target != VehicleID::Invalid() && Train::GetIfValid(consist->rescue_target) == nullptr && !consist->IsInDepot()) {
		LogAnomaly("Vlak {}: odtah - pripad {} zmizel cestou, koncim a jedu domu", consist->unitnumber, consist->rescue_target.base());
		FreeTrainTrackReservation(consist);
		consist->ReserveTrackUnderConsist();
		EndRescueErrand(consist);
		SendTowHome(consist);
		InvalidateWindowData(WindowClass::VehicleView, consist->index);
		/* It asks for the road home now, standing or rolling, by the ordinary rules: to the next signal, as any train
		 * does -- the whole road is booked only to fetch a case. Rolling, it asked nothing until the next path signal,
		 * and drove on over track nobody had booked, the road it had just given back (the player, 26. 12.: "jestli
		 * jede do depa a reservuje si jen kousek k dalšimu semaforu tak to je v pořádku"). A refusal stops it at the
		 * next signal, as any train. */
		TryPathReserve(consist, consist->cur_speed == 0, false);
	}

	/* What this train left in a shed is out of its own reach only while it is
	 * still standing in that shed working the order that put it down. Once it
	 * has driven out, those wagons are an ordinary stored rake and it may be
	 * sent back for them like anybody else. Dropped as soon as the wagons
	 * themselves are gone, too, for the same reason the couple target is:
	 * vehicle numbers get handed out again. */
	if (consist->depot_dropped_rake != VehicleID::Invalid() &&
			(consist->track != Track::Depot || Train::GetIfValid(consist->depot_dropped_rake) == nullptr)) {
		consist->depot_dropped_rake = VehicleID::Invalid();
	}

	/* A train that stood because it could not buy is no longer standing for
	 * that once it has what it came for, or its order no longer buys: the
	 * player switched the buying off, or the order is done. Its window then
	 * says what it is doing now. The buying itself clears it when the shed
	 * has room again (BuyWagonsIntoDepot()); the decoupling hold clears where
	 * the split is made. */
	if ((consist->depot_hold == DepotHold::BuyFull || consist->depot_hold == DepotHold::BuyNeverFull) &&
			(consist->couple_target != VehicleID::Invalid() || !consist->current_order.IsType(OT_GOTO_DEPOT) ||
			!consist->current_order.ShouldGoToCouple() || !consist->current_order.ShouldBuyWagons())) {
		SetDepotHold(consist, DepotHold::None);
	}
	if (consist->depot_hold == DepotHold::DecoupleFull && consist->depot_decouple_pending == 0) {
		SetDepotHold(consist, DepotHold::None);
	}

	if (consist->cur_speed == 0 && consist->IsFrontEngine() && IsWholeTrainInsideDepot(consist)) {
		if (consist->depot_decouple_pending != 0) {
			/* Held as wagons-to-keep plus one, because zero wagons is a real
			 * answer now and zero is also how this field says "nothing to do". */
			bool whole = consist->depot_decouple_pending == Train::DEPOT_DECOUPLE_WHOLE;
			uint8_t keep = whole ? 0 : consist->depot_decouple_pending - 1;
			bool sell = consist->depot_decouple_sell;
			/* A shed takes only so many (DEPOT_WAGON_LIMIT). Wagons that are
			 * sold as they come off are not stored and are not asked about. One
			 * that would overfill it keeps its wagons, stands in the shed with
			 * the split still owed, and puts them down once there is room --
			 * when something has taken wagons out, or the player has sold some.
			 * Asked again every so often rather than every tick: counting the
			 * shed walks every train in the game. */
			if (!sell) {
				if (consist->depot_hold == DepotHold::DecoupleFull && (TimerGameTick::counter + consist->index.base()) % 32 != 0) return true;
				uint adding = DepotDecoupleStoredUnits(consist, keep, whole);
				if (adding != 0) {
					uint stored = StoredWagonsInDepot(consist->tile);
					if (stored + adding > DEPOT_WAGON_LIMIT) {
						SetDepotHold(consist, DepotHold::DecoupleFull, stored);
						return true;
					}
				}
			}
			if (consist->depot_hold == DepotHold::DecoupleFull) SetDepotHold(consist, DepotHold::None);
			consist->depot_decouple_pending = 0;
			consist->depot_decouple_sell = false;
			TryDecoupleAtDepot(consist, keep, whole, sell);
			return true;
		}
		/* Speak for a rake right here if nobody has yet. Choosing one is
		 * otherwise done further down, on the way to fetch it -- and that is
		 * past the point where a stopped train turns back (a few lines
		 * below), so an engine that is already standing in the very shed its
		 * order names, with the brake on, never got as far as choosing.
		 * Which is the ordinary way to arrive: a depot order that says
		 * "stop" leaves the train standing exactly like that. It sat there
		 * with the wagons beside it and did nothing, and forcing it in by
		 * hand did not help, because being driven in was never what was
		 * missing -- having chosen was.
		 *
		 * Nothing is driven anywhere by this: the two are already in the
		 * same shed, and coupling in a shed is assembling a train standing
		 * still, which is exactly what the depot window lets the player do
		 * by hand while the brake is on. */
		if (consist->couple_target == VehicleID::Invalid() && consist->current_order.IsType(OT_GOTO_DEPOT) &&
				consist->current_order.ShouldGoToCouple() &&
				consist->current_order.GetDestination().ToDepotID() == GetDepotIndex(consist->tile)) {
			FindOrClaimCoupleTarget(consist, consist->current_order);
		}

		if (consist->couple_target != VehicleID::Invalid()) {
			Train *rake = Train::GetIfValid(consist->couple_target);
			if (rake != nullptr && rake->IsFreeWagon() && rake->track == Track::Depot && rake->tile == consist->tile) {
				TryCoupleAtDepot(consist, rake);
				return true;
			}
		}
	}

	if (consist->flags.Test(VehicleRailFlag::Reversing) && consist->cur_speed == 0) {
		ReverseTrainDirection(consist, "priznak otoceni (reversni chod, nebo otoceni za jizdy)");
	}

	/* exit if train is stopped */
	if (consist->vehstatus.Test(VehState::Stopped) && consist->cur_speed == 0) return true;

	/* A collector standing short of a station waypoint is already on its
	 * collecting errand -- the waypoint only names the group of platforms the
	 * couple order behind it is for, placed where the road into them forks.
	 * Driving in is not possible yet and must not be: the tracks past the
	 * waypoint end in the platforms the wagons are still loading on, so
	 * there is nowhere to stand and nothing to choose. So it is held right
	 * here, and the search runs through the waypoint to the couple order:
	 * the moment a rake at that station is ready, it is claimed -- which of
	 * the platforms finished first is decided by that, not by anybody in
	 * advance -- and the waypoint order is concluded on the spot so the
	 * ordinary collecting run takes over, with all its rights of pulling up
	 * against the claimed wagons. The route in passes the waypoint's tiles
	 * either way; that is where the player put it.
	 *
	 * An ordinary waypoint is deliberately none of this: it stays a place to
	 * drive to, so the player controls where the waiting happens by which
	 * kind they build. See #WPF_STATION_SEARCH. */
	/* Asked through IsHoldingShortOfStationWaypoint(), which is what every
	 * path request asks too, so the hold and the refusal of a path agree --
	 * and both give way to the player's hand at once. */
	if (consist->current_order.IsType(OT_GOTO_WAYPOINT) && consist->IsFrontEngine() && consist->cur_speed == 0 &&
			IsHoldingShortOfStationWaypoint(consist)) {
		const Order *couple_order = CoupleOrderBehindStationWaypoints(consist);
		if (couple_order != nullptr) {
			/* It came to a stand because no path was given to it (see
			 * TryPathReserve()), which marks a train stuck. It is not stuck,
			 * it is waiting; the mark would show "cannot find a route" in its
			 * window and, given time, turn it round. */
			if (consist->flags.Test(VehicleRailFlag::Stuck)) {
				consist->flags.Reset(VehicleRailFlag::Stuck);
				consist->wait_counter = 0;
				SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
			}
			const Waypoint *through = Waypoint::GetIfValid(consist->current_order.GetDestination().ToStationID());
			bool saw_full_rake = false;
			if (FindOrClaimCoupleTarget(consist, *couple_order, through, &saw_full_rake) == nullptr) {
				/* A founding order with nothing to couple to does not wait: it
				 * goes and founds. But not by concluding the waypoint here --
				 * that made the couple order current with the train still
				 * standing at the plain waypoint before, and its search, no
				 * longer scoped by anything, took the first rake at the
				 * station: one on the loading platforms behind the other
				 * station waypoint, where the feeder then started building.
				 * The station waypoint names the platforms the rake is to be
				 * founded on, and the road into them runs through it and
				 * nowhere else. So the train drives to it as a plain via
				 * (the hold is lifted by the flag, see
				 * IsHoldingShortOfStationWaypoint()), and the couple order
				 * comes up when the waypoint is passed, searched through the
				 * waypoint again (see the hold below); the decouple order then
				 * drives in from there, and from there only its platforms are
				 * to be reached. */
				StationID found_dest = couple_order->GetDestination().ToStationID();
				/* A finished rake behind the waypoint does not hold this train
				 * back while there is an empty platform behind that same
				 * waypoint to found the next one on -- one waypoint can be
				 * built across two platforms, and then both are its. */

				bool may_found = !saw_full_rake || EmptyPlatformToFoundOn(consist, found_dest, through);
				if (couple_order->ShouldFoundRake() && may_found && FeederWagonsFitAt(consist, found_dest, through)) {
					if (_show_train_orientation) {
						IConsolePrint(CC_INFO, "Vlak {}: zaklada radu - za smerovanim zadna rada, jede se na smerovani a zalozit za nim", consist->unitnumber);
					}
					consist->flags.Set(VehicleRailFlag::FoundingViaWaypoint);
					/* Standing here it holds nothing, and it stands in a path
					 * signal block: it may not roll a single tile without a
					 * booked road, the way vanilla never lets it (a train that
					 * turned on a stub is stuck until it has one). Lifting the
					 * hold with the stuck mark rubbed off let it drive, unbooked,
					 * straight into a junction another train had booked. So
					 * either it has its road now, or it is stuck and asks again.
					 *
					 * Except from inside a shed, where asking for a road is the
					 * one thing that keeps the train in: the request books the
					 * depot tile, and the shed refuses to let anybody out of a
					 * booked depot (CheckTrainStayInDepot()). A founding run
					 * whose order sits behind a station waypoint stood in its
					 * shed for good that way -- it fetched its wagons, said it
					 * was going, and never moved again. The flag alone lifts
					 * the hold; the shed then lets it out the ordinary way. */
					if (!IsWholeTrainInsideDepot(consist)) TryPathReserve(consist, true, false);
					return true;
				}
				/* A founding run says its own reason (the rake is full, or its
				 * wagons would not fit); the generic count below would then
				 * take turns with it, and two "said once" lines that alternate
				 * are said every tick -- seventy thousand of them in one run. */
				if (couple_order->ShouldFoundRake()) {
					FoundingCoupleOrderHold(consist, *couple_order, through, saw_full_rake);
				} else if (_show_train_orientation) {
					/* Not just "nothing" -- how many rakes stand waiting at the
					 * station at all, and how many of them the waypoint's own
					 * rails reach. A collector waiting for ever with full rakes
					 * in plain sight is one of two different failures, and from
					 * the outside they look identical. */
					uint waiting = 0, in_reach = 0;
					std::set<TileIndex> behind;
					StationID dest = couple_order->GetDestination().ToStationID();
					if (through != nullptr) CollectPlatformTilesBehindWaypoint(consist, through, dest, behind);
					for (const Train *rake : Train::Iterate()) {
						if (rake == consist || rake->owner != consist->owner) continue;
						if (!rake->IsFreeWagon() && !rake->IsFrontEngine()) continue;
						if (!IsWaitingToBeCoupled(rake) || rake->last_station_visited != dest) continue;
						waiting++;
						for (const Train *u = rake; u != nullptr; u = u->Next()) {
							if (behind.count(u->tile) != 0) {
								in_reach++;
								break;
							}
						}
					}
					SayOnChange(consist, fmt::format("Vlak {}: ceka pred nadraznim smerovanim na ({},{}) - na stanici ceka rad: {}, za timhle smerovanim z nich: {}",
							consist->unitnumber, TileX(consist->tile), TileY(consist->tile), waiting, in_reach));
				}
				/* It holds no track while it waits -- same reasoning, and the
				 * same depot guard, as the collecting hold below. */
				if ((consist->tick_counter & 0x1F) == 0 && !IsWholeTrainInsideDepot(consist)) {
					FreeTrainTrackReservation(consist);
					consist->ReserveTrackUnderConsist();
				}
				return true;
			}

			/* It has its rake, so the waypoint has done all a station waypoint
			 * does. Concluded here, standing short of it, never by arriving:
			 * arriving is the thing that cannot happen. One order per tick;
			 * a second station waypoint in the chain concludes on the next. */
			/* The waypoint is concluded here, standing short of it; the horn
			 * it asks for is kept for the moment the train passes its tile
			 * (see TrainController()). */
			if (consist->current_order.ShouldHonk()) consist->honk_waypoint = consist->current_order.GetDestination().ToStationID();
			consist->DeleteUnreachedImplicitOrders();
			UpdateVehicleTimetable(consist, true);
			consist->IncrementImplicitOrderIndex();
			ProcessOrders(consist);

			/* And whatever path was standing goes with it. It was booked for
			 * the waypoint leg, while the train was still rolling toward its
			 * waiting spot -- and past a waypoint whose tiles guard the
			 * platforms, the nearest safe end for such a path is whichever
			 * platform lay easiest, claimed rake or no. A train leaving a wait
			 * follows a standing reservation without asking again, so the
			 * leftover took the collector onto the wrong platform and parked
			 * it against somebody else's wagons for good. The collecting run
			 * books its own road to the rake it now has. */
			if (!IsWholeTrainInsideDepot(consist)) {
				FreeTrainTrackReservation(consist);
				consist->ReserveTrackUnderConsist();
				/* And the road to the rake is booked before a wheel turns, or
				 * the train is stuck until it can be: it stands in a path
				 * signal block with nothing booked, and a train let go from
				 * such a stand drives unbooked as far as the next signal --
				 * through whatever junction lies on the way and whoever holds
				 * it (the founding release found that out, see below). */
				TryPathReserve(consist, true, false);
			}
			if (_show_train_orientation) {
				IConsolePrint(CC_INFO, "Vlak {}: vagonky pripraveny - nadrazni smerovani ma splneno, jede se pro ne", consist->unitnumber);
			}
			return true;
		}
	}

	/* A train told to go and collect wagons does not set off until it has a
	 * rake to collect, and once it has one, that rake is nobody else's. Asked
	 * only of a train standing still, so an engine already on its way is never
	 * halted in the middle of the line by this; and the answer is remembered on
	 * the rake, so asking again on the next tick returns the same one. See
	 * FindOrClaimCoupleTarget().
	 *
	 * And asked only while the couple order itself is current. The flag leaks
	 * into the loading state of an ordinary stop en route -- non-stop off --
	 * and a hold read off that state asks for a rake at whatever station the
	 * train happens to be standing in, finds none, and parks it there for
	 * good before the stop can even finish. */
	if ((consist->current_order.IsType(OT_GOTO_STATION) || consist->current_order.IsType(OT_GOTO_DEPOT)) &&
			consist->current_order.ShouldGoToCouple() &&
			(consist->cur_speed == 0 || consist->flags.Test(VehicleRailFlag::FoundingViaWaypoint))) {
		/* The via drive to the station waypoint is over; the couple order is
		 * current -- the train still rolling over the waypoint, which is why
		 * the founding flag lets it in here in motion: the answer must be
		 * given before the next road is asked for, or that road is planned
		 * for a couple order with nothing to couple to. Searched through
		 * that waypoint, as the hold before it searched: the platforms
		 * behind it are the order's, the rest of the station is not (a
		 * founding run that came this way took a rake on the loading
		 * platforms behind the other waypoint otherwise). */
		consist->flags.Reset(VehicleRailFlag::FoundingViaWaypoint);
		const Waypoint *through = consist->current_order.IsType(OT_GOTO_STATION) ? StationWaypointBeforeCurrentOrder(consist) : nullptr;
		bool saw_full_rake = false;
		if (FindOrClaimCoupleTarget(consist, consist->current_order, through, &saw_full_rake) == nullptr) {
			/* A founding order founds instead of waiting; see FoundingCoupleOrderHold(). */
			if (consist->current_order.ShouldFoundRake() && FoundingCoupleOrderHold(consist, consist->current_order, through, saw_full_rake)) return true;
			/* And it holds no track while it waits. Reserving first and choosing
			 * afterwards was the whole trouble: the path was held against every
			 * other train for as long as the wait lasted, and when the choice was
			 * finally made the train went to what it had reserved rather than to
			 * what it had chosen. Nothing is reserved until there is something to
			 * reserve it for. Not every tick -- there is nothing to release most of
			 * the time. */
			/* Not for a train standing in a depot. It holds no reservation there
			 * to let go of -- and reservations carry no owner, so the walk that
			 * frees "its" path starts at the shed door and eats whatever exit
			 * reservation a stablemate has just made through it. Three collectors
			 * sharing a depot with a fourth that had no rake yet crashed exactly
			 * this way: the empty one kept wiping the mouth clean behind each one
			 * that reserved it, and two of them met on the doorstep. */
			/* Said seldom, and said once. A train with nothing to fetch waits
			 * for as long as that stays true, which is often the rest of the
			 * game; at the rate the track was being let go, that filled the
			 * console with the same line over and over and buried everything
			 * worth reading between the repeats. And the repeated line said
			 * only that there was a reason, never what it was -- while "the
			 * rake is not in that shed" is exactly the thing a player cannot
			 * check from outside, because an empty shed and a shed holding
			 * the wrong wagons look identical from the track. So: one line,
			 * rarely, carrying the whole reason. */
			if (_show_train_orientation) {
				std::string say;
				const Depot *depot = consist->current_order.IsType(OT_GOTO_DEPOT) ?
						Depot::GetIfValid(consist->current_order.GetDestination().ToDepotID()) : nullptr;
				if (consist->current_order.IsType(OT_GOTO_DEPOT) && depot == nullptr) {
					say = fmt::format("Vlak {}: ceka na ({},{}) - rozkaz jet se spojit ukazuje na depo, ktere neexistuje",
							consist->unitnumber, TileX(consist->tile), TileY(consist->tile));
				} else if (depot != nullptr) {
					std::string what;
					for (const Train *rake : Train::Iterate()) {
						if (rake == consist || rake->owner != consist->owner) continue;
						if (rake->track != Track::Depot || rake->tile != depot->xy) continue;
						if (!rake->IsFreeWagon()) continue;
						uint units = 0;
						for (const Train *u = rake; u != nullptr; u = u->GetNextUnit()) units++;
						if (!what.empty()) what += ", ";
						what += fmt::format("rada o {} vozech{}", units,
								rake->couple_claim == VehicleID::Invalid() ? "" :
								(rake->couple_claim == consist->index ? " (moje)" : " (uz zabrana jinym vlakem)"));
					}
					uint wanted = consist->current_order.GetCoupleCount();
					if (what.empty()) {
						say = fmt::format("Vlak {}: ceka na ({},{}) - v depu ({},{}) nejsou zadne odlozene vagonky",
								consist->unitnumber, TileX(consist->tile), TileY(consist->tile),
								TileX(depot->xy), TileY(depot->xy));
					} else {
						/* A number on a depot order is how many to take out of the
						 * store, not which ready-made rake to pick -- so the reason
						 * for waiting has to be put the same way, or it reads as a
						 * refusal to take five when four were asked for. */
						say = fmt::format("Vlak {}: ceka na ({},{}) - v depu ({},{}) je {}; rozkaz chce {}",
								consist->unitnumber, TileX(consist->tile), TileY(consist->tile),
								TileX(depot->xy), TileY(depot->xy), what,
								wanted == 0 ? std::string("cokoli") : fmt::format("sebrat {} vozu", wanted));
					}
				} else {
					say = fmt::format("Vlak {}: ceka na ({},{}) - na stanici nejsou zadne vagonky, pro ktere by mohl jet",
							consist->unitnumber, TileX(consist->tile), TileY(consist->tile));
				}

				/* Only when it is news. A train with nothing to fetch waits
				 * for as long as that stays true, which is regularly the rest
				 * of the game -- printed on a timer, the same sentence buries
				 * everything else in the log. Printed on change, it says the
				 * reason once, and says it again the moment the reason is a
				 * different one. (Only the console is written here, never any
				 * game state, so remembering this outside the savegame is
				 * safe -- reload and the reason simply gets said once more.) */
				static std::map<VehicleID, std::string> last_said;
				std::string &prev = last_said[consist->index];
				if (prev != say) {
					prev = say;
					IConsolePrint(CC_WARNING, "{}", say);
				}
			}

			if ((consist->tick_counter & 0x1F) == 0 && !IsWholeTrainInsideDepot(consist)) {
				FreeTrainTrackReservation(consist);
				consist->ReserveTrackUnderConsist();
			}
			return true;
		}

		/* It has a rake to go for -- but the wait above threw its path away,
		 * so it is standing in the middle of the line with nothing reserved
		 * ahead. Setting off like that is driving blind: the rake appeared
		 * the moment its dropper put it down, the dropper is still pulling
		 * clear on a path of its own, and a collector that just goes meets it
		 * head on -- while its window honestly says it cannot reach the
		 * station yet. So it leaves the wait the way a train leaves anywhere
		 * else: with a reservation, or not at all. A train in a depot is not
		 * this rule's business -- the depot-exit code holds it back with its
		 * own path check. An already-standing safe reservation releases it at
		 * once; a fresh search is only run every few ticks, because the times
		 * it fails are exactly the times the way ahead is busy. */
		if (!IsWholeTrainInsideDepot(consist)) {
			PBSTileInfo res = FollowTrainReservation(consist);
			/* The walk cannot tell this train's reservation from the rake's
			 * own, which lies flush against its end, and glides on across the
			 * seam to the rake's far end -- no place to wait, so the answer
			 * came back "not safe" for a path that in fact ends right in front
			 * of what it was booked for, and the train stood on it for good.
			 * Ending on the rake is ending in front of it. */
			if (!res.okay && !IsCoupleTargetOnTile(consist, res.tile)) {
				if ((consist->tick_counter & 0x7) != 0) return true;
				if (!TryPathReserve(consist)) return true;
			}
		}
	}

	/* A train just put down stands until the one that put it down has pulled
	 * clear; see the note where the claim is written, in TryDecoupleAtStation().
	 * Measured, not timed: gone or a couple of tiles away ends the wait. Only
	 * for a dropped train -- a waiting train's claim means a collector is
	 * coming for it and is none of this rule's business. */
	if (consist->IsFrontEngine() && consist->couple_claim != VehicleID::Invalid() && !IsWaitingToBeCoupled(consist)) {
		const Train *dropper = Train::GetIfValid(consist->couple_claim);
		if (dropper == nullptr || dropper->First() == consist ||
				DistanceManhattan(dropper->First()->tile, consist->tile) > 2) {
			consist->couple_claim = VehicleID::Invalid();
		} else if (consist->cur_speed == 0) {
			return true;
		}
	}

	/* And the same for the train at the other end of that arrangement: one
	 * waiting to be fetched plans nothing at all. It is not going anywhere
	 * under its own steam -- whoever comes for it brings the orders -- so it
	 * has no business looking for a way out, and every reason not to: a train
	 * that is never going to move must not be holding track that other trains
	 * are queueing for. Demolishing a piece of line was enough to set every
	 * waiting engine in the station looking for a new way round and reserving
	 * one. It keeps hold of the ground it is standing on and nothing else.
	 *
	 * Not while it is still loading: the order says wait to be fetched, but
	 * the cargo going aboard is the train's own business and finishes on its
	 * own. */
	if (consist->cur_speed == 0 && !consist->current_order.IsType(OT_LOADING) && IsWaitingToBeCoupled(consist)) {
		/* Same depot guard as the collector's hold above: a train wholly in a
		 * depot holds no path of its own, and the ownerless free would eat a
		 * stablemate's exit reservation through the shared door. */
		if ((consist->tick_counter & 0x1F) == 0 && !IsWholeTrainInsideDepot(consist)) {
			FreeTrainTrackReservation(consist);
			consist->ReserveTrackUnderConsist();
		}
		return true;
	}

	bool valid_order = !consist->current_order.IsType(OT_NOTHING) && consist->current_order.GetType() != OT_CONDITIONAL;
	bool order_advanced = ProcessOrders(consist);

	bool turn_on_advance = order_advanced && CheckReverseTrain(consist);
	/* The permission an automatic departure gave (see Vehicle::LeaveStation())
	 * is for this one question; asked, it is spent, whichever way it went. */
	if (order_advanced) consist->flags.Reset(VehicleRailFlag::AutomaticDeparture);

	if (turn_on_advance) {
		consist->wait_counter = 0;
		consist->cur_speed = 0;
		consist->subspeed = 0;
		consist->flags.Reset(VehicleRailFlag::LeavingStation);
		ReverseTrainDirection(consist, "posun prikazu (otazka otaceni)");
		return true;
	} else if (consist->flags.Test(VehicleRailFlag::LeavingStation)) {
		/* Try to reserve a path when leaving the station as we
		 * might not be marked as wanting a reservation, e.g.
		 * when an overlength train gets turned around in a station. */
		const Train *moving_front = consist->GetMovingFront();
		DiagDirection dir = VehicleExitDir(moving_front->GetMovingDirection(), moving_front->track);
		if (IsRailDepotTile(moving_front->tile) || IsTileType(moving_front->tile, TileType::TunnelBridge)) dir = DiagDirection::Invalid;

		if (UpdateSignalsOnSegment(moving_front->tile, dir, consist->owner) == SigSegState::Path || _settings_game.pf.reserve_paths) {
			TryPathReserve(consist, true, true);
		}
		consist->flags.Reset(VehicleRailFlag::LeavingStation);
	}

	consist->HandleLoading(mode);

	if (consist->current_order.IsType(OT_LOADING)) return true;

	if (CheckTrainStayInDepot(consist)) return true;

	if (!mode) consist->ShowVisualEffect();

	/* We had no order but have an order now, do look ahead. */
	if (!valid_order && !consist->current_order.IsType(OT_NOTHING)) {
		CheckNextTrainTile(consist);
	}

	/* Handle stuck trains. */
	if (!mode && consist->flags.Test(VehicleRailFlag::Stuck)) {
		++consist->wait_counter;

		/* Should we try reversing this tick if still stuck? */
		bool turn_around = consist->wait_counter % (_settings_game.pf.wait_for_pbs_path * Ticks::DAY_TICKS) == 0 && _settings_game.pf.reverse_at_signals;

		if (!turn_around && consist->wait_counter % _settings_game.pf.path_backoff_interval != 0 && consist->force_proceed == TFP_NONE) return true;
		if (_show_train_orientation && (consist->wait_counter % (16 * _settings_game.pf.path_backoff_interval)) == 0) {
			IConsolePrint(CC_INFO, "Vlak {}: zasekly, znovu zada o cestu z ({},{})", consist->unitnumber, TileX(consist->tile), TileY(consist->tile));
		}
		if (!TryPathReserve(consist)) {
			/* Still stuck. */
			/* Turning round to try the other way is no use when the other
			 * way is blocked by the wagons this train has just left there. */
			if (turn_around && !WouldReverseIntoFreeWagons(consist)) ReverseTrainDirection(consist, "zaseknuty vlak");

			if (consist->flags.Test(VehicleRailFlag::Stuck) && consist->wait_counter > 2 * _settings_game.pf.wait_for_pbs_path * Ticks::DAY_TICKS) {
				/* A train that has been asking this long is the shape the old
				 * crashes now take: nothing falls over, it simply never goes
				 * anywhere again, and nobody finds out. Written whoever it
				 * belongs to and whatever the news setting says -- the record
				 * is ours, the news is the player's. */
				LogAnomaly("Vlak {}: zasekly uz dlouho na ({},{}) - rozkaz {}, cil ({},{}), couva {}",
						consist->unitnumber, TileX(consist->tile), TileY(consist->tile),
						to_underlying(consist->current_order.GetType()),
						TileX(consist->dest_tile), TileY(consist->dest_tile),
						consist->vehicle_flags.Test(VehicleFlag::DrivingBackwards) ? "ano" : "ne");

				/* Show message to player. */
				if (_settings_client.gui.lost_vehicle_warn && consist->owner == _local_company) {
					AddVehicleAdviceNewsItem(AdviceType::TrainStuck, GetEncodedString(STR_NEWS_TRAIN_IS_STUCK, consist->index), consist->index);
				}
				consist->wait_counter = 0;
			}
			/* Exit if force proceed not pressed, else reset stuck flag anyway. */
			if (consist->force_proceed == TFP_NONE) return true;
			consist->flags.Reset(VehicleRailFlag::Stuck);
			consist->wait_counter = 0;
			SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
		}
	}

	if (consist->current_order.IsType(OT_LEAVESTATION)) {
		consist->current_order.Free();
		SetWindowWidgetDirty(WindowClass::VehicleView, consist->index, WID_VV_START_STOP);
		return true;
	}

	int j = consist->UpdateSpeed();

	/* Held against the back of the train in front of it in the same bore: it
	 * does not advance this tick, whatever the speed above works out to be.
	 * See TrainHeldInBore() for why this is on the movement and not on the
	 * speed. */
	if (TrainHeldInBore(consist, consist->GetMovingFront())) {
		consist->vehstatus.Set(VehState::TrainSlowing);
		consist->cur_speed = 0;
		consist->subspeed = 0;
		j = 0;
	}

	/* Driven by hand up against wagons (WagonsOnSight()): touching them it goes no further, whatever its controls ask
	 * -- buffers on buffers, where the driver couples by hand or changes the stand. Only a train that came at them
	 * braked: one still fast has not braked for them and runs into them like any other (OVERRUN_SPEED, the line
	 * the red signals draw between the two). On the movement and not on the collision check: brought to a stand
	 * there, it would start again each tick and creep through them a step at a time. */
	if (consist->cur_speed <= OVERRUN_SPEED) {
		const Train *wagons = WagonsOnSight(consist);
		if (wagons != nullptr && AreConsistsTouching(consist, wagons)) {
			if (_show_train_orientation && consist->cur_speed != 0 && !consist->vehstatus.Test(VehState::Stopped)) {
				SayOnChange(consist, fmt::format("Vlak {}: rizen z kabiny dojel k vagonum {} na ({},{}) a stoji o ne", consist->unitnumber,
						wagons->index.base(), TileX(wagons->tile), TileY(wagons->tile)));
			}
			consist->cur_speed = 0;
			consist->subspeed = 0;
			j = 0;
		}
	}

	/* we need to invalidate the widget if we are stopping from 'Stopping 0 km/h' to 'Stopped' */
	if (consist->cur_speed == 0 && consist->vehstatus.Test(VehState::Stopped)) {
		/* If we manually stopped, we're not force-proceeding anymore. */
		consist->force_proceed = TFP_NONE;
		InvalidateWindowData(WindowClass::VehicleView, consist->index);
	}

	Train* moving_front = consist->GetMovingFront();
	int adv_spd = moving_front->GetAdvanceDistance();
	if (j < adv_spd) {
		/* if the vehicle has speed 0, update the last_speed field. */
		if (consist->cur_speed == 0) consist->SetLastSpeed();
	} else {
		TrainCheckIfLineEnds(moving_front);
		moving_front = moving_front->GetMovingFront();
		/* Loop until the train has finished moving. */
		for (;;) {
			j -= adv_spd;
			TrainController(moving_front, nullptr);
			moving_front = moving_front->GetMovingFront();
			/* Don't continue to move if the train crashed. */
			if (CheckTrainCollision(moving_front)) break;
			/* Determine distance to next map position */
			adv_spd = moving_front->GetAdvanceDistance();

			/* No more moving this tick */
			if (j < adv_spd || consist->cur_speed == 0) break;

			OrderType order_type = consist->current_order.GetType();
			/* Do not skip waypoints (incl. 'via' stations) when passing through at full speed. */
			if ((order_type == OT_GOTO_WAYPOINT || order_type == OT_GOTO_STATION) &&
						consist->current_order.GetNonStopType().Test(OrderNonStopFlag::GoVia) &&
						IsTileType(moving_front->tile, TileType::Station) &&
						consist->current_order.GetDestination() == GetStationIndex(moving_front->tile)) {
				ProcessOrders(consist);
			}
		}
		consist->SetLastSpeed();
	}

	for (Train *u = consist; u != nullptr; u = u->Next()) {
		if (u->vehstatus.Test(VehState::Hidden)) continue;

		u->UpdateViewport(false, false);
	}

	if (consist->progress == 0) consist->progress = j; // Save unused spd for next time, if TrainController didn't set progress

	return true;
}

/**
 * Get running cost for the train consist.
 * @return Yearly running costs.
 */
Money Train::GetRunningCost() const
{
	Money cost = 0;
	const Train *v = this;

	do {
		const Engine *e = v->GetEngine();
		if (e->VehInfo<RailVehicleInfo>().running_cost_class == Price::Invalid) continue;

		uint cost_factor = GetVehicleProperty(v, PROP_TRAIN_RUNNING_COST_FACTOR, e->VehInfo<RailVehicleInfo>().running_cost);
		if (cost_factor == 0) continue;

		/* Halve running cost for multiheaded parts -- a real dual head is the
		 * same engine twice. The engine of a tender pair is the whole engine,
		 * and its tender is the articulated part it was and costs nothing. */
		if (v->IsTender()) continue;
		if (v->IsMultiheaded() && !v->flags.Test(VehicleRailFlag::TenderPair)) cost_factor /= 2;

		cost += GetPrice(e->VehInfo<RailVehicleInfo>().running_cost_class, cost_factor, e->GetGRF());
	} while ((v = v->GetNextVehicle()) != nullptr);

	return WithEngineCare(cost);
}

/**
 * Update train vehicle data for a tick.
 * @return True if the vehicle still exists, false if it has ceased to exist (front of consists only).
 */
/**
 * Does a standing train hold the ground under itself?
 *
 * The rule the collision fix of chapter 16 leans on: a train that is not
 * moving holds a booking on every tile it stands on, so that no other train's
 * search can lay a road through it. A train that has let go of it is invisible
 * to every other train's search and is about to be driven through, which is
 * why a breach goes in the record (anomaly_log.h) rather than on the trace.
 *
 * But the rule only holds where the game books at all. Under block signalling
 * a train books nothing and is protected by the signals seeing it, which is
 * ordinary, correct play: the player's own polygon runs that way, and the
 * first thing this said about a real game was a train crossing a bridge with
 * nothing booked under it -- true, and no fault of anybody's. So what is
 * reported is a train that holds *part* of itself and not the rest, which is
 * wrong however the line is signalled; a train holding nothing at all is only
 * reported when the game books for everything (pf.reserve_paths), where
 * holding nothing cannot be innocent.
 *
 * The cost of that narrowing, written down so it is not forgotten: a train
 * that loses its footing all at once on a path-signalled line, which is the
 * shape of the crash in chapter 16, is no longer reported unless the loss is
 * caught while it is still uneven. Telling that apart from block-signalled
 * running needs the signalling of the block the train is in, which is a walk
 * of the block and too dear to do for every standing train.
 *
 * Asked of each train once in a while rather than every tick: this is a state
 * a train is in for as long as it stands there, not an instant, and asking
 * every standing train every tick is a walk over every vehicle in the game.
 * Each train has its own tick counter, so the asking spreads itself out.
 *
 * @param v head of a standing train or rake
 */
static void CheckStandingTrainHoldsGround(const Train *v)
{
	if (IsConduitTrain(v)) return; // books nothing, ever

	const Train *loose = nullptr;
	uint held_count = 0;
	uint loose_count = 0;

	for (const Train *u = v; u != nullptr; u = u->Next()) {
		bool held;
		switch (u->track.base()) {
			case TrackBits{Track::Depot}.base():
				continue;
			case TrackBits{Track::Wormhole}.base():
				held = HasTunnelBridgeReservation(u->tile);
				break;
			default:
				held = (GetReservedTrackbits(u->tile) & u->track).Any();
				break;
		}
		if (held) {
			held_count++;
		} else {
			loose_count++;
			if (loose == nullptr) loose = u;
		}
	}

	if (loose == nullptr) {
		if (_show_train_orientation) SayOnChange(v, fmt::format("Vlak {}: zem drzi", v->unitnumber));
		return;
	}
	if (held_count == 0 && !_settings_game.pf.reserve_paths) return;

	LogAnomaly("Vlak {}: ZEM NEDRZI na ({},{}) clanek {} kolej {:#x} - drzi {} z {} vozu, rozkaz {}, stuck {}, ceka-spoj {}, reversing {}",
			v->unitnumber, TileX(loose->tile), TileY(loose->tile), loose->index, loose->track.base(),
			held_count, held_count + loose_count,
			to_underlying(v->current_order.GetType()), v->flags.Test(VehicleRailFlag::Stuck) ? "ano" : "ne",
			v->current_order.ShouldWaitForCouple() ? "ano" : "ne", v->flags.Test(VehicleRailFlag::Reversing) ? "ano" : "ne");
}

bool Train::Tick()
{
	this->tick_counter++;

	if (this->IsFrontEngine()) {
		PerformanceAccumulator framerate(PerformanceElement::GameLoopTrains);
		this->BrakeLightsTick();

		/* A wreck nobody came for clears itself off the line. Vanilla does this
		 * by shedding a wagon at a time until there is none left, which cannot
		 * be borrowed here: a wreck of ours is a whole train standing still and
		 * a rescue engine may be on its way to it, and it should arrive to find
		 * the whole train and not what is left of it. So it simply waits out
		 * the same deadline a breakdown waits, and then goes. Only asked of a
		 * train that is still standing on its own -- one that has been coupled
		 * to a rescue engine is not the head of anything and never gets here,
		 * which is what makes being fetched in time mean something. */
		/* A train the player sold that nobody ever came for goes the same way a
		 * wreck does. It is not the player's any more -- he has been paid --
		 * and it cannot mend itself the way a breakdown can, so leaving it
		 * would leave a train standing on the line for the rest of the game
		 * that nothing in the world will ever move. The wait is the ordinary
		 * one, and it is cut short when an engine sent for it gives up
		 * (TrainLocoHandler), because then there is nothing left to wait for. */
		if (this->IsSoldForScrap() && this->rescue_deadline != TimerGameEconomy::Date{} &&
				TimerGameEconomy::date >= this->rescue_deadline) {
			if (_show_train_orientation) {
				IConsolePrint(CC_INFO, "Vlak {}: prodany vlak nikdo neodvezl - mizi z ({},{})", this->unitnumber, TileX(this->tile), TileY(this->tile));
			}
			/* Two ways lead here: no engine ever came and the wait ran out, or
			 * one came, could not couple and gave up -- and that one cut the
			 * wait to today. Which of the two it was is not a thing this line
			 * can tell afterwards, and a line that guesses is worse than one
			 * that does not: the engine that gives up writes its own reason
			 * down, in words, at the moment it gives up. So this one says the
			 * plain event and points at that. */
			/* And nothing is paid for it. The player's rule, and his own reason
			 * for it: a player who tears up his own track to break the tow's
			 * road, so that the engine gives up and the train clears itself
			 * off the line, has found a way of tidying a train away that the
			 * game otherwise has not got. He is welcome to it -- at the price
			 * of the whole train, which is what he threw away to get it. */
			LogAnomaly("Vlak {}: prodany vlak mizi z ({},{}) - lhuta na odtah vyprsela. Prodej se neuskutecnil, takze zaplaceno nebylo a nebude. Jel-li pro nej odtah a vzdal to, je duvod v zaznamu vys",
					this->unitnumber, TileX(this->tile), TileY(this->tile));
			TakeTrainOffTheLine(this);
			return false;
		}

		if (this->IsWrecked()) {
			/* Start the clock here if nothing else did. It is set when the
			 * crash happens, but several things clear it again -- a breakdown
			 * ending, an errand being called off -- and a wreck that has lost
			 * its clock is a wreck that stands on the line for ever. Only the
			 * first one ever cleared itself away; the rest simply stayed. */
			if (this->rescue_deadline == TimerGameEconomy::Date{}) {
				this->rescue_deadline = TimerGameEconomy::date + RescueDeadlineDays();
			}

			if (TimerGameEconomy::date >= this->rescue_deadline) {
				/* Hand back the ground it was standing on before it goes.
				 * Nothing else will: vanilla gives a wreck's track back a
				 * wagon at a time as it falls apart, and this one does not
				 * fall apart. Left reserved, it is a piece of line marked
				 * taken with nothing on it and nothing coming to release it. */
				TakeTrainOffTheLine(this);
				return false;
			}

			/* Still lying there, so still smoking. The plumes the crash itself
			 * threw (ScatterWreckage()) are the bang and nothing more; without
			 * this the wreck goes quiet within days and then stands out on the
			 * line as a silent grey train for the rest of a wait that is a
			 * fortnight by default. Kept up the same way a breakdown keeps
			 * smoking while it waits (TrainAwaitsRescue()), so the two read as
			 * one thing, and the last puff dies shortly after the wreck is
			 * cleared -- towed away, or given up on just above.
			 *
			 * Here rather than in HandleCrashedTrain(), which is where a
			 * crash's own animation lives: that runs off VehState::Crashed,
			 * and a wreck of ours does not carry it. A wreck here is an
			 * ordinary train wearing a flag, which is what makes it towable at
			 * all (see Train::Crash()), so it never reaches that code. */
			if (!(this->tick_counter & WRECK_SMOKE_PERIOD)) SmokeOverWreck(this);
		}

		if (this->cur_speed == 0 && !this->IsWrecked() && (this->tick_counter & 0x3F) == 0) CheckStandingTrainHoldsGround(this);

		if (!this->vehstatus.Test(VehState::Stopped) || this->cur_speed > 0) this->running_ticks++;

		this->current_order_time++;

		if (!TrainLocoHandler(this, false)) return false;

		/* The first call can end in a coupling that puts this engine inside
		 * another chain -- nose first onto a waiting train with wagons behind
		 * it, so that a wagon heads the joined list and this engine rides
		 * along dormant. It is the head of nothing now, and the second call
		 * must not act for it: it would go on working the couple order it
		 * still carries and claim, as a collector, the very rake it is now
		 * part of -- which then reads as held by its dropper for good. */
		if (this->First() != this) return true;

		return TrainLocoHandler(this, true);
	} else if (this->IsFreeWagon() && !this->vehstatus.Test(VehState::Crashed)) {
		if (!this->IsInDepot() && (this->tick_counter & 0x3F) == 0) CheckStandingTrainHoldsGround(this);

		/* A rake put down by an order with a timetabled stay waits that stay
		 * out first, idle: it has not entered the station, so it loads and
		 * unloads nothing and takes no cargo from the platform next door, and
		 * it is nobody's to collect. The stay is the timetable's, so the
		 * player ends it early the same way they end anything of a rake's --
		 * the Skip button on its orders. When the time runs out, the rake
		 * starts the job it was left with, exactly as if it had just been put
		 * down. */
		if (this->wait_counter > 0) {
			if (--this->wait_counter == 0 && !this->current_order.IsType(OT_LOADING) && IsRailStationTile(this->tile)) {
				TrainEnterStation(this, GetStationIndex(this->tile));
				InvalidateWindowData(WindowClass::VehicleView, this->index);
			}
			return true;
		}

		/* A rake of wagons left at a platform works through the order the engine
		 * left it with -- fill up, or take nothing -- and only when that is done
		 * does it become something waiting to be collected. Nobody else will
		 * notice that moment for it: a rake has no engine at its head, so none
		 * of the code that moves a train on from one thing to the next is ever
		 * asked about it. This is the one place it gets a look in. */
		if (this->current_order.IsType(OT_LOADING) && !this->current_order.ShouldWaitForCouple() &&
				this->vehicle_flags.Test(VehicleFlag::LoadingFinished)) {
			AdoptWagonRakeOrder(this, 1);
		}
	} else if (this->IsFreeWagon() && this->vehstatus.Test(VehState::Crashed)) {
		/* Delete flooded standalone wagon chain */
		if (++this->crash_anim_pos >= 4400) {
			delete this;
			return false;
		}
	}

	return true;
}

/**
 * Check whether a train needs service, and if so, find a depot or service it.
 * @param v %Train to check.
 */
static void CheckIfTrainNeedsService(Train *v)
{
	if (Company::Get(v->owner)->settings.vehicle.servint_trains == 0 || !v->NeedsAutomaticServicing()) return;
	if (v->IsChainInDepot()) {
		VehicleServiceInDepot(v);
		return;
	}

	uint max_penalty = _settings_game.pf.yapf.maximum_go_to_depot_penalty;

	FindDepotData tfdd = FindClosestTrainDepot(v, max_penalty);
	/* Only go to the depot if it is not too far out of our way. */
	if (tfdd.best_length == UINT_MAX || tfdd.best_length > max_penalty) {
		if (v->current_order.IsType(OT_GOTO_DEPOT)) {
			/* If we were already heading for a depot but it has
			 * suddenly moved farther away, we continue our normal
			 * schedule? */
			v->current_order.MakeDummy();
			SetWindowWidgetDirty(WindowClass::VehicleView, v->index, WID_VV_START_STOP);
		}
		return;
	}

	DepotID depot = GetDepotIndex(tfdd.tile);

	if (v->current_order.IsType(OT_GOTO_DEPOT) &&
			v->current_order.GetDestination() != depot &&
			!Chance16(3, 16)) {
		return;
	}

	v->gv_flags.Set(GroundVehicleFlag::SuppressImplicitOrders);
	v->current_order.MakeGoToDepot(depot, OrderDepotTypeFlag::Service, OrderNonStopFlag::NonStop, OrderDepotActionFlag::NearestDepot);
	v->dest_tile = tfdd.tile;
	SetWindowWidgetDirty(WindowClass::VehicleView, v->index, WID_VV_START_STOP);
}

/** Calendar day handler. */
void Train::OnNewCalendarDay()
{
	AgeVehicle(this);
}

/** Economy day handler. */
void Train::OnNewEconomyDay()
{
	EconomyAgeVehicle(this);

	if ((++this->day_counter & 7) == 0) DecreaseVehicleValue(this);

	if (this->IsFrontEngine()) {
		CheckVehicleBreakdown(this);

		CheckIfTrainNeedsService(this);

		CheckOrders(this);

		/* update destination */
		if (this->current_order.IsType(OT_GOTO_STATION)) {
			TileIndex tile = Station::Get(this->current_order.GetDestination().ToStationID())->train_station.tile;
			if (tile != INVALID_TILE) this->dest_tile = tile;
		}

		if (this->running_ticks != 0) {
			/* running costs */
			CommandCost cost(ExpensesType::TrainRun, this->GetRunningCost() * this->running_ticks / (CalendarTime::DAYS_IN_YEAR  * Ticks::DAY_TICKS));

			this->profit_this_year -= cost.GetCost();
			this->running_ticks = 0;

			SubtractMoneyFromCompanyFract(this->owner, cost);

			SetWindowDirty(WindowClass::VehicleDetails, this->index);
			SetWindowClassesDirty(WindowClass::TrainList);
		}
	}
}

/**
 * Get the tracks of the train vehicle.
 * @return Current tracks of the vehicle.
 */
Trackdir Train::GetVehicleTrackdir() const
{
	if (this->vehstatus.Test(VehState::Crashed)) return Trackdir::Invalid;

	if (this->track == Track::Depot) {
		/* We'll assume the train is facing outwards */
		return DiagDirToDiagTrackdir(GetRailDepotDirection(this->tile)); // Train in depot
	}

	if (this->track == Track::Wormhole) {
		/* train in tunnel or on bridge, so just use its direction and assume a diagonal track */
		return DiagDirToDiagTrackdir(DirToDiagDir(this->GetMovingDirection()));
	}

	return TrackDirectionToTrackdir(FindFirstTrack(this->track), this->GetMovingDirection());
}

uint16_t Train::GetMaxWeight() const
{
	uint16_t weight = CargoSpec::Get(this->cargo_type)->WeightOfNUnitsInTrain(this->GetEngine()->DetermineCapacity(this));

	/* Vehicle weight is not added for articulated parts. */
	if (!this->IsArticulatedPart()) {
		weight += GetVehicleProperty(this, PROP_TRAIN_WEIGHT, RailVehInfo(this->engine_type)->weight);
	}

	/* Powered wagons have extra weight added. */
	if (this->flags.Test(VehicleRailFlag::PoweredWagon)) {
		weight += RailVehInfo(this->gcache.first_engine)->pow_wag_weight;
	}

	return weight;
}
