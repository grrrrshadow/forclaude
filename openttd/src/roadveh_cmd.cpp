/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file roadveh_cmd.cpp Handling of road vehicles. */

#include "stdafx.h"
#include "roadveh.h"
#include "command_func.h"
#include "error_func.h"
#include "news_func.h"
#include "station_base.h"
#include "economy_func.h"
#include "company_func.h"
#include "articulated_vehicles.h"
#include "newgrf_sound.h"
#include "pathfinder/yapf/yapf.h"
#include "strings_func.h"
#include "tunnelbridge_map.h"
#include "bridge_map.h"
#include "timer/timer_game_calendar.h"
#include "timer/timer_game_economy.h"
#include "vehicle_func.h"
#include "sound_func.h"
#include "ai/ai.hpp"
#include "game/game.hpp"
#include "depot_map.h"
#include "effectvehicle_func.h"
#include "roadstop_base.h"
#include "core/random_func.hpp"
#include "company_base.h"
#include "core/backup_type.hpp"
#include "train.h"
#include "company_func.h"
#include "newgrf.h"
#include "zoom_func.h"
#include "framerate_type.h"
#include "roadveh_cmd.h"
#include "road_cmd.h"
#include "newgrf_roadstop.h"
#include "road_on_rail.h"

#include "cab_drive.h"
#include "object_map.h"
#include "industry_map.h"

#include "table/strings.h"

#include "green_load.h"

#include "three_d_vehicle_object.h"
#include "town.h"
#include "autoreplace_gui.h"
#include "group.h"
#include "vehicle_gui.h"
#include "window_func.h"

#include "safeguards.h"

static const uint16_t _roadveh_images[] = {
	0xCD4, 0xCDC, 0xCE4, 0xCEC, 0xCF4, 0xCFC, 0xD0C, 0xD14,
	0xD24, 0xD1C, 0xD2C, 0xD04, 0xD1C, 0xD24, 0xD6C, 0xD74,
	0xD7C, 0xC14, 0xC1C, 0xC24, 0xC2C, 0xC34, 0xC3C, 0xC4C,
	0xC54, 0xC64, 0xC5C, 0xC6C, 0xC44, 0xC5C, 0xC64, 0xCAC,
	0xCB4, 0xCBC, 0xD94, 0xD9C, 0xDA4, 0xDAC, 0xDB4, 0xDBC,
	0xDCC, 0xDD4, 0xDE4, 0xDDC, 0xDEC, 0xDC4, 0xDDC, 0xDE4,
	0xE2C, 0xE34, 0xE3C, 0xC14, 0xC1C, 0xC2C, 0xC3C, 0xC4C,
	0xC5C, 0xC64, 0xC6C, 0xC74, 0xC84, 0xC94, 0xCA4
};

static const uint16_t _roadveh_full_adder[] = {
	 0,  88,   0,   0,   0,   0,  48,  48,
	48,  48,   0,   0,  64,  64,   0,  16,
	16,   0,  88,   0,   0,   0,   0,  48,
	48,  48,  48,   0,   0,  64,  64,   0,
	16,  16,   0,  88,   0,   0,   0,   0,
	48,  48,  48,  48,   0,   0,  64,  64,
	 0,  16,  16,   0,   8,   8,   8,   8,
	 0,   0,   0,   8,   8,   8,   8
};
static_assert(lengthof(_roadveh_images) == lengthof(_roadveh_full_adder));

/** @copydoc IsValidImageIndex */
template <>
bool IsValidImageIndex<VehicleType::Road>(uint8_t image_index)
{
	return image_index < lengthof(_roadveh_images);
}

/** Track direction to use when reversing for each diagonal direction. */
static constexpr DiagDirectionIndexArray<Trackdir> _road_reverse_table{
	Trackdir::RvRev_NE, Trackdir::RvRev_SE, Trackdir::RvRev_SW, Trackdir::RvRev_NW
};

/**
 * Check whether a roadvehicle is a bus
 * @return true if bus
 */
bool RoadVehicle::IsBus() const
{
	assert(this->IsFrontEngine());
	return IsCargoInClass(this->cargo_type, CargoClass::Passengers);
}

/**
 * Get the width of a road vehicle image in the GUI.
 * @param offset Additional offset for positioning the sprite; set to nullptr if not needed
 * @return Width in pixels
 */
int RoadVehicle::GetDisplayImageWidth(Point *offset) const
{
	int reference_width = ROADVEHINFO_DEFAULT_VEHICLE_WIDTH;

	if (offset != nullptr) {
		offset->x = ScaleSpriteTrad(reference_width) / 2;
		offset->y = 0;
	}
	return ScaleSpriteTrad(this->gcache.cached_veh_length * reference_width / VEHICLE_LENGTH);
}

/**
 * The icon of a road vehicle facing a direction, for the 3D preview that turns
 * (three_d_preview_gui.cpp); the purchase list shows it facing west.
 * @param engine the engine
 * @param dir the direction it faces
 * @param image_type where the picture is shown
 * @param[out] result the sprites
 */
void GetRoadVehIcon(EngineID engine, Direction dir, EngineImageType image_type, VehicleSpriteSeq *result)
{
	const Engine *e = Engine::Get(engine);
	uint8_t spritenum = e->VehInfo<RoadVehicleInfo>().image_index;

	if (IsCustomVehicleSpriteNum(spritenum)) {
		GetCustomVehicleIcon(engine, dir, image_type, result);
		if (result->IsValid()) return;

		spritenum = e->original_image_index;
	}

	assert(IsValidImageIndex<VehicleType::Road>(spritenum));
	result->Set(to_underlying(dir) + _roadveh_images[spritenum]);
}

static void GetRoadVehIcon(EngineID engine, EngineImageType image_type, VehicleSpriteSeq *result)
{
	GetRoadVehIcon(engine, Direction::W, image_type, result);
}

void RoadVehicle::GetImage(Direction direction, EngineImageType image_type, VehicleSpriteSeq *result) const
{
	uint8_t spritenum = this->spritenum;

	if (IsCustomVehicleSpriteNum(spritenum)) {
		if (spritenum == CUSTOM_VEHICLE_SPRITENUM_REVERSED) direction = ReverseDir(direction);
		GetCustomVehicleSprite(this, direction, image_type, result);
		if (result->IsValid()) return;

		spritenum = this->GetEngine()->original_image_index;
	}

	assert(IsValidImageIndex<VehicleType::Road>(spritenum));
	SpriteID sprite = to_underlying(direction) + _roadveh_images[spritenum];

	if (this->cargo.StoredCount() >= this->cargo_cap / 2U) {
		sprite += _roadveh_full_adder[spritenum];
		/* Marijuana in a coal lorry's picture is drawn green (green_load.h). */
		if (IsValidCargoType(this->cargo_type) && CargoSpec::Get(this->cargo_type)->label == CT_MARIJUANA) sprite = GreenLoadSprite(sprite);
	}

	result->Set(sprite);
}

/**
 * The pictures of an original lorry, empty and loaded, one pair per
 * direction, for the ones with a loaded picture at all (green_load.h).
 * @param image_index the lorry's picture
 * @return empty and loaded, pair by pair
 */
std::vector<std::pair<SpriteID, SpriteID>> RoadVehicleLoadPictures(uint8_t image_index)
{
	std::vector<std::pair<SpriteID, SpriteID>> pictures;
	if (!IsValidImageIndex<VehicleType::Road>(image_index) || _roadveh_full_adder[image_index] == 0) return pictures;
	for (Direction dir : EnumRange(Direction::Begin, Direction::End)) {
		SpriteID empty = to_underlying(dir) + _roadveh_images[image_index];
		pictures.emplace_back(empty, empty + _roadveh_full_adder[image_index]);
	}
	return pictures;
}

/**
 * Draw a road vehicle engine.
 * @param left Left edge to draw within.
 * @param right Right edge to draw within.
 * @param preferred_x Preferred position of the engine.
 * @param y Vertical position of the engine.
 * @param engine Engine to draw
 * @param pal Palette to use.
 * @param image_type Context where the image is being drawn.
 */
void DrawRoadVehEngine(int left, int right, int preferred_x, int y, EngineID engine, PaletteID pal, EngineImageType image_type)
{
	VehicleSpriteSeq seq;
	GetRoadVehIcon(engine, image_type, &seq);

	Rect rect;
	seq.GetBounds(&rect);
	preferred_x = Clamp(preferred_x,
			left - UnScaleGUI(rect.left),
			right - UnScaleGUI(rect.right));

	seq.Draw(preferred_x, y, pal, pal == PALETTE_CRASH);
}

/**
 * Get the size of the sprite of a road vehicle sprite heading west (used for lists).
 * @param engine The engine to get the sprite from.
 * @param[out] width The width of the sprite.
 * @param[out] height The height of the sprite.
 * @param[out] xoffs Number of pixels to shift the sprite to the right.
 * @param[out] yoffs Number of pixels to shift the sprite downwards.
 * @param image_type Context the sprite is used in.
 */
void GetRoadVehSpriteSize(EngineID engine, uint &width, uint &height, int &xoffs, int &yoffs, EngineImageType image_type)
{
	VehicleSpriteSeq seq;
	GetRoadVehIcon(engine, image_type, &seq);

	Rect rect;
	seq.GetBounds(&rect);

	width  = UnScaleGUI(rect.Width());
	height = UnScaleGUI(rect.Height());
	xoffs  = UnScaleGUI(rect.left);
	yoffs  = UnScaleGUI(rect.top);
}

/**
 * Get length of a road vehicle.
 * @param v Road vehicle to query length.
 * @return Length of the given road vehicle.
 */
static uint GetRoadVehLength(const RoadVehicle *v)
{
	const Engine *e = v->GetEngine();
	uint length = VEHICLE_LENGTH;

	uint16_t veh_len = CALLBACK_FAILED;
	if (e->GetGRF() != nullptr && e->GetGRF()->grf_version >= 8) {
		/* Use callback 36 */
		veh_len = GetVehicleProperty(v, PROP_ROADVEH_SHORTEN_FACTOR, CALLBACK_FAILED);
		if (veh_len != CALLBACK_FAILED && veh_len >= VEHICLE_LENGTH) {
			/* Which vehicle: the set's name alone does not tell (the player's logs of 18. and 19. 11.: "callback 0x11
			 * returned 0x3E" of the lorries' set, the vehicle never found). Its length is asked by callback 0x36. */
			Debug(grf, 0, "road vehicle {} (engine {} '{}', cargo {} subtype {}): its length by callback 0x36 is 0x{:X}", v->First()->unitnumber, e->index.base(),
					StrMakeValid(GetString(STR_ENGINE_NAME, e->index)), v->cargo_type, v->cargo_subtype, veh_len);
			ErrorUnknownCallbackResult(e->GetGRFID(), CBID_VEHICLE_LENGTH, veh_len);
		}
	} else {
		/* Use callback 11 */
		veh_len = GetVehicleCallback(CBID_VEHICLE_LENGTH, 0, 0, v->engine_type, v);
	}
	if (veh_len == CALLBACK_FAILED) veh_len = e->VehInfo<RoadVehicleInfo>().shorten_factor;
	if (veh_len != 0) {
		length -= Clamp(veh_len, 0, VEHICLE_LENGTH - 1);
	}

	/* A road vehicle drawn from its 3D object is as long as the object (three_d_vehicle_object.h). */
	return ThreeDVehicleObjectPieceLengthOf(v, length);
}

/**
 * Update the cache of a road vehicle.
 * @param v Road vehicle needing an update of its cache.
 * @param same_length should length of vehicles stay the same?
 * @pre \a v must be first road vehicle.
 */
void RoadVehUpdateCache(RoadVehicle *v, bool same_length)
{
	assert(v->type == VehicleType::Road);
	assert(v->IsFrontEngine());

	v->InvalidateNewGRFCacheOfChain();

	v->gcache.cached_total_length = 0;

	for (RoadVehicle *u = v; u != nullptr; u = u->Next()) {
		/* Check the v->first cache. */
		assert(u->First() == v);

		/* Update the 'first engine' */
		u->gcache.first_engine = (v == u) ? EngineID::Invalid() : v->engine_type;

		/* Update the length of the vehicle. */
		uint veh_len = GetRoadVehLength(u);
		/* Verify length hasn't changed. */
		if (same_length && veh_len != u->gcache.cached_veh_length) VehicleLengthChanged(u);

		u->gcache.cached_veh_length = veh_len;
		v->gcache.cached_total_length += u->gcache.cached_veh_length;

		/* Update visual effect */
		u->UpdateVisualEffect();

		/* Update cargo aging period. */
		u->vcache.cached_cargo_age_period = GetVehicleProperty(u, PROP_ROADVEH_CARGO_AGE_PERIOD, EngInfo(u->engine_type)->cargo_age_period);
	}

	uint max_speed = GetVehicleProperty(v, PROP_ROADVEH_SPEED, 0);
	v->vcache.cached_max_speed = (max_speed != 0) ? max_speed * 4 : RoadVehInfo(v->engine_type)->max_speed;
}

/**
 * A new road vehicle of the current company with its articulated parts, stopped: in the depot of its tile (hidden), or
 * standing at a place of the map as it is (CmdBuildYardRoadVehicle()).
 * @param e         the engine to build.
 * @param tile      the tile it is on.
 * @param x         where it is, x.
 * @param y         and y.
 * @param direction the way it faces.
 * @param in_depot  whether it is in the depot of the tile.
 * @return the vehicle.
 */
static RoadVehicle *MakeRoadVehicle(const Engine *e, TileIndex tile, int x, int y, Direction direction, bool in_depot)
{
	RoadType rt = e->VehInfo<RoadVehicleInfo>().roadtype;
	const RoadTypeInfo *rti = GetRoadTypeInfo(rt);
	const RoadVehicleInfo *rvi = &e->VehInfo<RoadVehicleInfo>();

	RoadVehicle *v = RoadVehicle::Create();
	v->direction = direction;
	v->owner = _current_company;

	v->tile = tile;
	v->x_pos = x;
	v->y_pos = y;
	v->z_pos = GetSlopePixelZ(x, y, true);

	v->state = in_depot ? RVSB_IN_DEPOT : to_underlying(DiagDirToDiagTrackdir(DirToDiagDir(direction)));
	v->vehstatus = in_depot ? VehStates{VehState::Hidden, VehState::Stopped, VehState::DefaultPalette} : VehStates{VehState::Stopped, VehState::DefaultPalette};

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

	v->SetServiceInterval(Company::Get(v->owner)->settings.vehicle.servint_roadveh);

	v->date_of_last_service = TimerGameEconomy::date;
	v->date_of_last_service_newgrf = TimerGameCalendar::date;
	v->build_year = TimerGameCalendar::year;

	v->sprite_cache.sprite_seq.Set(SPR_IMG_QUERY);
	v->random_bits = Random();
	v->SetFrontEngine();

	v->roadtype = rt;
	v->compatible_roadtypes = rti->powered_roadtypes;
	v->gcache.cached_veh_length = VEHICLE_LENGTH;

	if (e->flags.Test(EngineFlag::ExclusivePreview)) v->vehicle_flags.Set(VehicleFlag::BuiltAsPrototype);
	v->SetServiceIntervalIsPercent(Company::Get(_current_company)->settings.vehicle.servint_ispercent);

	AddArticulatedParts(v);
	/* Out of a depot: off the road, driven from its cab (cab_drive.h), its parts with it; no road under it is asked
	 * of (RoadVehicle::GetMaxTrackSpeed()). */
	if (!in_depot) {
		for (RoadVehicle *u = v; u != nullptr; u = u->Next()) {
			u->state = v->state;
			u->cab_free = true;
		}
	}
	v->InvalidateNewGRFCacheOfChain();

	/* Call various callbacks after the whole consist has been constructed */
	for (RoadVehicle *u = v; u != nullptr; u = u->Next()) {
		u->cargo_cap = u->GetEngine()->DetermineCapacity(u);
		u->refit_cap = 0;
		v->InvalidateNewGRFCache();
		u->InvalidateNewGRFCache();
	}
	RoadVehUpdateCache(v);
	/* Initialize cached values for realistic acceleration. */
	if (_settings_game.vehicle.roadveh_acceleration_model != AccelerationModel::Original) v->CargoChanged();

	v->UpdatePosition();
	return v;
}

/**
 * Build a road vehicle.
 * @param flags    type of operation.
 * @param tile     tile of the depot where road vehicle is built.
 * @param e        the engine to build.
 * @param[out] ret the vehicle that has been built.
 * @return the cost of this operation or an error.
 */
CommandCost CmdBuildRoadVehicle(DoCommandFlags flags, TileIndex tile, const Engine *e, Vehicle **ret)
{
	/* Check that the vehicle can drive on the road in question */
	RoadType rt = e->VehInfo<RoadVehicleInfo>().roadtype;
	const RoadTypeInfo *rti = GetRoadTypeInfo(rt);
	if (!HasTileAnyRoadType(tile, rti->powered_roadtypes)) return CommandCost(STR_ERROR_DEPOT_WRONG_DEPOT_TYPE);

	if (flags.Test(DoCommandFlag::Execute)) {
		RoadVehicle *v = MakeRoadVehicle(e, tile, TileX(tile) * TILE_SIZE + TILE_SIZE / 2, TileY(tile) * TILE_SIZE + TILE_SIZE / 2, DiagDirToDir(GetRoadDepotDirection(tile)), true);
		*ret = v;
		CheckConsistencyOfArticulatedVehicle(v);
	}

	return CommandCost();
}

static FindDepotData FindClosestRoadDepot(const RoadVehicle *v, int max_distance)
{
	if (IsRoadDepotTile(v->tile)) return FindDepotData(v->tile, 0);

	return YapfRoadVehicleFindNearestDepot(v, max_distance);
}

ClosestDepot RoadVehicle::FindClosestDepot()
{
	FindDepotData rfdd = FindClosestRoadDepot(this, 0);
	if (rfdd.best_length == UINT_MAX) return ClosestDepot();

	return ClosestDepot(rfdd.tile, GetDepotIndex(rfdd.tile));
}

/**
 * Turn a roadvehicle around.
 * @param flags operation to perform
 * @param veh_id vehicle ID to turn
 * @return the cost of this operation or an error
 */
CommandCost CmdTurnRoadVeh(DoCommandFlags flags, VehicleID veh_id)
{
	RoadVehicle *v = RoadVehicle::GetIfValid(veh_id);
	if (v == nullptr) return CMD_ERROR;

	if (!v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	if (v->vehstatus.Any({VehState::Stopped, VehState::Crashed}) ||
			v->breakdown_ctr != 0 ||
			v->overtaking != 0 ||
			v->state == RVSB_WORMHOLE ||
			v->IsInDepot() ||
			v->current_order.IsType(OT_LOADING)) {
		return CMD_ERROR;
	}

	if (IsNormalRoadTile(v->tile) && GetDisallowedRoadDirections(v->tile).Any()) return CMD_ERROR;

	if (IsTileType(v->tile, TileType::TunnelBridge) && DirToDiagDir(v->direction) == GetTunnelBridgeDirection(v->tile)) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		v->reverse_ctr = 180;

		/* Unbunching data is no longer valid. */
		v->ResetDepotUnbunching();
	}

	return CommandCost();
}


void RoadVehicle::MarkDirty()
{
	for (RoadVehicle *v = this; v != nullptr; v = v->Next()) {
		v->colourmap = PAL_NONE;
		v->UpdateViewport(true, false);
	}
	RoadVehUpdateCache(this, true);
	this->CargoChanged();
}

void RoadVehicle::UpdateDeltaXY()
{
	/* Set common defaults. */
	this->bounds = {{-1, -1, 0}, {3, 3, 6}, {}};

	/* Sort every piece by the box of a whole vehicle, whatever its own length. A set may build a vehicle out of
	 * short pieces and paint all of it on one of them (the VW T1 set's car is one eighth long, between two bumpers
	 * of one eighth), and a box that short left two vehicles passing on a road along X with no rule for which is
	 * in front: the one heading south-west in the far lane came out on top of the one in the near lane. The picture
	 * stays where it was, origin plus offset is the same for every length. */
	const int length = VEHICLE_LENGTH;

	if (!IsDiagonalDirection(this->direction)) {
		static const DiagDirectionIndexArray<Point> _sign_table{{{
			/* x, y */
			{-1, -1}, // Direction::N
			{-1,  1}, // Direction::E
			{ 1,  1}, // Direction::S
			{ 1, -1}, // Direction::W
		}}};

		int half_shorten = (VEHICLE_LENGTH - length) / 2;

		/* For all straight directions, move the bound box to the centre of the vehicle, but keep the size. */
		this->bounds.offset.x -= half_shorten * _sign_table[DirToDiagDir(this->direction)].x;
		this->bounds.offset.y -= half_shorten * _sign_table[DirToDiagDir(this->direction)].y;
	} else {
		/* Unlike trains, road vehicles do not have their offsets moved to the centre. */
		switch (this->direction) {
				/* Shorten southern corner of the bounding box according the vehicle length. */
			case Direction::NE:
				this->bounds.origin.x = -3;
				this->bounds.extent.x = length;
				this->bounds.offset.x = 1;
				break;

			case Direction::NW:
				this->bounds.origin.y = -3;
				this->bounds.extent.y = length;
				this->bounds.offset.y = 1;
				break;

				/* Move northern corner of the bounding box down according to vehicle length. */
			case Direction::SW:
				this->bounds.origin.x = -3 + (static_cast<int>(VEHICLE_LENGTH) - length);
				this->bounds.extent.x = length;
				this->bounds.offset.x = 1 - (static_cast<int>(VEHICLE_LENGTH) - length);
				break;

			case Direction::SE:
				this->bounds.origin.y = -3 + (static_cast<int>(VEHICLE_LENGTH) - length);
				this->bounds.extent.y = length;
				this->bounds.offset.y = 1 - (static_cast<int>(VEHICLE_LENGTH) - length);
				break;

			default:
				NOT_REACHED();
		}
	}

	/* Riding on a wagon: lift the box clear of the wagon's own, without
	 * lifting the picture with it. Both boxes are six high and the vehicle is
	 * drawn three above the wagon, so they overlap, and two overlapping boxes
	 * are sorted by a rule of thumb -- which is how a wagon came to be drawn
	 * over the car it was carrying. A box that starts above the wagon's is
	 * always drawn after it, and taking the same off the picture's own offset
	 * leaves the car where it was on the screen. */
	if (this->IsCarried()) {
		static const int CARRIED_BOX_LIFT = 4;
		this->bounds.origin.z += CARRIED_BOX_LIFT;
		this->bounds.offset.z -= CARRIED_BOX_LIFT;
	}
}

/** How far from a town's middle its land is looked for at all (RoadRulesSpeedAt()), tiles (Manhattan). */
static constexpr uint ROAD_RULES_TOWN_REACH = 48;
/** How far around a town's built-up area its land goes for the rules of the road, tiles: as a themed town's land (GetThemedLand()). */
static constexpr double ROAD_RULES_TOWN_MARGIN = 4.0;
/** The speeds of the rules of the road, km/h: where the town's houses stand, and on the rest of its land. */
static constexpr int ROAD_RULES_HOUSES_KMH = 50;
static constexpr int ROAD_RULES_TOWN_KMH = 80;

/**
 * The speed limit of the rules of the road on a tile (vehicle.road_speed_rules; the player, 6. 11.: "50 km/h where the
 * houses of the town stand, 80 elsewhere on the town's land, none in the desert about the towns of the tropics nor
 * out of the towns"). By the town's houses: a house on a tile next to it. A town's land: within its built-up area
 * (HouseZone::TownEdge) and a margin about it, as a themed town's land is. The desert: the tropics' desert zone, and
 * the desert of a town of the desert houses in another climate (ThemedLand::Desert).
 * @return the limit in a road vehicle's units of speed (as the cab's, CabSpeedLimitInternal()), 0 none
 */
int RoadRulesSpeedAt(TileIndex tile)
{
	const int tx = TileX(tile), ty = TileY(tile);
	for (int dy = -1; dy <= 1; dy++) {
		for (int dx = -1; dx <= 1; dx++) {
			if ((dx == 0 && dy == 0) || !IsInsideBS(tx + dx, 0, Map::SizeX()) || !IsInsideBS(ty + dy, 0, Map::SizeY())) continue;
			if (IsTileType(TileXY(tx + dx, ty + dy), TileType::House)) return ROAD_RULES_HOUSES_KMH * 2;
		}
	}
	const Town *t = ClosestTownFromTile(tile, ROAD_RULES_TOWN_REACH);
	if (t == nullptr) return 0;
	const double r = std::sqrt(static_cast<double>(t->cache.squared_town_zone_radius[to_underlying(HouseZone::TownEdge)])) + ROAD_RULES_TOWN_MARGIN;
	if (DistanceSquare(tile, t->xy) > r * r) return 0;
	if (_settings_game.game_creation.landscape == LandscapeType::Tropic ? GetTropicZone(tile) == TropicZone::Desert : GetThemedLand(tile) == ThemedLand::Desert) return 0;
	return ROAD_RULES_TOWN_KMH * 2;
}

/**
 * Calculates the maximum speed of the vehicle under its current conditions.
 * @return Maximum speed of the vehicle.
 */
inline int RoadVehicle::GetCurrentMaxSpeed() const
{
	int max_speed = this->gcache.cached_max_track_speed;

	/* Limit speed to 50% while reversing, 75% in curves. */
	for (const RoadVehicle *u = this; u != nullptr; u = u->Next()) {
		if (_settings_game.vehicle.roadveh_acceleration_model == AccelerationModel::Realistic) {
			if (this->state <= RVSB_TRACKDIR_MASK && IsReversingRoadTrackdir(static_cast<Trackdir>(this->state))) {
				max_speed = this->gcache.cached_max_track_speed / 2;
				break;
			} else if (!IsDiagonalDirection(u->direction) && !u->cab_free) {
				/* Round a corner; not off the road, driven freely at any heading (cab_drive.h). */
				max_speed = this->gcache.cached_max_track_speed * 3 / 4;
			}
		}

		/* Vehicle is on the middle part of a bridge. */
		if (u->state == RVSB_WORMHOLE && !u->vehstatus.Test(VehState::Hidden)) {
			max_speed = std::min(max_speed, GetBridgeSpec(GetBridgeType(u->tile))->speed * 2);
		}
	}

	/* Off the road, driven freely from the cab (cab_drive.h): half the speed over the fields. */
	if (this->cab_free && !IsTileType(this->tile, TileType::Road) && !IsTileType(this->tile, TileType::Station)) max_speed /= 2;
	/* The rules of the road (RoadRulesSpeedAt()): the cars, the buses, the lorries and the trolleybuses; not the trams,
	 * nor one the player drives by hand from its cab. */
	if (_settings_game.vehicle.road_speed_rules && !RoadTypeIsTram(this->roadtype) && !this->IsCabSteered()) {
		if (const int rule = RoadRulesSpeedAt(this->tile); rule > 0) max_speed = std::min(max_speed, rule);
	}
	return std::min<int>({max_speed, this->current_order.GetMaxSpeed() * 2, this->CabSpeedLimitInternal()});
}

/**
 * Delete last vehicle of a chain road vehicles.
 * @param v First roadvehicle.
 */
static void DeleteLastRoadVeh(RoadVehicle *v)
{
	RoadVehicle *first = v->First();
	Vehicle *u = v;
	for (; v->Next() != nullptr; v = v->Next()) u = v;
	u->SetNext(nullptr);
	v->last_station_visited = first->last_station_visited; // for PreDestructor

	/* Only leave the road stop when we're really gone. */
	if (IsInsideMM(v->state, RVSB_IN_ROAD_STOP, RVSB_IN_ROAD_STOP_END)) RoadStop::GetByTile(v->tile, GetRoadStopType(v->tile))->Leave(v);

	delete v;
}

static void RoadVehSetRandomDirection(RoadVehicle *v)
{
	static const DirDiff delta[] = {
		DirDiff::Left45, DirDiff::Same, DirDiff::Same, DirDiff::Right45
	};

	do {
		uint32_t r = Random();

		v->direction = ChangeDir(v->direction, delta[r & 3]);
		v->UpdateViewport(true, true);
	} while ((v = v->Next()) != nullptr);
}

/**
 * Road vehicle chain has crashed.
 * @param v First roadvehicle.
 * @return whether the chain still exists.
 */
static bool RoadVehIsCrashed(RoadVehicle *v)
{
	v->crashed_ctr++;
	if (v->crashed_ctr == 2) {
		CreateEffectVehicleRel(v, 4, 4, 8, EV_EXPLOSION_LARGE);
	} else if (v->crashed_ctr <= 45) {
		if ((v->tick_counter & 7) == 0) RoadVehSetRandomDirection(v);
	} else if (v->crashed_ctr >= 2220 && !(v->tick_counter & 0x1F)) {
		bool ret = v->Next() != nullptr;
		DeleteLastRoadVeh(v);
		return ret;
	}

	return true;
}

uint RoadVehicle::Crash(bool flooded)
{
	uint victims = this->GroundVehicleBase::Crash(flooded);
	if (this->IsFrontEngine()) {
		victims += 1; // driver

		/* If we're in a drive through road stop we ought to leave it */
		if (IsInsideMM(this->state, RVSB_IN_DT_ROAD_STOP, RVSB_IN_DT_ROAD_STOP_END)) {
			RoadStop::GetByTile(this->tile, GetRoadStopType(this->tile))->Leave(this);
		}
	}
	this->crashed_ctr = flooded ? 2000 : 1; // max 2220, disappear pretty fast when flooded
	return victims;
}

/**
 * What a train that hits a road vehicle on a crossing costs its company.
 *
 * The player's number is half a million dollars, and the game keeps money in
 * pounds: a dollar is half of one, so this is what half a million of them
 * comes to. It does not follow inflation -- a fixed sum was asked for and a
 * fixed sum is what the papers say.
 */
static const Money CROSSING_DAMAGES = 250000;
/** How long a train is out of action after hitting one. */
static const uint8_t CROSSING_BREAKDOWN_DELAY = 0xC0;

/**
 * A train hit a road vehicle on a level crossing.
 *
 * Vanilla stops at the wreck and the news. The player wants the railway to
 * feel it too: the train that did it breaks down where it stands, and its
 * company pays for the damage. A crossing is not a free place to run people
 * over.
 *
 * @param v      the road vehicle that was hit
 * @param hit_by the train that hit it, or nullptr if it is already gone
 */
static void RoadVehCrash(RoadVehicle *v, Train *hit_by)
{
	uint victims = v->Crash();

	AI::NewEvent(v->owner, new ScriptEventVehicleCrashed(v->index, v->tile, ScriptEventVehicleCrashed::CRASH_RV_LEVEL_CROSSING, victims, v->owner));
	Game::NewEvent(new ScriptEventVehicleCrashed(v->index, v->tile, ScriptEventVehicleCrashed::CRASH_RV_LEVEL_CROSSING, victims, v->owner));

	/* Who pays: the company whose train it was. The papers name the company,
	 * not the person -- a crossing is the company's business, unlike a raid,
	 * which somebody orders. */
	Owner payer = hit_by != nullptr ? hit_by->owner : v->owner;
	bool billed = Company::IsValidID(payer);

	EncodedString headline;
	if (billed) {
		/* The sum is written in the money the reader's game is played in, not
		 * in the dollars it was thought up in: everybody sees their own
		 * currency everywhere else, and a line that does not is a line
		 * nobody can put beside their bank balance. */
		headline = (victims == 1)
			? GetEncodedString(STR_NEWS_ROAD_VEHICLE_CRASH_DRIVER_DAMAGES, static_cast<CompanyID>(payer), CROSSING_DAMAGES)
			: GetEncodedString(STR_NEWS_ROAD_VEHICLE_CRASH_DAMAGES, victims, static_cast<CompanyID>(payer), CROSSING_DAMAGES);
	} else {
		headline = (victims == 1)
			? GetEncodedString(STR_NEWS_ROAD_VEHICLE_CRASH_DRIVER)
			: GetEncodedString(STR_NEWS_ROAD_VEHICLE_CRASH, victims);
	}
	NewsType newstype = v->owner == _local_company ? NewsType::Accident : NewsType::AccidentOther;

	AddTileNewsItem(std::move(headline), newstype, v->tile);

	if (billed) {
		/* The tick this runs in belongs to the road vehicle, so the bill is
		 * addressed to the railway rather than to whoever is being ticked. */
		SubtractMoneyFromCompany(static_cast<CompanyID>(payer), CommandCost(ExpensesType::Other, CROSSING_DAMAGES));
	}

	/* And the train stops where it is. Due next tick rather than broken this
	 * one, which is the game's own way of breaking a vehicle down -- it does
	 * the smoke, the sound and the message. */
	if (hit_by != nullptr && hit_by->breakdown_ctr == 0) {
		hit_by->breakdown_ctr = 2;
		hit_by->breakdown_delay = CROSSING_BREAKDOWN_DELAY;
		hit_by->breakdown_chance = 0;
	}

	ModifyStationRatingAround(v->tile, v->owner, -160, 22);
	if (_settings_client.sound.disaster) SndPlayVehicleFx(SND_12_EXPLOSION, v);
}

static bool RoadVehCheckTrainCrash(RoadVehicle *v)
{
	/* Wherever a train meets it, any piece of it -- a level crossing, the rails driven over freely, a tunnel's tube
	 * driven through, whatever comes -- not each place apart (the player, test5: "whenever a train meets a car, that is
	 * simpler than splitting it again into the tunnel, the crossing, and then mending each apart"). Not in its depot;
	 * not a level apart (a bridge over, a road under). */
	for (RoadVehicle *u = v; u != nullptr; u = u->Next()) {
		if (u->state == RVSB_IN_DEPOT) continue;

		/* Which train, not just whether there is one: it is the one that pays
		 * and the one that breaks down. */
		VehicleID culprit = VehicleID::Invalid();
		if (HasVehicleNearTileXY(u->x_pos, u->y_pos, 4, [&u, &culprit](const Vehicle *t) {
				if (t->type != VehicleType::Train || t->vehstatus.Test(VehState::Crashed) || abs(t->z_pos - u->z_pos) > 6) return false;
				/* The pump in its pipe under the road and the spark on its cables over it hit no car. */
				if (IsOwnConduitRailType(Train::From(t)->railtypes.GetNthSetBit(0).value_or(RAILTYPE_RAIL))) return false;
				culprit = t->First()->index;
				return true;
			})) {
			RoadVehCrash(v, culprit == VehicleID::Invalid() ? nullptr : Train::From(Vehicle::Get(culprit)));
			return true;
		}
	}

	return false;
}

TileIndex RoadVehicle::GetOrderStationLocation(StationID station)
{
	if (station == this->last_station_visited) this->last_station_visited = StationID::Invalid();

	const Station *st = Station::Get(station);
	if (!CanVehicleUseStation(this, st)) {
		/* There is no stop left at the station, so don't even TRY to go there */
		this->IncrementRealOrderIndex();
		return TileIndex{};
	}

	return st->xy;
}

static void StartRoadVehSound(const RoadVehicle *v)
{
	if (!PlayVehicleSound(v, VSE_START)) {
		SoundID s = RoadVehInfo(v->engine_type)->sfx;
		if (s == SND_19_DEPARTURE_OLD_RV_1 && (v->tick_counter & 3) == 0) {
			s = SND_1A_DEPARTURE_OLD_RV_2;
		}
		SndPlayVehicleFx(s, v);
	}
}

struct RoadVehFindData {
	int x;
	int y;
	const Vehicle *veh;
	Vehicle *best;
	uint best_diff;
	Direction dir;
};

static void FindClosestBlockingRoadVeh(Vehicle *v, RoadVehFindData *rvf)
{
	static constexpr DirectionIndexArray<int8_t> dist_x{-4, -8, -4, -1, 4, 8, 4, 1};
	static constexpr DirectionIndexArray<int8_t> dist_y{-4, -1, 4, 8, 4, 1, -4, -8};

	int x_diff = v->x_pos - rvf->x;
	int y_diff = v->y_pos - rvf->y;

	/* Not a close Road vehicle when it's not a road vehicle, in the depot, or ourself. */
	if (v->type != VehicleType::Road || v->IsInDepot() || rvf->veh->First() == v->First()) return;
	/* Nor when it is riding on a train: it is on no road, and a line running
	 * beside one would otherwise have its traffic stopping for the cars on
	 * passing wagons. */
	if (RoadVehicle::From(v)->IsCarried()) return;

	/* Not close when at a different height or when going in a different direction. */
	if (abs(v->z_pos - rvf->veh->z_pos) >= 6 || v->direction != rvf->dir) return;

	/* We 'return' the closest vehicle, in distance and then VehicleID as tie-breaker. */
	uint diff = abs(x_diff) + abs(y_diff);
	if (diff > rvf->best_diff || (diff == rvf->best_diff && v->index > rvf->best->index)) return;

	auto IsCloseOnAxis = [](int dist, int diff) {
		if (dist < 0) return diff > dist && diff <= 0;
		return diff < dist && diff >= 0;
	};

	if (IsCloseOnAxis(dist_x[v->direction], x_diff) && IsCloseOnAxis(dist_y[v->direction], y_diff)) {
		rvf->best = v;
		rvf->best_diff = diff;
	}
}

static RoadVehicle *RoadVehFindCloseTo(RoadVehicle *v, int x, int y, Direction dir, bool update_blocked_ctr = true)
{
	RoadVehFindData rvf;
	RoadVehicle *front = v->First();

	if (front->reverse_ctr != 0) return nullptr;

	rvf.x = x;
	rvf.y = y;
	rvf.dir = dir;
	rvf.veh = v;
	rvf.best_diff = UINT_MAX;

	if (front->state == RVSB_WORMHOLE) {
		for (Vehicle *u : VehiclesOnTile(v->tile)) {
			FindClosestBlockingRoadVeh(u, &rvf);
		}
		for (Vehicle *u : VehiclesOnTile(GetOtherTunnelBridgeEnd(v->tile))) {
			FindClosestBlockingRoadVeh(u, &rvf);
		}
	} else {
		for (Vehicle *u : VehiclesNearTileXY(x, y, 8)) {
			FindClosestBlockingRoadVeh(u, &rvf);
		}
	}

	/* This code protects a roadvehicle from being blocked for ever
	 * If more than 1480 / 74 days a road vehicle is blocked, it will
	 * drive just through it. The ultimate backup-code of TTD.
	 * It can be disabled. */
	if (rvf.best_diff == UINT_MAX) {
		front->blocked_ctr = 0;
		return nullptr;
	}

	if (update_blocked_ctr && ++front->blocked_ctr > 1480) return nullptr;

	return RoadVehicle::From(rvf.best);
}

/**
 * A road vehicle arrives at a station. If it is the first time, create a news item.
 * @param v  Road vehicle that arrived.
 * @param st Station where the road vehicle arrived.
 */
static void RoadVehArrivesAt(const RoadVehicle *v, Station *st)
{
	if (v->IsBus()) {
		/* Check if station was ever visited before */
		if (!st->had_vehicle_of_type.Test(StationVehicleType::Bus)) {
			st->had_vehicle_of_type.Set(StationVehicleType::Bus);
			AddVehicleNewsItem(
				GetEncodedString(RoadTypeIsRoad(v->roadtype) ? STR_NEWS_FIRST_BUS_ARRIVAL : STR_NEWS_FIRST_PASSENGER_TRAM_ARRIVAL, st->index),
				(v->owner == _local_company) ? NewsType::ArrivalCompany : NewsType::ArrivalOther,
				v->index,
				st->index
			);
			AI::NewEvent(v->owner, new ScriptEventStationFirstVehicle(st->index, v->index));
			Game::NewEvent(new ScriptEventStationFirstVehicle(st->index, v->index));
		}
	} else {
		/* Check if station was ever visited before */
		if (!st->had_vehicle_of_type.Test(StationVehicleType::Truck)) {
			st->had_vehicle_of_type.Set(StationVehicleType::Truck);
			AddVehicleNewsItem(
				GetEncodedString(RoadTypeIsRoad(v->roadtype) ? STR_NEWS_FIRST_TRUCK_ARRIVAL : STR_NEWS_FIRST_CARGO_TRAM_ARRIVAL, st->index),
				(v->owner == _local_company) ? NewsType::ArrivalCompany : NewsType::ArrivalOther,
				v->index,
				st->index
			);
			AI::NewEvent(v->owner, new ScriptEventStationFirstVehicle(st->index, v->index));
			Game::NewEvent(new ScriptEventStationFirstVehicle(st->index, v->index));
		}
	}
}

/**
 * This function looks at the vehicle and updates its speed (cur_speed
 * and subspeed) variables. Furthermore, it returns the distance that
 * the vehicle can drive this tick. #Vehicle::GetAdvanceDistance() determines
 * the distance to drive before moving a step on the map.
 * @return distance to drive.
 */
/**
 * The most a road vehicle the player drives from its cab speeds up, 256ths of a unit of its speed (half a km/h) a tick:
 * some 10 km/h a second, a hundred in ten seconds (the player, test5: "the car should accelerate more naturally, it is
 * too abrupt, speed up a little slower"). A light car of a set took the realistic model's power to weight at once.
 */
static constexpr int CAB_MAX_ACCELERATION = 160;

int RoadVehicle::UpdateSpeed()
{
	int accel, min_speed;
	switch (_settings_game.vehicle.roadveh_acceleration_model) {
		default: NOT_REACHED();
		case AccelerationModel::Original:
			accel = this->overtaking != 0 ? 512 : 256;
			min_speed = 0;
			break;

		case AccelerationModel::Realistic:
			accel = this->GetAcceleration() + (this->overtaking != 0 ? 256 : 0);
			min_speed = this->GetAccelerationStatus() == AS_BRAKE ? 0 : 4;
			break;
	}
	if (this->IsCabSteered() && accel > CAB_MAX_ACCELERATION) accel = CAB_MAX_ACCELERATION;
	return this->DoUpdateSpeed(accel, min_speed, this->GetCurrentMaxSpeed());
}

static Direction RoadVehGetNewDirection(const RoadVehicle *v, int x, int y)
{
	static const Direction _roadveh_new_dir[] = {
		Direction::N, Direction::NW, Direction::W, Direction::Invalid,
		Direction::NE, Direction::N, Direction::SW, Direction::Invalid,
		Direction::E, Direction::SE, Direction::S
	};

	x = x - v->x_pos + 1;
	y = y - v->y_pos + 1;

	if ((uint)x > 2 || (uint)y > 2) return v->direction;
	return _roadveh_new_dir[y * 4 + x];
}

static Direction RoadVehGetSlidingDirection(const RoadVehicle *v, int x, int y)
{
	Direction new_dir = RoadVehGetNewDirection(v, x, y);
	Direction old_dir = v->direction;

	if (new_dir == old_dir) return old_dir;
	DirDiff dirdiff = DirDifference(new_dir, old_dir);
	return ChangeDir(old_dir, LimitDirDiff(dirdiff));
}

struct OvertakeData {
	const RoadVehicle *u;
	const RoadVehicle *v;
	TileIndex tile;
	Trackdir trackdir;
};

/**
 * Check if overtaking is possible on a piece of track
 *
 * @param od Information about the tile and the involved vehicles
 * @return true if we have to abort overtaking
 */
static bool CheckRoadBlockedForOvertaking(OvertakeData *od)
{
	if (!HasTileAnyRoadType(od->tile, od->v->compatible_roadtypes)) return true;
	TrackStatus ts = GetTileTrackStatus(od->tile, TransportType::Road, GetRoadTramType(od->v->roadtype));
	TrackBits trackbits = TrackdirBitsToTrackBits(ts.trackdirs);

	/* Track does not continue along overtaking direction || track has junction || levelcrossing is barred */
	if (!ts.trackdirs.Test(od->trackdir) || trackbits.Any({Track::Upper, Track::Lower, Track::Left, Track::Right}) || ts.signals.Any()) return true;

	/* Are there more vehicles on the tile except the two vehicles involved in overtaking */
	return HasVehicleOnTile(od->tile, [&](const Vehicle *v) {
		return v->type == VehicleType::Road && v->First() == v && v != od->u && v != od->v;
	});
}

static void RoadVehCheckOvertake(RoadVehicle *v, RoadVehicle *u)
{
	OvertakeData od;

	od.v = v;
	od.u = u;

	/* Trams can't overtake other trams */
	if (RoadTypeIsTram(v->roadtype)) return;

	/* Don't overtake in stations */
	if (IsTileType(v->tile, TileType::Station) || IsTileType(u->tile, TileType::Station)) return;

	/* For now, articulated road vehicles can't overtake anything. */
	if (v->HasArticulatedPart()) return;

	/* Vehicles are not driving in same direction || direction is not a diagonal direction */
	if (v->direction != u->direction || !IsDiagonalDirection(v->direction)) return;

	/* Check if vehicle is in a road stop, depot, tunnel or bridge or not on a straight road */
	if (v->state >= RVSB_IN_ROAD_STOP || !IsStraightRoadTrackdir(static_cast<Trackdir>(v->state & RVSB_TRACKDIR_MASK))) return;

	/* Can't overtake a vehicle that is moving faster than us. If the vehicle in front is
	 * accelerating, take the maximum speed for the comparison, else the current speed.
	 * Original acceleration always accelerates, so always use the maximum speed. */
	int u_speed = (_settings_game.vehicle.roadveh_acceleration_model == AccelerationModel::Original || u->GetAcceleration() > 0) ? u->GetCurrentMaxSpeed() : u->cur_speed;
	if (u_speed >= v->GetCurrentMaxSpeed() &&
			!u->vehstatus.Test(VehState::Stopped) &&
			u->cur_speed != 0) {
		return;
	}

	od.trackdir = DiagDirToDiagTrackdir(DirToDiagDir(v->direction));

	/* Are the current and the next tile suitable for overtaking?
	 *  - Does the track continue along od.trackdir
	 *  - No junctions
	 *  - No barred levelcrossing
	 *  - No other vehicles in the way
	 */
	od.tile = v->tile;
	if (CheckRoadBlockedForOvertaking(&od)) return;

	od.tile = v->tile + TileOffsByDiagDir(DirToDiagDir(v->direction));
	if (CheckRoadBlockedForOvertaking(&od)) return;

	/* When the vehicle in front of us is stopped we may only take
	 * half the time to pass it than when the vehicle is moving. */
	v->overtaking_ctr = (od.u->cur_speed == 0 || od.u->vehstatus.Test(VehState::Stopped)) ? RV_OVERTAKE_TIMEOUT / 2 : 0;
	v->overtaking = RVSB_DRIVE_SIDE;
}

static void RoadZPosAffectSpeed(RoadVehicle *v, int old_z)
{
	if (old_z == v->z_pos || _settings_game.vehicle.roadveh_acceleration_model != AccelerationModel::Original) return;

	if (old_z < v->z_pos) {
		v->cur_speed = v->cur_speed * 232 / 256; // slow down by ~10%
	} else {
		uint16_t spd = v->cur_speed + 2;
		if (spd <= v->gcache.cached_max_track_speed) v->cur_speed = spd;
	}
}

/**
 * Returns direction to for a road vehicle to take or
 * Trackdir::Invalid if the direction is currently blocked
 * @param v        the Vehicle to do the pathfinding for
 * @param tile     the where to start the pathfinding
 * @param enterdir the direction the vehicle enters the tile from
 * @return the Trackdir to take
 */
static Trackdir RoadFindPathToDest(RoadVehicle *v, TileIndex tile, DiagDirection enterdir)
{
	bool path_found = true;

	TrackStatus ts = GetTileTrackStatus(tile, TransportType::Road, GetRoadTramType(v->roadtype));

	/* Replaces the given trackdir with Trackdir::Invalid when there is red signal for that trackdir. */
	auto FilterRedSignal = [&ts](Trackdir trackdir) {
		if (ts.signals.Test(trackdir)) return Trackdir::Invalid;
		return trackdir;
	};

	if (IsTileType(tile, TileType::Road)) {
		if (IsRoadDepot(tile) && (!IsTileOwner(tile, v->owner) || GetRoadDepotDirection(tile) == enterdir)) {
			/* Road depot owned by another company or with the wrong orientation */
			ts.trackdirs.Reset();
		}
	} else if (IsTileType(tile, TileType::Station) && IsBayRoadStopTile(tile)) {
		/* Standard road stop (drive-through stops are treated as normal road) */

		if (!IsTileOwner(tile, v->owner) || GetBayRoadStopDir(tile) == enterdir || v->HasArticulatedPart()) {
			/* different station owner or wrong orientation or the vehicle has articulated parts */
			ts.trackdirs.Reset();
		} else {
			/* Our station */
			RoadStopType rstype = v->IsBus() ? RoadStopType::Bus : RoadStopType::Truck;

			if (GetRoadStopType(tile) != rstype) {
				/* Wrong station type */
				ts.trackdirs.Reset();
			} else {
				/* Proper station type, check if there is free loading bay */
				if (!_settings_game.pf.roadveh_queue && IsBayRoadStopTile(tile) &&
						!RoadStop::GetByTile(tile, rstype)->HasFreeBay()) {
					/* Station is full and RV queuing is off */
					ts.trackdirs.Reset();
				}
			}
		}
	}
	/* The above lookups should be moved to GetTileTrackStatus in the
	 * future, but that requires more changes to the pathfinder and other
	 * stuff, probably even more arguments to GTTS.
	 */

	/* Remove tracks unreachable from the enter dir */
	ts.trackdirs &= DiagdirReachesTrackdirs(enterdir);
	if (ts.trackdirs.None()) {
		/* If vehicle expected a path, it no longer exists, so invalidate it. */
		if (!v->path.empty()) v->path.clear();
		/* No reachable tracks, so we'll reverse */
		return FilterRedSignal(_road_reverse_table[enterdir]);
	}

	if (v->reverse_ctr != 0) {
		bool reverse = true;
		if (RoadTypeIsTram(v->roadtype)) {
			/* Trams may only reverse on a tile if it contains at least the straight
			 * trackbits or when it is a valid turning tile (i.e. one roadbit) */
			RoadBits rb = GetAnyRoadBits(tile, RoadTramType::Tram);
			RoadBits straight = AxisToRoadBits(DiagDirToAxis(enterdir));
			reverse = rb.All(straight) ||
			          rb == DiagDirToRoadBits(enterdir);
		}
		if (reverse) {
			v->reverse_ctr = 0;
			if (v->tile != tile) {
				return FilterRedSignal(_road_reverse_table[enterdir]);
			}
		}
	}

	if (v->dest_tile == INVALID_TILE) {
		/* We've got no destination, pick a random track */
		return FilterRedSignal(ts.trackdirs.GetNthSetBit(RandomRange(ts.trackdirs.Count())).value());
	}

	/* Only one track to choose between? */
	if (ts.trackdirs.Count() == 1) {
		if (!v->path.empty() && v->path.back().tile == tile) {
			/* Vehicle expected a choice here, invalidate its path. */
			v->path.clear();
		}
		return FilterRedSignal(ts.trackdirs.GetNthSetBit(0).value());
	}

	/* Attempt to follow cached path. */
	if (!v->path.empty()) {
		if (v->path.back().tile != tile) {
			/* Vehicle didn't expect a choice here, invalidate its path. */
			v->path.clear();
		} else {
			Trackdir trackdir = v->path.back().trackdir;

			if (ts.trackdirs.Test(trackdir)) {
				v->path.pop_back();
				return FilterRedSignal(trackdir);
			}

			/* Vehicle expected a choice which is no longer available. */
			v->path.clear();
		}
	}

	Trackdir best_track = YapfRoadVehicleChooseTrack(v, tile, enterdir, ts.trackdirs, path_found, v->path);

	v->HandlePathfindingResult(path_found);

	return FilterRedSignal(best_track);
}

struct RoadDriveEntry {
	uint8_t x, y;
};

#include "table/roadveh_movement.h"

bool RoadVehLeaveDepot(RoadVehicle *v, bool first)
{
	/* Don't leave unless v and following wagons are in the depot. */
	for (const RoadVehicle *u = v; u != nullptr; u = u->Next()) {
		if (u->state != RVSB_IN_DEPOT || u->tile != v->tile) return false;
	}

	DiagDirection dir = GetRoadDepotDirection(v->tile);
	v->direction = DiagDirToDir(dir);

	Trackdir tdir = DiagDirToDiagTrackdir(dir);
	const RoadDriveEntry *rdp = _road_drive_data[GetRoadTramType(v->roadtype)][(to_underlying(_settings_game.vehicle.road_side) << RVS_DRIVE_SIDE) + to_underlying(tdir)];

	int x = TileX(v->tile) * TILE_SIZE + (rdp[RVC_DEPOT_START_FRAME].x & 0xF);
	int y = TileY(v->tile) * TILE_SIZE + (rdp[RVC_DEPOT_START_FRAME].y & 0xF);

	if (first) {
		/* We are leaving a depot, but have to go to the exact same one; re-enter. */
		if (v->current_order.IsType(OT_GOTO_DEPOT) && v->tile == v->dest_tile) {
			VehicleEnterDepot(v);
			return true;
		}

		if (RoadVehFindCloseTo(v, x, y, v->direction, false) != nullptr) return true;

		VehicleServiceInDepot(v);
		v->LeaveUnbunchingDepot();

		StartRoadVehSound(v);

		/* Vehicle is about to leave a depot */
		v->cur_speed = 0;
	}

	v->vehstatus.Reset(VehState::Hidden);
	v->state = to_underlying(tdir);
	v->frame = RVC_DEPOT_START_FRAME;

	v->x_pos = x;
	v->y_pos = y;
	v->UpdatePosition();
	v->UpdateInclination(true, true);

	InvalidateWindowData(WindowClass::VehicleDepot, v->tile);

	return true;
}

/**
 * Put a road vehicle at the mouth of a road stop, about to drive in, as if it
 * had just come off the road onto the stop's tile. Used when a vehicle gets
 * off a train at a station (see road_on_rail.h): from here the ordinary
 * controller drives it into the bay, where it arrives the way any vehicle
 * arrives and loads or unloads by its order.
 *
 * Same recipe as leaving a depot: the piece of road is a straight one along
 * the entry direction, the first frame of it is the tile's edge, and the
 * position comes from the same table the controller reads. The stop is
 * entered here too (RoadStop::Enter()), which is what the tile-entry code
 * would otherwise do on the first frame -- and it will not do it twice, since
 * the state then already says "in a road stop".
 *
 * @param v    the road vehicle, front of its chain, a single vehicle
 * @param tile the road stop tile
 * @param into the direction of travel into the stop, a straight trackdir
 */
static void RoadVehLayChainBehind(RoadVehicle *v, TileIndex tile, DiagDirection behind);

void PlaceRoadVehicleAtStopEntrance(RoadVehicle *v, TileIndex tile, Trackdir into)
{
	assert(IsStationRoadStopTile(tile));

	v->tile = tile;
	v->direction = DiagDirToDir(TrackdirToExitdir(into));
	v->state = to_underlying(into);
	v->frame = RVC_DEFAULT_START_FRAME;
	v->cur_speed = 0;
	v->subspeed = 0;
	v->overtaking = 0;
	v->path.clear();

	const RoadDriveEntry *rdp = _road_drive_data[GetRoadTramType(v->roadtype)][(to_underlying(_settings_game.vehicle.road_side) << RVS_DRIVE_SIDE) + to_underlying(into)];
	v->x_pos = TileX(tile) * TILE_SIZE + (rdp[v->frame].x & 0xF);
	v->y_pos = TileY(tile) * TILE_SIZE + (rdp[v->frame].y & 0xF);

	v->vehstatus.Reset(VehState::Hidden);
	/* Off a wagon, a ship or an aircraft: the picture no longer sits on a deck (Vehicle::draw_offs). */
	v->draw_offs = {};
	RoadStop::GetByTile(tile, GetRoadStopType(tile))->Enter(v);

	v->UpdatePosition();
	v->UpdateInclination(true, true);
	v->UpdateViewport(true, true);
	RoadVehLayChainBehind(v, tile, ReverseDiagDir(TrackdirToExitdir(into)));
}

/**
 * Lay the trailers of a lorry behind it along the road it is driving in from (a road stop it was put at, a road it
 * comes back onto from the fields). Each piece of a road vehicle drives on from wherever it stands and by its own
 * frame, so pieces left on top of each other would stay on top of each other for good; they have to be laid out
 * with the gaps they are to keep. Frames are a pixel apart and a tile is TILE_SIZE of them, so a piece that belongs
 * D pixels behind the entrance stands D pixels back along that road, however many tiles back that is.
 *
 * Where there is no road to stand on -- nothing promises there is any behind a stop -- the chain stays folded into
 * the lorry. That is the one thing this cannot get right, and it comes apart again as the lorry drives away from
 * anything it meets on the way.
 * @param v the lorry, placed on its tile already
 * @param tile its tile
 * @param behind the way from the tile to where the chain is to lie
 */
static void RoadVehLayChainBehind(RoadVehicle *v, TileIndex tile, DiagDirection behind)
{
	Trackdir along = DiagDirToDiagTrackdir(ReverseDiagDir(behind));
	const RoadDriveEntry *back_rdp = _road_drive_data[GetRoadTramType(v->roadtype)][(to_underlying(_settings_game.vehicle.road_side) << RVS_DRIVE_SIDE) + to_underlying(along)];
	TileIndexDiffC step = TileIndexDiffCByDiagDir(behind);

	uint behind_by = 0;
	for (RoadVehicle *u = v->Next(); u != nullptr; u = u->Next()) {
		behind_by += u->Previous()->gcache.cached_veh_length;
		uint tiles_back = (behind_by + TILE_SIZE - 1) / TILE_SIZE;
		uint frame = tiles_back * TILE_SIZE - behind_by;
		TileIndex back_tile = TileAddWrap(tile, (int)tiles_back * step.x, (int)tiles_back * step.y);

		u->direction = v->direction;
		u->overtaking = 0;
		u->vehstatus.Reset(VehState::Hidden);
		u->draw_offs = {};
		if (back_tile == INVALID_TILE || !HasTileAnyRoadType(back_tile, v->compatible_roadtypes)) {
			/* Folded into the piece ahead of it. */
			u->tile = u->Previous()->tile;
			u->state = u->Previous()->state;
			u->frame = u->Previous()->frame;
			u->x_pos = u->Previous()->x_pos;
			u->y_pos = u->Previous()->y_pos;
		} else {
			u->tile = back_tile;
			u->state = to_underlying(along);
			u->frame = frame;
			u->x_pos = TileX(back_tile) * TILE_SIZE + (back_rdp[frame].x & 0xF);
			u->y_pos = TileY(back_tile) * TILE_SIZE + (back_rdp[frame].y & 0xF);
		}
		u->UpdatePosition();
		u->UpdateInclination(true, true);
		u->UpdateViewport(true, true);
	}
}

static Trackdir FollowPreviousRoadVehicle(const RoadVehicle *v, const RoadVehicle *prev, TileIndex tile, DiagDirection entry_dir, bool already_reversed)
{
	if (prev->tile == v->tile && !already_reversed) {
		/* If the previous vehicle is on the same tile as this vehicle is
		 * then it must have reversed. */
		return _road_reverse_table[entry_dir];
	}

	uint8_t prev_state = prev->state;
	Trackdir dir;

	if (prev_state == RVSB_WORMHOLE || prev_state == RVSB_IN_DEPOT) {
		DiagDirection diag_dir = DiagDirection::Invalid;

		if (IsTileType(tile, TileType::TunnelBridge)) {
			diag_dir = GetTunnelBridgeDirection(tile);
		} else if (IsRoadDepotTile(tile)) {
			diag_dir = ReverseDiagDir(GetRoadDepotDirection(tile));
		}

		if (diag_dir == DiagDirection::Invalid) return Trackdir::Invalid;
		dir = DiagDirToDiagTrackdir(diag_dir);
	} else {
		if (already_reversed && (prev->tile != tile || (static_cast<Trackdir>(prev_state) < Trackdir::End && IsReversingRoadTrackdir(static_cast<Trackdir>(prev_state))))) {
			/*
			 * The vehicle has reversed, but did not go straight back.
			 * It immediately turn onto another tile. This means that
			 * the roadstate of the previous vehicle cannot be used
			 * as the direction we have to go with this vehicle.
			 *
			 * Next table is build in the following way:
			 *  - first row for when the vehicle in front went to the northern or
			 *    western tile, second for southern and eastern.
			 *  - columns represent the entry direction.
			 *  - cell values are determined by the Trackdir one has to take from
			 *    the entry dir (column) to the tile in north or south by only
			 *    going over the trackdirs used for turning 90 degrees, i.e.
			 *    TRACKDIR_{UPPER,RIGHT,LOWER,LEFT}_{N,E,S,W}.
			 */
			bool north;
			if (prev->tile != tile) {
				north = prev->tile < tile;
			} else {
				north = static_cast<Trackdir>(prev_state) == Trackdir::RvRev_NW || static_cast<Trackdir>(prev_state) == Trackdir::RvRev_NE;
			}
			static const DiagDirectionIndexArray<Trackdir> reversed_turn_lookup[2] = {
				{ Trackdir::Upper_W, Trackdir::Right_N, Trackdir::Left_N,  Trackdir::Upper_E },
				{ Trackdir::Right_S, Trackdir::Lower_W, Trackdir::Lower_E, Trackdir::Left_S  }};
			dir = reversed_turn_lookup[north ? 0 : 1][ReverseDiagDir(entry_dir)];
		} else if (HasBit(prev_state, RVS_IN_DT_ROAD_STOP)) {
			dir = static_cast<Trackdir>(prev_state & RVSB_ROAD_STOP_TRACKDIR_MASK);
		} else if (static_cast<Trackdir>(prev_state) < Trackdir::End) {
			dir = static_cast<Trackdir>(prev_state);
		} else {
			return Trackdir::Invalid;
		}
	}

	/* Do some sanity checking. */
	static const RoadBits required_roadbits[] = {
		ROAD_X,
		ROAD_Y,
		{RoadBit::NW, RoadBit::NE},
		{RoadBit::SW, RoadBit::SE},
		{RoadBit::NW, RoadBit::SW},
		{RoadBit::NE, RoadBit::SE},
		ROAD_X,
		ROAD_Y,
	};
	RoadBits required = required_roadbits[to_underlying(dir) & 0x07];

	if (!required.Any(GetAnyRoadBits(tile, GetRoadTramType(v->roadtype), true))) {
		dir = Trackdir::Invalid;
	}

	return dir;
}

/**
 * Can a tram track build without destruction on the given tile?
 * @param c the company that would be building the tram tracks
 * @param t the tile to build on.
 * @param rt the tram type to build.
 * @param r the road bits needed.
 * @return true when a track track can be build on 't'
 */
static bool CanBuildTramTrackOnTile(CompanyID c, TileIndex t, RoadType rt, RoadBits r)
{
	/* The 'current' company is not necessarily the owner of the vehicle. */
	AutoRestoreBackup cur_company(_current_company, c);
	return Command<Commands::BuildRoad>::Do(DoCommandFlag::NoWater, t, r, rt, {}, TownID::Invalid()).Succeeded();
}

bool IndividualRoadVehicleController(RoadVehicle *v, const RoadVehicle *prev)
{
	if (v->overtaking != 0)  {
		if (IsTileType(v->tile, TileType::Station)) {
			/* Force us to be not overtaking! */
			v->overtaking = 0;
		} else if (++v->overtaking_ctr >= RV_OVERTAKE_TIMEOUT) {
			/* If overtaking just aborts at a random moment, we can have a out-of-bound problem,
			 *  if the vehicle started a corner. To protect that, only allow an abort of
			 *  overtake if we are on straight roads */
			if (v->state < RVSB_IN_ROAD_STOP && IsStraightRoadTrackdir(static_cast<Trackdir>(v->state))) {
				v->overtaking = 0;
			}
		}
	}

	/* If this vehicle is in a depot and we've reached this point it must be
	 * one of the articulated parts. It will stay in the depot until activated
	 * by the previous vehicle in the chain when it gets to the right place. */
	if (v->IsInDepot()) return true;

	if (v->state == RVSB_WORMHOLE) {
		/* Vehicle is entering a depot or is on a bridge or in a tunnel */
		GetNewVehiclePosResult gp = GetNewVehiclePos(v);

		if (v->IsFrontEngine()) {
			const Vehicle *u = RoadVehFindCloseTo(v, gp.x, gp.y, v->direction);
			if (u != nullptr) {
				v->cur_speed = u->First()->cur_speed;
				return false;
			}
		}

		if (IsTileType(gp.new_tile, TileType::TunnelBridge) && VehicleEnterTile(v, gp.new_tile, gp.x, gp.y).Test(VehicleEnterTileState::EnteredWormhole)) {
			/* Vehicle has just entered a bridge or tunnel */
			v->x_pos = gp.x;
			v->y_pos = gp.y;
			v->UpdatePosition();
			v->UpdateInclination(true, true);
			return true;
		}

		v->x_pos = gp.x;
		v->y_pos = gp.y;
		v->UpdatePosition();
		if (!v->vehstatus.Test(VehState::Hidden)) v->Vehicle::UpdateViewport(true);
		return true;
	}

	/* Get move position data for next frame.
	 * For a drive-through road stop use 'straight road' move data.
	 * In this case v->state is masked to give the road stop entry direction. */
	RoadDriveEntry rd = _road_drive_data[GetRoadTramType(v->roadtype)][(
		(HasBit(v->state, RVS_IN_DT_ROAD_STOP) ? v->state & RVSB_ROAD_STOP_TRACKDIR_MASK : v->state) +
		(to_underlying(_settings_game.vehicle.road_side) << RVS_DRIVE_SIDE)) ^ v->overtaking][v->frame + 1];

	if (rd.x & RDE_NEXT_TILE) {
		DiagDirection diagdir = static_cast<DiagDirection>(rd.x & 3);
		TileIndex tile = v->tile + TileOffsByDiagDir(diagdir);
		Trackdir dir;

		if (v->IsFrontEngine()) {
			/* If this is the front engine, look for the right path. */
			if (HasTileAnyRoadType(tile, v->compatible_roadtypes)) {
				dir = RoadFindPathToDest(v, tile, diagdir);
			} else {
				dir = _road_reverse_table[diagdir];
			}
		} else {
			dir = FollowPreviousRoadVehicle(v, prev, tile, diagdir, false);
		}

		if (dir == Trackdir::Invalid) {
			if (!v->IsFrontEngine()) FatalError("Disconnecting road vehicle.");
			v->cur_speed = 0;
			return false;
		}

again:
		uint start_frame = RVC_DEFAULT_START_FRAME;
		if (IsReversingRoadTrackdir(dir)) {
			/* When turning around we can't be overtaking. */
			v->overtaking = 0;

			/* Turning around */
			if (RoadTypeIsTram(v->roadtype)) {
				/* Determine the road bits the tram needs to be able to turn around
				 * using the 'big' corner loop. */
				RoadBit needed;
				switch (dir) {
					default: NOT_REACHED();
					case Trackdir::RvRev_NE: needed = RoadBit::SW; break;
					case Trackdir::RvRev_SE: needed = RoadBit::NW; break;
					case Trackdir::RvRev_SW: needed = RoadBit::NE; break;
					case Trackdir::RvRev_NW: needed = RoadBit::SE; break;
				}
				if ((v->Previous() != nullptr && v->Previous()->tile == tile) ||
						(v->IsFrontEngine() && IsNormalRoadTile(tile) && !HasRoadWorks(tile) &&
							HasTileAnyRoadType(tile, v->compatible_roadtypes) &&
							GetRoadBits(tile, RoadTramType::Tram).Test(needed))) {
					/*
					 * Taking the 'big' corner for trams only happens when:
					 * - The previous vehicle in this (articulated) tram chain is
					 *   already on the 'next' tile, we just follow them regardless of
					 *   anything. When it is NOT on the 'next' tile, the tram started
					 *   doing a reversing turn when the piece of tram track on the next
					 *   tile did not exist yet. Do not use the big tram loop as that is
					 *   going to cause the tram to split up.
					 * - Or the front of the tram can drive over the next tile.
					 */
				} else if (!v->IsFrontEngine() || !CanBuildTramTrackOnTile(v->owner, tile, v->roadtype, needed) || GetAnyRoadBits(v->tile, RoadTramType::Tram, false).Reset(needed).Any()) {
					/*
					 * Taking the 'small' corner for trams only happens when:
					 * - We are not the from vehicle of an articulated tram.
					 * - Or when the company cannot build on the next tile.
					 *
					 * The 'small' corner means that the vehicle is on the end of a
					 * tram track and needs to start turning there. To do this properly
					 * the tram needs to start at an offset in the tram turning 'code'
					 * for 'big' corners. It furthermore does not go to the next tile,
					 * so that needs to be fixed too.
					 */
					tile = v->tile;
					start_frame = RVC_TURN_AROUND_START_FRAME_SHORT_TRAM;
				} else {
					/* The company can build on the next tile, so wait till they do. */
					v->cur_speed = 0;
					return false;
				}
			} else if (IsNormalRoadTile(v->tile) && GetDisallowedRoadDirections(v->tile).Any()) {
				v->cur_speed = 0;
				return false;
			} else {
				tile = v->tile;
			}
		}

		/* Get position data for first frame on the new tile */
		const RoadDriveEntry *rdp = _road_drive_data[GetRoadTramType(v->roadtype)][(to_underlying(dir) + (to_underlying(_settings_game.vehicle.road_side) << RVS_DRIVE_SIDE)) ^ v->overtaking];

		int x = TileX(tile) * TILE_SIZE + rdp[start_frame].x;
		int y = TileY(tile) * TILE_SIZE + rdp[start_frame].y;

		Direction new_dir = RoadVehGetSlidingDirection(v, x, y);
		if (v->IsFrontEngine()) {
			const Vehicle *u = RoadVehFindCloseTo(v, x, y, new_dir);
			if (u != nullptr) {
				v->cur_speed = u->First()->cur_speed;
				/* We might be blocked, prevent pathfinding rerun as we already know where we are heading to. */
				v->path.emplace_back(dir, tile);
				return false;
			}
		}

		auto vets = VehicleEnterTile(v, tile, x, y);
		if (vets.Test(VehicleEnterTileState::CannotEnter)) {
			if (!IsTileType(tile, TileType::TunnelBridge)) {
				v->cur_speed = 0;
				return false;
			}
			/* Try an about turn to re-enter the previous tile */
			dir = _road_reverse_table[static_cast<DiagDirection>(rd.x & 3)];
			goto again;
		}

		if (IsInsideMM(v->state, RVSB_IN_ROAD_STOP, RVSB_IN_DT_ROAD_STOP_END) && IsTileType(v->tile, TileType::Station)) {
			if (IsReversingRoadTrackdir(dir) && IsInsideMM(v->state, RVSB_IN_ROAD_STOP, RVSB_IN_ROAD_STOP_END)) {
				/* New direction is trying to turn vehicle around.
				 * We can't turn at the exit of a road stop so wait.*/
				v->cur_speed = 0;
				return false;
			}

			/* If we are a drive through road stop and the next tile is of
			 * the same road stop and the next tile isn't this one (i.e. we
			 * are not reversing), then keep the reservation and state.
			 * This way we will not be shortly unregister from the road
			 * stop. It also makes it possible to load when on the edge of
			 * two road stops; otherwise you could get vehicles that should
			 * be loading but are not actually loading. */
			if (IsDriveThroughStopTile(v->tile) &&
					RoadStop::IsDriveThroughRoadStopContinuation(v->tile, tile) &&
					v->tile != tile) {
				/* So, keep 'our' state */
				dir = static_cast<Trackdir>(v->state);
			} else if (IsStationRoadStop(v->tile)) {
				/* We're not continuing our drive through road stop, so leave. */
				RoadStop::GetByTile(v->tile, GetRoadStopType(v->tile))->Leave(v);
			}
		}

		if (!vets.Test(VehicleEnterTileState::EnteredWormhole)) {
			TileIndex old_tile = v->tile;

			v->tile = tile;
			v->state = (uint8_t)dir;
			v->frame = start_frame;
			RoadTramType rtt = GetRoadTramType(v->roadtype);
			if (GetRoadType(old_tile, rtt) != GetRoadType(tile, rtt)) {
				if (v->IsFrontEngine()) {
					RoadVehUpdateCache(v);
				}
				v->First()->CargoChanged();
			}
		}
		if (new_dir != v->direction) {
			v->direction = new_dir;
			if (_settings_game.vehicle.roadveh_acceleration_model == AccelerationModel::Original) v->cur_speed -= v->cur_speed >> 2;
		}
		v->x_pos = x;
		v->y_pos = y;
		v->UpdatePosition();
		RoadZPosAffectSpeed(v, v->UpdateInclination(true, true));
		return true;
	}

	if (rd.x & RDE_TURNED) {
		/* Vehicle has finished turning around, it will now head back onto the same tile */
		Trackdir dir;
		uint turn_around_start_frame = RVC_TURN_AROUND_START_FRAME;

		if (RoadTypeIsTram(v->roadtype) && !IsRoadDepotTile(v->tile) && GetAnyRoadBits(v->tile, RoadTramType::Tram, true).Count() == 1) {
			/*
			 * The tram is turning around with one tram 'roadbit'. This means that
			 * it is using the 'big' corner 'drive data'. However, to support the
			 * trams to take a small corner, there is a 'turned' marker in the middle
			 * of the turning 'drive data'. When the tram took the long corner, we
			 * will still use the 'big' corner drive data, but we advance it one
			 * frame. We furthermore set the driving direction so the turning is
			 * going to be properly shown.
			 */
			turn_around_start_frame = RVC_START_FRAME_AFTER_LONG_TRAM;
			switch (static_cast<DiagDirection>(rd.x & 0x3)) {
				default: NOT_REACHED();
				case DiagDirection::NW: dir = Trackdir::RvRev_SE; break;
				case DiagDirection::NE: dir = Trackdir::RvRev_SW; break;
				case DiagDirection::SE: dir = Trackdir::RvRev_NW; break;
				case DiagDirection::SW: dir = Trackdir::RvRev_NE; break;
			}
		} else {
			if (v->IsFrontEngine()) {
				/* If this is the front engine, look for the right path. */
				dir = RoadFindPathToDest(v, v->tile, (DiagDirection)(rd.x & 3));
			} else {
				dir = FollowPreviousRoadVehicle(v, prev, v->tile, (DiagDirection)(rd.x & 3), true);
			}
		}

		if (dir == Trackdir::Invalid) {
			v->cur_speed = 0;
			return false;
		}

		const RoadDriveEntry *rdp = _road_drive_data[GetRoadTramType(v->roadtype)][(to_underlying(_settings_game.vehicle.road_side) << RVS_DRIVE_SIDE) + to_underlying(dir)];

		int x = TileX(v->tile) * TILE_SIZE + rdp[turn_around_start_frame].x;
		int y = TileY(v->tile) * TILE_SIZE + rdp[turn_around_start_frame].y;

		Direction new_dir = RoadVehGetSlidingDirection(v, x, y);
		if (v->IsFrontEngine()) {
			const Vehicle *u = RoadVehFindCloseTo(v, x, y, new_dir);
			if (u != nullptr) {
				v->cur_speed = u->First()->cur_speed;
				/* We might be blocked, prevent pathfinding rerun as we already know where we are heading to. */
				v->path.emplace_back(dir, v->tile);
				return false;
			}
		}

		auto vets = VehicleEnterTile(v, v->tile, x, y);
		if (vets.Test(VehicleEnterTileState::CannotEnter)) {
			v->cur_speed = 0;
			return false;
		}

		v->state = to_underlying(dir);
		v->frame = turn_around_start_frame;

		if (new_dir != v->direction) {
			v->direction = new_dir;
			if (_settings_game.vehicle.roadveh_acceleration_model == AccelerationModel::Original) v->cur_speed -= v->cur_speed >> 2;
		}

		v->x_pos = x;
		v->y_pos = y;
		v->UpdatePosition();
		RoadZPosAffectSpeed(v, v->UpdateInclination(true, true));
		return true;
	}

	/* This vehicle is not in a wormhole and it hasn't entered a new tile. If
	 * it's on a depot tile, check if it's time to activate the next vehicle in
	 * the chain yet. */
	if (v->Next() != nullptr && IsRoadDepotTile(v->tile)) {
		if (v->frame == v->gcache.cached_veh_length + RVC_DEPOT_START_FRAME) {
			RoadVehLeaveDepot(v->Next(), false);
		}
	}

	/* Calculate new position for the vehicle */
	int x = (v->x_pos & ~15) + (rd.x & 15);
	int y = (v->y_pos & ~15) + (rd.y & 15);

	Direction new_dir = RoadVehGetSlidingDirection(v, x, y);

	if (v->IsFrontEngine() && !IsInsideMM(v->state, RVSB_IN_ROAD_STOP, RVSB_IN_ROAD_STOP_END)) {
		/* Vehicle is not in a road stop.
		 * Check for another vehicle to overtake */
		RoadVehicle *u = RoadVehFindCloseTo(v, x, y, new_dir);

		if (u != nullptr) {
			u = u->First();
			/* There is a vehicle in front overtake it if possible */
			if (v->overtaking == 0) RoadVehCheckOvertake(v, u);
			if (v->overtaking == 0) v->cur_speed = u->cur_speed;

			/* In case an RV is stopped in a road stop, why not try to load? */
			if (v->cur_speed == 0 && IsInsideMM(v->state, RVSB_IN_DT_ROAD_STOP, RVSB_IN_DT_ROAD_STOP_END) &&
					v->current_order.ShouldStopAtStation(v, GetStationIndex(v->tile)) &&
					v->owner == GetTileOwner(v->tile) && !v->current_order.IsType(OT_LEAVESTATION) &&
					GetRoadStopType(v->tile) == (v->IsBus() ? RoadStopType::Bus : RoadStopType::Truck)) {
				Station *st = Station::GetByTile(v->tile);
				v->last_station_visited = st->index;
				RoadVehArrivesAt(v, st);
				v->BeginLoading();
				TriggerRoadStopRandomisation(st, v->tile, StationRandomTrigger::VehicleArrives);
				TriggerRoadStopAnimation(st, v->tile, StationAnimationTrigger::VehicleArrives);
			}
			return false;
		}
	}

	Direction old_dir = v->direction;
	if (new_dir != old_dir) {
		v->direction = new_dir;
		if (_settings_game.vehicle.roadveh_acceleration_model == AccelerationModel::Original) v->cur_speed -= v->cur_speed >> 2;

		/* Delay the vehicle in curves by making it require one additional frame per turning direction (two in total).
		 * A vehicle has to spend at least 9 frames on a tile, so the following articulated part can follow.
		 * (The following part may only be one tile behind, and the front part is moved before the following ones.)
		 * The short (inner) curve has 8 frames, this elongates it to 10. */
		v->UpdateViewport(true, true);
		return true;
	}

	/* If the vehicle is in a normal road stop and the frame equals the stop frame OR
	 * if the vehicle is in a drive-through road stop and this is the destination station
	 * and it's the correct type of stop (bus or truck) and the frame equals the stop frame...
	 * (the station test and stop type test ensure that other vehicles, using the road stop as
	 * a through route, do not stop) */
	if (v->IsFrontEngine() && ((IsInsideMM(v->state, RVSB_IN_ROAD_STOP, RVSB_IN_ROAD_STOP_END) &&
			_road_stop_stop_frame[v->state - RVSB_IN_ROAD_STOP + (to_underlying(_settings_game.vehicle.road_side) << RVS_DRIVE_SIDE)] == v->frame) ||
			(IsInsideMM(v->state, RVSB_IN_DT_ROAD_STOP, RVSB_IN_DT_ROAD_STOP_END) &&
			v->current_order.ShouldStopAtStation(v, GetStationIndex(v->tile)) &&
			v->owner == GetTileOwner(v->tile) &&
			GetRoadStopType(v->tile) == (v->IsBus() ? RoadStopType::Bus : RoadStopType::Truck) &&
			v->frame == RVC_DRIVE_THROUGH_STOP_FRAME))) {

		RoadStop *rs = RoadStop::GetByTile(v->tile, GetRoadStopType(v->tile));
		Station *st = Station::GetByTile(v->tile);

		/* Vehicle is at the stop position (at a bay) in a road stop.
		 * Note, if vehicle is loading/unloading it has already been handled,
		 * so if we get here the vehicle has just arrived or is just ready to leave. */
		if (!HasBit(v->state, RVS_ENTERED_STOP)) {
			/* Vehicle has arrived at a bay in a road stop */

			if (IsDriveThroughStopTile(v->tile)) {
				TileIndex next_tile = TileAddByDir(v->tile, v->direction);

				/* Check if next inline bay is free and has compatible road. */
				if (RoadStop::IsDriveThroughRoadStopContinuation(v->tile, next_tile) && HasTileAnyRoadType(next_tile, v->compatible_roadtypes)) {
					v->frame++;
					v->x_pos = x;
					v->y_pos = y;
					v->UpdatePosition();
					RoadZPosAffectSpeed(v, v->UpdateInclination(true, false));
					return true;
				}
			}

			rs->SetEntranceBusy(false);
			SetBit(v->state, RVS_ENTERED_STOP);

			v->last_station_visited = st->index;

			if (IsDriveThroughStopTile(v->tile) || (v->current_order.IsType(OT_GOTO_STATION) && v->current_order.GetDestination() == st->index)) {
				RoadVehArrivesAt(v, st);
				v->BeginLoading();
				TriggerRoadStopRandomisation(st, v->tile, StationRandomTrigger::VehicleArrives);
				TriggerRoadStopAnimation(st, v->tile, StationAnimationTrigger::VehicleArrives);
				return false;
			}
		} else {
			/* Vehicle is ready to leave a bay in a road stop */
			if (rs->IsEntranceBusy()) {
				/* Road stop entrance is busy, so wait as there is nowhere else to go */
				v->cur_speed = 0;
				return false;
			}
			if (v->current_order.IsType(OT_LEAVESTATION)) v->current_order.Free();
		}

		if (IsBayRoadStopTile(v->tile)) rs->SetEntranceBusy(true);

		StartRoadVehSound(v);
		SetWindowWidgetDirty(WindowClass::VehicleView, v->index, WID_VV_START_STOP);
	}

	/* Check tile position conditions - i.e. stop position in depot,
	 * entry onto bridge or into tunnel */
	auto vets = VehicleEnterTile(v, v->tile, x, y);
	if (vets.Test(VehicleEnterTileState::CannotEnter)) {
		v->cur_speed = 0;
		return false;
	}

	if (v->current_order.IsType(OT_LEAVESTATION) && IsDriveThroughStopTile(v->tile)) {
		v->current_order.Free();
	}

	/* Move to next frame unless vehicle arrived at a stop position
	 * in a depot or entered a tunnel/bridge */
	if (!vets.Test(VehicleEnterTileState::EnteredWormhole)) v->frame++;
	v->x_pos = x;
	v->y_pos = y;
	v->UpdatePosition();
	RoadZPosAffectSpeed(v, v->UpdateInclination(false, true));
	return true;
}

/**
 * Whether a road vehicle driven freely from its cab (cab_drive.h) may go onto a tile: land, fields, trees (it drives
 * through them), roads and rails (over them anywhere, not only at a level crossing: the player, 21. 10.), the end of
 * a bridge of rails or of a road along it (up its ramp, the player 26. 10.: "by car over the railway one, off-road");
 * not a house or any building (it stops there, the player), water, a steep slope, a tunnel or a depot.
 * @param enterdir the way it comes onto it, DiagDirection::Invalid not across an edge
 */
static bool RoadVehFreeCanEnter(TileIndex tile, DiagDirection enterdir)
{
	switch (GetTileType(tile)) {
		case TileType::TunnelBridge:
			/* A tunnel's end only towards its portal, to go in (RoadVehFreeTunnelStep()), a road's and a railway's alike. */
			if (IsTunnel(tile)) return GetTunnelBridgeTransportType(tile) != TransportType::Water && enterdir == GetTunnelBridgeDirection(tile);
			return GetTunnelBridgeTransportType(tile) != TransportType::Water && enterdir != DiagDirection::Invalid &&
					DiagDirToAxis(enterdir) == DiagDirToAxis(GetTunnelBridgeDirection(tile));
		case TileType::Clear:
		case TileType::Trees:
			return !IsSteepSlope(GetTileSlope(tile));
		case TileType::Railway:
			return IsPlainRail(tile) && !IsSteepSlope(GetTileSlope(tile));
		case TileType::Road:
			return (IsNormalRoad(tile) || IsLevelCrossing(tile)) && HasTileRoadType(tile, RoadTramType::Road);
		case TileType::Station:
			return IsDriveThroughStopTile(tile) && HasTileRoadType(tile, RoadTramType::Road);
		case TileType::Object:
			return IsObjectType(tile, OBJECT_OWNED_LAND);
		default:
			return false;
	}
}

/**
 * Whether a road vehicle driven freely from its cab may go from a tile of an industry onto another tile of it: about
 * its yard and out of it (one given there, CmdBuildYardRoadVehicle()), not into an industry from outside.
 */
static bool RoadVehFreeInYard(TileIndex from, TileIndex to)
{
	return IsTileType(from, TileType::Industry) && IsTileType(to, TileType::Industry) && GetIndustryIndex(from) == GetIndustryIndex(to);
}

/**
 * For the record of a vehicle that stands while driven from its cab (cab_view_gui.cpp, jizda.log): the tile a unit
 * along its heading, and whether it may go onto it.
 */
std::string DescribeRoadVehFreeAhead(const Vehicle *v)
{
	if (v->type != VehicleType::Road || !v->cab_free) return "-";
	const int way = v->cab_reverse ? -1 : 1;
	const int32_t px = v->cab_px + way * CabCos(v->cab_yaw), py = v->cab_py + way * CabSin(v->cab_yaw);
	const int x = px / CAB_SUBUNIT, y = py / CAB_SUBUNIT;
	if (px < 0 || py < 0 || x < static_cast<int>(TILE_SIZE) || y < static_cast<int>(TILE_SIZE) ||
			x >= static_cast<int>(Map::MaxX() * TILE_SIZE) || y >= static_cast<int>(Map::MaxY() * TILE_SIZE)) {
		return "kraj mapy";
	}
	const TileIndex tile = TileVirtXY(x, y);
	if (tile == v->tile) return fmt::format("stejna dlazdice {},{}", TileX(tile), TileY(tile));
	return fmt::format("dlazdice {},{} typu {}{} {}", TileX(tile), TileY(tile), to_underlying(GetTileType(tile)),
			IsRoadDepotTile(tile) ? " (depo)" : "", RoadVehFreeCanEnter(tile, DiagdirBetweenTiles(v->tile, tile)) || RoadVehFreeInYard(v->tile, tile) ? "lze vjet" : "NELZE VJET");
}

/**
 * A road vehicle driven freely and asked back to its orders comes onto a road's end: into the lane its orders choose
 * there, at the tile's edge, as if it had come along that road.
 * @param tile the tile it comes onto
 * @param enterdir the way it comes onto it
 * @return whether it is on the road again
 */
static bool RoadVehRejoinRoad(RoadVehicle *v, TileIndex tile, DiagDirection enterdir)
{
	/* Or straight into a road tunnel (RoadVehFreeIntoTunnel()): the game drives it through. */
	const bool tunnel = IsTileType(tile, TileType::TunnelBridge) && IsTunnel(tile) && GetTunnelBridgeTransportType(tile) == TransportType::Road &&
			GetTunnelBridgeDirection(tile) == enterdir && HasTileRoadType(tile, RoadTramType::Road);
	if (!tunnel && (!IsTileType(tile, TileType::Road) || !(IsNormalRoad(tile) || IsLevelCrossing(tile)))) return false;
	if (!GetAnyRoadBits(tile, RoadTramType::Road).Any(DiagDirToRoadBits(ReverseDiagDir(enterdir)))) return false;
	TrackdirBits reachable = GetTileTrackStatus(tile, TransportType::Road, RoadTramType::Road).trackdirs & DiagdirReachesTrackdirs(enterdir);
	if (reachable.None()) return false;

	v->cab_free = false;
	v->cab_rejoin = false;
	v->cab_reverse = false;
	v->cab_turn = Vehicle::CAB_TURN_NONE;
	v->path.clear();
	Trackdir td = RoadFindPathToDest(v, tile, enterdir);
	if (td == Trackdir::Invalid || !reachable.Test(td)) td = reachable.GetNthSetBit(0).value();

	v->tile = tile;
	v->direction = DiagDirToDir(enterdir);
	v->state = to_underlying(td);
	v->frame = RVC_DEFAULT_START_FRAME;
	v->overtaking = 0;
	const RoadDriveEntry *rdp = _road_drive_data[GetRoadTramType(v->roadtype)][(to_underlying(_settings_game.vehicle.road_side) << RVS_DRIVE_SIDE) + to_underlying(td)];
	v->x_pos = TileX(tile) * TILE_SIZE + (rdp[v->frame].x & 0xF);
	v->y_pos = TileY(tile) * TILE_SIZE + (rdp[v->frame].y & 0xF);
	v->UpdatePosition();
	RoadZPosAffectSpeed(v, v->UpdateInclination(true, true));
	/* Its trailers behind it on the road it comes onto, on the road again themselves. */
	for (RoadVehicle *u = v->Next(); u != nullptr; u = u->Next()) {
		u->cab_free = false;
		u->cab_rejoin = false;
	}
	RoadVehLayChainBehind(v, tile, ReverseDiagDir(enterdir));
	Debug(misc, 5, "road vehicle {} back on the road at {},{} trackdir {}", v->unitnumber, TileX(tile), TileY(tile), to_underlying(td));
	return true;
}

/**
 * The deck of the bridge over a tile, for a road vehicle driven freely from its cab that is up there: as high as the
 * deck already, or up the bridge's ramp to it (not on the road under the bridge). -1 none.
 */
static int RoadVehFreeBridgeDeck(const RoadVehicle *v, TileIndex tile)
{
	if (!IsBridgeAbove(tile)) return -1;
	const int deck = GetBridgePixelHeight(GetSouthernBridgeEnd(tile));
	return v->z_pos >= deck - TILE_HEIGHT / 2 ? deck : -1;
}

/** The height of a piece of a road vehicle driven freely from its cab, where it now is: on a bridge's deck, or on the ground (its ramp). */
static int RoadVehFreeHeight(RoadVehicle *u)
{
	const int deck = RoadVehFreeBridgeDeck(u, u->tile);
	if (deck < 0) return u->UpdateInclination(true, true);
	const int old_z = u->z_pos;
	u->z_pos = deck;
	u->gv_flags.Reset({GroundVehicleFlag::GoingUp, GroundVehicleFlag::GoingDown});
	u->UpdateViewport(true, true);
	return old_z;
}

/**
 * Whether a world point lies in the tube of a tunnel between its ends, not on them: of the tunnel one of whose ends is
 * given (a road vehicle or a ship driven freely through it, RoadVehFreeTunnelStep(), ShipFreeController()).
 */
bool CabInTunnelSpan(TileIndex end, int x, int y)
{
	if (!IsValidTile(end) || !IsTunnelTile(end)) return false;
	const TileIndex other = GetOtherTunnelEnd(end);
	const TileIndex t = TileVirtXY(x, y);
	if (t == end || t == other) return false;
	if (DiagDirToAxis(GetTunnelBridgeDirection(end)) == Axis::X) {
		return TileY(t) == TileY(end) && TileX(t) > std::min(TileX(end), TileX(other)) && TileX(t) < std::max(TileX(end), TileX(other));
	}
	return TileX(t) == TileX(end) && TileY(t) > std::min(TileY(end), TileY(other)) && TileY(t) < std::max(TileY(end), TileY(other));
}

/** How far across a tunnel's tube from its middle a point is, world units (of the tunnel one of whose ends is given). */
int CabTubeAcross(TileIndex end, int x, int y)
{
	const int mid = TILE_SIZE / 2;
	return DiagDirToAxis(GetTunnelBridgeDirection(end)) == Axis::X ? y - static_cast<int>(TileY(end) * TILE_SIZE) - mid : x - static_cast<int>(TileX(end) * TILE_SIZE) - mid;
}

/**
 * A piece of a road vehicle driven freely, in the tube of a tunnel (CabInTunnelSpan()) or out of it: hidden in it
 * as the game hides what goes through a tunnel, its tile the end it went in by, on the floor's height; out of it, shown
 * again. Steered in it as anywhere, between its walls (the player, test5: "I want to steer the car in the tunnel").
 * @return whether it is in the tube
 */
static bool RoadVehFreeInTube(RoadVehicle *u, TileIndex end)
{
	if (!CabInTunnelSpan(end, u->x_pos, u->y_pos)) {
		u->vehstatus.Reset(VehState::Hidden);
		return false;
	}
	u->vehstatus.Set(VehState::Hidden);
	u->tile = end;
	/* The floor: the end's lower edge, as the game's vehicles in a tunnel go (GetSlopePixelZ() of a tunnel's end). */
	u->z_pos = GetTilePixelZ(end);
	u->gv_flags.Reset({GroundVehicleFlag::GoingUp, GroundVehicleFlag::GoingDown});
	u->UpdatePosition();
	u->UpdateViewport(true, true);
	return true;
}

/**
 * The trailers of a lorry driven freely from its cab (cab_drive.h), pulled after it: each piece sits the length of
 * the piece before it behind that piece's position, on the line to it, and points at it (the player: "let the
 * trailers off the road too"). Nothing of the ground stops a trailer; it goes where its lorry went.
 */
static void RoadVehPullChain(RoadVehicle *v)
{
	for (RoadVehicle *u = v->Next(); u != nullptr; u = u->Next()) {
		const RoadVehicle *prev = RoadVehicle::From(u->Previous());
		/* Moved by the game in the meantime: the exact position anew. */
		if (u->cab_px / CAB_SUBUNIT != u->x_pos || u->cab_py / CAB_SUBUNIT != u->y_pos) {
			u->cab_px = u->x_pos * CAB_SUBUNIT + CAB_SUBUNIT / 2;
			u->cab_py = u->y_pos * CAB_SUBUNIT + CAB_SUBUNIT / 2;
		}
		int64_t dx = static_cast<int64_t>(prev->cab_px) - u->cab_px, dy = static_cast<int64_t>(prev->cab_py) - u->cab_py;
		int64_t sq = dx * dx + dy * dy;
		if (sq == 0) continue;
		int64_t want = static_cast<int64_t>(prev->gcache.cached_veh_length) * CAB_SUBUNIT;
		if (sq > static_cast<int64_t>(UINT32_MAX)) {
			/* Far apart (a piece the game put elsewhere): snapped to the piece ahead. */
			u->cab_px = prev->cab_px;
			u->cab_py = prev->cab_py;
		} else {
			int64_t len = IntSqrt(static_cast<uint32_t>(sq));
			if (len == 0) continue;
			u->cab_px = static_cast<int32_t>(prev->cab_px - dx * want / len);
			u->cab_py = static_cast<int32_t>(prev->cab_py - dy * want / len);
			/* Pointing at the piece ahead: the heading whose step goes furthest along the line to it. */
			int best = u->cab_yaw;
			int64_t best_dot = INT64_MIN;
			for (int yaw = 0; yaw < CAB_YAW_TURN; yaw++) {
				int64_t dot = dx * CabCos(yaw) + dy * CabSin(yaw);
				if (dot > best_dot) {
					best_dot = dot;
					best = yaw;
				}
			}
			u->cab_yaw = static_cast<uint8_t>(best);
			u->direction = CabYawToDirection(best);
		}
		int x = Clamp(u->cab_px / CAB_SUBUNIT, 0, static_cast<int>(Map::MaxX() * TILE_SIZE) - 1);
		int y = Clamp(u->cab_py / CAB_SUBUNIT, 0, static_cast<int>(Map::MaxY() * TILE_SIZE) - 1);
		/* Through a tunnel after its lorry (RoadVehFreeTunnelStep()): the tunnel the lorry is in or at, or the one it is in. */
		const TileIndex was = u->tile;
		u->x_pos = x;
		u->y_pos = y;
		if ((IsTunnelTile(v->tile) && RoadVehFreeInTube(u, v->tile)) || (IsValidTile(was) && IsTunnelTile(was) && RoadVehFreeInTube(u, was))) continue;
		/* Out of the game's way through a bridge or a tunnel (the lorry driven freely once out of it, its trailer still
		 * in it): no longer in its wormhole, or the game would ask the bridge under it how fast it may go, and there is
		 * none (the player's crash of test9, GetBridgeType() while driving a car). Along the piece ahead of it. */
		if (u->state == RVSB_WORMHOLE) {
			u->state = prev->state != RVSB_WORMHOLE ? prev->state : to_underlying(DiagDirToDiagTrackdir(DirToDiagDir(u->direction)));
		}
		u->tile = TileVirtXY(x, y);
		u->UpdatePosition();
		RoadVehFreeHeight(u);
		u->UpdateViewport(true, true);
	}
}

/**
 * A unit of a road vehicle driven freely through a tunnel, a road's or a railway's (the player, test5: "in the car I
 * could not drive into the tunnel for the cars nor for the trains", "yes, the cars go into the railway's tunnel", "I
 * want to steer the car in the tunnel"): the game has no way of a road vehicle through a railway's tunnel, so it goes
 * on its own -- hidden in the tube at its floor's height, steered as anywhere between its walls (it stands at a wall),
 * out at either end. Its tile the end it went in by while in the tube, as the game's vehicles in a tunnel have.
 * @return false at a wall: it stands, and may turn
 */
static bool RoadVehFreeTunnelStep(RoadVehicle *v)
{
	const TileIndex end = v->tile;
	const int way = v->cab_reverse ? -1 : 1;
	const int32_t px = v->cab_px + way * CabCos(v->cab_yaw), py = v->cab_py + way * CabSin(v->cab_yaw);
	const int x = px / CAB_SUBUNIT, y = py / CAB_SUBUNIT;
	/* Its walls; out of an end only within them (the portal's face beside the opening). */
	if (std::abs(CabTubeAcross(end, x, y)) > CAB_TUBE_REACH) return false;
	v->cab_px = px;
	v->cab_py = py;
	v->x_pos = x;
	v->y_pos = y;
	v->direction = CabYawToDirection(v->cab_yaw);
	if (!RoadVehFreeInTube(v, end)) {
		/* Out: on the end it came to, shown, on the ground again. */
		v->tile = TileVirtXY(v->x_pos, v->y_pos);
		v->UpdatePosition();
		RoadVehFreeHeight(v);
	}
	RoadVehPullChain(v);
	return true;
}

/**
 * A unit along the heading of a road vehicle driven freely from its cab (cab_drive.h), its trailers after it; going
 * backwards (Vehicle::cab_reverse) a unit against it, still facing along it, its trailers pushed back on their line.
 * @return false when it may not go on: it stands, and may turn
 */
static bool RoadVehFreeStep(RoadVehicle *v)
{
	/* In a tunnel's tube: along it (RoadVehFreeTunnelStep()). */
	if (v->vehstatus.Test(VehState::Hidden) && IsTunnelTile(v->tile)) return RoadVehFreeTunnelStep(v);
	const int way = v->cab_reverse ? -1 : 1;
	int32_t px = v->cab_px + way * CabCos(v->cab_yaw), py = v->cab_py + way * CabSin(v->cab_yaw);
	int x = px / CAB_SUBUNIT, y = py / CAB_SUBUNIT;
	/* Not off the map, nor onto its outer tiles. */
	if (px < 0 || py < 0 || x < static_cast<int>(TILE_SIZE) || y < static_cast<int>(TILE_SIZE) ||
			x >= static_cast<int>(Map::MaxX() * TILE_SIZE) || y >= static_cast<int>(Map::MaxY() * TILE_SIZE)) {
		return false;
	}
	TileIndex tile = TileVirtXY(x, y);
	bool new_tile = tile != v->tile;
	if (new_tile) {
		DiagDirection enterdir = DiagdirBetweenTiles(v->tile, tile);
		/* Along a bridge's deck, whatever is under it; off its side or its ends only where the ground is (its ramp):
		 * the railings. */
		const bool on_deck = RoadVehFreeBridgeDeck(v, v->tile) >= 0;
		const bool along_deck = RoadVehFreeBridgeDeck(v, tile) >= 0 && enterdir != DiagDirection::Invalid && DiagDirToAxis(enterdir) == GetBridgeAxis(tile);
		if (on_deck && !along_deck && !(IsBridgeTile(tile) && RoadVehFreeCanEnter(tile, enterdir))) return false;
		if (!along_deck && v->cab_rejoin && enterdir != DiagDirection::Invalid && RoadVehRejoinRoad(v, tile, enterdir)) return true;
		/* Straight into a road tunnel: on its road, the game drives it through, and out of it the arrows take the wheel
		 * again (CabArrows::Drive(): not on a tunnel's tile, CabCanDriveFreely()). Driven freely it stood at the portal
		 * (the player, test5: "in the car I could not drive into the tunnel"). */
		if (!along_deck && enterdir != DiagDirection::Invalid && IsTileType(tile, TileType::TunnelBridge) && IsTunnel(tile) && RoadVehRejoinRoad(v, tile, enterdir)) return true;
		/* From a tunnel's end through its portal into its tube (RoadVehFreeTunnelStep()): through its opening, not its face. */
		if (IsTunnelTile(v->tile) && enterdir == GetTunnelBridgeDirection(v->tile) && CabInTunnelSpan(v->tile, x, y)) {
			if (std::abs(CabTubeAcross(v->tile, x, y)) > CAB_TUBE_REACH) return false;
			v->cab_px = px;
			v->cab_py = py;
			v->x_pos = x;
			v->y_pos = y;
			v->direction = CabYawToDirection(v->cab_yaw);
			RoadVehFreeInTube(v, v->tile);
			RoadVehPullChain(v);
			return true;
		}
		if (!along_deck && !RoadVehFreeCanEnter(tile, enterdir) && !RoadVehFreeInYard(v->tile, tile)) return false;
		v->tile = tile;
	}
	v->cab_px = px;
	v->cab_py = py;
	v->direction = CabYawToDirection(v->cab_yaw);
	v->x_pos = x;
	v->y_pos = y;
	v->UpdatePosition();
	RoadZPosAffectSpeed(v, RoadVehFreeHeight(v));
	RoadVehPullChain(v);
	return true;
}

/**
 * A tick of a road vehicle driven freely from its cab (cab_drive.h): as far along its heading as its speed takes it,
 * standing where it may not go. Its orders wait.
 */
static void RoadVehFreeController(RoadVehicle *v)
{
	/* Moved by the game in the meantime (out of its depot, a game of an older version): the exact position anew. */
	if (v->cab_px / CAB_SUBUNIT != v->x_pos || v->cab_py / CAB_SUBUNIT != v->y_pos) {
		v->cab_px = v->x_pos * CAB_SUBUNIT + CAB_SUBUNIT / 2;
		v->cab_py = v->y_pos * CAB_SUBUNIT + CAB_SUBUNIT / 2;
	}
	v->ShowVisualEffect();
	int j = v->UpdateSpeed();
	int adv_spd = v->GetAdvanceDistance();
	bool blocked = false;
	while (j >= adv_spd) {
		j -= adv_spd;
		if (!RoadVehFreeStep(v)) {
			blocked = true;
			break;
		}
		if (!v->cab_free) break; // back on the road
		adv_spd = v->GetAdvanceDistance();
	}
	if (blocked) {
		/* At a house, the water, the rails: it stands, and turns there. */
		v->cur_speed = 0;
		v->subspeed = 0;
	}
	v->SetLastSpeed();
	v->UpdateViewport(false, false);
	if (v->progress == 0) v->progress = blocked ? adv_spd - 1 : j;
}

/**
 * A road vehicle like one of the sets standing in an industry's yard (the farm's Zetor and its wheelbarrow,
 * ThreeDIndustryTileParts::vehicles; the horse by the forest's cabin) or by a building on its event's days (the horse on
 * the stadium's pitch), the company's for nothing (the player, 26. 10.: "with E I take the wheelbarrow
 * and drive; the Zetor a vehicle by E too"): it stands where that one stands, the way it faces, off the road and
 * driven from its cab already (cab_drive.h), stopped till it is driven off; its trailers behind it. The one of the
 * yard stays there (the player: "the wheelbarrow may spawn again").
 * @param flags operation to perform
 * @param tile a tile of the industry it stands at, or the building's tile it stands on
 * @param eid the engine of the vehicle
 * @param px where it stands, x, CAB_SUBUNIT of a unit
 * @param py and y
 * @param yaw the way it faces, 128ths of a turn (cab_drive.h)
 * @return the cost (none) and the new vehicle, or an error
 */
std::tuple<CommandCost, VehicleID> CmdBuildYardRoadVehicle(DoCommandFlags flags, TileIndex tile, EngineID eid, int32_t px, int32_t py, uint8_t yaw)
{
	if (!IsValidTile(tile) || !(IsTileType(tile, TileType::Industry) || IsTileType(tile, TileType::House)) || yaw >= CAB_YAW_TURN || !Company::IsValidID(_current_company)) return { CMD_ERROR, VehicleID::Invalid() };
	/* On the industry's tile or by it (a building's: on the ground of its event), not on the outer tiles of the map. */
	const int x = px / CAB_SUBUNIT, y = py / CAB_SUBUNIT;
	if (px < 0 || py < 0 || x < static_cast<int>(TILE_SIZE) || y < static_cast<int>(TILE_SIZE) ||
			x >= static_cast<int>(Map::MaxX() * TILE_SIZE) || y >= static_cast<int>(Map::MaxY() * TILE_SIZE)) {
		return { CMD_ERROR, VehicleID::Invalid() };
	}
	const TileIndex at = TileVirtXY(x, y);
	if (DistanceMax(at, tile) > 1) return { CMD_ERROR, VehicleID::Invalid() };
	/* An engine of the climate, of the road (no tram), whatever the year: the one of the yard stands there anyway. */
	const Engine *e = Engine::GetIfValid(eid);
	if (e == nullptr || e->type != VehicleType::Road || !e->IsEnabled() || RoadTypeIsTram(e->VehInfo<RoadVehicleInfo>().roadtype) || !IsValidCargoType(e->GetDefaultCargoType())) {
		return { CommandCost(STR_ERROR_ROAD_VEHICLE_NOT_AVAILABLE), VehicleID::Invalid() };
	}
	if (!Vehicle::CanAllocateItem(1 + CountArticulatedParts(eid))) return { CommandCost(STR_ERROR_TOO_MANY_VEHICLES_IN_GAME), VehicleID::Invalid() };
	const UnitID unit = GetFreeUnitNumber(VehicleType::Road);
	if (unit == UINT16_MAX) return { CommandCost(STR_ERROR_TOO_MANY_VEHICLES_IN_GAME), VehicleID::Invalid() };
	if (!flags.Test(DoCommandFlag::Execute)) return { CommandCost(), VehicleID::Invalid() };

	RoadVehicle *v = MakeRoadVehicle(e, at, x, y, CabYawToDirection(yaw), false);
	v->unitnumber = unit;
	v->value = 0;
	/* Driven from its cab, each piece the length of the one before it behind it (RoadVehPullChain()). */
	int32_t ux = px, uy = py;
	for (RoadVehicle *u = v; u != nullptr; u = u->Next()) {
		if (u != v) {
			const int len = u->Previous()->gcache.cached_veh_length;
			ux -= CabCos(yaw) * len;
			uy -= CabSin(yaw) * len;
		}
		u->cab_free = true;
		u->cab_rejoin = false;
		u->cab_turn = Vehicle::CAB_TURN_NONE;
		u->cab_heading = Direction::Invalid;
		u->cab_yaw = yaw;
		u->cab_px = ux;
		u->cab_py = uy;
		u->direction = CabYawToDirection(yaw);
		u->x_pos = Clamp(ux / CAB_SUBUNIT, 0, static_cast<int>(Map::MaxX() * TILE_SIZE) - 1);
		u->y_pos = Clamp(uy / CAB_SUBUNIT, 0, static_cast<int>(Map::MaxY() * TILE_SIZE) - 1);
		u->tile = TileVirtXY(u->x_pos, u->y_pos);
		u->UpdatePosition();
		RoadVehFreeHeight(u);
		u->cab_altitude = static_cast<uint16_t>(std::clamp(u->z_pos, 0, static_cast<int>(UINT16_MAX)));
	}
	CheckConsistencyOfArticulatedVehicle(v);

	/* Counted as one bought (CmdBuildVehicle()). */
	InvalidateWindowClassesData(GetWindowClassForVehicleType(VehicleType::Road), 0);
	SetWindowDirty(WindowClass::Company, _current_company);
	if (IsLocalCompany()) InvalidateAutoreplaceWindow(v->engine_type, v->group_id);
	GroupStatistics::CountEngine(v, 1);
	GroupStatistics::UpdateAutoreplace(_current_company);
	GroupStatistics::CountVehicle(v, 1);
	Company::Get(_current_company)->freeunits[VehicleType::Road].UseID(unit);
	return { CommandCost(), v->index };
}

static bool RoadVehController(RoadVehicle *v)
{
	/* decrease counters */
	v->current_order_time++;
	if (v->reverse_ctr != 0) v->reverse_ctr--;

	/* handle crashed */
	if (v->vehstatus.Test(VehState::Crashed) || RoadVehCheckTrainCrash(v)) {
		return RoadVehIsCrashed(v);
	}

	/* road vehicle has broken down? */
	if (v->HandleBreakdown()) return true;
	if (v->vehstatus.Test(VehState::Stopped)) {
		v->SetLastSpeed();
		return true;
	}

	/* Driven freely from the cab: off the road, at any angle (cab_drive.h). */
	if (v->cab_free && !v->IsInDepot() && v->state != RVSB_WORMHOLE) {
		RoadVehFreeController(v);
		return true;
	}

	ProcessOrders(v);
	v->HandleLoading();

	/* The loading may have ended in boarding a train (see TryBoardTrain()),
	 * and a vehicle on a wagon is not driven any further this tick. */
	if (v->IsCarried()) return true;

	if (v->current_order.IsType(OT_LOADING)) return true;

	if (v->IsInDepot()) {
		/* Check if we should wait here for unbunching. */
		if (v->IsWaitingForUnbunching()) return true;
		if (RoadVehLeaveDepot(v, true)) return true;
	}

	v->ShowVisualEffect();

	/* Check how far the vehicle needs to proceed */
	int j = v->UpdateSpeed();

	int adv_spd = v->GetAdvanceDistance();
	bool blocked = false;
	while (j >= adv_spd) {
		j -= adv_spd;

		RoadVehicle *u = v;
		for (RoadVehicle *prev = nullptr; u != nullptr; prev = u, u = u->Next()) {
			if (!IndividualRoadVehicleController(u, prev)) {
				blocked = true;
				break;
			}
		}
		if (blocked) break;

		/* Determine distance to next map position */
		adv_spd = v->GetAdvanceDistance();

		/* Test for a collision, but only if another movement will occur. */
		if (j >= adv_spd && RoadVehCheckTrainCrash(v)) break;
	}

	v->SetLastSpeed();

	for (RoadVehicle *u = v; u != nullptr; u = u->Next()) {
		if (u->vehstatus.Test(VehState::Hidden)) continue;

		u->UpdateViewport(false, false);
	}

	/* If movement is blocked, set 'progress' to its maximum, so the roadvehicle does
	 * not accelerate again before it can actually move. I.e. make sure it tries to advance again
	 * on next tick to discover whether it is still blocked. */
	if (v->progress == 0) v->progress = blocked ? adv_spd - 1 : j;

	return true;
}

Money RoadVehicle::GetRunningCost() const
{
	const Engine *e = this->GetEngine();
	if (e->VehInfo<RoadVehicleInfo>().running_cost_class == Price::Invalid) return 0;

	uint cost_factor = GetVehicleProperty(this, PROP_ROADVEH_RUNNING_COST_FACTOR, e->VehInfo<RoadVehicleInfo>().running_cost);
	if (cost_factor == 0) return 0;

	return WithEngineCare(GetPrice(e->VehInfo<RoadVehicleInfo>().running_cost_class, cost_factor, e->GetGRF()));
}

bool RoadVehicle::Tick()
{
	PerformanceAccumulator framerate(PerformanceElement::GameLoopRoadVehicles);

	this->tick_counter++;

	if (this->IsFrontEngine()) {
		this->BrakeLightsTick();
		/* Riding on a train: none of the driving below applies, it goes where
		 * the wagon goes. See road_on_rail.h. */
		if (this->IsCarried()) return CarriedRoadVehicleTick(this);

		if (!this->vehstatus.Test(VehState::Stopped)) this->running_ticks++;
		/* Loading or unloading from its cab at a stop, a step now and then (CmdCabCargo()). */
		CabCargoTick(this);
		return RoadVehController(this);
	}

	return true;
}

void RoadVehicle::SetDestTile(TileIndex tile)
{
	if (tile == this->dest_tile) return;
	this->path.clear();
	this->dest_tile = tile;
}

static void CheckIfRoadVehNeedsService(RoadVehicle *v)
{
	/* Driven freely off the road from the cab: no way to a depot from there (cab_drive.h). */
	if (v->cab_free) return;
	/* If we already got a slot at a stop, use that FIRST, and go to a depot later */
	if (Company::Get(v->owner)->settings.vehicle.servint_roadveh == 0 || !v->NeedsAutomaticServicing()) return;
	if (v->IsChainInDepot()) {
		VehicleServiceInDepot(v);
		return;
	}

	uint max_penalty = _settings_game.pf.yapf.maximum_go_to_depot_penalty;

	FindDepotData rfdd = FindClosestRoadDepot(v, max_penalty);
	/* Only go to the depot if it is not too far out of our way. */
	if (rfdd.best_length == UINT_MAX || rfdd.best_length > max_penalty) {
		if (v->current_order.IsType(OT_GOTO_DEPOT)) {
			/* If we were already heading for a depot but it has
			 * suddenly moved farther away, we continue our normal
			 * schedule? */
			v->current_order.MakeDummy();
			SetWindowWidgetDirty(WindowClass::VehicleView, v->index, WID_VV_START_STOP);
		}
		return;
	}

	DepotID depot = GetDepotIndex(rfdd.tile);

	if (v->current_order.IsType(OT_GOTO_DEPOT) &&
			v->current_order.GetNonStopType().Test(OrderNonStopFlag::NonStop) &&
			!Chance16(1, 20)) {
		return;
	}

	v->gv_flags.Set(GroundVehicleFlag::SuppressImplicitOrders);
	v->current_order.MakeGoToDepot(depot, OrderDepotTypeFlag::Service);
	v->SetDestTile(rfdd.tile);
	SetWindowWidgetDirty(WindowClass::VehicleView, v->index, WID_VV_START_STOP);
}

/** Calender day handler */
void RoadVehicle::OnNewCalendarDay()
{
	if (!this->IsFrontEngine()) return;
	AgeVehicle(this);
}

/** Economy day handler. */
void RoadVehicle::OnNewEconomyDay()
{
	if (!this->IsFrontEngine()) return;
	EconomyAgeVehicle(this);

	if ((++this->day_counter & 7) == 0) DecreaseVehicleValue(this);
	if (this->blocked_ctr == 0) CheckVehicleBreakdown(this);

	CheckIfRoadVehNeedsService(this);

	CheckOrders(this);

	if (this->running_ticks == 0) return;

	CommandCost cost(ExpensesType::RoadVehRun, this->GetRunningCost() * this->running_ticks / (CalendarTime::DAYS_IN_YEAR * Ticks::DAY_TICKS));

	this->profit_this_year -= cost.GetCost();
	this->running_ticks = 0;

	SubtractMoneyFromCompanyFract(this->owner, cost);

	SetWindowDirty(WindowClass::VehicleDetails, this->index);
	SetWindowClassesDirty(WindowClass::RoadVehicleList);
}

Trackdir RoadVehicle::GetVehicleTrackdir() const
{
	if (this->vehstatus.Test(VehState::Crashed)) return Trackdir::Invalid;

	if (this->IsInDepot()) {
		/* We'll assume the road vehicle is facing outwards */
		return DiagDirToDiagTrackdir(GetRoadDepotDirection(this->tile));
	}

	if (IsBayRoadStopTile(this->tile)) {
		/* We'll assume the road vehicle is facing outwards */
		return DiagDirToDiagTrackdir(GetBayRoadStopDir(this->tile)); // Road vehicle in a station
	}

	/* Drive through road stops / wormholes (tunnels) */
	if (this->state > RVSB_TRACKDIR_MASK) return DiagDirToDiagTrackdir(DirToDiagDir(this->direction));

	/* If vehicle's state is a valid track direction (vehicle is not turning around) return it,
	 * otherwise transform it into a valid track direction */
	return static_cast<Trackdir>(IsReversingRoadTrackdir(static_cast<Trackdir>(this->state)) ? (this->state - 6) : this->state);
}

uint16_t RoadVehicle::GetMaxWeight() const
{
	uint16_t weight = CargoSpec::Get(this->cargo_type)->WeightOfNUnits(this->GetEngine()->DetermineCapacity(this));

	/* Vehicle weight is not added for articulated parts. */
	if (!this->IsArticulatedPart()) {
		/* Road vehicle weight is in units of 1/4 t. */
		/* At least 1 t: a vehicle under 1 t (0.75 t = 3) would weigh 0 t, have no tractive effort and never start. */
		weight += std::max<uint>(1, GetVehicleProperty(this, PROP_ROADVEH_WEIGHT, RoadVehInfo(this->engine_type)->weight) / 4);
	}

	return weight;
}
