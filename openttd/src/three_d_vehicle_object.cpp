/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file three_d_vehicle_object.cpp Vehicles drawn from 3D objects (three_d_vehicle_object.h): their sprites made from the object, and the object in the turned view. */

#include "stdafx.h"
#include "core/backup_type.hpp"
#include "cab_drive.h"
#include "three_d_vehicle_object.h"
#include "blitter/factory.hpp"
#include "three_d_objects.h"
#include "three_d_gpu.h"
#include "three_d.h"
#include "engine_base.h"
#include "cargotype.h"
#include "vehicle_base.h"
#include "vehicle_func.h"
#include "train.h"
#include "tunnel_map.h"
#include "spritecache.h"
#include "zoom_func.h"
#include "landscape.h"
#include "viewport_func.h"
#include "direction_func.h"
#include "round_track.h"
#include "climate_industries.h"
#include "debug.h"
#include "settings_type.h"
#include "newgrf/newgrf_internal.h"
#include "vehicle_config.h"
#include "true_colour.h"
#include "roadveh.h"
#include "timer/timer_game_calendar.h"
#include "timer/timer_game_economy.h"
#include "timer/timer_game_tick.h"
#include "timer/timer.h"
#include "timer/timer_window.h"
#include "cab_view.h"
#include "thread.h"
#include "window_func.h"
#include "window_gui.h"
#include "beamng.h"
#include "strings_func.h"
#include "table/strings.h"

#include <span>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <bit>
#include <unordered_map>
#include <utility>
#include <optional>
#include <set>
#include <thread>

#include "fileio_func.h"

#include "aircraft.h"
#include "airport.h"

#include "safeguards.h"

/** Pixels to a metre at 16x: the camera of the sprites of this game's sets. */
static constexpr float PXM_16X = 48.8f;
/** The camera of the sprites: 30 degrees above the horizon. */
static constexpr float CAM_SIN = 0.5f;
static constexpr float CAM_COS = 0.86602540f;

/**
 * The camera of the pictures being made on this thread: how far down it looks (the map view tipped, GetViewPitch();
 * the player, 18. 11.: "pohled shora otáčení nahoru dolu aspoň kousek"), its sine and cosine -- the sprites' 30 degrees
 * but while a picture of the tipped map is made (CameraElevationScope, PictureToMake::elevation).
 */
static thread_local float _cam_sin = CAM_SIN, _cam_cos = CAM_COS;

/** The camera of the pictures made on this thread looking down so far while this lives (_cam_sin). */
struct CameraElevationScope {
	float was_sin, was_cos;
	explicit CameraElevationScope(float degrees) : was_sin(_cam_sin), was_cos(_cam_cos)
	{
		if (degrees == THREE_D_PITCH_DEFAULT) {
			_cam_sin = CAM_SIN;
			_cam_cos = CAM_COS;
			return;
		}
		const float a = degrees * static_cast<float>(M_PI) / 180.0f;
		_cam_sin = std::sin(a);
		_cam_cos = std::cos(a);
	}
	~CameraElevationScope()
	{
		_cam_sin = this->was_sin;
		_cam_cos = this->was_cos;
	}
};

/** How far down the camera of a picture of the map looks: the map view's tilt while the turned map is drawn, else the sprites' 30 degrees (a window's preview). */
static float MapPictureElevation()
{
	return ViewportDrawingTurned() ? GetViewPitch() : THREE_D_PITCH_DEFAULT;
}
/** World units along x and y to a metre: a tile, 16 units, is 14.84 m (CZTR's scale). */
static constexpr double UNITS_PER_METRE = 16.0 / 14.83765;
/** The foreshortening along a vehicle in the four directions of straight track, as the sets draw it. */
static constexpr float SQUEEZE = 0.70710678f;
/** The pictures are drawn at this many times the size and shrunk: soft edges. */
static constexpr int SUPERSAMPLE = 2;
/** The pictures of a turn of a thing that turns (ThreeDVehicleObject::spin_ticks, the spit of the pub). */
static constexpr int SPIN_STEPS = 24;
/**
 * The pictures of the turned view kept: the vehicles ask for the same few over and over. The memory (PICTURE_BYTES_KEPT)
 * is what bounds them; this only the count, high: at 1024 a wood's small pictures of trees filled it at 20 MB of the
 * 128, half of them went and the trees not drawn till made again, over and over (the colleague's look at the Oppo's
 * snimky.log, 26. 12.: the count a saw from 512 to 1024; the player: "zahazuje a načita furt to same").
 */
static constexpr size_t PICTURES_KEPT = 8192;
/** When full, the longest not asked for go till so many quarters are left: a quarter made again, not half. */
static constexpr size_t PICTURES_LEFT_QUARTERS = 3;
/**
 * And no more memory than this for them: a figure close up is a big picture, and one moving is a new picture each frame
 * and each angle -- a flying dragon (120 frames, three times its size on the map) zoomed 16 times in, some 10 MB a
 * picture, took a phone's memory in seconds (the player, 24. 10.: "I zoomed in on the dragon over the sea and it went
 * down", the music of another app and the browser killed with it).
 */
static constexpr size_t PICTURE_BYTES_KEPT = 128u * 1024 * 1024;

/** The game's unit step of a direction (Direction: N, NE, E, SE, S, SW, W, NW), world units. */
static const int8_t DIR_DX[8] = {-1, -1, -1, 0, 1, 1, 1, 0};
static const int8_t DIR_DY[8] = {-1, 0, 1, 1, 1, 0, -1, -1};

/** The angle a vehicle facing a direction is drawn at by the camera of the sprites, degrees (as the 3D likeness, three_d_vehicle.cpp). */
static inline float ViewAzimuth(int d)
{
	return 90.0f - 45.0f * d;
}

/** A sprite to make from an object: which object, facing where, about which point. */
struct ObjectSpriteRequest {
	const ThreeDVehicleObject *obj = nullptr; ///< nullptr: the empty picture of the pieces that draw nothing
	int dir = 0;                              ///< the direction it faces
	float off_x = 0, off_y = 0;               ///< world units from the point the game draws the sprite about to the object's origin
	float scale = 1.0f;                       ///< the object's metres to the game's
	int fade = 0;                             ///< its state (StateStep())
	uint64_t walk = 0;                        ///< the frames of its crew that walks (WalkCode())
	int bounds_of = 0;                        ///< what its bounds before it is made were worked out of (ThreeDVehicleObjectSpriteBounds()): 0 not yet, 1 a guess, 2 its object's extent
	uint32_t extent_version = 0;              ///< with 2, of which extent of the object (ThreeDVehicleObject::KnownExtent()): it grows as parts are added
	Rect bounds{};
	bool gui = false;                         ///< for the windows (the purchase list, the news): made at the zoom of the interface (ThreeDVehicleObjectSpriteStandIn())
	uint32_t where = 0;                       ///< the piece and the place along of its key in _object_sprites (ObjectSprite())
};
static std::vector<ObjectSpriteRequest> _object_sprite_requests;
/** The sprites made: by the object, the piece it is hung from (and whether for the windows), the direction, its scale (thousandths), its state (StateStep()) and the frames of its crew that walks. */
static std::map<std::tuple<const ThreeDVehicleObject *, int, int, int, int, uint64_t>, SpriteID> _object_sprites;
static SpriteID _object_empty_sprite = 0;

/** A picture of an object in the turned view, kept. */
struct ObjectPictureEntry {
	uint64_t used;
	ThreeDModelPicture picture;
};
/** What a picture is of (ObjectPicture()): the object, the zoom, the angles seen and stood at, the size, the state (and the lean), the frame (and the spin, tint, lights), the stretch, the foreshortening, the crew's frames. */
using ObjectPictureKey = std::tuple<const ThreeDVehicleObject *, int, int, int, int, int, int, int, int, uint64_t>;
static std::map<ObjectPictureKey, ObjectPictureEntry> _object_pictures;
static uint64_t _object_pictures_clock = 0;
/** Counts the times the objects were read anew (ResetThreeDVehicleObjectSprites()): another object may be where one was. */
static uint64_t _object_pictures_generation = 0;

static void ForgetEyePainted();
static void ForgetGuiSpritesAndPreviews();

/** Forget the sprites made: the sprite cache they were in is gone (GfxInitSpriteMem()). */
void ResetThreeDVehicleObjectSprites()
{
	/* The thread making the pictures first, and the frame of the view from the eyes being drawn: the objects they draw from go. */
	StopThreeDPictureThread();
	WaitEyeFrame();
	_object_sprite_requests.clear();
	_object_sprites.clear();
	_object_empty_sprite = 0;
	_object_pictures.clear();
	_object_pictures_generation++;
	ForgetEyePainted();
	ForgetGuiSpritesAndPreviews();
	/* The GRFs are loaded anew: their packages read again the next time they are looked at, one put into the NewGRF
	 * folders meanwhile among them (three_d_objects.h). */
	ResetThreeDVehicleObjects();
}

/** Whether a vehicle of the type is foreshortened along itself on straight track, as the sets draw trains and road vehicles. */
static inline bool SqueezedType(VehicleType type)
{
	return type == VehicleType::Train || type == VehicleType::Road;
}

/**
 * The scale an object is drawn at: what its set's size parameter makes ("velikost": the player sets it, all the 3D
 * sets at once, at the bottom of the active list of the NewGRF window), else the size of the game's setting -- the
 * original game's, as the bigger sets draw (BRYLE), 1.2, or CZTR's, 1 (the player, 14. 10.: "the game can make the
 * object bigger, so there need not be two files"). The objects are in true metres.
 */
static float ObjectScale(const ThreeDVehicleObject *obj)
{
	if (obj != nullptr && obj->size.param >= 0) {
		const GRFFile *file = GetFileByGRFID(obj->grfid);
		if (file != nullptr) {
			auto scale = obj->size.ScaleOf(file->GetParam(obj->size.param));
			if (scale.has_value()) return *scale;
		}
	}
	return ThreeDObjectsOriginalSize() ? 1.2f : 1.0f;
}

/** The rig: 'test3d stav <n> [<n> ...]' draws every vehicle object with states in its state n, several the states of its layers made one (empty: as its GRF picks). */
std::vector<int> _three_d_rig_states;
/** The rig: the name of the only vehicle object _three_d_rig_states are of ('test3d stav jen'), empty every one. */
std::string _three_d_rig_states_of;
uint32_t _three_d_rig_cargo = 0; ///< the rig's cargo ('test3d naklad'): its label the load of a drawing of no vehicle (the purchase list, 'kresli') is of, 0 the engine's own

/**
 * The state of a vehicle's object its GRF picks ("stavy", grrrrf hra/3d/ROZHRANI-GRF-STAVY.md): for each layer of its
 * pictures the state of that layer whose range holds the number in the GRF of the first sprite of the set the GRF
 * chooses for the layer, by its own rules; the states of the layers made one (ThreeDVehicleObject::ComposeState()).
 * @return its step (ThreeDVehicleObject::State()); 0 none: the object as it is, its paint new, no rust
 */
static const Vehicle *PieceAway(const Vehicle *v, int steps);

/**
 * What the layers of a vehicle's state carry of the shared loads (ThreeDVehicleState::load_piece, on the bed of its
 * body): how many pieces -- of those its bed takes, as many as it is loaded (the colleague: "half the load, half the
 * pallets"), at least one with any cargo; its bed full in the purchase list -- and of which cargo, made one with the
 * state (ThreeDVehicleObject::ComposeState()). The pieces a layer puts on their places ("misto") are there whatever is
 * loaded, only of its cargo's colour. Of pieces with seats (a bench of the girls) the count is of the figures on the
 * seats of all of them, the benches all there.
 * @param v the piece of the vehicle the cargo is in, nullptr in the purchase list
 * @return the count above the cargo's label, 0 none
 */
static uint64_t LoadCode(const ThreeDVehicleObject *obj, const std::vector<int> &layers, const Vehicle *v, EngineID engine)
{
	std::string_view name;
	ThreeDLoadBed bed;
	bool placed = false;
	for (int step : layers) {
		if (step <= 0 || static_cast<size_t>(step) > obj->states.size()) continue;
		const ThreeDVehicleState &s = obj->states[step - 1];
		if (!s.load_piece.empty()) name = s.load_piece;
		if (s.bed.Given()) bed = s.bed;
		if (!s.placed_loads.empty()) placed = true;
	}
	CargoType cargo = INVALID_CARGO;
	if (v != nullptr) {
		cargo = v->cargo_type;
	} else if (const Engine *e = Engine::GetIfValid(engine); e != nullptr) {
		cargo = e->GetDefaultCargoType();
	}
	const uint32_t label = v == nullptr && _three_d_rig_cargo != 0 ? _three_d_rig_cargo : IsValidCargoType(cargo) ? CargoSpec::Get(cargo)->label.base() : 0;
	const ThreeDLoadPiece *piece = !name.empty() && bed.Given() ? GetThreeDLoadPiece(name) : nullptr;
	/* No GRF names it (a flatbed of BeamNG): its cargo's (ThreeDVehicleObject::ComposeState() puts it so). */
	if (piece == nullptr && name.empty() && obj->loads_by_cargo && bed.Given()) piece = GetThreeDLoadPieceOfCargo(label, bed);
	const int capacity = piece != nullptr ? ThreeDLoadCapacity(*piece, bed) * std::max<int>(1, static_cast<int>(piece->seats.size())) : 0;
	/* A cargo of no piece under its cover (the tarp of a flatbed of BeamNG): one, whenever anything is loaded. */
	const bool covered = piece == nullptr && name.empty() && obj->cover_part > 0 && bed.Given() && label != 0;
	if (capacity <= 0 && !placed && !covered) return 0;
	int count = covered ? 1 : std::min(capacity, 255);
	if (v != nullptr) {
		const uint stored = v->cargo.StoredCount(), cap = v->cargo_cap;
		if (covered) {
			count = stored > 0 ? 1 : 0;
		} else {
			count = cap == 0 || capacity <= 0 ? 0 : std::clamp<int>(static_cast<int>((static_cast<uint64_t>(stored) * capacity + cap / 2) / cap), stored > 0 ? 1 : 0, std::min(capacity, 255));
		}
	}
	return static_cast<uint64_t>(count) << 32 | label;
}

static int GrfStateStep(const ThreeDVehicleObject *obj, EngineID engine, const Vehicle *v, EngineImageType image_type)
{
	/* The vehicle's colours of its set for its masks of details (the colleague's hra/3d/PROSBA-NAKLADAKY-TATRA-3D.md,
	 * point 2): as its 2D pictures are painted (GetCustomEngineSprite()), the default ones in the purchase list. */
	const uint16_t colours = obj->HasDetails() ? (v != nullptr ? GetVehicleTrueColours(v) : GetEngineTrueColours(engine, {})) : 0;
	if (obj->states.empty() && colours == 0) return 0;
	if (!_three_d_rig_states.empty() && (_three_d_rig_states_of.empty() || obj->name == _three_d_rig_states_of)) {
		std::vector<int> layers;
		for (int s : _three_d_rig_states) layers.push_back(s > 0 && static_cast<size_t>(s) <= obj->states.size() ? s : 0);
		return obj->ComposeState(layers, colours, LoadCode(obj, layers, nullptr, engine));
	}
	/* A car of BeamNG: one of the mod's paints each car, the first in the purchase list, faded by its whole years; our
	 * 1203s the paint and the tarp's the player chose in the configurator (GetThreeDOwnConfigAspects()); a flatbed with
	 * the pieces of its cargo on its bed, as many as it is loaded. */
	if (obj->paint_random) {
		const size_t years = std::max<size_t>(obj->paint_years, 1), paints = std::max<size_t>(obj->states.size() / years, 1);
		int step = 1;
		if (v != nullptr) {
			const size_t age = std::min<size_t>(static_cast<size_t>(std::max(v->age.base(), 0)) / CalendarTime::DAYS_IN_YEAR, years - 1);
			size_t paint = v->random_bits % paints;
			if (!obj->paint_names.empty()) {
				const Vehicle *head = VehicleConfigHead(v);
				const size_t tarps = std::max<size_t>(obj->tarp_names.size(), 1);
				const size_t body = head->config_options[0] < obj->paint_names.size() ? head->config_options[0] : 0;
				const size_t tarp = head->config_options[1] < tarps ? head->config_options[1] : 0;
				paint = std::min(body * tarps + tarp, paints - 1);
			}
			step = 1 + static_cast<int>(paint * years + age);
		}
		if (!obj->loads_by_cargo) return step;
		return obj->ComposeState({step}, 0, LoadCode(obj, {step}, v, engine));
	}
	/* The sets of the layers of its pieces, each piece's after the one before: of every piece of it (the colleague's
	 * semi-trailer has its sets in its first piece and hangs from its middle one, the lesovoz has them in its second,
	 * PROSBA-NAKLADAKY-TATRA-3D.md point 3), or of its anchor alone when its states name their piece ("clanek": "the
	 * middle's sets decide", PROSBA-VAGONY-3D.md point 2). In the purchase list and the news the engine's own. */
	struct Source {
		EngineID engine;
		const Vehicle *v;
		int role; ///< the piece's "clanek" (ThreeDVehicleState::piece), -1 any
	};
	/* The lists kept from one vehicle to the next (each thread its own): asked of every vehicle in sight each frame,
	 * three or four pieces of memory taken and given back each time (the rig's samples of the gathering of the moving
	 * layer: a tenth of it in that). */
	struct Scratch {
		std::vector<Source> sources;
		std::vector<int> layers;
		std::vector<uint32_t> ids;
	};
	static thread_local Scratch scratch;
	std::vector<Source> &sources = scratch.sources;
	sources.assign(1, Source{engine, v, -1});
	if (v != nullptr && v->engine_type == engine && image_type != EngineImageType::Purchase && image_type != EngineImageType::Preview) {
		int piece = 0;
		if (ThreeDVehicleObjectOf(v, &piece) == obj) {
			/* (Its object with its weapons, ThreeDVehicleObject::raid_variant, is the same pieces.) */
			const int last = static_cast<int>(obj->pieces.size()) - 1;
			auto role = [&](int k) { return k == obj->anchor ? 1 : k == 0 ? 0 : k == last ? 2 : -1; };
			sources.clear();
			for (int k = 0; k <= last; k++) {
				if (obj->states_of_anchor && k != piece) continue;
				const Vehicle *u = PieceAway(v, k - piece);
				if (u != nullptr) sources.push_back({u->engine_type, u, role(k)});
			}
		}
	}
	std::vector<int> &layers = scratch.layers;
	std::vector<uint32_t> &ids = scratch.ids;
	layers.clear();
	/* The vehicle's colours of its set (callback 1C1) are those of the piece whose sets it shows, as in 2D each piece
	 * paints its own picture: the semi-trailer of the Terrno hangs from a piece of its own cargo, the marijuana on its
	 * first one. */
	const Source *painted_by = nullptr;
	const Source *loaded_by = nullptr; ///< the piece whose set names the pieces of a load: its cargo is theirs
	/* (The states by what picks them alone, ThreeDVehicleObject::StateRanges(): all of them gone through for each layer.) */
	const std::vector<ThreeDVehicleObject::StateRange> &ranges = obj->StateRanges();
	for (const Source &src : sources) {
		ids.clear();
		GetVehicleSetSpriteLocalIDs(src.engine, src.v, image_type, ids);
		for (size_t l = 0; l < ids.size(); l++) {
			int found = 0;
			for (size_t i = 0; i < ranges.size() && ids[l] != UINT32_MAX; i++) {
				const ThreeDVehicleObject::StateRange &s = ranges[i];
				if (src.role >= 0 && s.piece >= 0 && s.piece != src.role) continue;
				if (static_cast<size_t>(s.layer) == l && ids[l] >= s.first && ids[l] <= s.last) {
					found = static_cast<int>(i) + 1;
					break;
				}
			}
			if (found != 0 && painted_by == nullptr) painted_by = &src;
			if (found != 0 && ranges[found - 1].load_piece) loaded_by = &src;
			/* (A state its pieces all pick, Sergej's paint, once.) */
			if (found != 0 && std::ranges::find(layers, found) != layers.end()) found = 0;
			layers.push_back(found);
		}
	}
	const uint16_t painted = painted_by != nullptr && painted_by->v != nullptr && painted_by->v != v && obj->HasDetails() ? GetVehicleTrueColours(painted_by->v) : colours;
	return obj->ComposeState(layers, painted, LoadCode(obj, layers, loaded_by != nullptr ? loaded_by->v : v, engine));
}

int _three_d_rig_wear_years = -1; ///< the rig's age of every vehicle's wear ('test3d opotrebeni'), years; -1 their own

/**
 * How a vehicle has worn as old as it is (ThreeDVehicleState::wear; the player, 7. 11.: "graffiti and rust", the plan:
 * a train, a wagon, a car, a bus or a boat, not an aircraft; new clean, a renewed one new again): of its places of
 * graffiti the first sprayed at "grafiti_od_let" years (3), another every "grafiti_po_letech" (3) till all are; the
 * first pieces of rust at 8 years, more every 2 years, all at 20 (THREE_D_WEAR_RUST_LEVELS). Which places and which
 * boards by its variant, one of THREE_D_WEAR_VARIANTS by its number, so the wagons of a train differ. In the purchase
 * list and the news new; an animal (a horse of the Special) never.
 * @return the wear, 0 new
 */
static uint32_t WearCode(const ThreeDVehicleObject *obj, const Vehicle *v, EngineImageType image_type)
{
	if (v == nullptr || image_type == EngineImageType::Purchase || image_type == EngineImageType::Preview) return 0;
	if (v->type != VehicleType::Train && v->type != VehicleType::Road && v->type != VehicleType::Ship) return 0;
	if (!obj->body.empty() || !obj->frame_prefix.empty() || !obj->skeleton_file.empty()) return 0;
	const int years = _three_d_rig_wear_years >= 0 ? _three_d_rig_wear_years : std::max(v->age.base(), 0) / CalendarTime::DAYS_IN_YEAR;
	uint32_t sprayed = 0;
	if (!obj->graffiti_places.empty() && years >= obj->graffiti_from) {
		sprayed = std::min<uint32_t>(static_cast<uint32_t>(obj->graffiti_places.size()), 1 + static_cast<uint32_t>(years - obj->graffiti_from) / obj->graffiti_every);
	}
	const uint32_t rusted = years >= 8 ? std::min<uint32_t>(THREE_D_WEAR_RUST_LEVELS, 1 + static_cast<uint32_t>(years - 8) / 2) : 0;
	if (sprayed == 0 && rusted == 0) return 0;
	const uint32_t variant = (static_cast<uint32_t>(v->index.base()) * 2654435761u >> 16) % THREE_D_WEAR_VARIANTS;
	return variant | std::min<uint32_t>(sprayed, 0xFF) << 8 | rusted << 16;
}

/**
 * The step of the state a vehicle object is drawn in (ThreeDVehicleObject::State()): that its GRF picks (GrfStateStep()),
 * worn as old as the vehicle is (WearCode(), ThreeDVehicleObject::WornStateOf()).
 * @return its step; 0 none: the object as it is, its paint new, no rust
 */
static int StateStepNow(const ThreeDVehicleObject *obj, EngineID engine, const Vehicle *v, EngineImageType image_type)
{
	int step = GrfStateStep(obj, engine, v, image_type);
	/* Loaded (the player, 16. 11.: "put its wheels down when it is loaded"): the whole vehicle carrying half of what it
	 * can or more -- the nodes of its add-ons for that (ThreeDVehicleObject::load_parts). */
	if (v != nullptr && !obj->load_parts.empty()) {
		uint32_t carried = 0, room = 0;
		for (const Vehicle *u = v->First(); u != nullptr; u = u->Next()) {
			carried += u->cargo.StoredCount();
			room += u->cargo_cap;
		}
		if (room > 0 && carried * 2 >= room) step = obj->LoadedStateOf(step);
	}
	/* What the player chose of the record's own details of the configurator (the horn). */
	if (v != nullptr && !obj->config_details.empty()) step = obj->ConfiguredStateOf(step, VehicleConfigHead(v)->config_options);
	const uint32_t wear = WearCode(obj, v, image_type);
	const int worn = wear == 0 ? step : obj->WornStateOf(step, wear);
	/* Its pieces of rust in its own order (the player, 9. 11.: "make the chance"; the colleague: "a new vehicle a new
	 * pattern, an old one keeps its own all its life"): one of THREE_D_RUST_VARIANTS by its number and its year. */
	if (!obj->rust.Pieces() || v == nullptr || image_type == EngineImageType::Purchase || image_type == EngineImageType::Preview) return worn;
	const uint32_t seed = static_cast<uint32_t>(v->index.base()) * 2654435761u ^ static_cast<uint32_t>(v->build_year.base()) * 40503u;
	return obj->RustStateOf(worn, (seed >> 13) % THREE_D_RUST_VARIANTS);
}

bool _state_steps_kept_on = true; ///< Rig: a vehicle's state on the map kept a few ticks (test3d stavy drzet 0|1); else found every time
uint64_t _state_steps_found = 0, _state_steps_kept = 0; ///< the diary: states found, and given as kept

/**
 * The state of a vehicle on the map as StateStepNow() finds it, kept a few ticks (StateStep()): found for every piece
 * in every view every frame, its set's callbacks each time and the load of all its train for each wagon (the player's
 * diary #404 at the end of the game, a thousand vehicles about: "stav z GRF a svetla" a third of gathering them, 13 ms
 * a frame -- the frames fell to 15-20 a second as he bought them). What it shows changes no oftener than that.
 */
static int StateStep(const ThreeDVehicleObject *obj, EngineID engine, const Vehicle *v, EngineImageType image_type)
{
	static constexpr uint64_t STATE_KEPT_TICKS = 8;
	if (v == nullptr || image_type != EngineImageType::OnMap || !_state_steps_kept_on || !_three_d_rig_states.empty()) return StateStepNow(obj, engine, v, image_type);
	struct Kept {
		const ThreeDVehicleObject *obj;
		EngineID engine;
		uint64_t tick;
		int step;
	};
	thread_local std::unordered_map<uint32_t, Kept> kept;
	const uint64_t now = TimerGameTick::counter;
	auto it = kept.find(v->index.base());
	if (it != kept.end() && it->second.obj == obj && it->second.engine == engine && now - it->second.tick < STATE_KEPT_TICKS) {
		_state_steps_kept++;
		return it->second.step;
	}
	/* Those not drawn a while let go of, now and then. */
	if (kept.size() > 4096) std::erase_if(kept, [now](const auto &k) { return now - k.second.tick >= STATE_KEPT_TICKS; });
	const int step = StateStepNow(obj, engine, v, image_type);
	kept[v->index.base()] = {obj, engine, now, step};
	_state_steps_found++;
	return step;
}

/**
 * The rig ('test3d opotrebeni objekt <jmeno>'): where a vehicle object wears in its first state -- the places of graffiti
 * found in its file and how flat each is, the places for rust -- its shape read now; no vehicle of it needed (the Raj
 * of the colleague's wagons, of a cargo the rig's game has not).
 */
std::string DescribeThreeDObjectWear(std::string_view name)
{
	const ThreeDVehicleObject *obj = GetThreeDVehicleObjectNamed(name);
	if (obj == nullptr) return fmt::format("{}: neni", name);
	const ThreeDParts parts = obj->PartsOf(0);
	if (obj->GetShape(0, parts) == nullptr) return fmt::format("{}: tvar nejde precist", name);
	const ThreeDWear *spots = obj->Wear(parts);
	if (spots == nullptr) return fmt::format("{}: tvar jeste neprecten", name);
	std::string out = fmt::format("{}: mist grafiti {}/{}, mist pro rez {}, kusu rzi nejvys {}", obj->name, spots->graffiti.size(), obj->graffiti_places.size(), spots->rust.size(), spots->rust_full);
	for (size_t k = 0; k < spots->graffiti.size(); k++) {
		const ThreeDWear::Spot &g = spots->graffiti[k];
		out += fmt::format("; misto grafiti {} [{:.2f} {:.2f} {:.2f}] {:.2f} x {:.2f} m rovne {:.0f} %", k + 1, g.at[0], g.at[1], g.at[2], g.w, g.h, g.flat * 100);
	}
	return out;
}

/**
 * The rig ('test3d opotrebeni popis'): how a vehicle drawn by an object has worn -- its object, its age, its wear, the
 * places of graffiti and for rust found on its object, and the boards laid, each its figure, where and how big.
 * @return empty for a vehicle of no object, or not the one its object is drawn by
 */
std::string DescribeThreeDVehicleWear(const Vehicle *v)
{
	int piece = 0;
	const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(v, &piece);
	if (obj == nullptr || piece != obj->anchor) return {};
	const uint32_t wear = WearCode(obj, v, EngineImageType::OnMap);
	const ThreeDVehicleState *st = obj->State(StateStep(obj, v->engine_type, v, EngineImageType::OnMap));
	const ThreeDWear *spots = obj->Wear(obj->PartsOf(GrfStateStep(obj, v->engine_type, v, EngineImageType::OnMap)));
	if (spots == nullptr) return fmt::format("{}: tvar jeste neprecten", obj->name);
	std::string out = fmt::format("{} {} let, opotrebeni {:#x} (varianta {}, grafiti {}, rez {}); mist grafiti {}/{}, mist pro rez {}, kusu rzi nejvys {}", obj->name,
		std::max(v->age.base(), 0) / CalendarTime::DAYS_IN_YEAR, wear, wear & 0xFF, (wear >> 8) & 0xFF, (wear >> 16) & 0xFF,
		spots != nullptr ? spots->graffiti.size() : 0, obj->graffiti_places.size(), spots != nullptr ? spots->rust.size() : 0, spots != nullptr ? spots->rust_full : 0);
	for (size_t k = 0; k < spots->graffiti.size(); k++) {
		out += fmt::format("; misto grafiti {} rovne {:.0f} %", k + 1, spots->graffiti[k].flat * 100);
	}
	if (st != nullptr) {
		for (const ThreeDWearBoard &b : st->wear_boards) {
			out += fmt::format("; {} [{:.2f} {:.2f} {:.2f}] {:.0f}st x{:.2f}", b.fig != nullptr ? b.fig->name : std::string("?"), b.at[0], b.at[1], b.at[2], b.turn, b.scale);
		}
	}
	return out;
}

/**
 * The pieces of the shared loads a state carries, a kind of piece in a colour each: those side by side on the bed, as
 * many as are loaded (ThreeDVehicleState::load_piece), and those on their own places (ThreeDVehicleState::placed_loads);
 * of their own colour or their cargo's, where each lies on the bed. And the boards of its wear (the graffiti and the
 * pieces of rust of an old vehicle, ThreeDVehicleState::wear_boards), laid as the pieces are, so drawn wherever they
 * are: on the map, from the eyes and from the cab.
 * @return false none
 */
bool GetThreeDLoadPieces(const ThreeDVehicleState *st, std::vector<ThreeDLoadPieces> &out)
{
	out.clear();
	if (st == nullptr || (!st->bed.Given() && st->wear_boards.empty())) return false;
	/* The kind of a figure in a frame and a state, those of one kind together. */
	auto kind = [&out](const ThreeDVehicleObject *fig, int frame, int state) -> ThreeDLoadPieces * {
		if (fig == nullptr) return nullptr;
		for (ThreeDLoadPieces &k : out) {
			if (k.fig == fig && k.frame == frame && k.state == state) return &k;
		}
		ThreeDLoadPieces &k = out.emplace_back();
		k.fig = fig;
		k.frame = frame;
		k.state = state;
		return &k;
	};
	/* Of a piece, in a colour. */
	auto kind_of = [&kind, st](const ThreeDLoadPiece &piece, uint32_t colour) -> ThreeDLoadPieces * {
		if (piece.figure.empty()) return nullptr;
		return kind(GetThreeDFigure(piece.figure), piece.frame, ThreeDLoadColourState(piece, st->load_label, colour));
	};
	const ThreeDLoadPiece *piece = st->load_piece.empty() || !st->bed.Given() ? nullptr : GetThreeDLoadPiece(st->load_piece);
	if (piece != nullptr && (st->load_count > 0 || !piece->seats.empty())) {
		/* Pieces with seats (the benches of the girls) all, as many as the bed takes, empty too when the state shows them;
		 * the others as many as are loaded. */
		std::vector<ThreeDLoadPlace> places;
		ThreeDLoadPlaces(*piece, st->bed, piece->seats.empty() ? st->load_count : ThreeDLoadCapacity(*piece, st->bed), places);
		if (ThreeDLoadPieces *k = kind_of(*piece, st->load_colour); k != nullptr) k->places.insert(k->places.end(), places.begin(), places.end());
		/* The figures on their seats, as many as are loaded, from the front bench on, each bench's seats in their order. */
		int figures = piece->seats.empty() ? 0 : st->load_count;
		for (const ThreeDLoadPlace &at : places) {
			const float a = at.turn * static_cast<float>(M_PI) / 180.0f, c = std::cos(a), s = std::sin(a);
			for (const ThreeDVehicleCrew &seat : piece->seats) {
				if (figures <= 0) break;
				figures--;
				ThreeDLoadPieces *k = kind(GetThreeDFigure(seat.figure, piece->package), 0, 0);
				if (k == nullptr) continue;
				k->places.push_back({{at.at[0] + (seat.at[0] * c - seat.at[1] * s) * at.scale, at.at[1] + (seat.at[0] * s + seat.at[1] * c) * at.scale, at.at[2] + seat.at[2] * at.scale}, at.turn + seat.turn, seat.scale * at.scale});
			}
		}
	}
	for (const ThreeDPlacedLoad &placed : st->placed_loads) {
		const ThreeDLoadPiece *piece = st->bed.Given() ? GetThreeDLoadPiece(placed.piece) : nullptr;
		if (piece == nullptr) continue;
		if (ThreeDLoadPieces *k = kind_of(*piece, placed.colour); k != nullptr) k->places.push_back({{placed.at[0], placed.at[1], st->bed.floor}, 0.0f});
	}
	for (const ThreeDWearBoard &b : st->wear_boards) {
		if (ThreeDLoadPieces *k = kind(b.fig, 0, 0); k != nullptr) k->places.push_back({{b.at[0], b.at[1], b.at[2]}, b.turn, b.scale});
	}
	std::erase_if(out, [](const ThreeDLoadPieces &k) { return k.places.empty(); });
	return !out.empty();
}

/** The state of a step (StateStep()), nullptr for none. */
static const ThreeDVehicleState *StateOf(const ThreeDVehicleObject *obj, int step)
{
	return obj->State(step);
}

/** How far a state turns the whole object about z at its origin ("otoceni"), degrees. */
static float StateTurn(const ThreeDVehicleObject *obj, int step)
{
	const ThreeDVehicleState *s = StateOf(obj, step);
	return s != nullptr ? s->turn : 0.0f;
}

/** The colour of the paint a state gives (StateStep()): 0 none, the texture's own. */
static uint32_t PaletteColour(const ThreeDVehicleObject *obj, int step)
{
	const ThreeDVehicleState *s = StateOf(obj, step);
	return s != nullptr ? s->colour : 0;
}

/** The colour of a tree's second part a state gives (its snow, ThreeDVehicleState::second_colour): 0 none. */
static uint32_t SecondColour(const ThreeDVehicleObject *obj, int step)
{
	const ThreeDVehicleState *s = StateOf(obj, step);
	return s != nullptr ? s->second_colour : 0;
}

/** The fading of the paint in a state: 0 new, 1 the target's colour. */
static float FadeAmount(const ThreeDVehicleObject *obj, int step)
{
	const ThreeDVehicleState *s = StateOf(obj, step);
	return s != nullptr && obj->paint.fades ? s->fade : 0.0f;
}

/** How far a state has rusted: 0 new, 1 all of it. */
static float RustTime(const ThreeDVehicleObject *obj, int step)
{
	const ThreeDVehicleState *s = StateOf(obj, step);
	return s != nullptr && obj->rust.Any() ? s->rust : 0.0f;
}

/** The order of a state's pieces of rust (ThreeDVehicleState::rust_variant): 1 + the vehicle's variant, 0 none. */
static uint8_t RustVariant(const ThreeDVehicleObject *obj, int step)
{
	const ThreeDVehicleState *s = StateOf(obj, step);
	return s != nullptr ? s->rust_variant : 0;
}

/**
 * The view from the eyes: how far back on its way a vehicle's heading is taken from (EyeFacing()), world units -- its
 * back following where its front went, about a car's wheelbase. The game's bend is straight, diagonal, straight; from 3
 * units back the car stood at the diagonal's 45 degrees through the middle of the bend, as its sprites (the player,
 * test3: "they drive the bend in the angles of the sprites, they can go round it rounder"); from 6 it turns all the way
 * round, some 8 degrees a unit.
 */
static constexpr double EYE_TRAIL_UNITS = 6.0;
/** And how much of the way to that heading it turns a tick: smooth, not in the steps of its way's points. */
static constexpr double EYE_TURN_A_TICK = 0.5;

/**
 * Where a vehicle drawn from its object has been: for the way it faces in the view from the eyes (EyeFacing()), the
 * way its wheels turn there, and the way its crew walks wherever it is drawn (WalkCode()).
 */
struct EyeTrail {
	std::array<std::pair<int, int>, 12> at{}; ///< its last places, the newest last (enough for EYE_TRAIL_UNITS, a unit a place)
	int count = 0;
	double target = 0;  ///< the heading its way gives, radians in the world, 0 along +x
	double facing = 0;  ///< the heading it is drawn at, turning towards the target
	uint64_t tick = 0;  ///< the game's tick of the last turn
	double rolled = 0;  ///< how far it has gone, world units, back counting less (its wheels turn by it)
	double walked = 0;  ///< and as it is drawn: each step over the foreshortening along it there (SqueezeAt()), back counting less (its crew walks by it)
	double curvature = 0; ///< how much its way turns, radians a world unit, to the left (its front wheels steer by it)
	double since_turn = 0; ///< world units gone since its target last changed
	uint64_t seen = 0;  ///< the game's tick it was last looked at
};
static std::unordered_map<uint32_t, EyeTrail> _eye_trails; ///< by the vehicle's number (looked up for every vehicle in sight each frame)

/** The angle of a direction in the world, radians, 0 along +x, pi / 2 along +y. */
static inline double DirectionAngle(int d)
{
	return std::atan2(static_cast<double>(DIR_DY[d]), static_cast<double>(DIR_DX[d]));
}

/** A step of the chain along a heading, world units: 1 along x or y, the square root of 2 on the diagonal (DIR_DX[]). */
static inline double ChainStep(double facing)
{
	return 1.0 / std::max(std::abs(std::cos(facing)), std::abs(std::sin(facing)));
}

/** The foreshortening along a vehicle facing a heading, as the game spaces its vehicles: SQUEEZE along x or y, none on the diagonal. */
static inline float SqueezeAt(double facing)
{
	return 1.0f - (1.0f - SQUEEZE) * static_cast<float>(std::abs(std::cos(2.0 * facing)));
}

/**
 * The trail of a vehicle drawn from its object, brought to where it is now: the way gone since it was last looked at,
 * forward along its heading or back.
 * @param by_direction its direction's angle, radians (turned round when its object faces backwards)
 * @param squeezed whether it is foreshortened along itself (SqueezedType()): its crew walks the way as drawn
 */
static EyeTrail &TrailOf(const Vehicle *v, double by_direction, bool squeezed)
{
	const uint64_t now = TimerGameTick::counter;
	EyeTrail &e = _eye_trails[v->index.base()];
	const std::pair<int, int> here{v->x_pos, v->y_pos};
	if (e.count == 0 || std::hypot(here.first - e.at[e.count - 1].first, here.second - e.at[e.count - 1].second) > 2.0 * TILE_SIZE) {
		/* Seen first, or far from where it was (another vehicle of the number, one out of a depot). */
		e = {};
		e.at[0] = here;
		e.count = 1;
		e.target = e.facing = by_direction;
		e.tick = now;
	}
	if (e.at[e.count - 1] != here) {
		/* The way gone: forward along its heading, or back. */
		const double dx = here.first - e.at[e.count - 1].first, dy = here.second - e.at[e.count - 1].second;
		const double step = std::hypot(dx, dy);
		e.rolled += (dx * std::cos(e.facing) + dy * std::sin(e.facing)) >= 0 ? step : -step;
		const double drawn = squeezed ? step / SqueezeAt(std::atan2(dy, dx)) : step;
		e.walked += (dx * std::cos(by_direction) + dy * std::sin(by_direction)) >= 0 ? drawn : -drawn;
		e.since_turn += step;
		if (e.count == static_cast<int>(e.at.size())) {
			std::move(e.at.begin() + 1, e.at.end(), e.at.begin());
			e.count--;
		}
		e.at[e.count++] = here;
	}
	e.seen = now;
	/* The trails of vehicles gone, now and then (not this one: it was just seen); once in that tick, not for every
	 * vehicle looked at in it -- all the trails gone through as many times as there are vehicles in sight. */
	static uint64_t swept = 0;
	if (now % 512 == 0 && now != swept && _eye_trails.size() > 64) {
		swept = now;
		std::erase_if(_eye_trails, [&](const auto &kv) { return now - kv.second.seen > 2048; });
	}
	return e;
}

/**
 * The gait and the frame of an animal by its vehicle's speed (a vehicle that is one, ThreeDVehicleObject::body, the colleague's
 * horses of the Special 3D v4: "the game makes them move by the way gone"; one running behind it, ThreeDWalkingCrew::behind):
 * its gait times BODY_GAIT_FRAMES and its frame. Standing
 * still it stands ("stoji"), its frames as the game's ticks go; moving, the gait whose own pace -- a round of its frames
 * walking its "krok_m", as big as it is drawn -- is nearest its speed, its frame by the way gone.
 * @param gait_of the animal's figure in the k-th of BODY_GAITS, nullptr none
 * @param walked the way gone as drawn (EyeTrail::walked), world units
 * @param scale the animal's metres to the game's
 * @param v the vehicle, nullptr none (the purchase list, one standing as a figure: standing)
 * @param phase how far its standing frames are from those of the others (a figure's number, phase)
 */
template <typename F>
static uint64_t GaitCode(F gait_of, double walked, float scale, const Vehicle *v, uint32_t phase)
{
	const double kmh = v != nullptr ? v->GetDisplaySpeed() : 0.0;
	size_t gait = 0;
	if (kmh > 0) {
		double best = std::numeric_limits<double>::infinity();
		for (size_t k = 1; k < BODY_GAITS.size(); k++) {
			const ThreeDVehicleObject *f = gait_of(k);
			if (f == nullptr || f->walk_step <= 0 || f->frames < 2) continue;
			const double seconds = f->frames * f->frame_ticks * MILLISECONDS_PER_TICK / 1000.0;
			const double pace_kmh = f->walk_step * scale / seconds * 3.6;
			const double off = std::abs(std::log(kmh / pace_kmh));
			if (off < best) {
				best = off;
				gait = k;
			}
		}
	}
	constexpr int per_gait = ThreeDVehicleObject::BODY_GAIT_FRAMES;
	const ThreeDVehicleObject *f = gait_of(gait);
	if (f == nullptr || f->frames < 2) return static_cast<uint64_t>(gait) * per_gait;
	int frame = 0;
	if (gait == 0) {
		frame = static_cast<int>((TimerGameTick::counter / std::max(1, f->frame_ticks) + phase) % f->frames);
	} else if (const double step = f->walk_step * scale * UNITS_PER_METRE; step > 0) {
		const double rounds = walked / step;
		frame = std::clamp(static_cast<int>((rounds - std::floor(rounds)) * f->frames), 0, f->frames - 1);
	}
	return static_cast<uint64_t>(gait) * per_gait + static_cast<uint64_t>(std::min(frame, per_gait - 1));
}

/** The gait and the frame of a vehicle that is an animal (GaitCode() of its body's figures). */
static uint64_t BodyCode(const ThreeDVehicleObject &obj, double walked, float scale, const Vehicle *v, uint32_t phase = 0)
{
	return GaitCode([&obj](size_t k) { return GetThreeDFigure(obj.body + "/" + std::string(BODY_GAITS[k]), obj.package); }, walked, scale, v, phase);
}

/**
 * The frames of the crew that walks (ThreeDVehicleObject::WalkingCrew()) the state shows, the way gone so far (the
 * colleague's hra/3d/PROSBA-SPECIAL-3D.md): a round of a figure's frames each "krok_m" of its own as big as it is drawn,
 * forward as it faces; the frame of the k-th of those the state shows in the bits 8k to 8k + 7, of the first eight (of
 * all its crew that walks, the colleague's Special 3D v3 has seven girls in three groups each). Standing, a figure
 * stays in its step.
 * @param walked the way gone as drawn (EyeTrail::walked), world units
 * @param scale the object's metres to the game's
 * @param v the vehicle (its speed, for the gait of an animal that is the vehicle, BodyCode()); nullptr none
 */
static uint64_t WalkCode(const ThreeDVehicleObject *obj, int state, double walked, float scale, const Vehicle *v = nullptr)
{
	uint64_t code = obj->body.empty() ? 0 : BodyCode(*obj, walked, scale, v);
	const std::vector<ThreeDWalkingCrew> &walking = obj->WalkingCrew();
	if (walking.empty() || walked == 0) return code;
	const ThreeDParts parts = obj->PartsOf(state);
	const float turn = StateTurn(obj, state);
	const size_t slots = obj->body.empty() ? 8 : (64 - ThreeDVehicleObject::BODY_FRAME_BITS) / 8;
	size_t slot = 0;
	for (size_t k = 0; k < walking.size() && slot < slots; k++) {
		const ThreeDWalkingCrew &w = walking[k];
		if (!ThreeDVehicleShape::Shown(w.part, parts)) continue;
		const size_t shown = slot++;
		const size_t bit = (obj->body.empty() ? 0 : ThreeDVehicleObject::BODY_FRAME_BITS) + 8 * shown;
		/* An animal running behind it: its gait by the speed, as the vehicle's own animal (BodyCode()). */
		if (w.behind) {
			code |= GaitCode([&w](size_t g) { return w.gaits[g]; }, walked, scale * w.scale, v, static_cast<uint32_t>(7 * shown + 3)) << bit;
			continue;
		}
		const ThreeDVehicleObject &f = *w.figure;
		const double step = f.walk_step * scale * w.scale * UNITS_PER_METRE;
		if (w.on_seat || step <= 0 || f.frames < 2) continue;
		/* Facing back as it goes (turned round in the vehicle, or the vehicle turned round), it walks back. */
		const double rounds = (std::cos((turn + w.turn) * M_PI / 180.0) < 0 ? -walked : walked) / step;
		const int frame = std::clamp(static_cast<int>((rounds - std::floor(rounds)) * f.frames), 0, f.frames - 1);
		code |= static_cast<uint64_t>(std::min(frame, 255)) << bit;
	}
	return code;
}

/** How far a vehicle drawn from its object has gone as drawn (EyeTrail::walked), for its crew that walks; 0 none (the purchase list). */
static double WalkedOf(const Vehicle *v, const ThreeDVehicleObject *obj)
{
	/* (Its crew that sits still is drawn on its own too, WalkingCrew(): the way gone only for one that walks.) */
	if (v == nullptr || (obj->body.empty() && std::ranges::none_of(obj->WalkingCrew(), [](const ThreeDWalkingCrew &w) { return w.behind || w.on_seat || (w.figure != nullptr && w.figure->Walks()); }))) return 0;
	bool reversed = false;
	if (v->type == VehicleType::Train) {
		const Train *t = Train::From(v);
		if (t->flags.Test(VehicleRailFlag::Flipped)) reversed = !reversed;
		if (t->spritenum == CUSTOM_VEHICLE_SPRITENUM_REVERSED) reversed = !reversed;
	}
	const int d = to_underlying(reversed ? ReverseDir(v->direction) : v->direction) & 7;
	return TrailOf(v, DirectionAngle(d), SqueezedType(obj->type)).walked;
}

/** The lengths of the object's pieces as its set says, eighths of a tile; a piece the game has not got counts as a whole vehicle. */
static std::vector<int> SetPieceLengths(const ThreeDVehicleObject *obj)
{
	std::vector<int> lengths;
	for (uint16_t local : obj->pieces) {
		EngineID e = _engine_mngr.GetID(obj->type, local, obj->grfid);
		lengths.push_back(e == EngineID::Invalid() ? static_cast<int>(VEHICLE_LENGTH) : ThreeDEngineLength(e));
	}
	return lengths;
}

/**
 * The lengths of the object's pieces on the map, eighths of a tile: the object's length at its scale, a step of
 * the chain a step of diagonal track (where a vehicle is not foreshortened), shared by the pieces in the
 * proportions of its set, each a whole vehicle at most (the player: "do it from the object"). A ship or an
 * aircraft keeps its set's.
 */
/** A step of the chain to a metre of a vehicle's object as drawn: a metre along a vehicle on the map, foreshortened as the sets draw. */
static constexpr double CHAIN_STEPS_PER_METRE = UNITS_PER_METRE / 1.41421356237;

/**
 * The steps of the chain to a length of its set of an object whose index gives the lengths its object is for
 * ("delky_clanku_grf", the colleague's hra/3d/PROSBA-NAKLADAKY-TATRA-3D.md point 3: "the metres to a unit from the
 * object, the lengths of the pieces from the GRF"); 0 for one that does not.
 */
static double StepsPerSetLength(const ThreeDVehicleObject *obj)
{
	if (obj->grf_lengths.empty() || !SqueezedType(obj->type)) return 0;
	int total = 0;
	for (int l : obj->grf_lengths) total += l;
	const float length = obj->Length();
	if (total <= 0 || length < 0.1f) return 0;
	return length * ObjectScale(obj) * CHAIN_STEPS_PER_METRE / total;
}

/** A piece's length on the map as its set's length makes it (StepsPerSetLength()), a whole vehicle at most. */
static int PieceLengthOfSet(const ThreeDVehicleObject *obj, int set_length)
{
	return std::clamp(static_cast<int>(std::lround(set_length * StepsPerSetLength(obj))), 1, static_cast<int>(VEHICLE_LENGTH));
}

static std::vector<int> PieceLengths(const ThreeDVehicleObject *obj)
{
	std::vector<int> lengths = SetPieceLengths(obj);
	/* A lorry of the colleague's: each piece as long as its set says, at the object's metres to a length. */
	if (StepsPerSetLength(obj) > 0) {
		for (int &l : lengths) l = PieceLengthOfSet(obj, l);
		return lengths;
	}
	const float object_length = SqueezedType(obj->type) ? obj->Length() : 0.0f;
	if (lengths.empty() || object_length < 0.1f) return lengths;
	const int n = static_cast<int>(lengths.size()), most = static_cast<int>(VEHICLE_LENGTH);
	int total = static_cast<int>(std::lround(object_length * ObjectScale(obj) * UNITS_PER_METRE / std::sqrt(2.0)));
	total = std::clamp(total, n, n * most);
	int set_total = 0;
	for (int l : lengths) set_total += l;
	int sum = 0;
	for (int &l : lengths) {
		l = std::clamp(static_cast<int>(std::lround(static_cast<double>(l) * total / std::max(set_total, 1))), 1, most);
		sum += l;
	}
	/* What the rounding left over: on the anchor piece first, then on the others from the middle out. */
	for (int k = 0; sum != total && k < 2 * n; k++) {
		int i = (obj->anchor + ((k & 1) ? (k + 1) / 2 : -(k / 2)) + n * 2) % n;
		while (sum < total && lengths[i] < most) { lengths[i]++; sum++; }
		while (sum > total && lengths[i] > 1) { lengths[i]--; sum--; }
	}
	return lengths;
}

/**
 * The length of a piece of a vehicle on the map, eighths of a tile (Train::ConsistChanged(), GetRoadVehLength()):
 * a piece of a vehicle drawn from its 3D object is as long as the object makes it (PieceLengths()).
 * @param set_length its length as its set says
 */
int ThreeDVehicleObjectPieceLength(EngineID engine, int set_length)
{
	int piece = 0;
	const ThreeDVehicleObject *obj = GetThreeDVehicleObject(engine, &piece);
	if (obj == nullptr || !SqueezedType(obj->type)) return set_length;
	if (StepsPerSetLength(obj) > 0) return PieceLengthOfSet(obj, set_length);
	std::vector<int> lengths = PieceLengths(obj);
	return piece >= 0 && piece < static_cast<int>(lengths.size()) ? lengths[piece] : set_length;
}

/**
 * The length of a piece of a vehicle on the map (Train::ConsistChanged(), GetRoadVehLength()), as
 * ThreeDVehicleObjectPieceLength() -- the object it is a piece of told by the pieces around it (a piece of several,
 * ThreeDVehicleObjectOf()), and its length its set's now, the refit's (callback 36: a lorry without a trailer has a
 * shorter snout and an empty trailer of length 1, the colleague's point 3).
 * @param v the piece, linked into its vehicle
 * @param set_length its length as its set says now
 */
int ThreeDVehicleObjectPieceLengthOf(const Vehicle *v, int set_length)
{
	int piece = 0;
	const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(v, &piece);
	if (obj == nullptr || !SqueezedType(obj->type)) return set_length;
	if (StepsPerSetLength(obj) > 0) return PieceLengthOfSet(obj, set_length);
	std::vector<int> lengths = PieceLengths(obj);
	return piece >= 0 && piece < static_cast<int>(lengths.size()) ? lengths[piece] : set_length;
}

/**
 * Where the object's origin is from a piece's position, steps forward along the vehicle: the middle of the chain.
 * An object whose index gives its lengths of its set (the colleague's lorries and wagons) the middle of what its
 * pieces cover, so that the objects of a vehicle's articles lie one after another as its pieces do ("the end of an
 * object exactly at the coupling"): a road vehicle's piece reaching a whole vehicle's half ahead of its position and
 * its length back (the next piece follows it at its length), a train's piece its half each way.
 */
static double MiddleFromPiece(const ThreeDVehicleObject *obj, const std::vector<int> &lengths, int piece)
{
	static thread_local std::vector<double> pos; // kept from one vehicle to the next: asked of every vehicle in sight each frame
	double middle = ThreeDChainPositions(obj->type, lengths, pos);
	if (piece < 0 || static_cast<size_t>(piece) >= pos.size()) return 0.0;
	if (!obj->grf_lengths.empty() && !lengths.empty()) {
		if (obj->type == VehicleType::Road) {
			middle += (static_cast<double>(VEHICLE_LENGTH) - lengths.back()) / 2.0;
		} else if (obj->type == VehicleType::Train) {
			middle += (lengths.front() - lengths.back()) / 4.0;
		}
	}
	return middle - pos[piece];
}

/** Whether a piece of a vehicle drawn from its object faces the other way: a train turned round, the rear head of a double-headed engine. */
static bool PieceReversed(const Vehicle *v)
{
	bool reversed = false;
	if (v->type == VehicleType::Train) {
		const Train *t = Train::From(v);
		if (t->flags.Test(VehicleRailFlag::Flipped)) reversed = !reversed;
		if (t->spritenum == CUSTOM_VEHICLE_SPRITENUM_REVERSED) reversed = !reversed;
	}
	return reversed;
}

/** The direction a piece is drawn facing (PieceReversed()). */
static int PieceDirection(const Vehicle *v)
{
	return to_underlying(PieceReversed(v) ? ReverseDir(v->direction) : v->direction) & 7;
}

/** A piece of a vehicle so many pieces before (negative) or after it, nullptr past the vehicle's ends. */
static const Vehicle *PieceAway(const Vehicle *v, int steps)
{
	for (; v != nullptr && steps < 0; steps++) v = v->Previous();
	for (; v != nullptr && steps > 0; steps--) v = v->Next();
	return v;
}

/** The length of a piece on the map now, eighths of a tile. */
static int CachedLength(const Vehicle *v)
{
	if (v->type == VehicleType::Train) return Train::From(v)->gcache.cached_veh_length;
	if (v->type == VehicleType::Road) return RoadVehicle::From(v)->gcache.cached_veh_length;
	return static_cast<int>(VEHICLE_LENGTH);
}

/**
 * The lengths of an object's pieces as they are on the map, eighths of a tile: a vehicle's pieces' own (the refit
 * makes them other than its set's in the purchase list, callback 36), of the object of its index's lengths; else as
 * the object makes them (PieceLengths()).
 * @param v a piece of the vehicle, the object's piece piece; nullptr for the purchase list
 */
static std::vector<int> ObjectLengths(const ThreeDVehicleObject *obj, const Vehicle *v, int piece)
{
	std::vector<int> lengths = PieceLengths(obj);
	if (v == nullptr || obj->grf_lengths.empty()) return lengths;
	for (size_t k = 0; k < lengths.size(); k++) {
		const Vehicle *u = PieceAway(v, static_cast<int>(k) - piece);
		if (u != nullptr) lengths[k] = CachedLength(u);
	}
	return lengths;
}

/**
 * How far along itself an object's origin is from its anchor piece on the map, steps of the chain: MiddleFromPiece() of
 * its ObjectLengths(), as the view from the eyes and the turned map hang it (EyeOrigin()) -- asked of every vehicle in
 * sight each frame, so nothing is asked of its set that does not tell (the rig's samples of the gathering of the moving
 * layer: a tenth of it in the lengths of the pieces, callback 36 of each piece of each vehicle, then thrown away for the
 * pieces' own): an object of one piece of no lengths of its index hangs from its position, whatever its length; one of
 * its index's lengths with all its pieces there takes their own.
 * @param anchor its anchor piece, linked into its vehicle
 */
static double MiddleOnMap(const ThreeDVehicleObject *obj, const Vehicle *anchor)
{
	const size_t n = obj->pieces.size();
	if (obj->grf_lengths.empty()) {
		if (n == 1 && obj->anchor == 0) return 0.0;
		return MiddleFromPiece(obj, PieceLengths(obj), obj->anchor);
	}
	static thread_local std::vector<int> lengths;
	lengths.resize(n);
	const Vehicle *u = PieceAway(anchor, -obj->anchor);
	size_t k = 0;
	for (; k < n && u != nullptr; k++, u = u->Next()) lengths[k] = CachedLength(u);
	/* A piece of it not there (never, of a vehicle on the map): as ObjectLengths() has it. */
	if (k < n) return MiddleFromPiece(obj, ObjectLengths(obj, anchor, obj->anchor), obj->anchor);
	return MiddleFromPiece(obj, lengths, obj->anchor);
}

/**
 * The object a vehicle's article is coupled behind ("spojeni", the colleague's point 3): the one of the piece just
 * before its first, when it has a front coupling and that one a back coupling, both facing the same way.
 * @param anchor the object's anchor piece
 * @param[out] before that object, and its anchor piece
 */
static bool CoupledBehind(const ThreeDVehicleObject *obj, const Vehicle *anchor, const ThreeDVehicleObject *&before, const Vehicle *&before_anchor)
{
	if (!obj->has_couple_front) return false;
	const Vehicle *first = PieceAway(anchor, -obj->anchor);
	const Vehicle *prev = first != nullptr ? first->Previous() : nullptr;
	if (prev == nullptr) return false;
	int piece = 0;
	before = ThreeDVehicleObjectOf(prev, &piece);
	if (before == nullptr || before == obj || !before->has_couple_back) return false;
	before_anchor = PieceAway(prev, before->anchor - piece);
	return before_anchor != nullptr && PieceReversed(before_anchor) == PieceReversed(anchor);
}

/** How far ahead of its front coupling an article's shape may reach and still not be drawn over the one before (DrawnOverBefore()), metres. */
static constexpr float OVERHANG_DRAWN_OVER_M = 0.1f;

/**
 * Whether an article is drawn over the one it is coupled behind (CoupledBehind()): its shape reaches ahead of its front
 * coupling, over the other's back (a semi-trailer over its tractor's fifth wheel by 1.3 to 2 m; a trailer on its
 * drawbar does not). Drawn as the boxes of their pieces sort them, the tractor of a lorry going towards the viewer was
 * drawn last, over the front of its semi-trailer (the colleague's hra/3d/TAHAC-NAVES-PORADI-PRO-HRU.md: the player,
 * "the Tatras have the tractor drawn over the semi-trailer going south-east and south-west").
 * @param anchor the article's anchor piece
 * @param[out] before the article before it, and its anchor piece
 */
static bool DrawnOverBefore(const ThreeDVehicleObject *obj, const Vehicle *anchor, const ThreeDVehicleObject *&before, const Vehicle *&before_anchor)
{
	if (!CoupledBehind(obj, anchor, before, before_anchor)) return false;
	/* Its front as far as any of its states reaches (the semi-trailer's body is a part its state shows, its frame ends
	 * at the kingpin). */
	const ThreeDVehicleShape *shape = obj->TryGetShape();
	if (shape == nullptr) return false;
	const float front = shape->all[1] > shape->all[0] ? shape->all[1] : shape->x1;
	return front > obj->couple_front[0] + OVERHANG_DRAWN_OVER_M;
}

/** The anchor piece of the article a vehicle's piece is drawn over (DrawnOverBefore()) when it is its article's anchor piece; nullptr else. */
const Vehicle *ThreeDVehicleDrawnOver(const Vehicle *v)
{
	int piece = 0;
	const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(v, &piece);
	if (obj == nullptr || piece != obj->anchor) return nullptr;
	const ThreeDVehicleObject *before = nullptr;
	const Vehicle *before_anchor = nullptr;
	return DrawnOverBefore(obj, v, before, before_anchor) ? before_anchor : nullptr;
}

/**
 * Where on the map an object hung from its anchor piece has its origin, world units: from the anchor piece along the
 * way it faces as far as the middle of its pieces (MiddleFromPiece()) -- or, an article coupled behind another
 * (CoupledBehind()), with its front coupling on the back coupling of that one, which is placed so in its turn: the
 * train of lorries bends at its couplings as the pieces turn, each article facing as its own anchor piece.
 * @param d the direction the anchor piece is drawn facing (PieceDirection())
 * @param depth how many articles before it are placed so (a few at most)
 */
static void ObjectOriginOnMap(const ThreeDVehicleObject *obj, const Vehicle *anchor, int d, double &x, double &y, int depth = 0)
{
	const double along = MiddleOnMap(obj, anchor);
	x = anchor->x_pos + along * DIR_DX[d];
	y = anchor->y_pos + along * DIR_DY[d];
	const ThreeDVehicleObject *before = nullptr;
	const Vehicle *before_anchor = nullptr;
	if (depth >= 4 || !CoupledBehind(obj, anchor, before, before_anchor)) return;
	const int bd = PieceDirection(before_anchor);
	double bx, by;
	ObjectOriginOnMap(before, before_anchor, bd, bx, by, depth + 1);
	const double back = before->couple_back[0] * ObjectScale(before) * CHAIN_STEPS_PER_METRE;
	const double front = obj->couple_front[0] * ObjectScale(obj) * CHAIN_STEPS_PER_METRE;
	x = bx + back * DIR_DX[bd] - front * DIR_DX[d];
	y = by + back * DIR_DY[bd] - front * DIR_DY[d];
}

/**
 * How far along its direction from its anchor piece an object is drawn on the map (ObjectOriginOnMap()), steps of the
 * chain: what its sprite of the direction is made about.
 */
static double ObjectAlongOnMap(const ThreeDVehicleObject *obj, const Vehicle *anchor, int d)
{
	double x, y;
	ObjectOriginOnMap(obj, anchor, d, x, y);
	const double dx = DIR_DX[d], dy = DIR_DY[d];
	return ((x - anchor->x_pos) * dx + (y - anchor->y_pos) * dy) / (dx * dx + dy * dy);
}

/** The empty picture of the pieces that draw nothing. */
static SpriteID EmptyObjectSprite()
{
	if (_object_empty_sprite != 0) return _object_empty_sprite;
	SpriteID made = AllocateDerivedSpriteID();
	if (made == 0) return 0;
	_object_sprite_requests.push_back({});
	if (!SetThreeDVehicleObjectSprite(made, static_cast<uint32_t>(_object_sprite_requests.size()))) return 0;
	_object_empty_sprite = made;
	return made;
}

/**
 * The sprite of an object facing a direction, hung from one of its pieces, its crew that walks at its frames: made when it is first drawn.
 * @param along how far along its direction from the piece its origin is, steps of the chain (MiddleFromPiece(), ObjectAlongOnMap())
 * @param length the piece's length on the map, eighths of a tile
 * @param gui for the windows (ObjectSpriteRequest::gui)
 */
static SpriteID ObjectSprite(const ThreeDVehicleObject *obj, int piece, int dir, int fade, uint64_t walk, double along, int length, bool gui)
{
	/* (The piece and the place along in eighths of a step: the article of a train of lorries is hung where its
	 * coupling puts it, and a refit changes its pieces' lengths.) */
	const uint32_t where = static_cast<uint32_t>(piece & 0xFF) | (static_cast<uint32_t>(std::lround(along * 8)) & 0xFFFF) << 8 | static_cast<uint32_t>(length & 0x7F) << 24 | (gui ? 1U << 31 : 0U);
	/* On the map its own size there ("meritko_mapy"); in the windows as through the eyes. */
	const float scale = ObjectScale(obj) * (gui ? 1.0f : obj->map_scale);
	auto key = std::make_tuple(obj, static_cast<int>(where), dir, static_cast<int>(std::lround(scale * 1000)), fade, walk);
	auto it = _object_sprites.find(key);
	if (it != _object_sprites.end()) return it->second;

	ObjectSpriteRequest req;
	req.obj = obj;
	req.dir = dir;
	req.scale = scale;
	req.fade = fade;
	req.walk = walk;
	req.gui = gui;
	req.where = where;
	Point anchor = ThreeDSpriteAnchor(obj->type, length, static_cast<Direction>(dir));
	req.off_x = static_cast<float>(along * DIR_DX[dir] - anchor.x);
	req.off_y = static_cast<float>(along * DIR_DY[dir] - anchor.y);

	SpriteID made = AllocateDerivedSpriteID();
	if (made == 0) return 0;
	_object_sprite_requests.push_back(req);
	if (!SetThreeDVehicleObjectSprite(made, static_cast<uint32_t>(_object_sprite_requests.size()))) return 0;
	_object_sprites.emplace(key, made);
	return made;
}

/**
 * The sprite of an engine drawn as an object (GetCustomEngineSprite()): on the map, in the depot and the lists the
 * object hung from its anchor piece, the other pieces an empty picture; in the purchase window and the news, where
 * only the first piece is drawn, the whole object from the first piece.
 * @return whether the engine is drawn as an object
 */
bool GetThreeDVehicleObjectSprite(EngineID engine, const Vehicle *v, Direction direction, EngineImageType image_type, VehicleSpriteSeq *result)
{
	int piece = 0;
	const ThreeDVehicleObject *obj = (v != nullptr && v->engine_type == engine) ? ThreeDVehicleObjectOf(v, &piece) : GetThreeDVehicleObject(engine, &piece);
	if (obj == nullptr || direction == Direction::Invalid) return false;
	const bool alone = image_type == EngineImageType::Purchase || image_type == EngineImageType::Preview || v == nullptr || v->engine_type != engine;
	int from = alone ? 0 : obj->anchor;
	SpriteID sprite = EmptyObjectSprite();
	if (piece == from) {
		const int state = StateStep(obj, engine, v, image_type);
		/* Its crew that walks at its step of the way gone (on the map, as it moves). */
		const uint64_t walk = image_type == EngineImageType::OnMap ? WalkCode(obj, state, WalkedOf(v, obj), ObjectScale(obj), v) : 0;
		const int d = to_underlying(direction) & 7;
		/* Hung from the middle of its pieces as they are, or where its coupling puts it (an article of a train of
		 * lorries on the map); alone from its first piece as its set's lengths make it. */
		const std::vector<int> lengths = ObjectLengths(obj, alone ? nullptr : v, from);
		const double along = !alone && image_type == EngineImageType::OnMap ? ObjectAlongOnMap(obj, v, d) : MiddleFromPiece(obj, lengths, from);
		/* The purchase list and the news: a small picture at the interface's zoom, made in the background (the player,
		 * 17. 10.: "the picture in the purchase menu is tiny, what are you photographing there"). */
		const bool gui = image_type == EngineImageType::Purchase || image_type == EngineImageType::Preview;
		sprite = ObjectSprite(obj, from, d, state, walk, along, lengths[std::clamp<int>(from, 0, static_cast<int>(lengths.size()) - 1)], gui);
	}
	if (sprite == 0) return false;
	result->Set(sprite);
	return true;
}

/**
 * An engine of a set drawn from the set's own pictures, as no 3D object was found for it: when those pictures are
 * empty -- a set whose vehicles are drawn from the objects of its package -- the package was not found, and nothing at
 * all would be seen. Said once a set in the log, at level 0, with where the game looked (the colleague's
 * hra/3d/PROSBA-TATRA-V6.md: "v5 was seen neither in the purchase list nor on the road"). Only by the pictures of the
 * purchase list and of the front of a vehicle: a part of an articulated vehicle no one is meant to see has empty ones.
 */
void NoteThreeDVehicleWithoutObject(EngineID engine, const Vehicle *v, EngineImageType image_type, const VehicleSpriteSeq &seq)
{
	if (image_type != EngineImageType::Purchase && (v == nullptr || !v->IsPrimaryVehicle())) return;
	const Engine *e = Engine::GetIfValid(engine);
	if (e == nullptr || e->grf_prop.grffile == nullptr) return;
	static std::set<uint32_t> told;
	static std::set<std::pair<uint32_t, uint16_t>> looked;
	const uint32_t grfid = e->grf_prop.grfid;
	if (told.contains(grfid) || !looked.insert({grfid, e->grf_prop.local_id}).second) return;
	for (uint i = 0; i < seq.count; i++) {
		/* A pixel at the normal zoom: ZOOM_BASE square as the cache keeps it, at the finest. */
		const Sprite *s = GetSprite(seq.seq[i].sprite, SpriteType::Normal);
		if (s != nullptr && (s->width > ZOOM_BASE || s->height > ZOOM_BASE)) return;
	}
	told.insert(grfid);
	Debug(misc, 0, "3D vehicles: the set {} ({:08X}) draws its engine {} with empty pictures, and no package of its 3D objects was found (looked in {}: <package>/objekty/<set>/objekty.json, a folder or a tar, with \"grf\": \"{:08X}\")",
			e->grf_prop.grffile->filename, std::byteswap(grfid), e->grf_prop.local_id, ThreeDPackagePlaces(), std::byteswap(grfid));
}

/** An object drawn into pixels about its origin. */
struct ObjectRaster {
	int left = 0, top = 0, width = 0, height = 0;
	std::vector<Colour> px;
	std::vector<uint8_t> lit;                ///< at night, whether a pixel is of the lit glass of its lights
	std::vector<ThreeDPictureLight> lights;  ///< at night, the lights that are on, pixels from its origin
};

/**
 * The lights of a vehicle object on at night (RasterObject()): its headlights, its red lights at the back; going back
 * first, the headlights on its back end and the red lights on its front end (ThreeDVehicleShape::front_back_lights).
 * The bit of the glass of each kind (ThreeDVehicleShape::night_kind) is 1 << kind.
 */
static constexpr int LIGHTS_FRONT = 1, LIGHTS_BACK = 2, LIGHTS_FRONT_AT_BACK = 4, LIGHTS_BACK_AT_FRONT = 8;

/** Whether the glass of a triangle of a shape's "noc" is lit with these lights on. */
static inline bool NightGlassLit(const ThreeDVehicleShape &shape, size_t triangle, int lights)
{
	return (lights & (1 << (triangle < shape.night_kind.size() ? shape.night_kind[triangle] & 3 : 0))) != 0;
}

/** The texels to a metre of a shape's texture at its full size: how fine a level of it a picture needs. */
static float TexelsPerMetre(const ThreeDVehicleObject &obj, const ThreeDVehicleShape &shape, int texture = 0)
{
	/* Asked on the thread making the pictures of the vehicles too (RasterObject()). */
	/* (By the shape and its triangles: a shape made again with more parts may be where one let go of was.) */
	static std::map<std::tuple<const ThreeDVehicleShape *, size_t, int>, float> known;
	static std::mutex known_mutex;
	const auto key = std::make_tuple(&shape, shape.tri.size(), texture);
	{
		std::lock_guard lock(known_mutex);
		auto it = known.find(key);
		if (it != known.end()) return it->second;
	}
	/* The texture's size at its finest, not the texture: its finest level is made only when drawn (the textures by need).
	 * Not known yet: as the most of them are, and not kept -- taken as 1 x 1, every picture of a figure, a few pixels
	 * big, asked for its textures at their full size (three of 1024 x 1024 for a girl at a stop). */
	int tw = 1, th = 1;
	const bool size_known = obj.TextureSize(texture, tw, th);
	if (!size_known) tw = th = 1024;
	double uv_area = 0, area = 0;
	for (size_t i = 0; i + 2 < shape.tri.size(); i += 3) {
		/* Another texture than the body's: by its own triangles (the saucer's beam, 4 x 128 texels down 12 m, was
		 * made as coarse as the body's 1024 x 1024 over the whole of it: its fading in a few steps). */
		if (texture != 0 && (i / 3 >= shape.tri_tex.size() || shape.tri_tex[i / 3] != texture)) continue;
		const uint32_t a = shape.tri[i], b = shape.tri[i + 1], c = shape.tri[i + 2];
		double ux = shape.uv[b * 2] - shape.uv[a * 2], uy = shape.uv[b * 2 + 1] - shape.uv[a * 2 + 1];
		double vx = shape.uv[c * 2] - shape.uv[a * 2], vy = shape.uv[c * 2 + 1] - shape.uv[a * 2 + 1];
		/* A triangle that draws from one point of the picture (a cell of a palette: the colleague's atlases of flat
		 * colours made small, grrrrf tools/atlas_paleta.py) needs no texels at all: not counted, or the few triangles
		 * that do draw a piece of the picture -- a wheel's disc -- got a level as coarse as the mean of them all. */
		const double triangle_uv = std::abs(ux * vy - uy * vx) / 2 * tw * th;
		if (triangle_uv <= 0) continue;
		uv_area += triangle_uv;
		double px = shape.pos[b * 3] - shape.pos[a * 3], py = shape.pos[b * 3 + 1] - shape.pos[a * 3 + 1], pz = shape.pos[b * 3 + 2] - shape.pos[a * 3 + 2];
		double qx = shape.pos[c * 3] - shape.pos[a * 3], qy = shape.pos[c * 3 + 1] - shape.pos[a * 3 + 1], qz = shape.pos[c * 3 + 2] - shape.pos[a * 3 + 2];
		double cx = py * qz - pz * qy, cy = pz * qx - px * qz, cz = px * qy - py * qx;
		area += std::sqrt(cx * cx + cy * cy + cz * cz) / 2;
	}
	float density = area > 0 ? static_cast<float>(std::sqrt(uv_area / area)) : 1.0f;
	if (!size_known) return density;
	std::lock_guard lock(known_mutex);
	known.emplace(key, density);
	return density;
}

/** Whether the levels of the textures are no coarser than the cells their triangles of one point draw from (CellsLevel()); 'test3d bunky 0|1'. */
bool _three_d_cells_kept = true;

/**
 * The coarsest level of a shape's texture that keeps the colours of the cells its triangles of one point draw from
 * (ThreeDVehicleObject::CellsKeptLevel()): a level is chosen by the triangles that draw from a piece of the picture
 * (TexelsPerMetre()), and those of one point have their colours mixed with what is about their cells at a level
 * coarser than these. The player 18. 11. (topic 376): the Tatra 141's tyres blue-grey and its hubs orange on the map,
 * right only near from the eyes -- its atlas (swatches of 8 x 8 above pictures, 2048 x 512) at level 7, 16 x 4 texels.
 * @return 255 when it has none
 */
static int CellsLevel(const ThreeDVehicleObject &obj, const ThreeDVehicleShape &shape, int texture)
{
	if (!_three_d_cells_kept) return 255;
	static std::map<std::tuple<const ThreeDVehicleShape *, size_t, int>, int> known;
	static std::mutex known_mutex;
	const auto key = std::make_tuple(&shape, shape.tri.size(), texture);
	{
		std::lock_guard lock(known_mutex);
		auto it = known.find(key);
		if (it != known.end()) return it->second;
	}
	std::set<std::pair<float, float>> at;
	for (size_t i = 0; i + 2 < shape.tri.size(); i += 3) {
		const size_t ti = i / 3 < shape.tri_tex.size() ? shape.tri_tex[i / 3] : 0;
		if (static_cast<int>(ti) != texture) continue;
		const uint32_t a = shape.tri[i], b = shape.tri[i + 1], c = shape.tri[i + 2];
		const float u = shape.uv[a * 2], v = shape.uv[a * 2 + 1];
		if (shape.uv[b * 2] != u || shape.uv[c * 2] != u || shape.uv[b * 2 + 1] != v || shape.uv[c * 2 + 1] != v) continue;
		at.emplace(u, v);
	}
	int level = 255;
	if (!at.empty()) {
		std::vector<float> points;
		points.reserve(at.size() * 2);
		for (const auto &[u, v] : at) {
			points.push_back(u);
			points.push_back(v);
		}
		level = obj.CellsKeptLevel(texture, points);
	}
	std::lock_guard lock(known_mutex);
	known.emplace(key, level);
	return level;
}

/** The level of detail of the body's texture (0) of a shape for a picture: about a texel to a pixel by all its triangles (TexelsPerMetre()), no coarser than its cells (CellsLevel()). */
static int BodyLevelAt(const ThreeDVehicleObject &obj, const ThreeDVehicleShape &shape, float pixels)
{
	int level = 0;
	for (float d = TexelsPerMetre(obj, shape); d >= 2.0f * pixels && level < 12; d /= 2.0f) level++;
	return std::min(level, CellsLevel(obj, shape, 0));
}

/**
 * The level of detail of a texture of a shape for a picture: about a texel to a pixel, each texture by its own
 * triangles (TexelsPerMetre()) -- an add-on's picture over a few small parts needs a coarser level than the body's.
 * @param pixels how big a metre of the shape is on the picture
 */
static int TextureLevelAt(const ThreeDVehicleObject &obj, const ThreeDVehicleShape &shape, int texture, double pixels)
{
	const float density = TexelsPerMetre(obj, shape, texture);
	int level = 0;
	if (density <= 0.0f) {
		/* Its triangles cover nothing of it, their corners at one point (the colleague's Tatra 148: six hundred
		 * triangles of a part at 0, 0 of a picture of 4096 x 3824, made at its full size, 80 MB, for the colour of one
		 * texel). The levels are the means of the texels drawn from (DecodeTextureLevels()): one of 128 texels keeps
		 * that colour. */
		int tw = 1024, th = 1024;
		if (!obj.TextureSize(texture, tw, th)) tw = th = 1024;
		while (std::max(tw, th) >> level > 128 && level < 12) level++;
		return std::min(level, CellsLevel(obj, shape, texture));
	}
	for (double d = density; d >= 2.0 * pixels && level < 12; d /= 2.0) level++;
	return std::min(level, CellsLevel(obj, shape, texture));
}

/**
 * The paint of a state over the body's texture (texture 0) of an object: its colour by number, faded with age, then
 * rusted (the colleague's points 6 and 7) -- each texel as RasterObject() draws it and as the processor paints a
 * texture for the view from the eyes (GetThreeDEyeVehicleTexture()); the card paints so by GpuPaintOf().
 */
struct ObjectPaintOfState {
	const ThreeDVehicleObject *obj = nullptr;
	const ThreeDObjectTexture *mask = nullptr;      ///< the paint's mask, nullptr: none (or all of it, whole)
	const ThreeDObjectTexture *rust_mask = nullptr; ///< the rust's mask, nullptr: none
	bool coloured = false, whole = false;
	Colour colour, target, rust_colour;
	float start = 255.0f, fade = 0, rust_time = 0;
	int level = 0;                                  ///< the level of detail of the textures and masks
	const ThreeDObjectTexture *second_mask = nullptr; ///< a tree's second part's mask (its snow, ThreeDVehicleObject::second_paint), nullptr: none painted
	Colour second_colour;                           ///< and its colour, at the texture's lightness over the first part's
	float second_start = 255.0f;
	bool pieces = false;                            ///< the rust of pieces (ThreeDVehicleRust::Pieces()): the mask's red a piece, its green the delay
	std::array<float, THREE_D_RUST_PIECES> moments{}; ///< and each piece's moment in the vehicle's order (ThreeDVehicleRust::Moments())
	uint8_t rust_variant = 0;                       ///< that order (ThreeDVehicleState::rust_variant), for the card

	/**
	 * @param second_colour a tree's second part's colour its state gives (ThreeDVehicleState::second_colour), 0 none
	 * @param rust_variant the order of its pieces of rust its state gives (ThreeDVehicleState::rust_variant), 0 none
	 */
	ObjectPaintOfState(const ThreeDVehicleObject &obj, const ThreeDVehicleShape &shape, int level, float fade, float rust_time, uint32_t paint_colour, uint32_t second_colour = 0, uint8_t rust_variant = 0) : obj(&obj), fade(fade), rust_time(rust_time), level(level)
	{
		if (second_colour != 0) {
			this->second_mask = obj.GetSecondMask(level);
			this->second_colour = Colour(second_colour);
			this->second_start = obj.second_paint.start > 0 ? static_cast<float>(obj.second_paint.start) : 255.0f;
		}
		const ThreeDVehiclePaint &paint = obj.paint;
		this->coloured = paint.coloured || paint_colour != 0;
		this->mask = (paint.fades || this->coloured) ? obj.GetPaintMask(level) : nullptr;
		this->whole = this->coloured && shape.paint_whole;
		this->target = Colour(paint.target);
		this->colour = Colour(paint_colour != 0 ? paint_colour : paint.colour);
		this->start = paint.start > 0 ? static_cast<float>(paint.start) : 255.0f;
		this->rust_mask = rust_time > 0 ? obj.GetRustMask(level) : nullptr;
		this->rust_colour = Colour(obj.rust.target);
		if (this->rust_mask != nullptr && obj.rust.Pieces()) {
			this->pieces = true;
			this->rust_variant = rust_variant;
			obj.rust.Moments(rust_variant > 0 ? rust_variant - 1u : 0u, this->moments);
		}
	}

	/** The paint at u, v of the body's texture over its colour: coloured at the texture's lightness, faded; a tree's second part over it. */
	inline void Paint(float u, float v, float &cr, float &cg, float &cb) const
	{
		this->PaintBody(u, v, cr, cg, cb);
		if (this->second_mask == nullptr) return;
		/* A tree's second part (its snow over its crown), as an add-on's colour is laid. */
		const int mx = std::min(this->second_mask->w - 1, static_cast<int>(u * this->second_mask->w)), my = std::min(this->second_mask->h - 1, static_cast<int>(v * this->second_mask->h));
		const float m = Colour(this->second_mask->px[static_cast<size_t>(my) * this->second_mask->w + mx]).r / 255.0f;
		if (m <= 0) return;
		const float l = std::max({cr, cg, cb}) / this->second_start;
		cr += (std::min(255.0f, this->second_colour.r * l) - cr) * m;
		cg += (std::min(255.0f, this->second_colour.g * l) - cg) * m;
		cb += (std::min(255.0f, this->second_colour.b * l) - cb) * m;
	}

	/** The body's own paint at u, v (Paint()). */
	inline void PaintBody(float u, float v, float &cr, float &cg, float &cb) const
	{
		if (this->mask == nullptr && !this->whole) return;
		float m = 1.0f;
		if (this->mask != nullptr) {
			int mx = std::min(this->mask->w - 1, static_cast<int>(u * this->mask->w)), my = std::min(this->mask->h - 1, static_cast<int>(v * this->mask->h));
			m = Colour(this->mask->px[static_cast<size_t>(my) * this->mask->w + mx]).r / 255.0f;
		}
		if (m <= 0) return;
		if (this->coloured) {
			/* The colour at the texture's lightness: its own where the texture is "zacatek" light. */
			float l = std::max({cr, cg, cb}) / this->start;
			cr += (std::min(255.0f, this->colour.r * l) - cr) * m;
			cg += (std::min(255.0f, this->colour.g * l) - cg) * m;
			cb += (std::min(255.0f, this->colour.b * l) - cb) * m;
		}
		if (this->fade > 0) {
			float f = this->fade * m;
			cr += (this->target.r - cr) * f;
			cg += (this->target.g - cg) * f;
			cb += (this->target.b - cb) * f;
		}
	}

	/** The rust at u, v of the body's texture over its colour. */
	inline void Rust(float u, float v, float &cr, float &cg, float &cb) const
	{
		if (this->rust_mask == nullptr) return;
		int rx = std::min(this->rust_mask->w - 1, static_cast<int>(u * this->rust_mask->w)), ry = std::min(this->rust_mask->h - 1, static_cast<int>(v * this->rust_mask->h));
		const Colour at(this->rust_mask->px[static_cast<size_t>(ry) * this->rust_mask->w + rx]);
		float m = at.r;
		if (m <= 0) return;
		if (this->pieces) {
			/* A piece's: from the moment the vehicle drew for it, later by its delay, all rust in "nabeh". */
			if (at.r >= THREE_D_RUST_PIECES) return;
			const float f = std::clamp((this->rust_time - (this->moments[at.r] + this->obj->rust.delay_share * at.g / 255.0f)) / this->obj->rust.ramp, 0.0f, 1.0f);
			cr += (this->rust_colour.r - cr) * f;
			cg += (this->rust_colour.g - cg) * f;
			cb += (this->rust_colour.b - cb) * f;
			return;
		}
		/* Gradual: the value is the moment it starts, from nothing to all rust in "nabeh"; else how much. */
		float f = this->obj->rust.gradual ? std::clamp((this->rust_time - (m - 1) / 254.0f) / this->obj->rust.ramp, 0.0f, 1.0f) : m / 255.0f * this->rust_time;
		cr += (this->rust_colour.r - cr) * f;
		cg += (this->rust_colour.g - cg) * f;
		cb += (this->rust_colour.b - cb) * f;
	}
};

/**
 * The masks of details of an object's textures painted in the vehicle's colours of its set (the colleague's
 * hra/3d/PROSBA-NAKLADAKY-TATRA-3D.md, point 2): a texel whose mask index is of a detail the set colours by callback
 * 1C1 (the configurator, the colour by the load, by chance) in the colour of the detail at the texel's lightness, as a
 * 32bpp sprite's mask is painted (ShadeTrueColour()); a detail that is turned (a heap of marijuana to hay) its own
 * colours turned (ShiftTrueColourHue()). Faded with age as the set gives it (AgeTrueColour()). A texel of no such
 * detail stays as it is, for the colours of the states ("barvy_doplnku", "lak") -- what the colleague's index gives
 * "until then".
 */
struct ObjectDetailPaint {
	const TrueColourSet *colours = nullptr; ///< the vehicle's colours, nullptr none
	std::vector<const ThreeDDetailMask *> masks; ///< each texture's mask of details, nullptr none

	/** @param drawn the textures drawn (RasterObject()), nullptr those not: their masks are not read; empty all */
	ObjectDetailPaint(const ThreeDVehicleObject &obj, const ThreeDVehicleShape &shape, const ThreeDVehicleState *st, size_t textures, std::span<const ThreeDObjectTexture *const> drawn = {})
	{
		if (st == nullptr || st->true_colours == 0 || st->true_colours > GetTrueColourSetCount()) return;
		this->colours = &GetTrueColourSet(st->true_colours);
		this->masks.assign(textures, nullptr);
		bool any = false;
		for (size_t i = 0; i < textures; i++) {
			const int addon = i < shape.tex_addon.size() ? shape.tex_addon[i] : -1;
			if (!drawn.empty() && (i >= drawn.size() || drawn[i] == nullptr)) continue;
			if (i == 0 || addon >= 0) this->masks[i] = obj.GetDetailMask(i == 0 ? -1 : addon);
			any |= this->masks[i] != nullptr;
		}
		if (!any) this->colours = nullptr;
	}

	/** The mask of a texture, nullptr when nothing is painted by it. */
	const ThreeDDetailMask *MaskOf(size_t texture) const
	{
		return this->colours != nullptr && texture < this->masks.size() ? this->masks[texture] : nullptr;
	}

	/**
	 * Paint a texel at u, v of a texture with a mask.
	 * @return whether its detail is one the set colours (the colours of the states then leave it as it is)
	 */
	bool Paint(const ThreeDDetailMask *mask, float u, float v, float &cr, float &cg, float &cb) const
	{
		const uint8_t m = mask->At(u, v);
		if (m == 0) return false;
		for (const TrueColourRange &range : *this->colours) {
			if (m < range.first || m >= range.first + TRUE_COLOUR_RANGE_SIZE) continue;
			const Colour own(static_cast<uint8_t>(std::min(255.0f, cr)), static_cast<uint8_t>(std::min(255.0f, cg)), static_cast<uint8_t>(std::min(255.0f, cb)));
			const Colour c = range.hue ? ShiftTrueColourHue(range, own) : ShadeTrueColour(range, std::max({own.r, own.g, own.b}));
			cr = c.r;
			cg = c.g;
			cb = c.b;
			return true;
		}
		return false;
	}
};

/**
 * The camera of the pictures of an object (RasterObject()): a point of the object's frame on the picture -- turned as
 * its state has it, leant, foreshortened, seen --, a normal of it lit by the world's light, a thing that turns turned
 * about its axis. The pictures of the processor and of the graphics card (GpuRasterObject()) by the same.
 */
struct ObjectCamera {
	float scale, along, stretch, p;
	float tp, tc, ts;   ///< the state's turn about z ("otoceni")
	float ca, sa;       ///< the camera's angle
	float fx, fy, lx, ly; ///< the object's front and left in the world, for the light
	float pitch, pc, ps, roll, rc, rs;
	float spin, sc, sn;
	float es = _cam_sin, ec = _cam_cos; ///< how far down the camera looks (the elevation, not the vehicle's pitch): the thread's (CameraElevationScope)
	const float *k, *kc; ///< the axis a thing that turns turns about, and a point of it
	float ll;           ///< the length of L
	static constexpr float L[3] = {-0.55f / 1.0f, 0.35f, 0.75f};

	ObjectCamera(const ThreeDVehicleObject &obj, const ThreeDVehicleState *st, float scale, float cam_az, float world_az, float along, float p, float stretch, float spin, float pitch, float roll) :
			scale(scale), along(along), stretch(stretch), p(p), pitch(pitch), roll(roll), spin(spin), k(obj.spin_axis), kc(obj.spin_centre)
	{
		this->tp = (st != nullptr ? st->turn : 0.0f) * static_cast<float>(M_PI) / 180.0f;
		this->tc = std::cos(this->tp);
		this->ts = std::sin(this->tp);
		this->ca = std::cos(cam_az * static_cast<float>(M_PI) / 180.0f);
		this->sa = std::sin(cam_az * static_cast<float>(M_PI) / 180.0f);
		/* The light: the object's front and left in the world, the normals turned into it. */
		const float wa = (world_az + 135.0f) * static_cast<float>(M_PI) / 180.0f;
		this->fx = std::cos(wa);
		this->fy = std::sin(wa);
		this->lx = -this->fy;
		this->ly = this->fx;
		this->ll = std::sqrt(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
		const float sp = spin * static_cast<float>(M_PI) / 180.0f;
		this->sc = std::cos(sp);
		this->sn = std::sin(sp);
		const float pp = pitch * static_cast<float>(M_PI) / 180.0f;
		this->pc = std::cos(pp);
		this->ps = std::sin(pp);
		const float rp = roll * static_cast<float>(M_PI) / 180.0f;
		this->rc = std::cos(rp);
		this->rs = std::sin(rp);
	}

	/** Turned about z at its origin as the state has it (a cart pushed). */
	inline void Turned(float &vx, float &vy) const
	{
		if (this->tp == 0.0f) return;
		const float x = vx * this->tc - vy * this->ts, y = vx * this->ts + vy * this->tc;
		vx = x;
		vy = y;
	}

	/** Turned about its axis (Rodrigues): v' = v cos + (k x v) sin + k (k . v)(1 - cos). */
	inline void Spin(float &vx, float &vy, float &vz) const
	{
		const float d = k[0] * vx + k[1] * vy + k[2] * vz;
		const float cx = k[1] * vz - k[2] * vy, cy = k[2] * vx - k[0] * vz, cz = k[0] * vy - k[1] * vx;
		vx = vx * sc + cx * sn + k[0] * d * (1 - sc);
		vy = vy * sc + cy * sn + k[1] * d * (1 - sc);
		vz = vz * sc + cz * sn + k[2] * d * (1 - sc);
	}

	/** Up a hill its front higher (pitch), in a curve leaning in (roll, its left side down): about its middle on the rail. */
	inline void Lean(float &vx, float &vy, float &vz) const
	{
		if (this->pitch != 0.0f) {
			const float x = vx * this->pc - vz * this->ps, z = vx * this->ps + vz * this->pc;
			vx = x;
			vz = z;
		}
		if (this->roll != 0.0f) {
			const float y = vy * this->rc + vz * this->rs, z = vz * this->rc - vy * this->rs;
			vy = y;
			vz = z;
		}
	}

	/** A point of the vehicle's frame on the picture: turned as the state has it, foreshortened, leant, seen. */
	inline void Place(float px, float py, float pz, float &osx, float &osy, float &od) const
	{
		this->Turned(px, py);
		float x = px * this->scale * this->along, y = py * this->scale, z = pz * this->scale * this->stretch;
		/* Leant as it stands foreshortened: as steep as the ground under it, not steeper for its length shortened (#287). */
		this->Lean(x, y, z);
		const float xr = x * this->ca - y * this->sa, yr = x * this->sa + y * this->ca;
		osx = xr * this->p;
		osy = (-yr * this->es - z * this->ec) * this->p;
		od = yr * this->ec - z * this->es;
	}

	/** A point of a thing that turns: turned about its axis's point, then placed. */
	inline void PlaceSpun(float px, float py, float pz, float &osx, float &osy, float &od) const
	{
		if (this->spin != 0.0f) {
			px -= kc[0]; py -= kc[1]; pz -= kc[2];
			this->Spin(px, py, pz);
			px += kc[0]; py += kc[1]; pz += kc[2];
		}
		this->Place(px, py, pz, osx, osy, od);
	}

	/** The light's angle at a normal of it: n . L, both in the world. */
	inline float LightAt(float nx, float ny, float nz) const
	{
		this->Turned(nx, ny);
		this->Lean(nx, ny, nz);
		const float wx = nx * this->fx + ny * this->lx, wy = nx * this->fy + ny * this->ly;
		return (wx * L[0] + wy * L[1] + nz * L[2]) / this->ll;
	}

	/** And how light it is there. */
	inline float Shade(float nx, float ny, float nz) const
	{
		return 0.55f + 0.45f * std::max(0.0f, this->LightAt(nx, ny, nz));
	}
};

/** The lights on at night of an object (RasterObject()): the places they shine from on the picture, pixels from its origin. */
static void ObjectLightsOn(const ThreeDVehicleShape &whole, const ThreeDParts &parts, int lights, const ObjectCamera &cam, std::vector<ThreeDPictureLight> &out)
{
	out.clear();
	if (lights == 0) return;
	auto add_light = [&](float px, float py, float pz, ThreeDPictureLight::Kind kind) {
		float lx, ly, ld;
		cam.Place(px, py, pz, lx, ly, ld);
		out.push_back({lx / SUPERSAMPLE, ly / SUPERSAMPLE, kind});
	};
	/* The light on the way as one cone, from 5 to 11 units on (HeadlightConeLight()). */
	auto add_cone = [&](float near_x, float far_x, float py) {
		float nx, ny, fx, fy, ld;
		cam.Place(near_x, py, 0.0f, nx, ny, ld);
		cam.Place(far_x, py, 0.0f, fx, fy, ld);
		out.push_back({nx / SUPERSAMPLE, ny / SUPERSAMPLE, ThreeDPictureLight::Kind::PoolCone, fx / SUPERSAMPLE, fy / SUPERSAMPLE});
	};
	if ((lights & LIGHTS_FRONT) != 0 && !whole.front_lights.empty()) {
		float ahead = -std::numeric_limits<float>::infinity(), mid = 0;
		size_t n_front = 0;
		for (size_t i = 0; i < whole.front_lights.size() / 3; i++) n_front += ThreeDVehicleShape::Shown(i < whole.front_part.size() ? whole.front_part[i] : 0, parts) ? 1 : 0;
		for (size_t i = 0; i < whole.front_lights.size() / 3; i++) {
			if (!ThreeDVehicleShape::Shown(i < whole.front_part.size() ? whole.front_part[i] : 0, parts)) continue;
			add_light(whole.front_lights[i * 3], whole.front_lights[i * 3 + 1], whole.front_lights[i * 3 + 2], ThreeDPictureLight::Kind::Front);
			ahead = std::max(ahead, whole.front_lights[i * 3]);
			mid += whole.front_lights[i * 3 + 1] / n_front;
		}
		/* The pool on the way, on the ground before the lamps (not over the bonnet): near, and further on. */
		if (n_front > 0) {
			add_cone(ahead + 5.0f, ahead + 11.0f, mid);
		}
	}
	if ((lights & LIGHTS_BACK) != 0) {
		for (size_t i = 0; i * 3 + 2 < whole.back_lights.size(); i++) {
			if (!ThreeDVehicleShape::Shown(i < whole.back_part.size() ? whole.back_part[i] : 0, parts)) continue;
			add_light(whole.back_lights[i * 3], whole.back_lights[i * 3 + 1], whole.back_lights[i * 3 + 2], ThreeDPictureLight::Kind::Back);
		}
	}
	/* Going back first: the headlights on its back end with their pool behind it, the red lights on its front end. */
	if ((lights & LIGHTS_FRONT_AT_BACK) != 0 && !whole.front_back_lights.empty()) {
		float behind = std::numeric_limits<float>::infinity(), mid = 0;
		const size_t n = whole.front_back_lights.size() / 3;
		for (size_t i = 0; i < n; i++) {
			add_light(whole.front_back_lights[i * 3], whole.front_back_lights[i * 3 + 1], whole.front_back_lights[i * 3 + 2], ThreeDPictureLight::Kind::Front);
			behind = std::min(behind, whole.front_back_lights[i * 3]);
			mid += whole.front_back_lights[i * 3 + 1] / n;
		}
		add_cone(behind - 5.0f, behind - 11.0f, mid);
	}
	if ((lights & LIGHTS_BACK_AT_FRONT) != 0) {
		for (size_t i = 0; i * 3 + 2 < whole.back_front_lights.size(); i++) {
			add_light(whole.back_front_lights[i * 3], whole.back_front_lights[i * 3 + 1], whole.back_front_lights[i * 3 + 2], ThreeDPictureLight::Kind::Back);
		}
	}
}

struct GpuObjectPicture;
static bool PrepareGpuObject(const ThreeDVehicleObject &obj, const ThreeDVehicleShape &whole, float scale, float cam_az, float world_az, float along, float pxm, float fade, float rust_time, uint32_t tint, uint32_t paint_colour, float stretch, float spin, float pitch, float roll, int lights, int state, uint64_t walk, GpuObjectPicture &gp, const std::shared_ptr<const ThreeDBonesFrame> &bones = nullptr, bool by_bones = false);
static bool FinishGpuObject(const GpuObjectPicture &gp, ObjectRaster &out);
static std::optional<bool> GpuRasterObject(const ThreeDVehicleObject &obj, const ThreeDVehicleShape &whole, float scale, float cam_az, float world_az, float along, float pxm, float fade, ObjectRaster &out, float rust_time, uint32_t tint, uint32_t paint_colour, float stretch, float spin, float pitch, float roll, int lights, int state, uint64_t walk);

/**
 * Draw an object with the camera of the sprites, turned: the triangles through a depth buffer, each pixel the
 * texture's, lit from the corners' normals by one light fixed to the world (the colleague's: from the left above
 * as the sprites of the original game and the sets, the brightness 0.55 + 0.45 max(0, n . L), L = (-0.55, 0.35,
 * 0.75) in the world's axes), at SUPERSAMPLE times the size and shrunk, the alpha from the cover.
 * @param scale the object's metres to the game's
 * @param cam_az the angle the camera sees it at, degrees (ViewAzimuth(): its front to the right of the picture at 0)
 * @param world_az the angle it stands at in the world, the same way counted: the light is the world's
 * @param along the foreshortening along it
 * @param pxm pixels to a metre of the picture
 * @param fade how far its paint has faded to the target (FadeAmount())
 * @param rust_time how far into its rusting it is (RustTime())
 * @param tint the colour of the material an effect is coloured in ("barvy"), 0 none
 * @param paint_colour the vehicle's colour of its palette ("barvy", PaletteColour()), 0 the paint's own
 * @param stretch its height against its width (a plant of a list, "meritko" [x, y, z])
 * @param spin how far a thing that turns has turned about its axis, degrees (ThreeDVehicleObject::spin_axis)
 * @param lights at night the lights that are on (LIGHTS_FRONT, LIGHTS_BACK): their glass at full brightness over the
 *               body, its pixels marked lit, and the places they shine from (ThreeDVehicleShape::front_lights)
 * @param state the state its GRF picks (StateStep()): the parts it shows -- an add-on's node, a group of the crew --,
 *              the colours of the add-ons ("barvy_doplnku") and how far the whole object is turned ("otoceni")
 * @param walk the frames of its crew that walks (WalkCode())
 */
static bool RasterObject(const ThreeDVehicleObject &obj, float scale, float cam_az, float world_az, float along, float pxm, float fade, ObjectRaster &out, int frame = 0, float rust_time = 0, uint32_t tint = 0, uint32_t paint_colour = 0, float stretch = 1.0f, float spin = 0.0f, float pitch = 0.0f, float roll = 0.0f, int lights = 0, int state = 0, uint64_t walk = 0)
{
	const ThreeDVehicleShape *whole = obj.GetShape(obj.ShapeFrame(frame, walk), obj.PartsOf(state));
	if (whole == nullptr) return false;
	/* On the graphics card where there is one (three_d_gpu.h); what it cannot draw the processor draws. */
	if (ThreeDGpuAvailable()) {
		const std::optional<bool> drawn = GpuRasterObject(obj, *whole, scale, cam_az, world_az, along, pxm, fade, out, rust_time, tint, paint_colour, stretch, spin, pitch, roll, lights, state, walk);
		if (drawn.has_value()) return *drawn;
	}
	/* As detailed as the picture is fine (the colleague's lorries and wagons are in full detail, PROSBA point 12: "the
	 * game makes fewer triangles when it is far"): its corners joined about one and a half pixels apart (Simpler()).
	 * Its textures, lamps and glass stay the whole shape's. */
	const ThreeDVehicleShape *shape = whole->Simpler(1.5 / (pxm * SUPERSAMPLE * std::max(scale, 0.1f)));
	/* The parts the state shows; the whole object turned about z at its origin as the state has it (a cart pushed). */
	const ThreeDParts parts = obj.PartsOf(state);
	const ThreeDVehicleState *st = obj.State(state);
	const int ss = SUPERSAMPLE;
	const float p = pxm * ss;
	const ObjectCamera cam(obj, st, scale, cam_az, world_az, along, p, stretch, spin, pitch, roll);
	const bool lit = !shape->nrm.empty();

	const size_t n = shape->pos.size() / 3;
	std::vector<float> sx(n), sy(n), depth(n), light(n, 1.0f);
	float minx = std::numeric_limits<float>::infinity(), miny = minx, maxx = -minx, maxy = -minx;
	auto place = [&](float px, float py, float pz, float &osx, float &osy, float &od) { cam.Place(px, py, pz, osx, osy, od); };
	auto shade = [&](float nx, float ny, float nz) { return cam.Shade(nx, ny, nz); };
	/* The triangles drawn: of the parts the state shows (an object of seventy five loads draws one), the glass after
	 * the rest; only their corners are placed, and the picture is as big as they are. */
	std::vector<size_t> drawn_triangles, glass_triangles;
	std::vector<uint8_t> used(n, 0);
	for (size_t t = 0; t + 2 < shape->tri.size(); t += 3) {
		const uint8_t part = t / 3 < shape->tri_part.size() ? shape->tri_part[t / 3] : 0;
		const bool glass = shape->IsSeeThrough(t / 3);
		if (part != ThreeDVehicleShape::PART_GLASS && !ThreeDVehicleShape::Shown(part, parts)) continue;
		(glass ? glass_triangles : drawn_triangles).push_back(t);
		for (int c = 0; c < 3; c++) used[shape->tri[t + c]] = 1;
	}
	for (size_t i = 0; i < n; i++) {
		if (used[i] == 0) continue;
		cam.PlaceSpun(shape->pos[i * 3], shape->pos[i * 3 + 1], shape->pos[i * 3 + 2], sx[i], sy[i], depth[i]);
		minx = std::min(minx, sx[i]); maxx = std::max(maxx, sx[i]);
		miny = std::min(miny, sy[i]); maxy = std::max(maxy, sy[i]);
		if (lit) {
			float nx = shape->nrm[i * 3], ny = shape->nrm[i * 3 + 1], nz = shape->nrm[i * 3 + 2];
			if (spin != 0.0f) cam.Spin(nx, ny, nz);
			light[i] = shade(nx, ny, nz);
		}
	}
	/* The side of a triangle facing away left out where its shape knows its outer side (a car of BeamNG); placed with
	 * its length or height turned the other way, the picture is the model mirrored. */
	if (!shape->facing.empty()) {
		const int mirror = along * stretch < 0 ? -1 : 1;
		auto away = [&](size_t t) {
			const uint32_t a = shape->tri[t], b = shape->tri[t + 1], c = shape->tri[t + 2];
			const double cross = static_cast<double>(sx[b] - sx[a]) * (sy[c] - sy[a]) - static_cast<double>(sy[b] - sy[a]) * (sx[c] - sx[a]);
			return shape->FacesAway(t / 3, cross, mirror);
		};
		std::erase_if(drawn_triangles, away);
		std::erase_if(glass_triangles, away);
	}
	/* The crew that walks (the colleague's hra/3d/PROSBA-SPECIAL-3D.md): each figure the state shows at its frame of
	 * the way gone, turned, sized and stood at its place in the vehicle's frame, then as the vehicle. */
	struct CrewPiece {
		const ThreeDVehicleObject *fig;
		const ThreeDVehicleShape *shape;
		float scale;
		int state; ///< a piece of a load: its figure's state in the cargo's colour; 0 as it is
		std::vector<float> sx, sy, depth, light;
	};
	std::vector<CrewPiece> crew;
	auto add_piece = [&](const ThreeDVehicleObject *fig, const ThreeDVehicleShape *fs, const float at[3], float turn, float size, int piece_state) {
		CrewPiece &c = crew.emplace_back(CrewPiece{fig, fs, size, piece_state, {}, {}, {}, {}});
		const size_t m = fs->pos.size() / 3;
		const bool flit = lit && fs->nrm.size() == fs->pos.size();
		c.sx.resize(m);
		c.sy.resize(m);
		c.depth.resize(m);
		c.light.assign(m, 1.0f);
		const float wa = turn * static_cast<float>(M_PI) / 180.0f, wc = std::cos(wa), ws = std::sin(wa);
		for (size_t i = 0; i < m; i++) {
			const float fx0 = fs->pos[i * 3], fy0 = fs->pos[i * 3 + 1];
			place(at[0] + (fx0 * wc - fy0 * ws) * size, at[1] + (fx0 * ws + fy0 * wc) * size, at[2] + fs->pos[i * 3 + 2] * size, c.sx[i], c.sy[i], c.depth[i]);
			minx = std::min(minx, c.sx[i]); maxx = std::max(maxx, c.sx[i]);
			miny = std::min(miny, c.sy[i]); maxy = std::max(maxy, c.sy[i]);
			if (flit) {
				const float nx = fs->nrm[i * 3], ny = fs->nrm[i * 3 + 1];
				c.light[i] = shade(nx * wc - ny * ws, nx * ws + ny * wc, fs->nrm[i * 3 + 2]);
			}
		}
	};
	const std::vector<ThreeDWalkingCrew> &walking = obj.WalkingCrew();
	size_t slot = 0;
	for (size_t k = 0; k < walking.size(); k++) {
		const ThreeDWalkingCrew &w = walking[k];
		if (!ThreeDVehicleShape::Shown(w.part, parts)) continue;
		const size_t shown = slot++;
		int frame = obj.CrewFrame(walk, shown);
		const ThreeDVehicleObject *wf = w.FigureAt(frame);
		const ThreeDVehicleShape *fs = wf->GetShape(frame);
		float at[3];
		w.At(*whole, w.behind ? obj.GetShape() : nullptr, at);
		if (fs != nullptr) add_piece(wf, fs, at, w.turn, w.scale, 0);
	}
	/* The pieces of the shared loads on its bed (the colleague's hra/3d/TATRY-138-NAKLADY-PRO-HRU.md): each where it
	 * lies in the vehicle's frame, then as the vehicle; in the colour of the cargo. */
	if (std::vector<ThreeDLoadPieces> loads; GetThreeDLoadPieces(st, loads)) {
		for (const ThreeDLoadPieces &load : loads) {
			if (const ThreeDVehicleShape *ls = load.fig->GetShape(load.frame); ls != nullptr) {
				for (const ThreeDLoadPlace &at : load.places) add_piece(load.fig, ls, at.at, at.turn, at.scale, load.state);
			}
		}
	}
	if (minx > maxx) return false;
	int left = static_cast<int>(std::floor(minx)), top = static_cast<int>(std::floor(miny));
	left -= ((left % ss) + ss) % ss;
	top -= ((top % ss) + ss) % ss;
	int width = static_cast<int>(std::ceil(maxx)) - left + 1, height = static_cast<int>(std::ceil(maxy)) - top + 1;
	width += (ss - width % ss) % ss;
	height += (ss - height % ss) % ss;
	if (width <= 0 || height <= 0 || static_cast<size_t>(width) * height > 64u * 1024 * 1024) return false;

	/* The level of the textures: about a texel to a pixel, each its own. */
	const int level = BodyLevelAt(obj, *shape, p);
	auto level_of = [&](int k) {
		return k == 0 ? level : TextureLevelAt(obj, *shape, k, p);
	};
	/* Only the textures of the triangles drawn (and the body's, for a triangle without one): those of the add-ons the
	 * state does not show are not made at all (an add-on's picture is of sixteen million pixels). */
	std::vector<const ThreeDObjectTexture *> texs(std::max<size_t>(1, whole->pngs.size()), nullptr);
	texs[0] = obj.GetTexture(level, 0);
	for (const std::vector<size_t> *list : {&drawn_triangles, &glass_triangles}) {
		for (size_t t : *list) {
			const size_t ti = t / 3 < shape->tri_tex.size() ? shape->tri_tex[t / 3] : 0;
			if (ti < texs.size() && texs[ti] == nullptr) texs[ti] = obj.GetTexture(level_of(static_cast<int>(ti)), static_cast<int>(ti));
		}
	}
	/* The paint of the body's texture: a colour by number, faded with age (the colleague's point 6); the rust after
	 * the paint has faded (the colleague: the paint fades, the rust grows over it). */
	const ObjectPaintOfState painted(obj, *whole, level, fade, rust_time, paint_colour, st != nullptr ? st->second_colour : 0, st != nullptr ? st->rust_variant : 0);
	/* The masks of details in the vehicle's colours of its set (callback 1C1). */
	const ObjectDetailPaint details(obj, *whole, st, texs.size(), texs);
	/* The textures an effect is coloured in: those of its material ("barvy"), the texture times the colour. */
	const Colour tint_colour(tint);
	std::vector<bool> tinted(texs.size(), false);
	if (tint != 0) {
		for (size_t i = 0; i < texs.size() && i < whole->tex_names.size(); i++) tinted[i] = whole->tex_names[i] == obj.tint_material;
	}

	/* The add-ons' colours the state gives, each over its mask at the texture's lightness. */
	struct AddonPaint {
		const ThreeDObjectTexture *mask = nullptr;
		Colour colour;
		float start = 255.0f;
	};
	std::vector<AddonPaint> addon_paint(texs.size());
	for (size_t i = 0; i < texs.size() && i < whole->tex_addon.size(); i++) {
		const int a = whole->tex_addon[i];
		if (texs[i] == nullptr) continue; // not drawn
		if (a < 0 || st == nullptr || static_cast<size_t>(a) >= st->addon_colours.size() || st->addon_colours[a] == 0) continue;
		addon_paint[i].mask = obj.GetAddonMask(a, level);
		addon_paint[i].colour = Colour(st->addon_colours[a]);
		addon_paint[i].start = obj.addons[a].start > 0 ? static_cast<float>(obj.addons[a].start) : 255.0f;
	}

	std::vector<float> zb(static_cast<size_t>(width) * height, std::numeric_limits<float>::infinity());
	std::vector<Colour> buf(static_cast<size_t>(width) * height, Colour(0, 0, 0, 0));
	/* Each subpixel whether it is lit -- not darkened at night: of a material with a light of its own (tex_glow), or
	 * of the glass of a lamp on at night (below). */
	const bool glows = whole->Glows() || std::ranges::any_of(crew, [](const CrewPiece &c) { return c.shape->Glows(); });
	std::vector<uint8_t> litbuf(glows ? buf.size() : 0, 0);
	/* A texel lit by the light at it (k), and a material's own light over it, unshaded: the texel times its colour, or
	 * its colour alone. */
	auto shine = [](uint32_t glow, float cr, float cg, float cb, float k) {
		float r = cr * k, g = cg * k, b = cb * k;
		if (glow != 0) {
			const Colour e(glow);
			if (e.a == ThreeDVehicleShape::GLOW_TEXTURED) {
				r += e.r * cr / 255.0f;
				g += e.g * cg / 255.0f;
				b += e.b * cb / 255.0f;
			} else {
				r += e.r;
				g += e.g;
				b += e.b;
			}
		}
		return Colour(static_cast<uint8_t>(std::min(255.0f, r)), static_cast<uint8_t>(std::min(255.0f, g)), static_cast<uint8_t>(std::min(255.0f, b)));
	};
	/* A triangle of a shape through the depth: of the vehicle's (its body painted, its add-ons coloured, an effect
	 * tinted) or of its crew that walks (as it is). */
	auto fill = [&](const ThreeDVehicleShape &s, const std::vector<float> &sx, const std::vector<float> &sy, const std::vector<float> &depth, const std::vector<float> &light, const std::vector<const ThreeDObjectTexture *> &texs, size_t t, bool body, const ObjectPaintOfState *own = nullptr) {
		const uint32_t a = s.tri[t], b = s.tri[t + 1], c = s.tri[t + 2];
		const int ti0 = t / 3 < s.tri_tex.size() ? s.tri_tex[t / 3] : 0;
		/* A decal nearer (ThreeDVehicleShape::DECAL_NEARER, as the card draws it; the depth in the game's units), with
		 * the texture and the paint of the surface it is the material of again (Undecal()). */
		const float nearer = s.Decal(static_cast<size_t>(ti0)) ? ThreeDVehicleShape::DECAL_NEARER * scale : 0.0f;
		const int ti = static_cast<int>(s.Undecal(static_cast<size_t>(ti0)));
		const ThreeDObjectTexture *tex = texs[static_cast<size_t>(ti) < texs.size() ? ti : 0];
		if (tex == nullptr) return;
		const uint32_t glow = s.Glow(static_cast<size_t>(ti));
		const float ax = sx[a] - left, ay = sy[a] - top, bx = sx[b] - left, by = sy[b] - top, cx = sx[c] - left, cy = sy[c] - top;
		const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
		if (std::abs(area) < 1e-6f) return;
		int x0 = std::max(0, static_cast<int>(std::floor(std::min({ax, bx, cx})))), x1 = std::min(width - 1, static_cast<int>(std::ceil(std::max({ax, bx, cx}))));
		int y0 = std::max(0, static_cast<int>(std::floor(std::min({ay, by, cy})))), y1 = std::min(height - 1, static_cast<int>(std::ceil(std::max({ay, by, cy}))));
		const float inv = 1.0f / area;
		for (int py = y0; py <= y1; py++) {
			const float qy = py + 0.5f;
			for (int px = x0; px <= x1; px++) {
				const float qx = px + 0.5f;
				float w0 = ((cx - bx) * (qy - by) - (cy - by) * (qx - bx)) * inv;
				float w1 = ((ax - cx) * (qy - cy) - (ay - cy) * (qx - cx)) * inv;
				float w2 = 1.0f - w0 - w1;
				if (w0 < 0 || w1 < 0 || w2 < 0) continue;
				size_t at = static_cast<size_t>(py) * width + px;
				float dz = w0 * depth[a] + w1 * depth[b] + w2 * depth[c] - nearer;
				if (dz >= zb[at]) continue;
				float u = w0 * s.uv[a * 2] + w1 * s.uv[b * 2] + w2 * s.uv[c * 2];
				float v = w0 * s.uv[a * 2 + 1] + w1 * s.uv[b * 2 + 1] + w2 * s.uv[c * 2 + 1];
				u -= std::floor(u);
				v -= std::floor(v);
				int tx = std::min(tex->w - 1, static_cast<int>(u * tex->w)), ty = std::min(tex->h - 1, static_cast<int>(v * tex->h));
				uint32_t texel = tex->px[static_cast<size_t>(ty) * tex->w + tx];
				if (texel == 0) continue; // a hole in the texture
				float k = w0 * light[a] + w1 * light[b] + w2 * light[c];
				Colour col(texel);
				float cr = col.r, cg = col.g, cb = col.b;
				if (!body) {
					if (own != nullptr && ti == 0) own->Paint(u, v, cr, cg, cb);
					zb[at] = dz;
					buf[at] = shine(glow, cr, cg, cb, k);
					if (!litbuf.empty()) litbuf[at] = glow != 0 ? 1 : 0;
					continue;
				}
				/* A detail the set colours in the vehicle's colours; else the colours of the state. */
				const ThreeDDetailMask *dm = details.MaskOf(ti);
				const bool by_detail = dm != nullptr && details.Paint(dm, u, v, cr, cg, cb);
				if (ti == 0 && !by_detail) painted.Paint(u, v, cr, cg, cb);
				if (!by_detail && static_cast<size_t>(ti) < addon_paint.size() && addon_paint[ti].mask != nullptr) {
					const AddonPaint &ap = addon_paint[ti];
					const int mx = std::min(ap.mask->w - 1, static_cast<int>(u * ap.mask->w)), my = std::min(ap.mask->h - 1, static_cast<int>(v * ap.mask->h));
					const float m = Colour(ap.mask->px[static_cast<size_t>(my) * ap.mask->w + mx]).r / 255.0f;
					if (m > 0) {
						const float l = std::max({cr, cg, cb}) / ap.start;
						cr += (std::min(255.0f, ap.colour.r * l) - cr) * m;
						cg += (std::min(255.0f, ap.colour.g * l) - cg) * m;
						cb += (std::min(255.0f, ap.colour.b * l) - cb) * m;
					}
				}
				if (tint != 0 && static_cast<size_t>(ti) < tinted.size() && tinted[ti]) {
					cr = cr * tint_colour.r / 255.0f;
					cg = cg * tint_colour.g / 255.0f;
					cb = cb * tint_colour.b / 255.0f;
				}
				if (ti == 0) painted.Rust(u, v, cr, cg, cb);
				zb[at] = dz;
				buf[at] = shine(glow, cr, cg, cb, k);
				if (!litbuf.empty()) litbuf[at] = glow != 0 ? 1 : 0;
			}
		}
	};
	for (size_t t : drawn_triangles) fill(*shape, sx, sy, depth, light, texs, t, true);
	for (const CrewPiece &c : crew) {
		/* Its textures at about a texel to a pixel, as big as it is drawn. */
		int crew_level = 0;
		for (float d = TexelsPerMetre(*c.fig, *c.shape); d >= 2.0f * p * c.scale && crew_level < 12; d /= 2.0f) crew_level++;
		crew_level = std::min(crew_level, CellsLevel(*c.fig, *c.shape, 0));
		std::vector<const ThreeDObjectTexture *> crew_texs(std::max<size_t>(1, c.shape->pngs.size()));
		for (size_t i = 0; i < crew_texs.size(); i++) crew_texs[i] = c.fig->GetTexture(crew_level, static_cast<int>(i));
		/* A piece of a load in its cargo's colour over its mask, as a vehicle's paint. */
		std::optional<ObjectPaintOfState> own;
		if (c.state != 0) own.emplace(*c.fig, *c.shape, crew_level, 0.0f, 0.0f, PaletteColour(c.fig, c.state));
		for (size_t t = 0; t + 2 < c.shape->tri.size(); t += 3) fill(*c.shape, c.sx, c.sy, c.depth, c.light, crew_texs, t, false, own.has_value() ? &*own : nullptr);
	}

	/* The glass of its windows ("sklo") and what is of a material "BLEND" (the ghost), after all else: see-through,
	 * each layer of it laying its colour over what is behind by its alpha, not hiding what is behind it (no depth
	 * written); over nothing, a pane of that alpha. */
	for (size_t t : glass_triangles) {
		const uint32_t a = shape->tri[t], b = shape->tri[t + 1], c = shape->tri[t + 2];
		const int ti0 = t / 3 < shape->tri_tex.size() ? shape->tri_tex[t / 3] : 0;
		/* Glass lying in a solid surface, a decal (the UAZ van's right side): nearer, as the card draws it. */
		const float nearer = shape->Decal(static_cast<size_t>(ti0)) ? ThreeDVehicleShape::DECAL_NEARER * scale : 0.0f;
		const int ti = static_cast<int>(shape->Undecal(static_cast<size_t>(ti0)));
		const ThreeDObjectTexture *tex = texs[static_cast<size_t>(ti) < texs.size() ? ti : 0];
		const float material_alpha = shape->SeeThroughAlpha(t / 3);
		const bool by_texel = shape->BlendsByTexel(t / 3);
		const uint32_t glow = shape->Glow(static_cast<size_t>(ti));
		const float ax = sx[a] - left, ay = sy[a] - top, bx = sx[b] - left, by = sy[b] - top, cx = sx[c] - left, cy = sy[c] - top;
		const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
		if (std::abs(area) < 1e-6f) continue;
		int x0 = std::max(0, static_cast<int>(std::floor(std::min({ax, bx, cx})))), x1 = std::min(width - 1, static_cast<int>(std::ceil(std::max({ax, bx, cx}))));
		int y0 = std::max(0, static_cast<int>(std::floor(std::min({ay, by, cy})))), y1 = std::min(height - 1, static_cast<int>(std::ceil(std::max({ay, by, cy}))));
		const float inv = 1.0f / area;
		for (int py = y0; py <= y1; py++) {
			const float qy = py + 0.5f;
			for (int px = x0; px <= x1; px++) {
				const float qx = px + 0.5f;
				const float w0 = ((cx - bx) * (qy - by) - (cy - by) * (qx - bx)) * inv;
				const float w1 = ((ax - cx) * (qy - cy) - (ay - cy) * (qx - cx)) * inv;
				const float w2 = 1.0f - w0 - w1;
				if (w0 < 0 || w1 < 0 || w2 < 0) continue;
				const size_t at = static_cast<size_t>(py) * width + px;
				const float dz = w0 * depth[a] + w1 * depth[b] + w2 * depth[c] - nearer;
				if (dz >= zb[at]) continue;
				float u = w0 * shape->uv[a * 2] + w1 * shape->uv[b * 2] + w2 * shape->uv[c * 2];
				float v = w0 * shape->uv[a * 2 + 1] + w1 * shape->uv[b * 2 + 1] + w2 * shape->uv[c * 2 + 1];
				u -= std::floor(u);
				v -= std::floor(v);
				const int tx = std::min(tex->w - 1, static_cast<int>(u * tex->w)), ty = std::min(tex->h - 1, static_cast<int>(v * tex->h));
				const Colour g(tex->px[static_cast<size_t>(ty) * tex->w + tx]);
				/* A material "BLEND": as see-through as its texel too (the saucer's beam fading to the ground). */
				const float glass_alpha = by_texel ? material_alpha * g.a / 255.0f : material_alpha;
				if (glass_alpha <= 0.0f) continue;
				const float k = w0 * light[a] + w1 * light[b] + w2 * light[c];
				const Colour shone = shine(glow, g.r, g.g, g.b, k);
				const float gr = shone.r, gg = shone.g, gb = shone.b;
				if (glow != 0 && !litbuf.empty()) litbuf[at] = 1;
				Colour &d = buf[at];
				if (d.a == 0) {
					d = Colour(static_cast<uint8_t>(gr), static_cast<uint8_t>(gg), static_cast<uint8_t>(gb), static_cast<uint8_t>(glass_alpha * 255.0f));
				} else {
					const float keep = 1.0f - glass_alpha;
					const float da = d.a / 255.0f, na = da + glass_alpha * (1.0f - da);
					d = Colour(static_cast<uint8_t>((d.r * da * keep + gr * glass_alpha) / na), static_cast<uint8_t>((d.g * da * keep + gg * glass_alpha) / na), static_cast<uint8_t>((d.b * da * keep + gb * glass_alpha) / na), static_cast<uint8_t>(std::min(255.0f, na * 255.0f)));
				}
			}
		}
	}

	/* At night the glass of its lights that are on (the colleague's hra/3d/PROSBA-SVETLA-VOZIDEL-UZLY.md): over the
	 * body as it is turned and leant, in its material's colour unshaded, through the depth (it lies a few millimetres
	 * before the body), each subpixel of it marked lit; and where its lights are, the pool of the headlights ahead. */
	if (lights != 0 && !whole->night_tri.empty()) {
		if (litbuf.empty()) litbuf.assign(static_cast<size_t>(width) * height, 0);
		const size_t corners = whole->night_pos.size() / 3;
		std::vector<float> nx(corners), ny(corners), nd(corners);
		for (size_t i = 0; i < corners; i++) place(whole->night_pos[i * 3], whole->night_pos[i * 3 + 1], whole->night_pos[i * 3 + 2], nx[i], ny[i], nd[i]);
		const float bias = 0.03f * scale; // a few centimetres: the glass is drawn over the lamp it lies on
		for (size_t t = 0; t + 2 < whole->night_tri.size(); t += 3) {
			const size_t tn = t / 3;
			if (!NightGlassLit(*whole, tn, lights)) continue;
			/* The lamps of a part only where the part is (the cab's headlights only on the cab shown). */
			if (!ThreeDVehicleShape::Shown(tn < whole->night_part.size() ? whole->night_part[tn] : 0, parts)) continue;
			const Colour glass(tn < whole->night_colour.size() ? whole->night_colour[tn] : Colour(255, 244, 216).data);
			const uint32_t a = whole->night_tri[t], b = whole->night_tri[t + 1], c = whole->night_tri[t + 2];
			if (a >= corners || b >= corners || c >= corners) continue;
			const float ax = nx[a] - left, ay = ny[a] - top, bx = nx[b] - left, by = ny[b] - top, cx = nx[c] - left, cy = ny[c] - top;
			const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
			if (std::abs(area) < 1e-6f) continue;
			const float inv = 1.0f / area;
			int x0 = std::max(0, static_cast<int>(std::floor(std::min({ax, bx, cx})))), x1 = std::min(width - 1, static_cast<int>(std::ceil(std::max({ax, bx, cx}))));
			int y0 = std::max(0, static_cast<int>(std::floor(std::min({ay, by, cy})))), y1 = std::min(height - 1, static_cast<int>(std::ceil(std::max({ay, by, cy}))));
			for (int py = y0; py <= y1; py++) {
				const float qy = py + 0.5f;
				for (int px = x0; px <= x1; px++) {
					const float qx = px + 0.5f;
					const float w0 = ((cx - bx) * (qy - by) - (cy - by) * (qx - bx)) * inv;
					const float w1 = ((ax - cx) * (qy - cy) - (ay - cy) * (qx - cx)) * inv;
					const float w2 = 1.0f - w0 - w1;
					if (w0 < 0 || w1 < 0 || w2 < 0) continue;
					const size_t at = static_cast<size_t>(py) * width + px;
					const float dz = w0 * nd[a] + w1 * nd[b] + w2 * nd[c];
					if (dz >= zb[at] + bias) continue;
					zb[at] = std::min(zb[at], dz);
					buf[at] = Colour(glass.r, glass.g, glass.b);
					litbuf[at] = 1;
				}
			}
		}
	}
	ObjectLightsOn(*whole, parts, lights, cam, out.lights);

	/* Shrink: the mean of the covered subpixels by their alpha, the alpha from how much they cover (a pane of glass over
	 * nothing a part); lit where any of them is (a lamp far off smaller than a pixel still shines). */
	out.width = width / ss;
	out.height = height / ss;
	out.left = left / ss;
	out.top = top / ss;
	out.px.assign(static_cast<size_t>(out.width) * out.height, Colour(0, 0, 0, 0));
	out.lit.assign(litbuf.empty() ? 0 : out.px.size(), 0);
	bool any = false;
	for (int y = 0; y < out.height; y++) {
		for (int x = 0; x < out.width; x++) {
			uint r = 0, g = 0, bl = 0, cover = 0, glass = 0;
			for (int dy = 0; dy < ss; dy++) {
				for (int dx = 0; dx < ss; dx++) {
					const size_t at = static_cast<size_t>(y * ss + dy) * width + (x * ss + dx);
					Colour cc = buf[at];
					if (cc.a == 0) continue;
					r += cc.r * cc.a; g += cc.g * cc.a; bl += cc.b * cc.a; cover += cc.a;
					if (!litbuf.empty() && litbuf[at] != 0) glass++;
				}
			}
			if (cover == 0) continue;
			any = true;
			out.px[static_cast<size_t>(y) * out.width + x] = Colour(r / cover, g / cover, bl / cover, static_cast<uint8_t>(cover / (ss * ss)));
			if (glass > 0) out.lit[static_cast<size_t>(y) * out.width + x] = 1;
		}
	}
	/* Not a pixel of it seen (the colleague's lorry without its trailer: the trailer's main file is two transparent
	 * triangles of a millimetre, its state shows nothing): no picture, and no lights of it. */
	if (!any) return false;
	return true;
}

/*
 * The colours of the details of a vehicle's set as the graphics card paints them (ThreeDGpuPaint::detail_colours): by
 * the set's colours, a picture of each mask index (a row) at each lightness (a column) -- the colour ShadeTrueColour()
 * gives, or for a detail turned its turn, saturation and value --, as ObjectDetailPaint::Paint() picks the first detail
 * of the index. Kept by the colours themselves; let go of when the objects are read anew.
 */
static std::vector<std::pair<TrueColourSet, std::shared_ptr<const ThreeDObjectTexture>>> _gpu_detail_colours;
static std::mutex _gpu_detail_colours_mutex;

/** The picture of the colours of the details of a set (_gpu_detail_colours), made the first time. */
static std::shared_ptr<const ThreeDObjectTexture> GpuDetailColoursOf(const TrueColourSet &colours)
{
	std::lock_guard lock(_gpu_detail_colours_mutex);
	for (const auto &[known, made] : _gpu_detail_colours) {
		if (known == colours) return made;
	}
	auto t = std::make_shared<ThreeDObjectTexture>();
	t->w = 256;
	t->h = 256;
	t->px.assign(256 * 256, 0);
	std::vector<bool> taken(256, false);
	for (const TrueColourRange &range : colours) {
		for (uint m = range.first; m < range.first + TRUE_COLOUR_RANGE_SIZE && m < 256; m++) {
			if (m == 0 || taken[m]) continue; // the first detail of an index paints it; 0 none
			taken[m] = true;
			uint32_t *row = &t->px[static_cast<size_t>(m) * 256];
			if (range.hue) {
				row[0] = Colour(static_cast<uint8_t>(range.hue_turn + 128), range.hue_sat, range.hue_val, 128).data;
				for (int l = 1; l < 256; l++) row[l] = Colour(0, 0, 0, 128).data;
				continue;
			}
			for (int l = 0; l < 256; l++) {
				Colour c = ShadeTrueColour(range, static_cast<uint8_t>(l));
				c.a = 255;
				row[l] = c.data;
			}
		}
	}
	if (_gpu_detail_colours.size() > 64) _gpu_detail_colours.clear();
	_gpu_detail_colours.emplace_back(colours, t);
	return t;
}

/** The objects are read anew: the colours of their sets' details go with them. */
static void ForgetGpuDetailColours()
{
	std::lock_guard lock(_gpu_detail_colours_mutex);
	_gpu_detail_colours.clear();
}

/**
 * How the graphics card paints a texture of an object as it draws it (GpuRasterObject()): as RasterObject() paints a
 * pixel over it -- the details in the vehicle's colours of its set, the body's paint faded, the add-ons' colours, an
 * effect's tint, the rust --, each texel on the card as it is drawn. It was painted on the processor once for each
 * state, level and colour, a texture of a lorry tens of megabytes (the player, 18. 10.: "the paint on the card").
 * @param held keeps the colours of the details while the picture is drawn
 */
static ThreeDGpuPaint GpuPaintOf(const ThreeDVehicleObject &obj, const ThreeDVehicleShape &whole, const ThreeDVehicleState *st, int index, const ObjectPaintOfState &painted, const ObjectDetailPaint &details, uint32_t tint, std::vector<std::shared_ptr<const ThreeDObjectTexture>> &held, int level = -1)
{
	ThreeDGpuPaint g;
	auto rgb = [](Colour c) { return std::array<float, 3>{static_cast<float>(c.r), static_cast<float>(c.g), static_cast<float>(c.b)}; };
	if (const ThreeDDetailMask *dm = details.MaskOf(index); dm != nullptr && details.colours != nullptr) {
		std::shared_ptr<const ThreeDObjectTexture> lut = GpuDetailColoursOf(*details.colours);
		g.detail = dm;
		g.detail_colours = lut.get();
		held.push_back(std::move(lut));
	}
	const bool body = index == 0;
	if (body && (painted.mask != nullptr || painted.whole)) {
		g.body = true;
		g.paint_mask = painted.mask;
		g.coloured = painted.coloured;
		g.colour = rgb(painted.colour);
		g.target = rgb(painted.target);
		g.start = painted.start;
		g.fade = painted.fade;
	}
	const int a = static_cast<size_t>(index) < whole.tex_addon.size() ? whole.tex_addon[index] : -1;
	if (a >= 0 && st != nullptr && static_cast<size_t>(a) < st->addon_colours.size() && st->addon_colours[a] != 0) {
		/* The add-on's mask as fine as its texture (TextureLevelAt()), else as the body's. */
		g.addon_mask = obj.GetAddonMask(a, level >= 0 ? level : painted.level);
		g.addon_colour = rgb(Colour(st->addon_colours[a]));
		g.addon_start = obj.addons[a].start > 0 ? static_cast<float>(obj.addons[a].start) : 255.0f;
	} else if (body && painted.second_mask != nullptr) {
		/* A tree's second part (its snow) over the body's paint, as an add-on's colour is laid over it. */
		g.addon_mask = painted.second_mask;
		g.addon_colour = rgb(painted.second_colour);
		g.addon_start = painted.second_start;
	}
	if (tint != 0 && static_cast<size_t>(index) < whole.tex_names.size() && whole.tex_names[index] == obj.tint_material) {
		g.tinted = true;
		g.tint = rgb(Colour(tint));
	}
	if (body && painted.rust_mask != nullptr) {
		g.rust_mask = painted.rust_mask;
		g.rust_colour = rgb(painted.rust_colour);
		g.rust_time = painted.rust_time;
		g.rust_ramp = obj.rust.ramp;
		g.rust_gradual = obj.rust.gradual;
		if (painted.pieces) {
			g.rust_pieces = &obj.rust;
			g.rust_variant = painted.rust_variant;
		}
	}
	return g;
}

/** The extent of all the corners of a shape: x0, x1, y0, y1, z0, z1 (ThreeDVehicleShape::all, else counted). */
static void ShapeExtent(const ThreeDVehicleShape &s, float e[6])
{
	if (s.all[1] > s.all[0] || s.all[3] > s.all[2] || s.all[5] > s.all[4]) {
		std::copy(std::begin(s.all), std::end(s.all), e);
		return;
	}
	for (int k = 0; k < 3; k++) {
		e[k * 2] = std::numeric_limits<float>::infinity();
		e[k * 2 + 1] = -std::numeric_limits<float>::infinity();
	}
	for (size_t i = 0; i + 2 < s.pos.size(); i += 3) {
		for (int k = 0; k < 3; k++) {
			e[k * 2] = std::min(e[k * 2], s.pos[i + k]);
			e[k * 2 + 1] = std::max(e[k * 2 + 1], s.pos[i + k]);
		}
	}
}

/**
 * A frame of a figure as the card draws it: posed by the card by its bones (ThreeDBonesFrame) where it is a figure on
 * bones and the card poses them (ThreeDGpuPosesBones()) -- no shape of the frame posed by the processor --, else the
 * shape of the frame.
 * @param try_only not waited for: what is not made yet is made in the background (TryGetBones(), TryGetShape())
 * @param[out] bones the frame's joints; nullptr: the shape returned is the frame's own
 * @param[out] posed what the frame's shape has as it is posed: its extent, its seat (ThreeDBonesFrame::posed, or the shape)
 * @return the shape to draw -- its shape at rest, or the frame's --; nullptr, not made yet (or none)
 */
const ThreeDVehicleShape *ThreeDCardFrame(const ThreeDVehicleObject &fig, int frame, bool try_only, std::shared_ptr<const ThreeDBonesFrame> &bones, const ThreeDVehicleShape *&posed)
{
	bones = nullptr;
	posed = nullptr;
	if (fig.OnBones() && ThreeDGpuPosesBones()) {
		std::shared_ptr<const ThreeDBonesFrame> b = try_only ? fig.TryGetBones(frame) : fig.GetBones(frame);
		if (b == nullptr) return nullptr;
		if (b->rest != nullptr) {
			bones = std::move(b);
			posed = &bones->posed;
			return bones->rest.get();
		}
		/* The card cannot pose it (more joints than a corner names): the processor's frames. */
	}
	const ThreeDVehicleShape *s = try_only ? fig.TryGetShape(frame) : fig.GetShape(frame);
	posed = s;
	return s;
}

/**
 * A figure's picture for the map no more pixels across than this as it is drawn (SUPERSAMPLE times its own): one bigger
 * is made at a coarser zoom and its pixels doubled on the map (FigurePictureZoom()), as the map's sprites at 16x are
 * doubled from 8x. A dragon three times its size zoomed 16 times in was 5608 x 4188, some 90 MB read back from the
 * card at once and 47 MB kept, each frame of its flight a new one (the player, 24. 10.: the phone went down as he
 * zoomed in on the dragon over the sea).
 */
static constexpr float FIGURE_PICTURE_SIDE = 2048.0f;

/**
 * The zoom a figure's picture for the map is made at: the map's, or coarser while the picture would be more than
 * FIGURE_PICTURE_SIDE across.
 * @param[out] up how many times coarser: its pixels drawn doubled so many times (AddTurnedVehiclePicture())
 * @param side the most it may be across, subpixels
 */
static ZoomLevel FigurePictureZoom(const ThreeDVehicleShape &shape, float scale, ZoomLevel zoom, int &up, float side = FIGURE_PICTURE_SIDE)
{
	float e[6];
	ShapeExtent(shape, e);
	/* Seen from above at the camera's angle: as wide as its diagonal, as tall as that foreshortened and its height. */
	const float across = std::hypot(e[1] - e[0], e[3] - e[2]), tall = std::max(0.0f, e[5] - e[4]);
	const float side_m = std::max(across, across * _cam_sin + tall * _cam_cos) * scale * SUPERSAMPLE;
	up = 0;
	while (zoom < ZoomLevel::Max && side_m * PXM_16X / (1 << to_underlying(zoom)) > side) {
		zoom = static_cast<ZoomLevel>(to_underlying(zoom) + 1);
		up++;
	}
	return zoom;
}

/** A picture of an object for the card (PrepareGpuObject()), drawn with others at once (ThreeDGpuRender()), shrunk to its pixels (FinishGpuObject()). */
struct GpuObjectPicture {
	ThreeDGpuPicture pic;
	std::vector<std::shared_ptr<const ThreeDObjectTexture>> held; ///< the colours of its details, kept till it is drawn
	int left = 0, top = 0;                  ///< where its subpixels begin
	std::vector<ThreeDPictureLight> lights; ///< its lights on at night (ObjectLightsOn())
};

/**
 * RasterObject() on the graphics card (three_d_gpu.h): the same picture -- the camera, the light, the paint, the
 * glass, the crew that walks, the lights at night, at SUPERSAMPLE times the size and shrunk the same way, of the shape
 * as simple as the picture is small -- its triangles drawn by the card instead of one by one here. The picture is as
 * big as the boxes of what is drawn are seen, then cut to its pixels (FinishGpuObject()). Made ready here, drawn by
 * the card with the others asked for at once (ThreeDGpuRender()).
 * @return whether there is a picture to draw
 */
static bool PrepareGpuObject(const ThreeDVehicleObject &obj, const ThreeDVehicleShape &whole, float scale, float cam_az, float world_az, float along, float pxm, float fade, float rust_time, uint32_t tint, uint32_t paint_colour, float stretch, float spin, float pitch, float roll, int lights, int state, uint64_t walk, GpuObjectPicture &gp, const std::shared_ptr<const ThreeDBonesFrame> &bones, bool by_bones)
{
	/* All it asks for is for the card alone (ThreeDTexturesForCard): its textures, and the masks of its paint, its
	 * rust and its add-ons too, which the card lays as it draws it -- asked for as the processor's, the masks of every
	 * thing in sight kept their pixels here though the card held them (the rig on the player's save: of the vehicles'
	 * 73 MB of textures here 33 MB so; the player's diary of 17. 11.: 518 MB of them). */
	const ThreeDTexturesForCard all_for_card;
	/* A figure on bones posed by the card (bones): whole its shape at rest, the frame's extent and seat its pose's. */
	const ThreeDVehicleShape &frame_of = bones != nullptr ? bones->posed : whole;
	const ThreeDParts parts = obj.PartsOf(state);
	const ThreeDVehicleState *st = obj.State(state);
	const int ss = SUPERSAMPLE;
	const float p = pxm * ss;
	const ObjectCamera cam(obj, st, scale, cam_az, world_az, along, p, stretch, spin, pitch, roll);
	/* Its corners joined about one and a half pixels apart, as RasterObject() draws it (Simpler()); not made yet, not
	 * waited for (ThreeDLazyNoWait, CardVehicle()), the whole shape meanwhile. */
	const ThreeDVehicleShape &shape = *whole.Simpler(1.5 / (pxm * SUPERSAMPLE * std::max(scale, 0.1f)));
	const bool lit = !shape.nrm.empty();

	ThreeDGpuPicture &pic = gp.pic;
	pic.glass_alpha = whole.glass_alpha;
	std::vector<std::shared_ptr<const ThreeDObjectTexture>> &held = gp.held;
	float minx = std::numeric_limits<float>::infinity(), miny = minx, mind = minx, maxx = -minx, maxy = -minx, maxd = -minx;
	auto grow = [&](float x, float y, float d) {
		minx = std::min(minx, x); maxx = std::max(maxx, x);
		miny = std::min(miny, y); maxy = std::max(maxy, y);
		mind = std::min(mind, d); maxd = std::max(maxd, d);
	};
	/* A shape's frame on the picture is affine: its matrix from where the origin and the unit vectors are seen; what of
	 * the shape is seen lies within its box's corners seen. */
	auto matrix_of = [](auto &&to, ThreeDGpuMatrix &m) {
		float ox, oy, od;
		to(0.0f, 0.0f, 0.0f, ox, oy, od);
		m = {};
		for (int a = 0; a < 3; a++) {
			float x, y, d;
			to(a == 0 ? 1.0f : 0.0f, a == 1 ? 1.0f : 0.0f, a == 2 ? 1.0f : 0.0f, x, y, d);
			m[a] = x - ox;
			m[4 + a] = y - oy;
			m[8 + a] = d - od;
		}
		m[3] = ox;
		m[7] = oy;
		m[11] = od;
		m[15] = 1.0f;
	};
	auto box = [&](const ThreeDVehicleShape &s, auto &&to) {
		float e[6];
		ShapeExtent(s, e);
		if (!(e[1] >= e[0])) return;
		for (int i = 0; i < 8; i++) {
			float x, y, d;
			to(e[(i & 1) ? 1 : 0], e[(i & 2) ? 3 : 2], e[(i & 4) ? 5 : 4], x, y, d);
			grow(x, y, d);
		}
	};
	/* The light at a corner from its normal: n . light, the linear part of ObjectCamera::LightAt(). */
	auto light_of = [](auto &&at, std::array<float, 3> &l) {
		for (int a = 0; a < 3; a++) l[a] = at(a == 0 ? 1.0f : 0.0f, a == 1 ? 1.0f : 0.0f, a == 2 ? 1.0f : 0.0f);
	};

	/* The vehicle, turned about its axis if it turns; its textures at about a texel to a pixel, painted as its state has it. */
	auto vehicle_to = [&cam](float x, float y, float z, float &ox, float &oy, float &od) { cam.PlaceSpun(x, y, z, ox, oy, od); };
	{
		ThreeDGpuMesh &m = pic.meshes.emplace_back();
		m.shape = &shape;
		m.bones = bones;
		m.triangles = ThreeDGpuTrianglesOf(shape, parts, true, whole.pngs.size());
		matrix_of(vehicle_to, m.matrix);
		m.lit = lit;
		light_of([&cam, spin](float nx, float ny, float nz) {
			if (spin != 0.0f) cam.Spin(nx, ny, nz);
			return cam.LightAt(nx, ny, nz);
		}, m.light);
		box(frame_of, vehicle_to);
		const int level = BodyLevelAt(obj, shape, p);
		/* Its textures as they are, each at its own level, painted by the card as they are drawn (GpuPaintOf()). */
		m.textures.assign(m.triangles->used.size(), nullptr);
		std::vector<int> levels(m.textures.size(), level);
		for (size_t i = 0; i < m.textures.size(); i++) {
			if (!m.triangles->used[i]) continue;
			if (i != 0) levels[i] = TextureLevelAt(obj, shape, static_cast<int>(i), p);
			/* For the card alone (ThreeDTexturesForCard): a level whose pixels were let go of as the card holds it will do. */
			const ThreeDTexturesForCard for_card;
			m.textures[i] = obj.GetTexture(levels[i], static_cast<int>(i));
		}
		const ObjectPaintOfState painted(obj, whole, level, fade, rust_time, paint_colour, st != nullptr ? st->second_colour : 0, st != nullptr ? st->rust_variant : 0);
		const ObjectDetailPaint details(obj, whole, st, std::max<size_t>(1, whole.pngs.size()), m.textures);
		m.paints.resize(m.textures.size());
		for (size_t i = 0; i < m.textures.size(); i++) {
			if (m.textures[i] != nullptr) m.paints[i] = GpuPaintOf(obj, whole, st, static_cast<int>(i), painted, details, tint, held, levels[i]);
		}
	}
	/* The crew that walks: each figure the state shows at its frame of the way gone, turned, sized and stood at its
	 * place in the vehicle's frame, then as the vehicle; its textures as they are. */
	const std::vector<ThreeDWalkingCrew> &walking = obj.WalkingCrew();
	size_t slot = 0;
	for (size_t k = 0; k < walking.size(); k++) {
		const ThreeDWalkingCrew &w = walking[k];
		if (!ThreeDVehicleShape::Shown(w.part, parts)) continue;
		const size_t shown = slot++;
		/* Posed by the card where it is on bones and the vehicle is (by_bones). */
		std::shared_ptr<const ThreeDBonesFrame> crew_bones;
		const ThreeDVehicleShape *crew_posed = nullptr;
		int frame = obj.CrewFrame(walk, shown);
		const ThreeDVehicleObject *wf = w.FigureAt(frame);
		const ThreeDVehicleShape *fs = by_bones ? ThreeDCardFrame(*wf, frame, false, crew_bones, crew_posed) : wf->GetShape(frame);
		if (fs == nullptr) continue;
		if (crew_posed == nullptr) crew_posed = fs;
		const float wa = w.turn * static_cast<float>(M_PI) / 180.0f, wc = std::cos(wa), ws = std::sin(wa);
		std::array<float, 3> at;
		w.At(frame_of, w.behind ? obj.GetShape() : nullptr, at.data());
		auto crew_to = [&cam, &w, at, wc, ws](float fx0, float fy0, float fz0, float &ox, float &oy, float &od) {
			cam.Place(at[0] + (fx0 * wc - fy0 * ws) * w.scale, at[1] + (fx0 * ws + fy0 * wc) * w.scale, at[2] + fz0 * w.scale, ox, oy, od);
		};
		ThreeDGpuMesh &m = pic.meshes.emplace_back();
		m.shape = fs;
		m.bones = crew_bones;
		m.triangles = ThreeDGpuTrianglesOf(*fs, 0, false, fs->pngs.size());
		matrix_of(crew_to, m.matrix);
		m.lit = lit && fs->nrm.size() == fs->pos.size();
		light_of([&cam, wc, ws](float nx, float ny, float nz) { return cam.LightAt(nx * wc - ny * ws, nx * ws + ny * wc, nz); }, m.light);
		box(*crew_posed, crew_to);
		int crew_level = 0;
		for (float d = TexelsPerMetre(*wf, *fs); d >= 2.0f * p * w.scale && crew_level < 12; d /= 2.0f) crew_level++;
		crew_level = std::min(crew_level, CellsLevel(*wf, *fs, 0));
		m.textures.assign(m.triangles->used.size(), nullptr);
		for (size_t i = 0; i < m.textures.size(); i++) {
			const ThreeDTexturesForCard for_card;
			if (m.triangles->used[i]) m.textures[i] = wf->GetTexture(crew_level, static_cast<int>(i));
		}
	}
	/* The pieces of the shared loads on its bed, each where it lies, as the vehicle; in the cargo's colour over the
	 * piece's mask, painted by the card as a vehicle's paint. */
	std::vector<ThreeDLoadPieces> loads;
	GetThreeDLoadPieces(st, loads);
	for (const ThreeDLoadPieces &load : loads) {
		std::shared_ptr<const ThreeDBonesFrame> load_bones;
		const ThreeDVehicleShape *load_posed = nullptr;
		if (const ThreeDVehicleShape *ls = by_bones ? ThreeDCardFrame(*load.fig, load.frame, false, load_bones, load_posed) : load.fig->GetShape(load.frame); ls != nullptr) {
			if (load_posed == nullptr) load_posed = ls;
			/* Its textures as fine as its biggest one needs (a girl on a bench twice her size). */
			float biggest = 1.0f;
			for (const ThreeDLoadPlace &at : load.places) biggest = std::max(biggest, at.scale);
			int load_level = 0;
			for (float d = TexelsPerMetre(*load.fig, *ls); d >= 2.0f * p * biggest && load_level < 12; d /= 2.0f) load_level++;
			load_level = std::min(load_level, CellsLevel(*load.fig, *ls, 0));
			std::shared_ptr<const ThreeDGpuTriangles> triangles = ThreeDGpuTrianglesOf(*ls, 0, false, ls->pngs.size());
			std::vector<const ThreeDObjectTexture *> textures(triangles->used.size(), nullptr);
			std::vector<int> levels(textures.size(), load_level);
			for (size_t i = 0; i < textures.size(); i++) {
				if (!triangles->used[i]) continue;
				if (i != 0) levels[i] = TextureLevelAt(*load.fig, *ls, static_cast<int>(i), p * biggest);
				const ThreeDTexturesForCard for_card;
				textures[i] = load.fig->GetTexture(levels[i], static_cast<int>(i));
			}
			std::vector<ThreeDGpuPaint> paints;
			if (load.state != 0) {
				const ObjectPaintOfState painted(*load.fig, *ls, load_level, 0.0f, 0.0f, PaletteColour(load.fig, load.state));
				const ObjectDetailPaint details(*load.fig, *ls, nullptr, std::max<size_t>(1, ls->pngs.size()), textures);
				paints.resize(textures.size());
				for (size_t i = 0; i < textures.size(); i++) {
					if (textures[i] != nullptr) paints[i] = GpuPaintOf(*load.fig, *ls, load.fig->State(load.state), static_cast<int>(i), painted, details, 0, held, levels[i]);
				}
			}
			for (const ThreeDLoadPlace &at : load.places) {
				const float wa = at.turn * static_cast<float>(M_PI) / 180.0f, wc = std::cos(wa), ws = std::sin(wa);
				auto piece_to = [&cam, &at, wc, ws](float fx0, float fy0, float fz0, float &ox, float &oy, float &od) {
					cam.Place(at.at[0] + (fx0 * wc - fy0 * ws) * at.scale, at.at[1] + (fx0 * ws + fy0 * wc) * at.scale, at.at[2] + fz0 * at.scale, ox, oy, od);
				};
				ThreeDGpuMesh &m = pic.meshes.emplace_back();
				m.shape = ls;
				m.bones = load_bones;
				m.triangles = triangles;
				matrix_of(piece_to, m.matrix);
				m.lit = lit && ls->nrm.size() == ls->pos.size();
				light_of([&cam, wc, ws](float nx, float ny, float nz) { return cam.LightAt(nx * wc - ny * ws, nx * ws + ny * wc, nz); }, m.light);
				box(*load_posed, piece_to);
				m.textures = textures;
				m.paints = paints;
			}
		}
	}
	/* At night the glass of its lights that are on, over the body as it is turned and leant, a few centimetres before
	 * it (it lies on the lamp). */
	const bool night = lights != 0 && !whole.night_tri.empty();
	if (night) {
		const size_t corners = whole.night_pos.size() / 3;
		std::vector<float> nx(corners), ny(corners), nd(corners);
		for (size_t i = 0; i < corners; i++) cam.Place(whole.night_pos[i * 3], whole.night_pos[i * 3 + 1], whole.night_pos[i * 3 + 2], nx[i], ny[i], nd[i]);
		const float bias = 0.03f * scale;
		for (size_t t = 0; t + 2 < whole.night_tri.size(); t += 3) {
			const size_t tn = t / 3;
			if (!NightGlassLit(whole, tn, lights)) continue;
			if (!ThreeDVehicleShape::Shown(tn < whole.night_part.size() ? whole.night_part[tn] : 0, parts)) continue;
			const uint32_t a = whole.night_tri[t], b = whole.night_tri[t + 1], c = whole.night_tri[t + 2];
			if (a >= corners || b >= corners || c >= corners) continue;
			ThreeDGpuNightTriangle &g = pic.night.emplace_back();
			const uint32_t abc[3] = {a, b, c};
			for (int i = 0; i < 3; i++) {
				g.x[i] = nx[abc[i]];
				g.y[i] = ny[abc[i]];
				g.depth[i] = nd[abc[i]] - bias;
				grow(g.x[i], g.y[i], g.depth[i]);
			}
			g.colour = tn < whole.night_colour.size() ? whole.night_colour[tn] : Colour(255, 244, 216).data;
		}
	}
	if (minx > maxx) return false;
	/* As RasterObject() aligns its picture: its subpixels in whole pixels of the picture shrunk. */
	int left = static_cast<int>(std::floor(minx)), top = static_cast<int>(std::floor(miny));
	left -= ((left % ss) + ss) % ss;
	top -= ((top % ss) + ss) % ss;
	int width = static_cast<int>(std::ceil(maxx)) - left + 1, height = static_cast<int>(std::ceil(maxy)) - top + 1;
	width += (ss - width % ss) % ss;
	height += (ss - height % ss) % ss;
	if (width <= 0 || height <= 0 || static_cast<size_t>(width) * height > 64u * 1024 * 1024) return false;
	pic.width = width;
	pic.height = height;
	const float margin = 0.01f * (maxd - mind) + 0.01f;
	pic.depth_near = mind - margin;
	pic.depth_far = maxd + margin;
	for (ThreeDGpuMesh &m : pic.meshes) {
		m.matrix[3] -= left;
		m.matrix[7] -= top;
	}
	for (ThreeDGpuNightTriangle &g : pic.night) {
		for (int i = 0; i < 3; i++) {
			g.x[i] -= left;
			g.y[i] -= top;
		}
	}
	/* Lit where a material has a light of its own (tex_glow), day and night: the card marks those pixels too. */
	const bool glows = std::ranges::any_of(pic.meshes, [](const ThreeDGpuMesh &m) { return m.shape->Glows(); });
	pic.read_lit = night || glows;
	gp.left = left;
	gp.top = top;
	ObjectLightsOn(whole, parts, lights, cam, gp.lights);
	return true;
}

/** A picture of an object the card drew (PrepareGpuObject()) shrunk as RasterObject() does, cut to its pixels: false when not a pixel of it is seen. */
static bool FinishGpuObject(const GpuObjectPicture &gp, ObjectRaster &out)
{
	const ThreeDGpuPicture &pic = gp.pic;
	const int ss = SUPERSAMPLE;
	const int width = pic.width, height = pic.height, left = gp.left, top = gp.top;
	/* Shrink as RasterObject() does: the mean of the covered subpixels by their alpha (the card's colours have it
	 * multiplied in), the alpha from how much they cover; lit where any is. Then cut to the pixels drawn. */
	const int ow = width / ss, oh = height / ss;
	std::vector<Colour> px(static_cast<size_t>(ow) * oh, Colour(0, 0, 0, 0));
	std::vector<uint8_t> lit_px(pic.read_lit ? px.size() : 0, 0);
	int x0 = ow, y0 = oh, x1 = -1, y1 = -1;
	for (int y = 0; y < oh; y++) {
		for (int x = 0; x < ow; x++) {
			uint r = 0, g = 0, bl = 0, cover = 0, glass = 0;
			for (int dy = 0; dy < ss; dy++) {
				for (int dx = 0; dx < ss; dx++) {
					const size_t at = static_cast<size_t>(y * ss + dy) * width + (x * ss + dx);
					const Colour cc(pic.pixels[at]);
					if (cc.a == 0) continue;
					r += cc.r * 255u; g += cc.g * 255u; bl += cc.b * 255u; cover += cc.a;
					if (!pic.lit.empty() && pic.lit[at] != 0) glass++;
				}
			}
			if (cover == 0) continue;
			px[static_cast<size_t>(y) * ow + x] = Colour(std::min(255u, r / cover), std::min(255u, g / cover), std::min(255u, bl / cover), static_cast<uint8_t>(cover / (ss * ss)));
			if (glass > 0 && !lit_px.empty()) lit_px[static_cast<size_t>(y) * ow + x] = 1;
			x0 = std::min(x0, x); x1 = std::max(x1, x);
			y0 = std::min(y0, y); y1 = std::max(y1, y);
		}
	}
	/* Not a pixel of it seen: no picture, and no lights of it. */
	if (x1 < x0) return false;
	out.left = left / ss + x0;
	out.top = top / ss + y0;
	out.width = x1 - x0 + 1;
	out.height = y1 - y0 + 1;
	out.px.resize(static_cast<size_t>(out.width) * out.height);
	out.lit.assign(pic.read_lit ? out.px.size() : 0, 0);
	for (int y = 0; y < out.height; y++) {
		std::copy_n(px.begin() + static_cast<size_t>(y + y0) * ow + x0, out.width, out.px.begin() + static_cast<size_t>(y) * out.width);
		if (pic.read_lit) std::copy_n(lit_px.begin() + static_cast<size_t>(y + y0) * ow + x0, out.width, out.lit.begin() + static_cast<size_t>(y) * out.width);
	}
	out.lights = gp.lights;
	return true;
}

/**
 * RasterObject() on the graphics card, a picture alone (PrepareGpuObject()).
 * @return whether there is a picture; nullopt: the card could not draw it (a texture bigger than it holds), the
 *         processor draws it
 */
static std::optional<bool> GpuRasterObject(const ThreeDVehicleObject &obj, const ThreeDVehicleShape &whole, float scale, float cam_az, float world_az, float along, float pxm, float fade, ObjectRaster &out, float rust_time, uint32_t tint, uint32_t paint_colour, float stretch, float spin, float pitch, float roll, int lights, int state, uint64_t walk)
{
	GpuObjectPicture gp;
	if (!PrepareGpuObject(obj, whole, scale, cam_az, world_az, along, pxm, fade, rust_time, tint, paint_colour, stretch, spin, pitch, roll, lights, state, walk, gp)) return false;
	ThreeDGpuPicture *one = &gp.pic;
	if (!ThreeDGpuRender({&one, 1}) || !gp.pic.drawn) return std::nullopt;
	return FinishGpuObject(gp, out);
}

/**
 * The pixels of a sprite of an object (MakeThreeDVehicleObjectSprite()): at 16x for the map, the levels coarser made
 * from it as from a set's zin16; for the windows (ObjectSpriteRequest::gui) at the zoom of the interface, not at 16x
 * and shrunk. On either thread.
 */
static bool RasterObjectSprite(const ObjectSpriteRequest &req, ZoomLevel zoom, float fade, float rust_time, uint32_t paint_colour, ObjectRaster &r)
{
	const float along = (SqueezedType(req.obj->type) && (req.dir & 1)) ? SQUEEZE : 1.0f;
	const float az = ViewAzimuth(req.dir);
	return RasterObject(*req.obj, req.scale, az, az, along, PXM_16X / (1 << to_underlying(zoom)), fade, r, 0, rust_time, 0, paint_colour, 1.0f, 0.0f, 0.0f, 0.0f, 0, req.fade, req.walk) && r.width <= UINT16_MAX && r.height <= UINT16_MAX;
}

/** The zoom a sprite of an object is made at: 16x for the map, the interface's for the windows. */
static ZoomLevel ObjectSpriteZoom(const ObjectSpriteRequest &req)
{
	return req.gui ? _gui_zoom : ZoomLevel::Min;
}

/** A sprite of an object made on the thread (ThreeDVehicleObjectSpriteStandIn()), for MakeThreeDVehicleObjectSprite() to take. */
struct SpriteMadeInBackground {
	ObjectRaster raster;
	ZoomLevel zoom = ZoomLevel::Min; ///< the zoom it was made at (ObjectSpriteZoom())
	bool drawn = false;              ///< false: not a pixel of the object seen
	/* Made ready for the sprite cache by the thread too (EncodeThreeDObjectSpriteOffMainThread()): the raster let go
	 * of then, the main thread takes this (TakeThreeDVehicleObjectSpriteEncoded()). */
	std::unique_ptr<std::byte[]> encoded; ///< the sprite as the cache keeps it; nullptr: only the raster
	size_t encoded_size = 0;
	const SpriteEncoder *encoder = nullptr;        ///< the blitter it was made for
	ZoomLevel zoom_min = ZoomLevel::Min, zoom_max = ZoomLevel::Max; ///< and the settings its levels were made by
	bool mitchell = false;
};
/**
 * Whether a sprite the thread made ready for the cache (SpriteMadeInBackground::encoded) is for the blitter there is
 * now and by the settings its levels are made by now: one that is not is made anew.
 */
static bool EncodedSpriteFits(const SpriteMadeInBackground &m)
{
	return m.encoder == BlitterFactory::GetCurrentBlitter() && m.zoom_min == _settings_client.gui.zoom_min && m.zoom_max == _settings_client.gui.zoom_max && m.mitchell == _settings_client.gui.sprite_mitchell;
}

/** The sprites made on the thread, by their request; those asked of it. Under _bg_sprites_mutex. */
static std::map<uint32_t, SpriteMadeInBackground> _bg_sprites_made;
static std::set<uint32_t> _bg_sprites_asked;
static std::mutex _bg_sprites_mutex;
/** Some came: the windows, and the vehicles of the map, that draw them are drawn again (_owed_pictures_timer). */
static std::atomic<bool> _gui_sprites_came = false;
static std::atomic<bool> _map_sprites_came = false;

/** The cell of the purchase list a sprite for the windows may fill (FillObjectSprite()), pixels; 0: no limit. The main thread's to ask (ObjectSpriteCellOf()). */
struct ObjectSpriteCell {
	int w = 0, h = 0;
};

/** The cell a sprite of an object for the windows is made to fit (GetVehicleImageCellSize()): on the main thread. */
static ObjectSpriteCell ObjectSpriteCellOf(const ObjectSpriteRequest &req)
{
	if (!req.gui || req.obj == nullptr) return {};
	const VehicleCellSize cell = GetVehicleImageCellSize(req.obj->type, EngineImageType::Purchase);
	return {static_cast<int>(cell.extend_left + cell.extend_right), static_cast<int>(cell.height)};
}

/**
 * The pixels of a sprite of an object (RasterObjectSprite()) as the sprite cache takes them, at the level they were
 * made at: about the point the game draws the sprite about. On either thread (MakeThreeDVehicleObjectSprite(), the
 * thread of ThreeDVehicleObjectSpriteStandIn()).
 * @param drawn false: not a pixel of the object seen -- a transparent pixel
 * @param cell for the windows, the cell it may fill
 * @return the level made
 */
static ZoomLevels FillObjectSprite(const ObjectSpriteRequest &req, ZoomLevel zoom, const ObjectRaster &r, bool drawn, ObjectSpriteCell cell, SpriteLoader::SpriteCollection &sprite)
{
	ZoomLevels avail;
	if (!drawn) {
		/* The empty picture, or an object that cannot be drawn: a transparent pixel. */
		SpriteLoader::Sprite &s = sprite[ZoomLevel::Min];
		s.colours = SpriteComponents{SpriteComponent::RGB, SpriteComponent::Alpha};
		s.width = 1;
		s.height = 1;
		s.x_offs = 0;
		s.y_offs = 0;
		s.AllocateData(ZoomLevel::Min, 1);
		avail.Set(ZoomLevel::Min);
		return avail;
	}
	SpriteLoader::Sprite &s = sprite[zoom];
	s.colours = SpriteComponents{SpriteComponent::RGB, SpriteComponent::Alpha};
	/* The object's origin from the point the sprite is drawn about, in pixels of the zoom (RemapCoords()). */
	const double ox = (req.off_y - req.off_x) * 2.0 * ZOOM_BASE / (1 << to_underlying(zoom)), oy = (req.off_x + req.off_y) * static_cast<double>(ZOOM_BASE) / (1 << to_underlying(zoom));
	/* For the windows: no bigger than the cell of the list of its kind of vehicle -- an object taller or longer than
	 * that made smaller as a whole (the player, 15. 11.: "the ships' purchase list, the yacht's picture is too big,
	 * the submarine's too": the yacht with its mast three rows tall over its neighbours). */
	double fit = 1.0;
	if (req.gui && r.width > 0 && r.height > 0 && cell.w > 0 && cell.h > 0) fit = std::min({1.0, static_cast<double>(cell.w) / r.width, static_cast<double>(cell.h) / r.height});
	if (fit < 1.0) {
		const int w = std::max(1, static_cast<int>(std::lround(r.width * fit))), h = std::max(1, static_cast<int>(std::lround(r.height * fit)));
		s.width = static_cast<uint16_t>(w);
		s.height = static_cast<uint16_t>(h);
		s.x_offs = static_cast<int16_t>(std::lround((r.left + ox) * fit));
		s.y_offs = static_cast<int16_t>(std::lround((r.top + oy) * fit));
		s.AllocateData(zoom, static_cast<size_t>(w) * h);
		for (int y = 0; y < h; y++) {
			const int y0 = y * r.height / h, y1 = std::max(y0 + 1, (y + 1) * r.height / h);
			for (int x = 0; x < w; x++) {
				const int x0 = x * r.width / w, x1 = std::max(x0 + 1, (x + 1) * r.width / w);
				/* The pixels under it averaged, their colours by how opaque they are. */
				uint64_t sr = 0, sg = 0, sb = 0, sa = 0, n = 0;
				for (int yy = y0; yy < y1; yy++) {
					for (int xx = x0; xx < x1; xx++) {
						const Colour c = r.px[static_cast<size_t>(yy) * r.width + xx];
						sr += static_cast<uint64_t>(c.r) * c.a;
						sg += static_cast<uint64_t>(c.g) * c.a;
						sb += static_cast<uint64_t>(c.b) * c.a;
						sa += c.a;
						n++;
					}
				}
				SpriteLoader::CommonPixel &d = s.data[static_cast<size_t>(y) * w + x];
				d.r = sa > 0 ? static_cast<uint8_t>(sr / sa) : 0;
				d.g = sa > 0 ? static_cast<uint8_t>(sg / sa) : 0;
				d.b = sa > 0 ? static_cast<uint8_t>(sb / sa) : 0;
				d.a = static_cast<uint8_t>(sa / std::max<uint64_t>(n, 1));
				d.m = 0;
			}
		}
	} else {
		s.width = static_cast<uint16_t>(r.width);
		s.height = static_cast<uint16_t>(r.height);
		s.x_offs = static_cast<int16_t>(r.left + std::lround(ox));
		s.y_offs = static_cast<int16_t>(r.top + std::lround(oy));
		s.AllocateData(zoom, static_cast<size_t>(r.width) * r.height);
		for (size_t i = 0; i < r.px.size(); i++) {
			SpriteLoader::CommonPixel &d = s.data[i];
			d.r = r.px[i].r;
			d.g = r.px[i].g;
			d.b = r.px[i].b;
			d.a = r.px[i].a;
			d.m = 0;
		}
	}
	avail.Set(zoom);
	return avail;
}

/**
 * What stands in on the map for a sprite of an object not made yet: the vehicle's sprite of the nearest direction made
 * (a vehicle turning shows the way it faced a moment longer), else nothing (the first of its object).
 */
static SpriteID NearestObjectSpriteMade(const ObjectSpriteRequest &req)
{
	for (int off = 1; off <= 4; off++) {
		for (int side : {1, -1}) {
			const int dir = (req.dir + side * off) & 7;
			auto it = _object_sprites.find(std::make_tuple(req.obj, static_cast<int>(req.where), dir, static_cast<int>(std::lround(req.scale * 1000)), req.fade, req.walk));
			if (it != _object_sprites.end() && ThreeDObjectSpriteMade(it->second)) return it->second;
		}
	}
	return EmptyObjectSprite();
}

/**
 * What the sprite cache draws for a sprite of an object not made yet (the main thread, GetRawSprite()): it is made on
 * the thread in the background, and drawn again when it comes. For the windows (ObjectSpriteRequest::gui) the object
 * read is tenths of a second, the first of a set seconds; the purchase list stood still as it scrolled, for a picture
 * of a few pixels (the player, 17. 10.: "the picture in the purchase menu is tiny, what are you photographing there"):
 * nothing drawn till then. On the map, the first vehicle of an object stood the game two or three seconds, each
 * direction after it ten or twenty milliseconds, "the last place where 0 degrees may bite" (the player, 17. 10.): the
 * vehicle's nearest direction made stands in. The rig makes it now.
 * @return the sprite to draw instead; 0: make it now (it is made)
 */
SpriteID ThreeDVehicleObjectSpriteStandIn(uint32_t request)
{
	if (request < 1 || request > _object_sprite_requests.size()) return 0;
	const ObjectSpriteRequest &req = _object_sprite_requests[request - 1];
	if (req.obj == nullptr || _three_d_load_at_once) return 0;
	const ZoomLevel zoom = ObjectSpriteZoom(req);
	{
		std::lock_guard lock(_bg_sprites_mutex);
		auto it = _bg_sprites_made.find(request);
		if (it != _bg_sprites_made.end()) {
			if (it->second.zoom == zoom && (it->second.encoded == nullptr || EncodedSpriteFits(it->second))) return 0;
			/* Made ready for another blitter or by other settings of the levels (the sprite cache was emptied since):
			 * asked of the thread again, not made by the main thread. */
			if (it->second.encoded != nullptr) _bg_sprites_made.erase(it);
		}
		if (!_bg_sprites_asked.insert(request).second) return req.gui ? EmptyObjectSprite() : NearestObjectSpriteMade(req); // asked already
	}
	/* What the game's state gives it now (its paint faded by the date), for the thread. */
	const float fade = FadeAmount(req.obj, req.fade), rust_time = RustTime(req.obj, req.fade);
	const uint32_t paint_colour = PaletteColour(req.obj, req.fade);
	/* And what makes it ready for the sprite cache there too (EncodeThreeDObjectSpriteOffMainThread()): the blitter
	 * (the thread is stopped before it changes, ThreeDVehicleObjectSpritesBeforeBlitterChange()), the settings of the
	 * levels, the cell of the list. */
	SpriteEncoder *encoder = BlitterFactory::GetCurrentBlitter();
	const ObjectSpriteCell cell = ObjectSpriteCellOf(req);
	const ZoomLevel zoom_min = _settings_client.gui.zoom_min, zoom_max = _settings_client.gui.zoom_max;
	const bool mitchell = _settings_client.gui.sprite_mitchell;
	ThreeDLoadInBackground([req, request, zoom, fade, rust_time, paint_colour, encoder, cell, zoom_min, zoom_max, mitchell] {
		{
			std::lock_guard lock(_bg_sprites_mutex);
			if (!_bg_sprites_asked.contains(request)) return; // forgotten meanwhile (the objects read anew)
		}
		SpriteMadeInBackground made;
		made.zoom = zoom;
		made.drawn = RasterObjectSprite(req, zoom, fade, rust_time, paint_colour, made.raster);
		if (made.drawn) {
			extern bool EncodeThreeDObjectSpriteOffMainThread(SpriteLoader::SpriteCollection &sprite, ZoomLevels avail, SpriteEncoder *encoder, std::unique_ptr<std::byte[]> &data, size_t &size);
			SpriteLoader::SpriteCollection sprite;
			const ZoomLevels avail = FillObjectSprite(req, zoom, made.raster, true, cell, sprite);
			if (EncodeThreeDObjectSpriteOffMainThread(sprite, avail, encoder, made.encoded, made.encoded_size)) {
				made.encoder = encoder;
				made.zoom_min = zoom_min;
				made.zoom_max = zoom_max;
				made.mitchell = mitchell;
				made.raster = ObjectRaster{};
			} else {
				made.encoded.reset();
			}
		}
		std::lock_guard lock(_bg_sprites_mutex);
		if (_bg_sprites_asked.erase(request) == 0) return;
		_bg_sprites_made[request] = std::move(made);
		(req.gui ? _gui_sprites_came : _map_sprites_came) = true;
	});
	/* Without the thread it was made now. */
	{
		std::lock_guard lock(_bg_sprites_mutex);
		if (_bg_sprites_made.contains(request)) return 0;
	}
	return req.gui ? EmptyObjectSprite() : NearestObjectSpriteMade(req);
}

/**
 * Make a sprite of an object (ReadSprite()): the object drawn with the camera of the sprites, facing the direction
 * asked, about the point the game draws the sprite about -- at 16x for the map, the coarser levels made from it as from
 * a set's zin16, at the zoom of the interface for the windows, the finer made from it (ResizeSprites()); from the
 * thread's pixels when it made them (ThreeDVehicleObjectSpriteStandIn()). What the thread made ready for the cache
 * whole is taken before this (TakeThreeDVehicleObjectSpriteEncoded()); this is the way of a blitter of 8 bpp, of the
 * rig making it now, and of a sprite read with another encoder.
 * @param request the sprite's request, counted from 1
 * @return the level made
 */
ZoomLevels MakeThreeDVehicleObjectSprite(uint32_t request, SpriteLoader::SpriteCollection &sprite)
{
	const ObjectSpriteRequest *req = (request >= 1 && request <= _object_sprite_requests.size()) ? &_object_sprite_requests[request - 1] : nullptr;
	const ZoomLevel zoom = req != nullptr ? ObjectSpriteZoom(*req) : ZoomLevel::Min;
	auto start = std::chrono::steady_clock::now();
	SpriteMadeInBackground made;
	bool found = false;
	if (req != nullptr && req->obj != nullptr) {
		{
			std::lock_guard lock(_bg_sprites_mutex);
			auto it = _bg_sprites_made.find(request);
			/* (One made ready for the cache has no raster any more: it stays for the cache to take.) */
			if (it != _bg_sprites_made.end() && it->second.encoded == nullptr) {
				if (it->second.zoom == zoom) {
					made = std::move(it->second);
					found = true;
				}
				_bg_sprites_made.erase(it);
			}
		}
		if (!found) {
			made.zoom = zoom;
			made.drawn = RasterObjectSprite(*req, zoom, FadeAmount(req->obj, req->fade), RustTime(req->obj, req->fade), PaletteColour(req->obj, req->fade), made.raster);
		}
	}
	const ObjectRaster &r = made.raster;
	if (!made.drawn || req == nullptr) return FillObjectSprite(ObjectSpriteRequest{}, zoom, r, false, {}, sprite);
	const ZoomLevels avail = FillObjectSprite(*req, zoom, r, true, ObjectSpriteCellOf(*req), sprite);
	if (_debug_sprite_level >= 3) {
		/* And where the game thought it would be before it was made (ThreeDVehicleObjectSpriteBounds()): around it. */
		const SpriteLoader::Sprite &s = sprite[zoom];
		Rect before{};
		ThreeDVehicleObjectSpriteBounds(request, before);
		const int sc = 1 << to_underlying(zoom);
		const bool around = req->gui || (before.left <= s.x_offs && before.top <= s.y_offs && before.right >= s.x_offs + s.width - 1 && before.bottom >= s.y_offs + s.height - 1);
		Debug(sprite, 3, "3D vehicle {}: sprite{} of direction {}, state {}, {}x{} at zoom {}, {}, {} ms; at {},{}..{},{}, thought {},{}..{},{}{}", req->obj->name, req->gui ? " for the windows" : "", req->dir, req->fade, r.width, r.height, to_underlying(zoom),
				found ? "made in the background" : "made now", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count(),
				s.x_offs * sc, s.y_offs * sc, (s.x_offs + s.width - 1) * sc, (s.y_offs + s.height - 1) * sc, before.left, before.top, before.right, before.bottom, around ? "" : " NOT AROUND IT");
	}
	return avail;
}

/**
 * What the thread of the pictures made of a sprite of an object ready for the sprite cache (the job of
 * ThreeDVehicleObjectSpriteStandIn(), EncodeThreeDObjectSpriteOffMainThread()): taken by the main thread when the
 * sprite is read (GetRawSprite()), nothing left for it to make.
 * @param request the sprite's request, counted from 1
 * @param encoder the blitter now
 * @param[out] data,size the sprite as the cache keeps it
 * @return false: none made so, or made for another blitter or by other settings of the levels (forgotten then) --
 *         the main thread makes it (MakeThreeDVehicleObjectSprite())
 */
bool TakeThreeDVehicleObjectSpriteEncoded(uint32_t request, const SpriteEncoder *encoder, std::unique_ptr<std::byte[]> &data, size_t &size)
{
	if (request < 1 || request > _object_sprite_requests.size()) return false;
	const ZoomLevel zoom = ObjectSpriteZoom(_object_sprite_requests[request - 1]);
	std::lock_guard lock(_bg_sprites_mutex);
	auto it = _bg_sprites_made.find(request);
	if (it == _bg_sprites_made.end() || it->second.encoded == nullptr) return false;
	SpriteMadeInBackground &m = it->second;
	const bool fits = m.encoder == encoder && m.zoom == zoom && EncodedSpriteFits(m);
	if (fits) {
		data = std::move(m.encoded);
		size = m.encoded_size;
	}
	_bg_sprites_made.erase(it);
	return fits;
}

/**
 * Where a sprite of an object not made yet lies about the point the game draws it about (MakeThreeDVehicleObjectSprite()),
 * pixels of 16x: the box of the object's extent (and of its crew, which may walk beside it) seen with the camera of the
 * sprites, and a pixel of the normal zoom round it (the rounding of RasterObject()). The game asks this of every vehicle as it moves, in
 * its tick (VehicleSpriteSeq::GetBounds(): the box redrawn about it), and the sprite itself was made for it -- tens of
 * milliseconds, the first of an object seconds -- wherever the player looked from (the player, 17. 10.: "we make
 * pictures from the objects even when we look at them from other angles"). An object whose shape was never read
 * (nothing drew it yet) a box as long as it is said to be, or of the longest lorry; its shape is not read for this.
 * @return false: no such sprite
 */
bool ThreeDVehicleObjectSpriteBounds(uint32_t request, Rect &bounds)
{
	if (request < 1 || request > _object_sprite_requests.size()) return false;
	ObjectSpriteRequest &req = _object_sprite_requests[request - 1];
	if (req.obj == nullptr) {
		/* The empty picture: a transparent pixel. */
		bounds = {0, 0, 0, 0};
		return true;
	}
	const ThreeDVehicleObject &obj = *req.obj;
	float e[6];
	uint32_t version = 0;
	const bool known = obj.KnownExtent(e, &version);
	if (req.bounds_of == 2 && version == req.extent_version) {
		bounds = req.bounds;
		return true;
	}
	if (!known && req.bounds_of == 1) {
		bounds = req.bounds;
		return true;
	}
	if (!known) {
		/* Its origin is in its middle (ThreeDVehicleShape). */
		const float half = (obj.length_m > 0 ? obj.length_m : 20.0f) / 2 + 1.0f;
		const float guess[6] = {-half, half, -2.0f, 2.0f, -0.5f, 5.0f};
		std::copy(std::begin(guess), std::end(guess), e);
	}
	const ThreeDVehicleState *st = obj.State(req.fade);
	const float tp = (st != nullptr ? st->turn : 0.0f) * static_cast<float>(M_PI) / 180.0f, tc = std::cos(tp), ts = std::sin(tp);
	const float along = (SqueezedType(obj.type) && (req.dir & 1)) ? SQUEEZE : 1.0f;
	const float az = ViewAzimuth(req.dir) * static_cast<float>(M_PI) / 180.0f, ca = std::cos(az), sa = std::sin(az);
	float minx = std::numeric_limits<float>::infinity(), miny = minx, maxx = -minx, maxy = -minx;
	/* The corners of a box in the object's frame on the picture, as RasterObject() places them. */
	auto add_box = [&](const float b[6]) {
		for (int c = 0; c < 8; c++) {
			const float px = b[c & 1], py = b[2 + ((c >> 1) & 1)], pz = b[4 + ((c >> 2) & 1)];
			const float x = (px * tc - py * ts) * req.scale * along, y = (px * ts + py * tc) * req.scale, z = pz * req.scale;
			const float xr = x * ca - y * sa, yr = x * sa + y * ca;
			const float sx = xr * PXM_16X, sy = (-yr * CAM_SIN - z * CAM_COS) * PXM_16X;
			minx = std::min(minx, sx); maxx = std::max(maxx, sx);
			miny = std::min(miny, sy); maxy = std::max(maxy, sy);
		}
	};
	add_box(e);
	auto add_crew = [&](const ThreeDVehicleCrew &c) {
		const float r = 0.6f * c.scale, h = 2.2f * c.scale;
		const float b[6] = {c.at[0] - r, c.at[0] + r, c.at[1] - r, c.at[1] + r, c.at[2], c.at[2] + h};
		add_box(b);
	};
	for (const ThreeDVehicleCrew &c : obj.crew) add_crew(c);
	for (const auto &group : obj.crew_groups) {
		for (const ThreeDVehicleCrew &c : group.second) add_crew(c);
	}
	const double ox = (req.off_y - req.off_x) * 2.0 * ZOOM_BASE, oy = (req.off_x + req.off_y) * static_cast<double>(ZOOM_BASE);
	const int pad = ZOOM_BASE;
	req.bounds.left = static_cast<int>(std::floor(minx)) + static_cast<int>(std::lround(ox)) - pad;
	req.bounds.top = static_cast<int>(std::floor(miny)) + static_cast<int>(std::lround(oy)) - pad;
	req.bounds.right = static_cast<int>(std::ceil(maxx)) + static_cast<int>(std::lround(ox)) + pad;
	req.bounds.bottom = static_cast<int>(std::ceil(maxy)) + static_cast<int>(std::lround(oy)) + pad;
	req.bounds_of = known ? 2 : 1;
	req.extent_version = version;
	bounds = req.bounds;
	return true;
}

/** Time spent making pictures of objects for the turned view, and how many, for the rig (test3d casy): at once, and on the thread. */
double _object_picture_ms = 0, _object_picture_thread_ms = 0;
uint64_t _object_pictures_made = 0, _object_pictures_made_thread = 0;

/** The pictures asked for since this clock stay (PinThreeDPictures()). */
static uint64_t _pictures_pinned_from = UINT64_MAX;
/** And those asked for by the block of the map being drawn: it draws them after it asked for them (KeepThreeDPicturesOfBlock()). */
static uint64_t _pictures_block_from = UINT64_MAX;

/** The clocks the frames of the view from the eyes pinned from (PinThreeDPictures()): a frame drawn and the next collected meanwhile, two. */
static std::multiset<uint64_t> _pictures_pins;

/**
 * Keep the pictures of the 3D objects asked for from now on until unpinned (UnpinThreeDPictures()): a view that
 * collects its triangles and draws them at once on every core (the view from the eyes) draws their pixels after it
 * asked for more of them. Each frame its own pin: the next is collected while the card draws the one before
 * (EyeView() of viewport.cpp), whose pictures stay -- a pin of the next one moved the clock past them.
 * @return the pin, to let go of with UnpinThreeDPictures()
 */
uint64_t PinThreeDPictures()
{
	const uint64_t from = _object_pictures_clock + 1;
	_pictures_pins.insert(from);
	_pictures_pinned_from = *_pictures_pins.begin();
	return from;
}

/** A frame's pin let go of (PinThreeDPictures()); UINT64_MAX all of them. */
void UnpinThreeDPictures(uint64_t pin)
{
	if (pin == UINT64_MAX) {
		_pictures_pins.clear();
	} else if (auto it = _pictures_pins.find(pin); it != _pictures_pins.end()) {
		_pictures_pins.erase(it);
	}
	_pictures_pinned_from = _pictures_pins.empty() ? UINT64_MAX : *_pictures_pins.begin();
}

/**
 * A block of the map is drawn from now on (ViewportDoDraw()): the pictures it asks for are kept till it is drawn, as it
 * draws them after it asked for them all.
 */
void KeepThreeDPicturesOfBlock()
{
	_pictures_block_from = _object_pictures_clock + 1;
}

/** The memory of a picture kept: its pixels and its lit pixels. */
static size_t PictureBytes(const ThreeDModelPicture &p)
{
	return (p.pixels.capacity() + p.lit.capacity()) * sizeof(uint32_t);
}

/** Room for one more picture kept: at PICTURES_KEPT pictures, or PICTURE_BYTES_KEPT of them, the longest not asked for go till three quarters are left. */
static void MakeRoomForPicture()
{
	size_t bytes = 0;
	for (const auto &e : _object_pictures) bytes += PictureBytes(e.second.picture);
	if (_object_pictures.size() < PICTURES_KEPT && bytes <= PICTURE_BYTES_KEPT) return;
	std::vector<std::pair<uint64_t, std::map<ObjectPictureKey, ObjectPictureEntry>::iterator>> ages;
	ages.reserve(_object_pictures.size());
	for (auto i = _object_pictures.begin(); i != _object_pictures.end(); ++i) ages.emplace_back(i->second.used, i);
	std::ranges::sort(ages, {}, &std::pair<uint64_t, std::map<ObjectPictureKey, ObjectPictureEntry>::iterator>::first);
	/* Never those of the picture being drawn (PinThreeDPictures()) or the block (KeepThreeDPicturesOfBlock()): their
	 * pixels are still to be drawn. */
	const uint64_t keep_from = std::min(_pictures_pinned_from, _pictures_block_from);
	size_t count = _object_pictures.size();
	for (const auto &[used, it] : ages) {
		if (used >= keep_from || (count <= PICTURES_KEPT / 4 * PICTURES_LEFT_QUARTERS && bytes <= PICTURE_BYTES_KEPT / 4 * PICTURES_LEFT_QUARTERS)) break;
		bytes -= PictureBytes(it->second.picture);
		count--;
		_object_pictures.erase(it);
	}
}

/**
 * Between the frames (ForgetUnusedThreeDObjects(), every fifteen seconds): the pictures of the turned view not asked
 * for since the last time let go of, the longest not asked for first, till half of PICTURE_BYTES_KEPT is left. Room
 * was made only when a picture was added (MakeRoomForPicture()), and never of those the block being drawn uses: at the
 * nearest zoom the things bigger than the card draws one made 58 pictures of 594 MB, all in use; the view zoomed out
 * no picture was added any more and they stayed for good (the player's diary of 17. 11.: the game from 3.0 to 4.1 GB,
 * then a frame or four a second).
 */
void TrimThreeDPictures()
{
	static uint64_t last = 0;
	const uint64_t not_since = std::exchange(last, _object_pictures_clock);
	const size_t keep = PICTURE_BYTES_KEPT / 2;
	size_t bytes = 0;
	for (const auto &e : _object_pictures) bytes += PictureBytes(e.second.picture);
	if (bytes <= keep) return;
	std::vector<std::pair<uint64_t, std::map<ObjectPictureKey, ObjectPictureEntry>::iterator>> ages;
	for (auto i = _object_pictures.begin(); i != _object_pictures.end(); ++i) {
		if (i->second.used <= not_since) ages.emplace_back(i->second.used, i);
	}
	std::ranges::sort(ages, {}, &std::pair<uint64_t, std::map<ObjectPictureKey, ObjectPictureEntry>::iterator>::first);
	const size_t before = bytes;
	for (const auto &[used, it] : ages) {
		if (bytes <= keep) break;
		bytes -= PictureBytes(it->second.picture);
		_object_pictures.erase(it);
	}
	if (bytes < before) Debug(misc, 1, "3D objects: {:.1f} MB of the turned view's pictures not asked for let go of", (before - bytes) / (1024.0 * 1024.0));
}

/** A picture of the turned view from an object drawn into pixels (RasterObject()). */
static void PictureOfRaster(ThreeDModelPicture &picture, ObjectRaster &r)
{
	static std::atomic<uint64_t> uids = 0;
	picture.uid = ++uids;
	picture.width = r.width;
	picture.height = r.height;
	picture.left = r.left;
	picture.top = r.top;
	picture.pixels.resize(r.px.size());
	for (size_t i = 0; i < r.px.size(); i++) picture.pixels[i] = r.px[i].a == 0 ? 0 : r.px[i].data;
	picture.lit.clear();
	for (size_t i = 0; i < r.lit.size(); i++) {
		if (r.lit[i] != 0) picture.lit.push_back(static_cast<uint32_t>(i));
	}
	picture.lights = std::move(r.lights);
}

/* (PictureToMake, PictureMade below.) */
struct PictureToMake;
struct PictureMade;
static void MakePictures(std::span<const PictureToMake> ps, std::vector<PictureMade> &made);

/*
 * The pictures of the vehicles on the map are made on a thread of their own (the player, 17. 10.: "put a thread in
 * the background"): each is a few or tens of milliseconds, the first of an object half a second (its textures read),
 * and all were made the moment they were asked for, on the thread that draws -- the game stood still as a lorry came
 * out of its depot or bent its trailer in a curve (a dozen pictures at once). Now the main thread asks the thread for
 * a picture it has not got and draws the vehicle as the nearest one made of it (or not at all, the first time), the
 * thread makes it (RasterObject()), and the vehicle is drawn again the moment it is there (_owed_pictures_timer).
 * The pictures of all else -- the figures, the plants, the effects, the previews, the view from the eyes -- are
 * made as they were, at once. What the thread makes of the objects on the way (their shapes, their textures) is
 * made under the locks of three_d_objects.cpp (MakeOnce() there).
 */
/** A picture to make: what ObjectPicture() was asked for, as RasterObject() takes it. */
struct PictureToMake {
	ObjectPictureKey key;
	const ThreeDVehicleObject *obj = nullptr;
	float scale = 1, cam_az = 0, world_az = 0, along = 1, pxm = PXM_16X, fade = 0, rust_time = 0, stretch = 1, spin = 0, pitch = 0, roll = 0;
	float elevation = THREE_D_PITCH_DEFAULT; ///< how far down the camera looks, degrees (MapPictureElevation(); pitch is the vehicle's lean)
	uint32_t tint = 0, paint_colour = 0;
	int frame = 0, lights = 0, state = 0;
	uint64_t walk = 0;
};
/** A picture made, for the main thread to keep. */
struct PictureMade {
	ObjectPictureKey key;
	ThreeDModelPicture picture; ///< width 0: the object draws nothing so
	double ms = 0;              ///< how long it took
};
/** Only so many wait to be made: the oldest asked for go when more come (a vehicle long gone round its curve). */
static constexpr size_t PICTURES_WAITING = 128;
/** So many the thread hands the graphics card at once (ThreeDGpuRender()): drawn side by side, read back once. */
static constexpr size_t PICTURES_AT_ONCE = 16; ///< (not more: the main thread's drawing waits for a job in hand, QueueGpuJob())

/**
 * The pictures of objects drawn by the graphics card all at once (ThreeDGpuRender(); the player, 20. 10.: "fix the
 * card so it works"): one frame of the card read back once, not a picture at a time -- 5-19 ms each on the player's
 * phone, a turn of the map a thousand of them.
 * @param[out] result per picture: 1 drawn, 0 nothing of it seen, -1 not drawn by the card (the processor draws it)
 */
static void RasterObjectsOnCard(std::span<const PictureToMake> ps, std::span<ObjectRaster> out, std::span<int8_t> result)
{
	std::vector<GpuObjectPicture> gps(ps.size());
	std::vector<ThreeDGpuPicture *> pics;
	for (size_t i = 0; i < ps.size(); i++) {
		const PictureToMake &p = ps[i];
		result[i] = 0;
		const CameraElevationScope camera(p.elevation);
		const ThreeDVehicleShape *whole = p.obj->GetShape(p.obj->ShapeFrame(p.frame, p.walk), p.obj->PartsOf(p.state));
		if (whole == nullptr || !PrepareGpuObject(*p.obj, *whole, p.scale, p.cam_az, p.world_az, p.along, p.pxm, p.fade, p.rust_time, p.tint, p.paint_colour, p.stretch, p.spin, p.pitch, p.roll, p.lights, p.state, p.walk, gps[i])) continue;
		result[i] = -1;
		pics.push_back(&gps[i].pic);
	}
	if (pics.empty()) return;
	ThreeDGpuRender(pics);
	for (size_t i = 0; i < ps.size(); i++) {
		if (result[i] < 0 && gps[i].pic.drawn) result[i] = FinishGpuObject(gps[i], out[i]) ? 1 : 0;
	}
}

/** Pictures of objects made (RasterObject()): by the card all at once where it draws them, else one by one; how long each took, a share of all. */
static void MakePictures(std::span<const PictureToMake> ps, std::vector<PictureMade> &made)
{
	const auto start = std::chrono::steady_clock::now();
	std::vector<ObjectRaster> rasters(ps.size());
	std::vector<int8_t> result(ps.size(), -1);
	if (ps.size() > 1 && ThreeDGpuAvailable()) RasterObjectsOnCard(ps, rasters, result);
	made.resize(ps.size());
	for (size_t i = 0; i < ps.size(); i++) {
		const PictureToMake &p = ps[i];
		if (result[i] < 0) {
			const CameraElevationScope camera(p.elevation);
			result[i] = RasterObject(*p.obj, p.scale, p.cam_az, p.world_az, p.along, p.pxm, p.fade, rasters[i], p.frame, p.rust_time, p.tint, p.paint_colour, p.stretch, p.spin, p.pitch, p.roll, p.lights, p.state, p.walk) ? 1 : 0;
		}
		made[i].key = p.key;
		if (result[i] > 0) PictureOfRaster(made[i].picture, rasters[i]);
	}
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	for (PictureMade &m : made) m.ms = ms / made.size();
}
static std::mutex _pictures_mutex; ///< of _pictures_to_make, _loads_to_do, _pictures_done, _picture_in_hand and _pictures_stop
static std::condition_variable _pictures_wake;
static std::deque<PictureToMake> _pictures_to_make;
/** What the view from the eyes asked to be made in the background (ThreeDLoadInBackground()): before the pictures, which may need it too. */
static std::deque<std::pair<std::chrono::steady_clock::time_point, std::function<void()>>> _loads_to_do;
/** A load asked for this long ago is made before the newest (MakePicturesInBackground()). */
static constexpr std::chrono::milliseconds LOAD_LONGEST_WAIT{2000};
static std::vector<PictureMade> _pictures_done;
static bool _picture_in_hand = false; ///< the thread is making one now
static bool _pictures_stop = false;
static std::thread _pictures_thread;
static bool _pictures_thread_failed = false; ///< it could not be started: the pictures are made at once, as before
/** The pictures asked of the thread and not kept yet (the main thread's own). */
static std::set<ObjectPictureKey> _pictures_asked;
/** The vehicles drawn with a picture not their own, or as nothing while the card had not all it needs of them: drawn again when pictures or loads come. */
static std::set<VehicleID> _vehicles_owed_pictures;
/** What the card drew of each vehicle last: its key and size, not its shapes (they may be gone by the next frame). */
struct CardDrawnOf {
	const ThreeDVehicleObject *obj = nullptr;
	int state = 0; ///< the state of its set it was drawn in (StateStep()): it stands in only for the same
	std::shared_ptr<const ThreeDGpuStandingVehicle> card;
};
static std::map<std::pair<VehicleID, int>, CardDrawnOf> _cards_drawn_of; ///< by the vehicle and the zoom it was drawn at

/** Loads done by the thread since the places owed them were drawn again (TakePicturesMade()); how many since it was told. */
static std::atomic<bool> _loads_came = false;
static int _loads_since_came = 0;

/** The thread: the loads first, then the pictures, the newest asked for first (what is on the screen now), each into _pictures_done. */
static void MakePicturesInBackground()
{
	std::unique_lock lock(_pictures_mutex);
	for (;;) {
		_pictures_wake.wait(lock, [] { return _pictures_stop || !_loads_to_do.empty() || !_pictures_to_make.empty(); });
		if (_pictures_stop) return;
		/* A load and a picture in turn when both wait: a town coming into view asks for a hundred loads. */
		static bool load_turn = true;
		load_turn = !load_turn;
		if (!_loads_to_do.empty() && (load_turn || _pictures_to_make.empty())) {
			/* The newest asked for first, as the pictures: what is on the screen now (a horse coming into view waited
			 * behind the loads of a whole town asked before it) -- but the oldest first once it has waited too long:
			 * with a load or so asked every frame and some sixty waiting, the oldest were never made (the player's
			 * save by night: trees, a dragon, a piece of track "not read yet" for good, their places and the buildings
			 * about them laid again by the card at every load that came). */
			const bool oldest = std::chrono::steady_clock::now() - _loads_to_do.front().first > LOAD_LONGEST_WAIT;
			std::function<void()> load = std::move(oldest ? _loads_to_do.front().second : _loads_to_do.back().second);
			if (oldest) {
				_loads_to_do.pop_front();
			} else {
				_loads_to_do.pop_back();
			}
			_picture_in_hand = true;
			lock.unlock();
			load();
			lock.lock();
			_picture_in_hand = false;
			/* The places drawn without what it made drawn again (OweThreeDPictureBox()): when the loads asked are done, or
			 * every few of a town's hundred. */
			if (_loads_to_do.empty() || ++_loads_since_came >= 8) {
				_loads_since_came = 0;
				_loads_came = true;
			}
			continue;
		}
		/* With the card as many as it draws at once (RasterObjectsOnCard()), else one. */
		std::vector<PictureToMake> batch;
		const size_t at_once = ThreeDGpuReady() ? PICTURES_AT_ONCE : 1;
		while (!_pictures_to_make.empty() && batch.size() < at_once) {
			batch.push_back(std::move(_pictures_to_make.back()));
			_pictures_to_make.pop_back();
		}
		_picture_in_hand = true;
		lock.unlock();

		std::vector<PictureMade> made;
		MakePictures(batch, made);
		for (size_t i = 0; i < made.size(); i++) {
			Debug(sprite, 4, "3D vehicle {}: picture at {} degrees, zoom {}: {}x{}, {:.0f} ms, in the background", batch[i].obj->name, std::get<2>(made[i].key), std::get<1>(made[i].key), made[i].picture.width, made[i].picture.height, made[i].ms);
		}

		lock.lock();
		for (PictureMade &m : made) _pictures_done.push_back(std::move(m));
		_picture_in_hand = false;
	}
}

/** The thread, started the first time it is wanted; false when it cannot be (the pictures are made at once then, the loads here). */
static bool StartPictureThread()
{
	if (_pictures_thread_failed) return false;
	if (_pictures_thread.joinable()) return true;
	if (!StartNewThread(&_pictures_thread, "ottd:3d-pictures", &MakePicturesInBackground)) {
		_pictures_thread_failed = true;
		Debug(misc, 0, "3D vehicles: the thread making their pictures cannot be started; they are made as asked for");
		return false;
	}
	return true;
}

bool _three_d_load_at_once = false;
/** How many jobs were asked of the thread in the background, for the rig (test3d casy). */
uint64_t _three_d_loads_asked = 0;
/** The rig: the loads waiting for the thread and whether it holds one now (test3d sidlostav). */
std::pair<size_t, bool> ThreeDLoadsWaiting()
{
	std::lock_guard lock(_pictures_mutex);
	return {_loads_to_do.size(), _picture_in_hand};
}

/** A job for the thread in the background (three_d_objects.h): what the view from the eyes has not got yet is made; without the thread (or for the rig), here. */
void ThreeDLoadInBackground(std::function<void()> job)
{
	_three_d_loads_asked++;
	if (_three_d_load_at_once || !StartPictureThread()) {
		job();
		return;
	}
	{
		std::lock_guard lock(_pictures_mutex);
		_loads_to_do.emplace_back(std::chrono::steady_clock::now(), std::move(job));
	}
	_pictures_wake.notify_one();
}

/** Pictures were asked of the thread since it was last woken for them (AskForPicture()). */
static std::atomic<bool> _pictures_asked_since = false;

/** Ask the thread for a picture (started the first time); false when there is none (it could not be started): made at once then. */
static bool AskForPicture(PictureToMake &&p)
{
	if (!StartPictureThread()) return false;
	if (!_pictures_asked.insert(p.key).second) return true; // asked already
	{
		std::lock_guard lock(_pictures_mutex);
		while (_pictures_to_make.size() >= PICTURES_WAITING) {
			_pictures_asked.erase(_pictures_to_make.front().key);
			_pictures_to_make.pop_front();
		}
		_pictures_to_make.push_back(std::move(p));
	}
	/* The thread woken when the frame is drawn (_owed_pictures_timer), so that it hands the card the frame's at once. */
	_pictures_asked_since = true;
	return true;
}

/** Drawing the map (ViewportDoDraw()): a picture not made yet has the nearest made stand in (ObjectPicture()). */
bool _three_d_pictures_stand_in = false;
/** The last picture asked for (ObjectPicture()) was not made and none of the object stood in: asked of the thread, nothing given. */
static bool _picture_asked_none = false;
/** The one asking owes the place of a picture not given (AddThreeDFigureToViewportInBox()): nothing may be given, the thread makes even the first. */
static bool _picture_none_owed = false;
/** The pictures given to stand in since the pictures last came, how many, and the places drawn with them, drawn again when they come. */
static std::set<const ThreeDModelPicture *> _stand_in_pictures;
static uint64_t _stand_ins_given = 0;
static std::vector<std::array<double, 7>> _boxes_owed_pictures;

/** How many pictures stood in so far: a building drawn with one has its box drawn again when the pictures come (OweThreeDPictureBox()). */
uint64_t ThreeDStandInsGiven()
{
	return _stand_ins_given;
}

/** Whether a picture given was one standing in for another not made yet (ObjectPicture()). */
bool ThreeDPictureStandsIn(const ThreeDModelPicture *pic)
{
	return _stand_in_pictures.contains(pic);
}

/** A box of the world drawn with a picture standing in: drawn again when the pictures come (TakePicturesMade()). */
static bool _card_vehicles_as_kept = false;   ///< the moving layer's pass is on (owed places then the layer's alone: OweThreeDPictureBox())
void OweThreeDPictureBox(double x0, double y0, double x1, double y1, int z0, int z1, bool mover)
{
	/* Owed in the moving layer's pass: all of it moves (OweCardPlace()). */
	mover = mover || _card_vehicles_as_kept;
	if (_boxes_owed_pictures.size() < 4096) _boxes_owed_pictures.push_back({x0, y0, x1, y1, static_cast<double>(z0), static_cast<double>(z1), mover ? 1.0 : 0.0});
}

/**
 * Keep the pictures the thread has made (the main thread); the places drawn with pictures standing in, or without what
 * the card needed (CardMade::NotYet), drawn again when pictures or loads came.
 * @return whether pictures or loads came
 */
static bool TakePicturesMade()
{
	std::vector<PictureMade> done;
	{
		std::lock_guard lock(_pictures_mutex);
		done.swap(_pictures_done);
	}
	for (PictureMade &made : done) {
		_pictures_asked.erase(made.key);
		_object_picture_thread_ms += made.ms;
		_object_pictures_made_thread++;
		MakeRoomForPicture();
		ObjectPictureEntry &e = _object_pictures[made.key];
		e.used = ++_object_pictures_clock;
		e.picture = std::move(made.picture);
	}
	const bool loads = _loads_came.exchange(false);
	if (done.empty() && !loads) return false;
	/* The places drawn with pictures standing in drawn again: with these, or with the nearest again till theirs come. */
	std::vector<std::array<double, 7>> owed;
	owed.swap(_boxes_owed_pictures);
	if (!done.empty()) _stand_in_pictures.clear();
	const DirtyWhyScope why(DirtyWhy::Pictures);
	for (const auto &b : owed) MarkWorldBoxDirty(b[0], b[1], b[2], b[3], static_cast<int>(b[4]), static_cast<int>(b[5]), b[6] != 0);
	return true;
}

/** The rig ('test3d dokresli'): the pictures the thread made kept now, not at the next round of the window's timer. */
void RigTakeThreeDPicturesMade()
{
	TakePicturesMade();
}

/** Whether the thread is making a picture of a vehicle or has some to make: what the objects made is held then (ForgetUnusedThreeDObjects()). */
bool ThreeDPicturesBeingMade()
{
	std::lock_guard lock(_pictures_mutex);
	return _picture_in_hand || !_pictures_to_make.empty() || !_loads_to_do.empty();
}

/** How many pictures of vehicles and loads wait for the thread, the one in hand among them (the rig, test3d casy). */
size_t ThreeDPicturesWaiting()
{
	if (_pictures_asked_since.exchange(false)) _pictures_wake.notify_one();
	std::lock_guard lock(_pictures_mutex);
	return _pictures_to_make.size() + _loads_to_do.size() + (_picture_in_hand ? 1 : 0);
}

static void ForgetCardReach();

/**
 * Stop the thread making the pictures of the vehicles and forget what it was asked for: the objects are read anew
 * (ResetThreeDVehicleObjectSprites()), or the game ends (ShutdownGame()). Started again the next time one is asked for.
 */
void StopThreeDPictureThread()
{
	if (_pictures_thread.joinable()) {
		{
			std::lock_guard lock(_pictures_mutex);
			_pictures_stop = true;
		}
		_pictures_wake.notify_all();
		_pictures_thread.join();
	}
	_pictures_stop = false;
	_pictures_to_make.clear();
	_loads_to_do.clear();
	/* What they were for asked again when wanted (ThreeDLazyForgetAsked()). */
	extern void ThreeDLazyForgetAsked();
	ThreeDLazyForgetAsked();
	_pictures_done.clear();
	_picture_in_hand = false;
	_pictures_asked.clear();
	_vehicles_owed_pictures.clear();
	_cards_drawn_of.clear();
	ForgetCardReach();
}

/** Whether the picture asked for now may wait for the thread (a vehicle on the map), and whether it waited: the nearest made was given. */
static bool _object_picture_may_wait = false;
static bool _object_picture_waited = false;
/** The pictures not made yet asked for while collecting (MakeThreeDPicturesAtOnce()), and their keys; nullptr: not collecting. */
static std::vector<PictureToMake> *_pictures_collected = nullptr;
static std::set<ObjectPictureKey> _pictures_collected_keys;

/**
 * How often at most the windows, and the vehicles of the map drawn as objects, are drawn again for the sprites made in
 * the background (_owed_pictures_timer): at every one that came, every 30 ms, the purchase window, the depot's and the
 * vehicles' windows were drawn whole about 30 times a second for as long as the thread made them -- the player's test7
 * diary, buying trains of big objects: a minute and a half of it on the phone, the purchase window 6 ms a time, the
 * mouse pointer slow ("whenever I open the purchase menu, the mouse pointer slows down").
 */
static constexpr auto SPRITES_CAME_REDRAW = std::chrono::milliseconds(250);
static std::chrono::steady_clock::time_point _gui_sprites_redrawn, _map_sprites_redrawn;

/** The pictures made come in, and the vehicles that waited for them are drawn again. */
static const IntervalTimer<TimerWindow> _owed_pictures_timer(std::chrono::milliseconds(30), [](auto) {
	/* The pictures asked for while the frames were drawn: the thread makes them now, together. */
	if (_pictures_asked_since.exchange(false)) _pictures_wake.notify_one();
	const auto now = std::chrono::steady_clock::now();
	/* The sprites for the windows made in the background (ThreeDVehicleObjectSpriteStandIn()): the windows that draw them. */
	if (now - _gui_sprites_redrawn >= SPRITES_CAME_REDRAW && _gui_sprites_came.exchange(false)) {
		_gui_sprites_redrawn = now;
		for (WindowClass wc : {WindowClass::BuildVehicle, WindowClass::ReplaceVehicle, WindowClass::EnginePreview}) SetWindowClassesDirty(wc);
	}
	/* Those of the map: the vehicles drawn as objects, and the windows of the vehicles. */
	if (now - _map_sprites_redrawn >= SPRITES_CAME_REDRAW && _map_sprites_came.exchange(false)) {
		_map_sprites_redrawn = now;
		for (const Vehicle *v : Vehicle::Iterate()) {
			if (ThreeDVehicleObjectOf(v) != nullptr) v->MarkAllViewportsDirty();
		}
		for (WindowClass wc : {WindowClass::VehicleDepot, WindowClass::VehicleView, WindowClass::VehicleDetails, WindowClass::TrainList, WindowClass::RoadVehicleList, WindowClass::ShipList, WindowClass::AircraftList}) SetWindowClassesDirty(wc);
	}
	/* Those owed their look drawn again when pictures or loads came -- and now and then when none did: what such a
	 * vehicle waited for may have come without a word (the card's own uploads, a load done before the vehicle was
	 * noted), and with the game paused nothing else draws it again (the rig, 22. 11.: the Buran's rocket not on its
	 * pad for seconds after the pause, at the zoom it was last seen at lying). */
	static std::chrono::steady_clock::time_point owed_redrawn;
	const bool came = TakePicturesMade();
	if (_vehicles_owed_pictures.empty() || (!came && now - owed_redrawn < std::chrono::milliseconds(200))) return;
	owed_redrawn = now;
	std::set<VehicleID> owed;
	owed.swap(_vehicles_owed_pictures);
	for (VehicleID id : owed) {
		const Vehicle *v = Vehicle::GetIfValid(id);
		if (v != nullptr) v->MarkAllViewportsDirty();
	}
});

/**
 * A picture of an object in the turned view at an angle and zoom, kept (RasterObject()): made now, or, for a vehicle
 * of the map (_object_picture_may_wait), asked of the thread and the nearest made given meanwhile.
 */
/**
 * What a picture of an object is made of, as ObjectPicture() is asked for it: the angles in whole degrees, the paint of
 * its state, foreshortened on its track as the map does (smoothly between the directions, as the likeness,
 * RenderThreeDVehicle()); its key.
 */
static PictureToMake PictureRequest(const ThreeDVehicleObject *obj, float scale, ZoomLevel zoom, float cam_az, float world_az, bool squeeze, int fade, int frame, int tint_index, float stretch, int spin_step, int pitch, int roll, int lights, float along_given, uint64_t walk)
{
	int cam_step = static_cast<int>(std::lround(std::fmod(cam_az + 720.0f, 360.0f))) % 360;
	int world_step = static_cast<int>(std::lround(std::fmod(world_az + 720.0f, 360.0f))) % 360;
	/* Any angle round, in steps of 2 degrees -- a figure thrown over a car turns over (three_d_walkers.h); the key holds
	 * a half of it (the slopes' 2 degrees steps as they were, VehicleSlopePitch()). */
	auto round_angle = [](int a) {
		a = ((a % 360) + 540) % 360 - 180;
		return a - (((a % 2) + 2) % 2);
	};
	pitch = round_angle(pitch);
	roll = round_angle(roll);
	PictureToMake p;
	/* The camera's elevation with the zoom (whole degrees over the zoom's byte): a small view's 30 degrees and the
	 * tipped main view's pictures of the same thing kept side by side. */
	p.elevation = MapPictureElevation();
	const int zoom_seen = to_underlying(zoom) | static_cast<int>(std::lround(p.elevation)) << 8;
	p.key = std::make_tuple(obj, zoom_seen, cam_step, world_step, static_cast<int>(std::lround(scale * 1000)), static_cast<int>(static_cast<uint32_t>(fade & 0xFFFF) | static_cast<uint32_t>(pitch / 2 + 90) << 16 | static_cast<uint32_t>(roll / 2 + 90) << 24), frame | spin_step << 8 | (tint_index + 1) << 16 | lights << 28, static_cast<int>(std::lround(stretch * 1000)), static_cast<int>(std::lround(along_given * 1000)), walk);
	const float f = cam_step * static_cast<float>(M_PI) / 180.0f;
	p.obj = obj;
	p.scale = scale;
	p.cam_az = static_cast<float>(cam_step);
	p.world_az = static_cast<float>(world_step);
	p.along = along_given > 0 ? along_given : (squeeze ? 1.0f - (1.0f - SQUEEZE) * std::fabs(std::sin(2.0f * f)) : 1.0f);
	p.pxm = PXM_16X / (1 << to_underlying(zoom));
	/* (Its state looked up once: FadeAmount(), RustTime() and PaletteColour() each look it up, under the lock when it is one made of layers.) */
	const ThreeDVehicleState *of_state = StateOf(obj, fade);
	p.fade = of_state != nullptr && obj->paint.fades ? of_state->fade : 0.0f;
	p.rust_time = of_state != nullptr && obj->rust.Any() ? of_state->rust : 0.0f;
	p.tint = tint_index >= 0 && static_cast<size_t>(tint_index) < obj->tint_palette.size() ? obj->tint_palette[tint_index] : 0;
	p.paint_colour = of_state != nullptr ? of_state->colour : 0;
	p.stretch = stretch;
	p.spin = spin_step * 360.0f / SPIN_STEPS;
	p.pitch = static_cast<float>(pitch);
	p.roll = static_cast<float>(roll);
	p.frame = frame;
	p.lights = lights;
	p.state = fade;
	p.walk = walk;
	return p;
}

static const ThreeDModelPicture *ObjectPictureOf(PictureToMake p);
static const ThreeDModelPicture *ObjectPicture(const ThreeDVehicleObject *obj, float scale, ZoomLevel zoom, float cam_az, float world_az, bool squeeze, int fade, int frame = 0, int tint_index = -1, float stretch = 1.0f, int spin_step = 0, int pitch = 0, int roll = 0, int lights = 0, float along_given = 0.0f, uint64_t walk = 0)
{
	return ObjectPictureOf(PictureRequest(obj, scale, zoom, cam_az, world_az, squeeze, fade, frame, tint_index, stretch, spin_step, pitch, roll, lights, along_given, walk));
}

/** A picture of an object as asked for (PictureRequest()), kept: ObjectPicture(). */
static const ThreeDModelPicture *ObjectPictureOf(PictureToMake p)
{
	const ThreeDVehicleObject *obj = p.obj;
	const ObjectPictureKey key = p.key;
	const int zoom_seen = std::get<1>(key); // the zoom and the camera's elevation (PictureRequest())
	const int cam_step = std::get<2>(key), world_step = std::get<3>(key);
	auto it = _object_pictures.find(key);
	if (it != _object_pictures.end()) {
		it->second.used = ++_object_pictures_clock;
		if (obj != nullptr) obj->MarkDrawn();
		return it->second.picture.width > 0 ? &it->second.picture : nullptr;
	}
	/* Drawing the map (_three_d_pictures_stand_in): the drawing waits for no card -- the nearest made of the object stands
	 * in, the thread makes this one and its place is drawn again when it comes (OweThreeDPictureBox()). Only the first of
	 * an object at a zoom is made at once. */
	const bool stand_in = _three_d_pictures_stand_in && !_object_picture_may_wait && !_three_d_load_at_once;
	if (_pictures_collected != nullptr || _object_picture_may_wait || stand_in) {
		/* Till it comes: the nearest made of the object at the zoom, its size and its state, by the angle seen. */
		const ThreeDModelPicture *nearest = nullptr;
		ObjectPictureEntry *nearest_entry = nullptr;
		int best = INT_MAX;
		for (auto n = _object_pictures.lower_bound(std::make_tuple(obj, zoom_seen, INT_MIN, INT_MIN, INT_MIN, INT_MIN, INT_MIN, INT_MIN, INT_MIN, uint64_t{0}));
				n != _object_pictures.end() && std::get<0>(n->first) == obj && std::get<1>(n->first) == zoom_seen; ++n) {
			if (std::get<4>(n->first) != std::get<4>(key) || (std::get<5>(n->first) & 0xFFFF) != (std::get<5>(key) & 0xFFFF) || n->second.picture.width <= 0) continue;
			auto apart = [](int a, int b) { const int d = std::abs(a - b) % 360; return std::min(d, 360 - d); };
			const int off = apart(std::get<2>(n->first), cam_step) * 4 + apart(std::get<3>(n->first), world_step);
			if (off < best) {
				best = off;
				nearest = &n->second.picture;
				nearest_entry = &n->second;
			}
		}
		/* The one standing in asked for now, as one found (above): the block drawing it keeps it till it is drawn
		 * (KeepThreeDPicturesOfBlock()). Its old clock let MakeRoomForPicture() let it go while the block was still
		 * collected, and the block drew from freed memory (the player's test14, 24. 11., no card: a crash in
		 * BlitTurnedPicture(), the pixels read from 0). */
		auto stand_in_used = [&]() {
			if (nearest_entry == nullptr) return;
			nearest_entry->used = ++_object_pictures_clock;
			if (obj != nullptr) obj->MarkDrawn();
		};
		if (stand_in && nearest != nullptr && AskForPicture(std::move(p))) {
			stand_in_used();
			_stand_ins_given++;
			_stand_in_pictures.insert(nearest);
			return nearest;
		}
		/* None made of it at the zoom yet (the first tree of a kind a drag of the map comes to): not made here either,
		 * the main thread would read its textures and draw it, a drag held up by it (the player's test9: "the moving
		 * of the map by the right mouse button bit"; snimky.log: the main thread read 36 things itself, 68 ms the
		 * longest). Asked of the thread, nothing drawn till it comes; the caller owes its place (_picture_asked_none). */
		if (stand_in && nearest == nullptr && _picture_none_owed && AskForPicture(std::move(p))) {
			_stand_ins_given++;
			_picture_asked_none = true;
			return nullptr;
		}
		if (_pictures_collected != nullptr) {
			/* Collected, made with the others after (MakeThreeDPicturesAtOnce()). */
			if (_pictures_collected_keys.insert(key).second) _pictures_collected->push_back(std::move(p));
			return nullptr;
		}
		if (_object_picture_may_wait && AskForPicture(std::move(p))) {
			_object_picture_waited = true;
			stand_in_used();
			return nearest;
		}
	}
	MakeRoomForPicture();
	ObjectPictureEntry &e = _object_pictures[key];
	e.used = ++_object_pictures_clock;
	ObjectRaster r;
	auto start = std::chrono::steady_clock::now();
	_object_pictures_made++;
	if (RasterObject(*obj, p.scale, p.cam_az, p.world_az, p.along, p.pxm, p.fade, r, p.frame, p.rust_time, p.tint, p.paint_colour, p.stretch, p.spin, p.pitch, p.roll, p.lights, p.state, p.walk)) {
		Debug(sprite, 4, "3D vehicle {}: picture at {} degrees, zoom {}: {}x{}, {} ms", obj->name, cam_step, zoom_seen & 0xFF, r.width, r.height,
				std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
		PictureOfRaster(e.picture, r);
	}
	_object_picture_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	return e.picture.width > 0 ? &e.picture : nullptr;
}

/**
 * The pictures of objects a drawing will ask for made before it, all at once (three_d_vehicle_object.h; the player,
 * 20. 10.: "fix the card so it works"): what ask asks for and is not made yet is collected, then made together -- by the
 * card in one frame read back once (RasterObjectsOnCard()), not a picture at a time as the drawing comes to each.
 * @param ask asks for the pictures as the drawing will (GetThreeDFigurePicture(), GetThreeDPlantPicture(), ...)
 */
void MakeThreeDPicturesAtOnce(const std::function<void()> &ask)
{
	std::vector<PictureToMake> wanted;
	_pictures_collected = &wanted;
	_pictures_collected_keys.clear();
	ask();
	_pictures_collected = nullptr;
	_pictures_collected_keys.clear();
	if (wanted.empty()) return;
	std::vector<PictureMade> made;
	MakePictures(wanted, made);
	for (PictureMade &m : made) {
		MakeRoomForPicture();
		ObjectPictureEntry &e = _object_pictures[m.key];
		e.used = ++_object_pictures_clock;
		e.picture = std::move(m.picture);
		_object_pictures_made++;
		_object_picture_ms += m.ms;
	}
}

/**
 * Which lights of a vehicle drawn as an object are on at night (the colleague's hra/3d/PROSBA-SVETLA-VOZIDEL-UZLY.md):
 * the headlights of its front, +x, when it leads, the red ones of its back when nothing follows it. One turned round
 * lights those its model has for going back first (VAGONY-3D-V5-PRO-HRU.md), else none.
 * @param front,last its first and its last piece
 */
static bool NothingSeenAfter(const Vehicle *last, ZoomLevel zoom);
static bool ShowsNothing(const ThreeDVehicleObject *obj, int state);

static int VehicleObjectLightsOn(const ThreeDVehicleObject *obj, const Vehicle *front, const Vehicle *last, bool reversed, ZoomLevel zoom)
{
	/* At night, or as the player switched them from the cab (VehicleLightsOn()); braking, the red ones by day too
	 * (VehicleBrakeLightsOn()). */
	const bool on = VehicleLightsOn(front);
	if (!on && !VehicleBrakeLightsOn(front)) return 0;
	const int red = LIGHTS_BACK | LIGHTS_BACK_AT_FRONT;
	/* Its shape not waited for (read in the background): no lights till it is read, the vehicle is drawn again as it
	 * goes. The main thread read the shape of each vehicle braking or lit the first time it was seen. */
	const ThreeDVehicleShape *shape = obj->TryGetShape();
	if (shape == nullptr || !shape->HasLights()) return 0;
	const bool leads = front->Previous() == nullptr;
	/* Its red lights when nothing follows it, or nothing seen: a lorry of the colleague's without its trailer has the
	 * trailer's pieces behind it, drawn as nothing. A lorry's always, a trailer behind it or not (the player, 4. 11.:
	 * "they must shine with the trailer too, then the trailer shines at the back and the Tatra that pulls it"); of a
	 * train only its last car's. */
	const bool last_one = front->type == VehicleType::Road || last->Next() == nullptr || NothingSeenAfter(last, zoom);
	/* Turned round, going back first (the colleague's hra/3d/VAGONY-3D-V5-PRO-HRU.md): the headlights on its back end
	 * when it leads, the red lights on its front end when nothing follows; without those, none. */
	if (reversed) return (shape->HasLightsGoingBack() ? (leads ? LIGHTS_FRONT_AT_BACK : 0) | (last_one ? LIGHTS_BACK_AT_FRONT : 0) : 0) & (on ? ~0 : red);
	return ((leads ? LIGHTS_FRONT : 0) | (last_one ? LIGHTS_BACK : 0)) & (on ? ~0 : red);
}

/** The first and the last piece of a vehicle an object hung from its anchor piece covers (an article of a train of lorries its own). */
static void ObjectEnds(const ThreeDVehicleObject *obj, const Vehicle *anchor, const Vehicle *&front, const Vehicle *&last)
{
	front = PieceAway(anchor, -obj->anchor);
	if (front == nullptr) front = anchor;
	last = front;
	for (size_t k = 1; k < obj->pieces.size() && last->Next() != nullptr; k++) last = last->Next();
}

/** Where a vehicle drawn as an object is drawn on the map (PlaceVehicleObject()). */
struct VehicleObjectPlace {
	const ThreeDModelPicture *pic = nullptr; ///< its picture at the view's angle, nullptr when it has none
	int ax = 0, ay = 0, az = 0;              ///< the world point the picture hangs from
	int xmin = 0, ymin = 0, zmin = 0, xmax = 0, ymax = 0, zmax = 0; ///< the box of its pieces, for the sorting
	bool on_card = false;                    ///< drawn by the card, no picture (card; ViewportVehiclesOnCard())
	std::shared_ptr<const ThreeDGpuStandingVehicle> card; ///< then its shapes, nullptr when it draws nothing so
	/** And its lights on at night, as its picture's; nullptr none. Shared with what the card keeps of it (CardVehicleKept):
	 * a place is copied several times a frame for each vehicle in sight, by night each time with a list of its own. */
	std::shared_ptr<const std::vector<ThreeDPictureLight>> card_lights;
	int state = 0;                           ///< its state as it was placed (StateStep()), for ObjectDrawsNothing()
};

/** A thing of the moving layer as it was given to the card the last time, without its shapes (CardVehicle()). */
struct CardVehicleKept {
	std::shared_ptr<const ThreeDGpuStandingVehicle> card;
	std::shared_ptr<const std::vector<ThreeDPictureLight>> lights; ///< its lights on, nullptr none (VehicleObjectPlace::card_lights)
	uint64_t used = 0; ///< the pass it was asked for last
	bool too_big = false; ///< bigger than the card draws one (CardMade::TooBig); card is nullptr then, as of one not seen at all
};
static std::unordered_map<uint64_t, CardVehicleKept> _card_vehicles_kept; ///< by its key; the main thread's
static uint64_t _card_vehicles_kept_pass = 0;
static uint64_t _card_vehicles_kept_given = 0;
/** For the diary, of the moving layer's pass: things placed, of them prepared anew with their shapes, and how long that took, ms. */
static uint64_t _card_things_placed = 0, _card_things_prepared = 0;
static double _card_things_prepared_ms = 0;
/** Of those prepared anew, how they came out: nothing of it seen, bigger than the card draws one, not made yet, drawn; and the time of each, ms. */
/** The things the card had no picture of when given as kept (ThreeDCardVehiclesGiveWhole()), and those of them it lacked more than once since the diary asked. */
static uint64_t _card_things_missing = 0, _card_things_missing_again = 0;
/** For the diary: the things kept here that the card, asked, kept no more: given with their shapes (CardVehicle()). */
static uint64_t _card_things_kept_gone = 0;
/** The rig ('test3d stojici ptatse 0|1'): the card asked whether it keeps a thing's picture before the thing is given as kept (1; CardVehicle()), or given as the main thread keeps it and the card tells which it lacks (0, as before 20. 11.). */
bool _card_kept_asked = true;
static std::unordered_map<uint64_t, int> _card_things_missing_keys;
static uint64_t _card_things_prepared_how[4] = {};
static double _card_things_prepared_how_ms[4] = {};

/** The things last found with something not made yet (CardVehicle()), by their key: ThreeDLazyMadeCount() and the redraw then. */
static thread_local std::unordered_map<uint64_t, std::pair<uint64_t, uint64_t>> _card_not_yet; ///< each thread its own
/** At most so many redraws a thing not made yet is not prepared again. */
static constexpr uint64_t CARD_NOT_YET_RETRY = 8;
/** For the diary: the things given as not made yet without being prepared again (_card_not_yet). */
static std::atomic<uint64_t> _card_not_yet_skipped = 0;

/**
 * For the diary: how many times each thing was prepared and found not made yet since it was last prepared whole
 * (CardVehicle()), and the one found so the most times with what it waited for -- a thing never made stays undrawn
 * (the rig, the game paused: a lorry not there, "jeste neudelane" at every pass).
 */
static std::unordered_map<uint64_t, uint32_t> _card_not_yet_times;
static uint32_t _card_not_yet_most = 0;
static std::string _card_not_yet_most_what;

/**
 * The things given whole to every one that asks for them in the pass that follows the one the card lacked them in
 * (ThreeDCardVehiclesGiveWhole()), by their key: what was made of each the first time it was asked for, for the
 * others of the same look (lorries of a kind going the same way are one picture). Only the first asked for was given
 * whole, the others as kept: with the first beside the view -- never sent to the card -- those in sight were lacked
 * again at every pass and not laid while that lasted (the rig, the game paused: a lorry not there; "karta nemela ani
 * napodruhe" 2 to 3 in every run).
 */
struct CardWhole {
	std::shared_ptr<const ThreeDGpuStandingVehicle> card;          ///< nullptr not asked for yet in the pass
	std::shared_ptr<const std::vector<ThreeDPictureLight>> lights;
};
static std::unordered_map<uint64_t, CardWhole> _card_keys_whole;

/** What the card makes of a thing of the map it draws (CardVehicle()). */
enum class CardMade : uint8_t {
	Drawn,  ///< its shapes for the card (nullptr: not a pixel of it seen)
	NotYet, ///< something of it not made yet: made in the background; a stand-in given (ThreeDStandInsGiven()), its place drawn again when it comes
	TooBig, ///< bigger than the card draws one: its picture
};

/**
 * A thing of the map drawn by the card among what stands on the turned view (ThreeDGpuStandingVehicle; the player,
 * 25. 10.: "finish the move to the GPU"): its shapes as its picture would have them (PrepareGpuObject()), prepared now
 * from what is made of its object -- nothing waited for (ThreeDLazyNoWait): what is not made yet is made in the
 * background. Meanwhile a vehicle is its picture made on the thread; a figure, a plant, an effect nothing, its place
 * drawn again when what it needs comes (OweThreeDPictureBox()) -- no picture of it made on the main thread (the
 * player, 31. 10.: "go on with the GPU"; the map at 8x made the pictures of its figures there, a second and more of
 * every five).
 * @param[out] card its shapes for the card; nullptr when not a pixel of it is seen
 * @param[out] lights its lights on at night, as its picture's (ThreeDModelPicture::lights)
 */
/**
 * A thing's card without its shapes: where it is and how near, its key -- nothing of its object's (no shape, no
 * triangles, no texture of it named). What is kept of a thing from one frame to the next is this: the card lays its
 * kept picture by the key; its shapes and textures may be made anew or let go of meanwhile (a finer level after a zoom).
 */
static std::shared_ptr<const ThreeDGpuStandingVehicle> CardWithoutShapes(const ThreeDGpuStandingVehicle &v)
{
	auto light = std::make_shared<ThreeDGpuStandingVehicle>();
	light->key = v.key;
	light->supersample = v.supersample;
	light->left = v.left; light->top = v.top; light->width = v.width; light->height = v.height;
	light->near_osy = v.near_osy; light->near_od = v.near_od; light->near_top = v.near_top; light->near_min = v.near_min; light->near_span = v.near_span;
	light->pic.width = v.pic.width; light->pic.height = v.pic.height;
	light->pic.depth_near = v.pic.depth_near; light->pic.depth_far = v.pic.depth_far;
	light->pic.glass_alpha = v.pic.glass_alpha;
	light->pic.read_lit = v.pic.read_lit;
	light->kept_only = true;
	return light;
}

static CardMade CardVehicle(const PictureToMake &p, std::shared_ptr<const ThreeDGpuStandingVehicle> &card, std::shared_ptr<const std::vector<ThreeDPictureLight>> &lights)
{
	/* What it looks like, as its picture is kept by (ObjectPictureKey), and of which reading of the objects. */
	uint64_t key = 14695981039346656037ull;
	auto mix = [&key](uint64_t v) {
		key ^= v + 0x9E3779B97F4A7C15ull + (key << 6) + (key >> 2);
		key *= 1099511628211ull;
	};
	mix(_object_pictures_generation);
	std::apply([&mix](const auto &...e) {
		auto one = [&mix](const auto &x) {
			if constexpr (std::is_pointer_v<std::decay_t<decltype(x)>>) {
				mix(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(x)));
			} else {
				mix(static_cast<uint64_t>(x));
			}
		};
		(one(e), ...);
	}, p.key);
	card = nullptr;
	lights = nullptr;
	/* The moving layer (ThreeDCardVehiclesAsKept): what the card keeps the picture of by this key is given as it was
	 * the last time, without its shapes -- the card lays the kept picture and needs none of them (the player's #371:
	 * the gathering of the layer 30 ms a frame on the phone, the shapes of every vehicle in sight prepared again each
	 * frame for a picture drawn long ago). */
	if (_card_vehicles_as_kept) {
		/* Lacked by the card in the pass before (ThreeDCardVehiclesGiveWhole()): whole, every one of this look -- what was
		 * made of the first for the others (_card_keys_whole). */
		const auto whole = _card_keys_whole.find(key);
		if (whole != _card_keys_whole.end() && whole->second.card != nullptr) {
			card = whole->second.card;
			lights = whole->second.lights;
			return CardMade::Drawn;
		}
		auto it = whole != _card_keys_whole.end() ? _card_vehicles_kept.end() : _card_vehicles_kept.find(key);
		/* Given as the main thread keeps it, whether the card has its picture or not: a thing beside the view is never
		 * sent to the card, so the card never has it -- asked of the card first, such a thing was prepared with its
		 * shapes again every frame (the rig on the player's save: 13 of them a pass, half of the gathering). The card
		 * tells which it lacks when it comes to lay one (ThreeDCardVehiclesGiveWhole()).
		 * (A vehicle whose picture reaches into the view is asked of the card by who places it, CardKeptGone().) */
		if (it != _card_vehicles_kept.end()) {
			it->second.used = _card_vehicles_kept_pass;
			card = it->second.card;
			lights = it->second.lights;
			_card_vehicles_kept_given++;
			return it->second.too_big ? CardMade::TooBig : CardMade::Drawn;
		}
	}
	/* Found the last time with something of it not made yet, asked of the thread in the background: not prepared again
	 * while nothing asked so came since (ThreeDLazyMadeCount()), tried again at least every few redraws all the same.
	 * Every frame it was prepared with all its shapes only to find the same again (the player's diary of 18. 11.: 1500
	 * to 4000 things in 5 s, the night switched on, half a second of the main thread). */
	extern uint64_t _dirty_blocks_pass;
	const uint64_t made_now = ThreeDLazyMadeCount();
	if (auto it = _card_not_yet.find(key); it != _card_not_yet.end()) {
		if (it->second.first == made_now && _dirty_blocks_pass < it->second.second + CARD_NOT_YET_RETRY) {
			_stand_ins_given++;
			_card_not_yet_skipped++;
			return CardMade::NotYet;
		}
		_card_not_yet.erase(it);
	}
	GpuObjectPicture gp;
	bool drawn = false;
	const auto prepare_from = std::chrono::steady_clock::now();
	struct PrepareTimed {
		std::chrono::steady_clock::time_point from;
		int how = 0; ///< how it came out: 0 nothing seen, 1 too big, 2 not made yet, 3 drawn
		~PrepareTimed()
		{
			if (!_card_vehicles_as_kept) return;
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - this->from).count();
			_card_things_prepared++;
			_card_things_prepared_ms += ms;
			_card_things_prepared_how[this->how]++;
			_card_things_prepared_how_ms[this->how] += ms;
		}
	} prepare_timed{prepare_from};
	{
		ThreeDLazyNoWait no_wait;
		/* A figure on bones posed by the card (ThreeDCardFrame()): its shape at rest and its frame's joints, no shape of
		 * the frame posed by the processor; so its crew and its loads. */
		const bool by_bones = ThreeDGpuPosesBones();
		const int shape_frame = p.obj->ShapeFrame(p.frame, p.walk);
		std::shared_ptr<const ThreeDBonesFrame> bones;
		const ThreeDVehicleShape *whole = nullptr;
		if (by_bones && p.obj->OnBones()) {
			const ThreeDVehicleShape *posed = nullptr;
			whole = ThreeDCardFrame(*p.obj, shape_frame, false, bones, posed);
		} else {
			whole = p.obj->GetShape(shape_frame, p.obj->PartsOf(p.state));
		}
		if (!no_wait.Missed()) {
			const CameraElevationScope camera(p.elevation);
			drawn = whole != nullptr && PrepareGpuObject(*p.obj, *whole, p.scale, p.cam_az, p.world_az, p.along, p.pxm, p.fade, p.rust_time, p.tint, p.paint_colour, p.stretch, p.spin, p.pitch, p.roll, p.lights, p.state, p.walk, gp, bones, by_bones);
		}
		if (no_wait.Missed()) {
			_stand_ins_given++;
			prepare_timed.how = 2;
			if (_card_not_yet.size() > 4096) _card_not_yet.clear();
			_card_not_yet[key] = {made_now, _dirty_blocks_pass};
			/* The diary: the thing found not made yet the most times, and what it waits for (ThreeDLazyMissedWhat()). */
			if (_card_not_yet_times.size() > 4096) _card_not_yet_times.clear();
			if (const uint32_t times = ++_card_not_yet_times[key]; times > _card_not_yet_most) {
				_card_not_yet_most = times;
				_card_not_yet_most_what = fmt::format("{} {}x, ceka na: {}", p.obj->name, times, ThreeDLazyMissedWhat());
			}
			return CardMade::NotYet;
		}
		_card_not_yet_times.erase(key);
	}
	/* Not a pixel of it seen, or bigger than the card draws one: remembered by its key as the drawn ones are, or it was
	 * prepared with all its shapes again every frame only to learn the same (the player's diary of 17. 11.: at the
	 * nearest zoom more things prepared anew in a pass than were placed, 80 a frame, the card drawing three of them). */
	if (!drawn) {
		if (_card_vehicles_as_kept) _card_vehicles_kept[key] = {nullptr, {}, _card_vehicles_kept_pass, false};
		return CardMade::Drawn;
	}
	/* Bigger than the card draws one (a dragon zoomed in): its picture instead. */
	if (gp.pic.width > THREE_D_GPU_VEHICLE_FRAME || gp.pic.height > THREE_D_GPU_VEHICLE_FRAME) {
		prepare_timed.how = 1;
		if (_card_vehicles_as_kept) _card_vehicles_kept[key] = {nullptr, {}, _card_vehicles_kept_pass, true};
		return CardMade::TooBig;
	}
	prepare_timed.how = 3;
	auto v = std::make_shared<ThreeDGpuStandingVehicle>();
	v->key = key;
	v->supersample = SUPERSAMPLE;
	v->left = gp.left / SUPERSAMPLE;
	v->top = gp.top / SUPERSAMPLE;
	v->width = gp.pic.width / SUPERSAMPLE;
	v->height = gp.pic.height / SUPERSAMPLE;
	/* How near each of its subpixels is (ThreeDGpuStandingVehicle::near_osy): one osy subpixels down from the point it
	 * hangs from, at depth od, is yr = C od - S osy / p metres further and z = -C osy / p - S od metres higher than it
	 * (ObjectCamera::Place(), p its subpixels a metre); further on the turned map xr + yr less by sqrt 2 units a metre,
	 * higher 2 z more by its units of height a metre -- as high as it is drawn (a plant's stretch its own height).
	 * Between its box's corners in the picture. */
	{
		const float pc = p.pxm * SUPERSAMPLE;
		const float further = static_cast<float>(OBJECT_UNITS_PER_METRE * std::sqrt(2.0)), higher = static_cast<float>(2.0 * OBJECT_HEIGHT_PER_METRE);
		/* S and C its camera's (PictureToMake::elevation): the map tipped, the depth's key xr + yr + 2 z the same. */
		const CameraElevationScope camera(p.elevation);
		v->near_osy = (further * _cam_sin - higher * _cam_cos) / pc;
		v->near_od = -further * _cam_cos - higher * _cam_sin;
		v->near_top = static_cast<float>(gp.top);
		float lo = std::numeric_limits<float>::max(), hi = std::numeric_limits<float>::lowest();
		for (const float osy : {v->near_top, v->near_top + gp.pic.height}) {
			for (const float od : {gp.pic.depth_near, gp.pic.depth_far}) {
				const float n = v->near_osy * osy + v->near_od * od;
				lo = std::min(lo, n);
				hi = std::max(hi, n);
			}
		}
		v->near_min = lo;
		v->near_span = std::max(1e-3f, hi - lo);
	}
	v->pic = std::move(gp.pic);
	v->held = std::move(gp.held);
	if (!gp.lights.empty()) lights = std::make_shared<const std::vector<ThreeDPictureLight>>(std::move(gp.lights));
	if (_card_vehicles_as_kept) {
		/* The same without its shapes, for the next time (above): where it is and how near, nothing of the object's. */
		_card_vehicles_kept[key] = {CardWithoutShapes(*v), lights, _card_vehicles_kept_pass, false};
	}
	card = std::move(v);
	if (auto whole = _card_keys_whole.find(key); whole != _card_keys_whole.end()) whole->second = {card, lights};
	return CardMade::Drawn;
}

/**
 * The moving layer's pass begins (TurnedCardLayMovers() of viewport.cpp): its things the card keeps the pictures of
 * given without their shapes from now till ThreeDCardVehiclesAsKeptEnd().
 * @param whole all of them with their shapes this time (the card kept one of them no more, ThreeDGpuStanding::missing)
 */
void ThreeDCardVehiclesAsKeptBegin(bool whole)
{
	_card_vehicles_kept_pass++;
	/* The pass again after the card lacked some: those are forgotten already (ThreeDCardVehiclesGiveWhole()), the
	 * others stay as kept. */
	(void)whole;
	_card_vehicles_as_kept = true;
}

/** The pass ends: those not asked for a while forgotten. */
void ThreeDCardVehiclesAsKeptEnd()
{
	_card_vehicles_as_kept = false;
	/* (Those the card lacked before it were given whole in it: as kept again from now.) */
	_card_keys_whole.clear();
	if (_card_vehicles_kept.size() > 4096) {
		std::erase_if(_card_vehicles_kept, [](const auto &e) { return e.second.used + 120 < _card_vehicles_kept_pass; });
	}
}

/**
 * The gathering of the vehicles of the moving layer by its steps, for the diary (TakeThreeDCardThingsPrepared()): where
 * the time of a piece goes on the player's machine -- the rig's processor tells little of the phone's (the player's
 * diary of 19. 11.: 87 us a thing there, 5 to 18 here). Every eighth piece is timed, so that the clock is not what is
 * measured.
 */
struct GatherSplit {
	uint64_t pieces = 0; ///< the pieces gathered
	uint64_t timed = 0;  ///< those of them timed
	double ms[5] = {};   ///< of the timed ones: all of it; of that its state of its GRF and its lights, where it is and how it faces, what the card draws of it, its laying
};
static GatherSplit _gather_split;
static bool _gather_timed = false; ///< the piece gathered now is timed

/** A step of a timed piece (GatherSplit::ms): from here to the end of its block. */
struct GatherStep {
	int step;
	std::chrono::steady_clock::time_point from;
	explicit GatherStep(int step) : step(_gather_timed ? step : -1)
	{
		if (this->step >= 0) this->from = std::chrono::steady_clock::now();
	}
	~GatherStep()
	{
		if (this->step >= 0) _gather_split.ms[this->step] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - this->from).count();
	}
	GatherStep(const GatherStep &) = delete;
	GatherStep &operator=(const GatherStep &) = delete;
};

/** For the diary: the things the moving layer's passes placed since it was last asked, those prepared anew and the time of that. */
std::string TakeThreeDCardThingsPrepared()
{
	const uint64_t *h = _card_things_prepared_how;
	const double *hm = _card_things_prepared_how_ms;
	extern uint64_t _lasting_places_reused;
	/* The gathering of the vehicles by its steps (GatherSplit): of the pieces gone through every eighth timed, their milliseconds. */
	const GatherSplit &g = _gather_split;
	std::string s = fmt::format("{} veci umisteno (z toho {} jak stalo), {} pripraveno znovu za {:.0f} ms (nic videt {} za {:.0f}, moc velke {} za {:.0f}, jeste neudelane {} za {:.0f}, nakreslene {} za {:.0f}); jeste neudelane bez pripravy {}; karta nemela {}, z toho opakovane {} ruznych, na dotaz uz nedrzela {}; sber vozidel po krocich: {} kusu, {} z nich mereno, ty staly {:.2f} ms (stav z GRF a svetla {:.2f}, poloha a natoceni {:.2f}, co kresli karta {:.2f}, polozeni {:.2f}); nejvickrat neudelane: {}",
			_card_things_placed, _lasting_places_reused, _card_things_prepared, _card_things_prepared_ms, h[0], hm[0], h[1], hm[1], h[2], hm[2], h[3], hm[3], _card_not_yet_skipped.load(), _card_things_missing, _card_things_missing_again, _card_things_kept_gone,
			g.pieces, g.timed, g.ms[0], g.ms[1], g.ms[2], g.ms[3], g.ms[4], _card_not_yet_most_what.empty() ? std::string("-") : _card_not_yet_most_what);
	_gather_split = {};
	if (_state_steps_found + _state_steps_kept > 0) {
		s += fmt::format("; stav vozidel nalezen {}x, drzeny {}x", _state_steps_found, _state_steps_kept);
		_state_steps_found = _state_steps_kept = 0;
	}
	_card_not_yet_most = 0;
	_card_not_yet_most_what.clear();
	_card_not_yet_skipped = 0;
	_card_things_missing = _card_things_missing_again = 0;
	_card_things_kept_gone = 0;
	_card_things_missing_keys.clear();
	_card_things_placed = _card_things_prepared = 0;
	_lasting_places_reused = 0;
	_card_things_prepared_ms = 0;
	std::fill(std::begin(_card_things_prepared_how), std::end(_card_things_prepared_how), 0);
	std::fill(std::begin(_card_things_prepared_how_ms), std::end(_card_things_prepared_how_ms), 0.0);
	return s;
}

static void ForgetPlacesOf(std::span<const uint64_t> keys);

/**
 * The card had no pictures of these things given as kept (ThreeDGpuStanding::missing_keys): with their shapes the next
 * time -- the pass that follows at once (TurnedCardLayMovers() of viewport.cpp). So nothing may give them as they were
 * placed before: not the places kept for the frame (PlaceVehicleObject()), not those of the vehicles that stand as they
 * stood (LastingPlace). Both did, the pass that followed gave them without their shapes again and the card lacked them
 * again: the vehicle not laid that frame, the second pass for nothing (the player's diary of 19. 11.: "karta nemela 94,
 * z toho opakovane 47 ruznych" -- each lacked twice, every time); and the game paused, when no frame follows, not laid
 * while the pause lasted (the rig, a view come to a lorry: its semi-trailer or all of it missing, one run in six).
 */
void ThreeDCardVehiclesGiveWhole(std::span<const uint64_t> keys)
{
	for (uint64_t key : keys) {
		_card_vehicles_kept.erase(key);
		_card_keys_whole.try_emplace(key);
		_card_things_missing++;
		if (++_card_things_missing_keys[key] == 2) _card_things_missing_again++;
	}
	ForgetPlacesOf(keys);
}

uint64_t TakeThreeDCardVehiclesAsKept()
{
	return std::exchange(_card_vehicles_kept_given, 0);
}

/**
 * The place of a thing of the map the card has not got all it needs of yet (CardMade::NotYet): drawn again when that
 * comes, as far as the thing reaches about where it stands.
 * @param reach how far it reaches aside, world units
 * @param height how tall it is, units of height
 */
static void OweCardPlace(int x, int y, int z, int reach, int height)
{
	/* Owed by the moving layer's pass (_card_vehicles_as_kept): that layer laid again, not what stands there -- every
	 * shape, texture or picture that came had all the buildings about each such thing laid again by the card (the
	 * player's log of 16. 11., build #373: by night 3 million triangles of buildings in the blocks of 5 s at zoom 3,
	 * 7 frames a second; the rig on the save: 25 such places a frame by night, 8 by day). */
	OweThreeDPictureBox(x - reach, y - reach, x + reach, y + reach, z - TILE_HEIGHT, z + height + reach);
}

/**
 * The place of a figure of the map whose shape is not read yet (FigureRequest()'s not_yet): its size not known, as far
 * as the biggest reaches -- a dragon of the map, three times its size, 30 m tall with its wings aside.
 */
static void OweUnknownFigurePlace(int x, int y, int z)
{
	OweCardPlace(x, y, z, 3 * TILE_SIZE, static_cast<int>(30 * OBJECT_HEIGHT_PER_METRE));
}

/**
 * Where and as which picture a vehicle drawn as an object is drawn on the map: the object at the angle of the view,
 * hung from the middle of its chain, sorted by the box of its pieces; its other pieces draw nothing.
 * @param pose where and at what angle to draw it instead (a round curve, round_track.h), or nullptr
 * @param[out] place where, filled for the anchor piece only
 * @return the object, nullptr for a vehicle not drawn as one; for a piece drawn with its anchor piece, the object with no picture
 */
static void EyeOrigin(const ThreeDVehicleObject *obj, const Vehicle *anchor, double &x, double &y, double &facing, double &rolled, double &curvature, int depth = 0);

/**
 * How far an aircraft's nose is raised, degrees (the player, 22. 11.: "the take-off from the runway, the climbing of the
 * Mrija with the shuttle: raise their nose, so that they do not climb flat as a flying carpet"): up off the runway and
 * climbing to its flight level nose up, coming down to it or onto a runway a little nose down; level in level flight,
 * rolling and taxiing. A helicopter and one a rocket carries up rise level as they are.
 */
static float AircraftPitch(const Aircraft *a)
{
	if (a->subtype == AIR_HELICOPTER || AircraftStartsByRocket(a->engine_type)) return 0;
	switch (a->state) {
		case ENDTAKEOFF: return 12;
		case FLYING:
			if (a->flags.Test(VehicleAirFlag::InMinimumHeightCorrection)) return 8;
			if (a->flags.Test(VehicleAirFlag::InMaximumHeightCorrection)) return -4;
			return 0;
		case LANDING: return -3;
		default: return 0;
	}
}

/**
 * How far a vehicle's front is raised over its back, degrees (the player, #287: "the cars do not lean up a hill"; the
 * tilting of OpenLoco, the player 16. 10.): the ground under its front end and under its back end, its length apart,
 * as its wheels stand on it -- so it tips as its front reaches a slope, not at once on the slope's tile. Level on a
 * bridge and in a tunnel, and a ship or an aircraft.
 * @param obj its object
 * @param v its anchor piece
 * @param x,y its middle, world units
 * @param facing the way its front faces, radians
 * @param stretch how much higher a level of the land is (EYE_LEVEL_STRETCH from the eyes, 1 on the map)
 */
static float VehicleSlopePitch(const ThreeDVehicleObject *obj, const Vehicle *v, double x, double y, double facing, double stretch = 1.0)
{
	if (v->type == VehicleType::Train) {
		if (Train::From(v)->track == Track::Wormhole) return 0;
	} else if (v->type == VehicleType::Road) {
		/* In a tunnel, driven freely through it too (hidden there, RoadVehFreeTunnelStep()). */
		if (RoadVehicle::From(v)->state == RVSB_WORMHOLE || v->vehstatus.Test(VehState::Hidden)) return 0;
	} else if (v->type == VehicleType::Aircraft) {
		return AircraftPitch(Aircraft::From(v));
	} else {
		return 0;
	}
	float length_m = obj->length_m;
	if (length_m <= 0) {
		const ThreeDVehicleShape *shape = obj->TryGetShape();
		if (shape == nullptr) return 0;
		length_m = shape->x1 - shape->x0;
	}
	const double half = length_m * ObjectScale(obj) * UNITS_PER_METRE / 2;
	if (half <= 0) return 0;
	/* The slope's plane at its ends, not the game's whole steps: it tips smoothly onto a slope and holds its angle on it.
	 * On a bridge's deck where it drives on it (DrivenGroundZF()), not the land under it. */
	auto ground = [v](double px, double py) { return DrivenGroundZF(px, py, v->z_pos); };
	const double ax = std::cos(facing) * half, ay = std::sin(facing) * half;
	const double rise_m = (ground(x + ax, y + ay) - ground(x - ax, y - ay)) / OBJECT_HEIGHT_PER_METRE * stretch;
	return static_cast<float>(std::atan2(rise_m, 2 * half / UNITS_PER_METRE) * 180.0 / M_PI);
}

/**
 * Whether a ship goes through a ship tunnel (SHIP_TUNNEL_ROOM_M): its object as high over its waterline as that at most
 * (its "rozmer_m" z less its "ponor_m", at its size). One without an object of its own -- the game's ships from their
 * sprites, the tankers, ferries and freighters, and a set's without one -- is a big ship, it does not.
 */
bool ShipFitsTunnel(const Vehicle *v)
{
	if (v == nullptr || v->type != VehicleType::Ship) return false;
	const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(v);
	if (obj == nullptr || obj->height_m <= 0) return false;
	return (obj->height_m - obj->draught_m) * ObjectScale(obj) <= SHIP_TUNNEL_ROOM_M;
}

/**
 * How deep a submarine may dive where it is, metres: as deep as its object lets it ("ponoreni_m"), its hull ("ponor_m",
 * as big as it is drawn) half a metre over the bed under it at most (EyeWaterDepth()); 0 a vehicle that does not dive.
 */
double ShipDiveRoomM(const Vehicle *v)
{
	if (v->type != VehicleType::Ship) return 0;
	int piece = 0;
	const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(v, &piece);
	if (obj == nullptr || obj->dive_m <= 0) return 0;
	const double bed = EyeWaterDepth(v->x_pos, v->y_pos) / OBJECT_HEIGHT_PER_METRE;
	return std::clamp(std::min<double>(obj->dive_m, bed - obj->draught_m * ObjectScale(obj) - 0.5), 0.0, static_cast<double>(obj->dive_m));
}

/**
 * How deep a submarine has dived, its waterline under the surface, metres (the player, test4: "we have no buttons up and
 * down to steer the submarine"): as far as it was steered (Vehicle::cab_dive), no deeper than there is room for it there
 * (ShipDiveRoomM(): over a shallower bed it rises). 0 at the surface, and every other vehicle.
 */
double ShipDiveM(const Vehicle *v)
{
	if (v->type != VehicleType::Ship || v->cab_dive <= 0) return 0;
	return std::min<double>(v->cab_dive, ShipDiveRoomM(v));
}

/**
 * The height a vehicle stands at, finer than the game's whole units: on the land the plane of the slope under the point
 * itself (GroundZF()), not the game's height of the vehicle, which goes up a slope a unit every two steps -- from the
 * eyes, a level 5 m, 0.6 m at once, and the cars went up and down a hill as up and down stairs (the player, 4. 11.: "the
 * cars jump up and down hills as on stairs"). The mean of the game's whole heights two by two, taken first, was half a
 * unit under the plane and still wavy (the player, test4: "the cars rock on small stairs, about half the tyre sunk into
 * the slope"). Over a bridge or in a tunnel, a ship or an aircraft, or off the land more than a unit: its own height.
 * @param v the vehicle (a piece)
 * @param x,y the point it stands at, world units (its middle from the eyes)
 */
double ThreeDVehicleEyeZ(const Vehicle *v, double x, double y)
{
	if (v->type == VehicleType::Train) {
		if (Train::From(v)->track == Track::Wormhole) {
			/* On our 3D track over a bridge or through a tunnel (DrawThreeDTrackOverBridge(), CabDrawTube()) on its
			 * rails: v->tile the end it went in by. On a bridge its metres kept over the deck lifted as the land (EyeBaseZ()
			 * of viewport.cpp), in a tunnel all its height stretched so: so much less there. */
			const ThreeDEyeScope from_eyes;
			const double over = ThreeDTrackRailTop(v->tile) * OBJECT_HEIGHT_PER_METRE;
			return v->z_pos + (IsTunnelTile(v->tile) ? over / EYE_LEVEL_STRETCH : over);
		}
	} else if (v->type == VehicleType::Road) {
		if (RoadVehicle::From(v)->state == RVSB_WORMHOLE) return v->z_pos;
	} else {
		/* A submarine dived: so much under the surface (ShipDiveM()). */
		return v->z_pos - ShipDiveM(v) * OBJECT_HEIGHT_PER_METRE;
	}
	const int max_x = static_cast<int>(Map::SizeX() * TILE_SIZE) - 1, max_y = static_cast<int>(Map::SizeY() * TILE_SIZE) - 1;
	if (std::abs(v->z_pos - GetSlopePixelZ(std::clamp(v->x_pos, 0, max_x), std::clamp(v->y_pos, 0, max_y), true)) > 1) return v->z_pos;
	const double on_plane = GroundZF(x, y, true);
	/* A train on our track in 3D on its rails (ThreeDTrackRailTop(), by the settings from the eyes); a road vehicle over
	 * a level crossing with it on its panels and ramps (ThreeDRoadOverTrack()). A height within a unit of the ground is
	 * stretched with it from the eyes (EyeBaseZ() of viewport.cpp), so its metres are a level's 5 m, not 3 m: so much
	 * less here. */
	const ThreeDEyeScope from_eyes;
	const double over = v->type == VehicleType::Train ? ThreeDTrackRailTop(v->tile) : ThreeDRoadOverTrack(v->tile, x, y);
	return on_plane + over * OBJECT_HEIGHT_PER_METRE / EYE_LEVEL_STRETCH;
}

/** Keep what the card drew of a vehicle: laid again by its key while its next look is not made yet (CardDrawnBefore()). */
static void KeepCardDrawn(const Vehicle *v, const ThreeDVehicleObject *obj, const std::shared_ptr<const ThreeDGpuStandingVehicle> &card, ZoomLevel zoom, int state)
{
	const std::pair<VehicleID, int> of(v->index, to_underlying(zoom));
	if (card == nullptr) {
		_cards_drawn_of.erase(of);
		return;
	}
	CardDrawnOf &kept = _cards_drawn_of[of];
	if (kept.card != nullptr && kept.card->key == card->key && kept.state == state) return;
	auto drawn = std::make_shared<ThreeDGpuStandingVehicle>();
	drawn->key = card->key;
	drawn->supersample = card->supersample;
	drawn->left = card->left;
	drawn->top = card->top;
	drawn->width = card->width;
	drawn->height = card->height;
	drawn->near_osy = card->near_osy;
	drawn->near_od = card->near_od;
	drawn->near_top = card->near_top;
	drawn->near_min = card->near_min;
	drawn->near_span = card->near_span;
	kept = {obj, state, std::move(drawn)};
}

/**
 * Whether a vehicle of the moving layer given as kept (CardVehicle()) is to be given with its shapes after all: its
 * picture reaches into the view and the card, asked, keeps that picture no more (ThreeDGpuStandingKeeps()) -- forgotten
 * here then, so the next asking prepares it. The card's kept pictures are few when the vehicles are big (the map zoomed
 * in): a place not laid from for a second is given to another, and a vehicle turning into a pose so let go of, or one
 * kept here from beside the view and never laid, was lacked -- all the moving things gathered and laid a second time
 * in the frame (the player's diary of 20. 11., #385, the map at 2x and 4x: "karta nemela" 200 to 480 in 5 s, places
 * given anew 460 times, the layer laid 199 times in 110 frames). Only one reaching into the view is asked: one beside
 * it the card lays nothing of, kept or not.
 */
static bool CardKeptGone(const ThreeDGpuStandingVehicle &card, double x, double y, int z)
{
	if (!_card_kept_asked || !_card_vehicles_as_kept) return false;
	extern bool TurnedMoverReachesFrame(double x, double y, int z, int left, int top, int width, int height);
	if (!TurnedMoverReachesFrame(x, y, z, card.left, card.top, card.width, card.height) || ThreeDGpuStandingKeeps(card.key)) return false;
	_card_vehicles_kept.erase(card.key);
	_card_things_kept_gone++;
	return true;
}

/**
 * What the card drew of a vehicle last, to stand in while its look now is not made yet (CardMade::NotYet: a frame of a
 * horse's walk, a finer texture after a zoom): laid by its key as the card keeps it, nothing drawn when the card does
 * not keep it any more -- no shapes, so nothing of the object is touched; nullptr when the card drew none of it.
 * What it drew at the same zoom only: kept by the vehicle alone it was whatever view drew the vehicle last, and a
 * view nearer in stood the vehicle in with the picture of one further out, a quarter of its size, till its look came
 * (the rig, 20. 11.: the Buran's rocket tiny on its pad as its engines were lit; a vehicle's window beside the map).
 */
static std::shared_ptr<const ThreeDGpuStandingVehicle> CardDrawnBefore(const Vehicle *v, const ThreeDVehicleObject *obj, ZoomLevel zoom, int state)
{
	auto it = _cards_drawn_of.find(std::pair<VehicleID, int>(v->index, to_underlying(zoom)));
	/* In the same state of its set only (the player, 22. 11., build #393: the Buran landing alone drawn with its rocket
	 * lying on the transporter, huge and cut, "the rocket is drawn with the landing Buran, the Buran is not to have a
	 * rocket when it lands", in one direction again and again -- what the card drew of it at that zoom last, on its
	 * way out of the hangar, stood in for the look of its landing not made yet): another state is another thing to
	 * see, and nothing for a moment is nearer the truth than that. */
	if (it == _cards_drawn_of.end() || it->second.obj != obj || it->second.state != state) return nullptr;
	return it->second.card;
}

/**
 * A vehicle of the moving layer as it was placed the last time (PlaceVehicleObjectNow()), placed so again while nothing
 * it is placed from changed: its pieces where they were and facing the same, its state of its set and its lights the
 * same, the view, the zoom and the day the same (the player's diary of 19. 11.: the gathering of the moving layer 19-34
 * ms a frame on the phone, ~107 us a thing -- every vehicle in sight every frame, those standing in a station or at a
 * signal too; the player: "1 ano"). Only one the card drew (CardMade::Drawn): one not made yet is placed again till it
 * is. Not an animal that is a vehicle nor one with crew that walks: they move standing (GaitCode() by the tick).
 */
struct LastingPlace {
	uint64_t sig = 0;
	VehicleObjectPlace place;
	uint64_t used = 0; ///< the tick it was placed so last
};
static std::unordered_map<uint64_t, LastingPlace> _lasting_places; ///< by the vehicle and the zoom; the main thread's
uint64_t _lasting_places_reused = 0; ///< the diary: things placed as they were
bool _lasting_places_on = true;      ///< the rig ('test3d stojici trvale 0'): off, each placed anew as before

/**
 * The places kept for the frame (PlaceVehicleObject()), by the vehicle, the zoom and whether on a round curve. Each kept
 * in its place from one frame to the next, marked with the frame it is of: a list made anew every frame took and gave
 * back a piece of memory a vehicle a frame (the rig's samples of the gathering of the moving layer). Let go of now and
 * then, so that none holds what a vehicle long gone was drawn from.
 */
struct FramePlace {
	uint64_t frame = 0; ///< the frame it was placed in
	const ThreeDVehicleObject *obj = nullptr;
	VehicleObjectPlace place;
};
static std::unordered_map<uint64_t, FramePlace> _frame_places; ///< the main thread's

/**
 * The vehicles the card had no pictures of (ThreeDCardVehiclesGiveWhole()) placed anew the next time they are asked for,
 * with their shapes: not as the frame placed them (_frame_places) nor as they stood (_lasting_places), nor standing in
 * for their look now (_cards_drawn_of).
 */
static void ForgetPlacesOf(std::span<const uint64_t> keys)
{
	if (keys.empty()) return;
	std::vector<uint64_t> sorted(keys.begin(), keys.end());
	std::ranges::sort(sorted);
	auto lacked = [&sorted](const VehicleObjectPlace &place) { return place.card != nullptr && std::ranges::binary_search(sorted, place.card->key); };
	std::erase_if(_frame_places, [&lacked](const auto &e) { return lacked(e.second.place); });
	std::erase_if(_lasting_places, [&lacked](const auto &e) { return lacked(e.second.place); });
	/* What stands in for a vehicle whose look now is not made yet (CardDrawnBefore()) and the card has no picture of
	 * -- drawn last beside the view, so never laid: no stand-in then. Given again and again it was lacked at every
	 * pass, each followed by a pass giving all whole that lacked it too (the rig's diary: "karta nemela ani napodruhe
	 * 2" to 3 in every run): the layer gathered and laid twice a frame while the vehicle waited. */
	std::erase_if(_cards_drawn_of, [&sorted](const auto &e) { return e.second.card != nullptr && std::ranges::binary_search(sorted, e.second.card->key); });
}

/** Whether an object's picture stays as it is while its vehicle stands (LastingPlace): no body of an animal, no crew that walks. */
static bool StandsStill(const ThreeDVehicleObject *obj)
{
	return obj->body.empty() && std::ranges::none_of(obj->WalkingCrew(), [](const ThreeDWalkingCrew &w) { return w.behind || (!w.on_seat && w.figure != nullptr && w.figure->Walks()); });
}

static const ThreeDVehicleObject *PlaceVehicleObjectNow(const Vehicle *v, ZoomLevel zoom, const RoundTrackPose *pose, VehicleObjectPlace &place, bool on_card)
{
	int piece = 0;
	const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(v, &piece);
	if (obj == nullptr || piece != obj->anchor) return obj;
	if (_card_vehicles_as_kept) _card_things_placed++;

	/* The way it faces: a train turned round, the rear head of a double-headed engine, the other way. */
	const bool reversed = PieceReversed(v);
	const int d = PieceDirection(v);

	/* The box of its own pieces for the sorting (an article of a train of lorries its own, not the whole train's). */
	const Vehicle *front = PieceAway(v, -piece);
	if (front == nullptr) front = v;
	const Vehicle *last = front;
	int xmin = INT32_MAX, ymin = INT32_MAX, zmin = INT32_MAX, xmax = INT32_MIN, ymax = INT32_MIN, zmax = INT32_MIN;
	/* What it is placed from (LastingPlace): where its pieces are and how they face. */
	uint64_t sig = 0xCBF29CE484222325ULL;
	auto mix = [&sig](uint64_t x) { sig = (sig ^ x) * 0x100000001B3ULL; };
	const Vehicle *u = front;
	for (size_t k = 0; u != nullptr && k < obj->pieces.size(); k++, u = u->Next()) {
		last = u;
		mix(static_cast<uint32_t>(u->x_pos));
		mix(static_cast<uint32_t>(u->y_pos));
		mix(static_cast<uint32_t>(u->z_pos));
		mix(to_underlying(u->direction) | static_cast<uint64_t>(u->progress) << 8 | static_cast<uint64_t>(u->vehstatus.base()) << 16);
		if (u->cab_free) mix(static_cast<uint64_t>(static_cast<uint32_t>(u->cab_px)) | static_cast<uint64_t>(static_cast<uint32_t>(u->cab_py)) << 32 ^ u->cab_yaw);
		xmin = std::min(xmin, u->x_pos + u->bounds.origin.x);
		ymin = std::min(ymin, u->y_pos + u->bounds.origin.y);
		zmin = std::min(zmin, u->z_pos + u->bounds.origin.z);
		xmax = std::max(xmax, u->x_pos + u->bounds.origin.x + u->bounds.extent.x - 1);
		ymax = std::max(ymax, u->y_pos + u->bounds.origin.y + u->bounds.extent.y - 1);
		zmax = std::max(zmax, u->z_pos + u->bounds.origin.z + u->bounds.extent.z - 1);
	}

	int lights, state;
	float scale;
	{
		GatherStep step(1);
		lights = VehicleObjectLightsOn(obj, front, last, reversed, zoom);
		scale = ObjectScale(obj) * obj->map_scale;
		state = StateStep(obj, v->engine_type, v, EngineImageType::OnMap);
	}
	/* Kept with the place: asked of every lit vehicle by night (ObjectDrawsNothing(), its lights and those of what it
	 * pulls), its state was found again each time -- its set's callbacks every time. */
	place.state = state;
	/* Standing as it stood when it was placed last: placed as then (LastingPlace). */
	const bool lasting = _lasting_places_on && on_card && pose == nullptr && StandsStill(obj);
	const uint64_t lasting_key = static_cast<uint64_t>(v->index.base()) << 8 | to_underlying(zoom);
	if (lasting) {
		mix(reinterpret_cast<uintptr_t>(obj));
		mix(static_cast<uint32_t>(state) | static_cast<uint64_t>(static_cast<uint32_t>(lights)) << 32);
		mix(std::bit_cast<uint32_t>(static_cast<float>(GetViewCameraKey())) | static_cast<uint64_t>(std::bit_cast<uint32_t>(scale)) << 32);
		mix(static_cast<uint64_t>(TimerGameEconomy::date.base()) | static_cast<uint64_t>(ViewportDrawingTurned()) << 40 | static_cast<uint64_t>(ViewportDrawingNorthObjects()) << 41 | static_cast<uint64_t>(ViewportDrawingEye()) << 42);
		if (auto it = _lasting_places.find(lasting_key); it != _lasting_places.end() && it->second.sig == sig) {
			/* (Its picture reaching into the view and the card keeping it no more: prepared anew below, with its shapes.) */
			const VehicleObjectPlace &was = it->second.place;
			if (was.card == nullptr || !CardKeptGone(*was.card, was.ax, was.ay, was.az)) {
				place = was;
				it->second.used = TimerGameTick::counter;
				_lasting_places_reused++;
				return obj;
			}
		}
	}
	/* Hung from the middle of its pieces (or where its coupling puts it), facing the way it goes: on a round curve as
	 * the curve has it; else smoothly as its way turns, as the view from the eyes has it (EyeOrigin(); the player,
	 * 17. 10.: "why do we turn in 45 degrees as the sprites, they can turn smoothly"), in steps of 5 degrees, its trailer
	 * bending on its coupling. */
	double ox, oy;
	float world_az;
	float along = 0.0f;
	int pitch;
	uint64_t walk;
	{
		GatherStep step(2);
		if (pose != nullptr) {
			world_az = pose->azimuth + (reversed ? 180.0f : 0.0f);
			ObjectOriginOnMap(obj, v, d, ox, oy);
		} else {
			double facing, rolled, curvature;
			EyeOrigin(obj, v, ox, oy, facing, rolled, curvature);
			world_az = std::round((static_cast<float>(facing * 180.0 / M_PI) - 135.0f) / 5.0f) * 5.0f;
			if (SqueezedType(obj->type)) along = std::round(SqueezeAt(facing) * 20.0f) / 20.0f;
		}
		/* Up or down a hill leaning so, in steps of 2 degrees: a few pictures for the slopes of the map. */
		pitch = static_cast<int>(std::lround(VehicleSlopePitch(obj, v, ox, oy, (world_az + 135.0f) * M_PI / 180.0) / 2.0f)) * 2;
		walk = WalkCode(obj, state, WalkedOf(v, obj), scale, v);
	}
	bool lasting_drawn = false;
	/* Drawn by the card from what is made of it (CardVehicle()); while something of it is not made yet, what the card
	 * drew of it last (CardDrawnBefore()), the vehicle drawn again when it comes -- no picture of it made (the player,
	 * 31. 10.: "go on with the GPU"; the walking horses of the Special 3D made their pictures on the thread, read back
	 * from the card, a hundred in five seconds). Bigger than the card draws one, or without the card, its picture. */
	if (on_card) {
		GatherStep step(3);
		const PictureToMake request = PictureRequest(obj, scale, zoom, world_az + GetViewYaw(), world_az, along == 0.0f && SqueezedType(obj->type), state, 0, -1, 1.0f, 0, pitch, 0, lights, along, walk);
		CardMade made = CardVehicle(request, place.card, place.card_lights);
		/* Given as kept, its picture reaching into the view, and the card keeps that picture no more: with its shapes. */
		if (made == CardMade::Drawn && place.card != nullptr && place.card->kept_only && CardKeptGone(*place.card, ox, oy, v->z_pos)) {
			made = CardVehicle(request, place.card, place.card_lights);
		}
		place.on_card = made != CardMade::TooBig;
		if (made == CardMade::Drawn) KeepCardDrawn(v, obj, place.card, zoom, state);
		if (made == CardMade::Drawn && lasting) lasting_drawn = true;
		if (made == CardMade::NotYet) {
			place.card = CardDrawnBefore(v, obj, zoom, state);
			_vehicles_owed_pictures.insert(v->index);
		}
	}
	if (!place.on_card) {
		_object_picture_may_wait = true;
		_object_picture_waited = false;
		place.pic = ObjectPicture(obj, scale, zoom, world_az + GetViewYaw(), world_az, along == 0.0f && SqueezedType(obj->type), state, 0, -1, 1.0f, 0, pitch, 0, lights, along, walk);
		_object_picture_may_wait = false;
		if (_object_picture_waited) _vehicles_owed_pictures.insert(v->index);
	}
	place.ax = static_cast<int>(std::lround(ox));
	place.ay = static_cast<int>(std::lround(oy));
	place.az = v->z_pos;
	/* A train on our track in 3D on its rails (ThreeDTrackRailTop()), a road vehicle over a level crossing with it on its
	 * panels (ThreeDRoadOverTrack()), its box with it; where the track is drawn so (the turned view, the objects facing
	 * north), not on the game's track of the view facing north. */
	if ((v->type == VehicleType::Train || v->type == VehicleType::Road) && (ViewportDrawingTurned() || ViewportDrawingNorthObjects())) {
		const double over = v->type == VehicleType::Train ? ThreeDTrackRailTop(v->tile) : ThreeDRoadOverTrack(v->tile, ox, oy);
		const int rails = static_cast<int>(std::lround(over * OBJECT_HEIGHT_PER_METRE));
		place.az += rails;
		zmin += rails;
		zmax += rails;
	}
	if (pose != nullptr) {
		int nx = static_cast<int>(std::lround(pose->x)), ny = static_cast<int>(std::lround(pose->y));
		xmin += nx - v->x_pos; xmax += nx - v->x_pos; ymin += ny - v->y_pos; ymax += ny - v->y_pos;
		place.ax = nx;
		place.ay = ny;
	}
	place.xmin = xmin; place.ymin = ymin; place.zmin = zmin;
	place.xmax = xmax; place.ymax = ymax; place.zmax = zmax;
	if (lasting_drawn) {
		/* Kept to be placed so again (LastingPlace); those of vehicles not placed for a while let go of. Its card without
		 * its shapes (CardWithoutShapes()): kept with them, its meshes named shapes and textures of its object from the
		 * frame it was prepared in -- made anew since (a finer level of a texture after a zoom) and let go of, and when
		 * the card kept its picture no more (all the kept pictures forgotten as they filled, zooming) it drew the thing
		 * again from them (the player's test12, build #386, 20. 11.: the game fell zooming in on the paused map,
		 * reading through a pointer of memory given to a sprite since; the rig with AddressSanitizer: TextureOnCard()
		 * of a texture freed, from the vehicles' pictures drawn first, only with these places kept). */
		VehicleObjectPlace kept = place;
		if (kept.card != nullptr && !kept.card->kept_only) {
			const auto light = _card_vehicles_kept.find(kept.card->key);
			kept.card = light != _card_vehicles_kept.end() && light->second.card != nullptr ? light->second.card : CardWithoutShapes(*kept.card);
		}
		_lasting_places[lasting_key] = {sig, std::move(kept), TimerGameTick::counter};
		if (_lasting_places.size() > 4096) std::erase_if(_lasting_places, [](const auto &e) { return TimerGameTick::counter - e.second.used > 1000; });
	} else if (lasting) {
		_lasting_places.erase(lasting_key);
	}
	return obj;
}

/**
 * PlaceVehicleObjectNow(), once a frame for a vehicle the card draws: the moving layer, each block the vehicle is near
 * and by night its lights each placed it again -- its shapes prepared for the card every time (the busy map of the
 * player, a hundred cars over a town: a quarter of the frame in it). What the card draws of it is kept by its shapes
 * (a shared pointer); one drawn as its picture is placed every time, as its picture may be let go of meanwhile.
 * Kept for the frame (the pass of the dirty blocks and the game's tick) and the view as it is drawn.
 */
static const ThreeDVehicleObject *PlaceVehicleObject(const Vehicle *v, ZoomLevel zoom, const RoundTrackPose *pose, VehicleObjectPlace &place, bool on_card = false)
{
	extern uint64_t _dirty_blocks_pass;
	struct Stamp {
		uint64_t pass = UINT64_MAX, tick = UINT64_MAX;
		float yaw = 0;
		bool turned = false, north = false, eye = false;
		int repeat = 0;
		bool operator==(const Stamp &) const = default;
	};
	static Stamp kept_for;
	static uint64_t frame_now = 0;
	std::unordered_map<uint64_t, FramePlace> &kept = _frame_places;
	extern int _rig_movers_repeat_now; // the rig's samples of the gathering: each of its repeats places as a frame does
	if (!on_card) return PlaceVehicleObjectNow(v, zoom, pose, place, on_card);
	const Stamp now{_dirty_blocks_pass, TimerGameTick::counter, GetViewCameraKey(), ViewportDrawingTurned(), ViewportDrawingNorthObjects(), ViewportDrawingEye(), _rig_movers_repeat_now};
	if (!(now == kept_for)) {
		kept_for = now;
		frame_now++;
		if (frame_now % 512 == 0 || kept.size() > 4096) kept.clear();
	}
	const uint64_t key = static_cast<uint64_t>(v->index.base()) << 9 | static_cast<uint64_t>(static_cast<uint8_t>(to_underlying(zoom))) << 1 | (pose != nullptr ? 1 : 0);
	if (auto it = kept.find(key); it != kept.end() && it->second.frame == frame_now) {
		place = it->second.place;
		return it->second.obj;
	}
	const ThreeDVehicleObject *obj = PlaceVehicleObjectNow(v, zoom, pose, place, on_card);
	if (place.on_card && place.pic == nullptr) {
		/* (Looked up again: placing it may place others -- a train's last car asks what is seen after it -- and the list grows.) */
		FramePlace &k = kept[key];
		k.frame = frame_now;
		k.obj = obj;
		k.place = place;
	}
	return obj;
}

/**
 * Whether an object shows nothing in this state: of the colleague's packages, whose own file is its length alone (two
 * invisible triangles, PROSBA-NAKLADAKY-TATRA-3D.md point 4), a state of no part -- the trailer of a lorry that pulls
 * none ("without the trailer's subtype the article is empty, a set of no state, nothing is drawn"). The card draws
 * those two triangles all the same (CardVehicle()). Its shape not made yet: not known, as if it showed something.
 */
static bool ShowsNothing(const ThreeDVehicleObject *obj, int state)
{
	if (obj->states.empty()) return false;
	const ThreeDParts parts = obj->PartsOf(state);
	const ThreeDVehicleShape *shape = obj->TryGetShape(0, parts);
	if (shape == nullptr) return false;
	size_t seen = 0;
	for (size_t t = 0; t * 3 + 2 < shape->tri.size(); t++) {
		if (ThreeDVehicleShape::Shown(t < shape->tri_part.size() ? shape->tri_part[t] : 0, parts) && ++seen > 2) return false;
	}
	return true;
}

/** Whether the object a piece of a vehicle is a piece of draws nothing now (not a pixel of its picture, RasterObject()). */
static bool ObjectDrawsNothing(const ThreeDVehicleObject *obj, const Vehicle *v, int piece, ZoomLevel zoom)
{
	const Vehicle *anchor = PieceAway(v, obj->anchor - piece);
	if (anchor == nullptr) return false;
	/* Placed as the frame places it (PlaceVehicleObject(), kept for the frame): whether its state shows nothing found
	 * with it, not its state found again by its set's callbacks for each piece of each lit vehicle by night (the
	 * player's diary of 18. 11.: the gathering of the moving layer twice as long by night as by day). */
	VehicleObjectPlace place;
	PlaceVehicleObject(anchor, zoom, nullptr, place, ViewportVehiclesOnCard());
	if (ShowsNothing(obj, place.state)) return true;
	return place.on_card ? place.card == nullptr : place.pic == nullptr;
}

/** Whether all that follows a piece of a vehicle is drawn as objects that draw nothing now (ObjectDrawsNothing()). */
static bool NothingSeenAfter(const Vehicle *last, ZoomLevel zoom)
{
	for (const Vehicle *u = last->Next(); u != nullptr;) {
		int piece = 0;
		const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(u, &piece);
		if (obj == nullptr || !ObjectDrawsNothing(obj, u, piece, zoom)) return false;
		u = PieceAway(u, static_cast<int>(obj->pieces.size()) - piece);
	}
	return true;
}

/** Rig (test3d dosah): of the vehicles the card drew, how many reached past what the game draws again as they move. */
static uint64_t _card_reach_drawn = 0, _card_reach_over = 0;
static int _card_reach_most = 0;
static std::string _card_reach_worst;

/** Where the card last drew each vehicle it drew from that piece, from the piece's point on the screen (CardReachOf()). */
static std::map<VehicleID, Rect> _card_reach;
static std::mutex _card_reach_lock;

/**
 * Where the card last drew a vehicle from this piece (NoteCardReach()), virtual coordinates from the screen's point of
 * its position: the box a move of it draws again holds it (Vehicle::UpdateBoundingBoxCoordinates()), whatever the
 * sprite of the GRF is -- else what the card drew past it is left on the map as the vehicle drives on.
 * @return whether it drew it
 */
/** Where the card drew the vehicles forgotten with the pictures (a game loaded, the objects read again). */
static void ForgetCardReach()
{
	std::lock_guard<std::mutex> lock(_card_reach_lock);
	_card_reach.clear();
}

bool CardReachOf(VehicleID id, Rect &reach)
{
	std::lock_guard<std::mutex> lock(_card_reach_lock);
	auto it = _card_reach.find(id);
	if (it == _card_reach.end()) return false;
	reach = it->second;
	return true;
}

/**
 * Where a vehicle is laid on the turned map from this piece (its point, its picture's corner and size, pixels of the
 * zoom), kept for the box a move of it draws again (CardReachOf()): drawn by the card, or its likeness from its sprites
 * (AddThreeDVehicleToViewport() of three_d_vehicle.cpp).
 */
void NoteVehicleReach(const Vehicle *v, int left, int top, int width, int height, int ax, int ay, int az, ZoomLevel zoom);

/**
 * Where the card draws a vehicle (AddTurnedLikeness(): its point and its picture's corner and size), kept for the box a
 * move of it draws again (CardReachOf()). For the rig and the diary, against the boxes of all its pieces as they were
 * (Vehicle::coord) -- what a move of it marked to be drawn again: past them, the card's picture of it was left behind as
 * it drove on (the player, 1. and 2. 11.: "a line behind the cars", Tatra lorries, V3S, 1203).
 */
void NoteVehicleReach(const Vehicle *v, int left, int top, int width, int height, int ax, int ay, int az, ZoomLevel zoom)
{
	if (width <= 0 || height <= 0) return;
	const Point pt = RemapCoords(ax, ay, az);
	const int scale = ScaleByZoom(1, zoom);
	/* Kept from the piece's own point: its next move draws again where this was drawn (CardReachOf()). */
	const Point own = RemapCoords(v->x_pos, v->y_pos, v->z_pos);
	const int l = pt.x + left * scale, t = pt.y + top * scale;
	std::lock_guard<std::mutex> lock(_card_reach_lock);
	_card_reach[v->index] = Rect{l - own.x, t - own.y, l + width * scale - own.x, t + height * scale - own.y};
}

static void NoteCardReach(const Vehicle *v, const ThreeDGpuStandingVehicle *card, int ax, int ay, int az, ZoomLevel zoom)
{
	if (card == nullptr || card->width <= 0) return;
	NoteVehicleReach(v, card->left, card->top, card->width, card->height, ax, ay, az, zoom);
	const Point pt = RemapCoords(ax, ay, az);
	const int scale = ScaleByZoom(1, zoom);
	const int left = pt.x + card->left * scale, top = pt.y + card->top * scale;
	const int right = left + card->width * scale, bottom = top + card->height * scale;
	int cl = INT32_MAX, ct = INT32_MAX, cr = INT32_MIN, cb = INT32_MIN;
	for (const Vehicle *u = v->First(); u != nullptr; u = u->Next()) {
		if (u->coord.left == INVALID_COORD) continue;
		cl = std::min(cl, u->coord.left);
		ct = std::min(ct, u->coord.top);
		cr = std::max(cr, u->coord.right);
		cb = std::max(cb, u->coord.bottom);
	}
	if (cl > cr) return;
	_card_reach_drawn++;
	const int over = std::max({0, cl - left, right - cr, ct - top, bottom - cb}) / scale;
	if (over == 0) return;
	_card_reach_over++;
	if (over > _card_reach_most) {
		_card_reach_most = over;
		_card_reach_worst = fmt::format("vozidlo {} smer {}: nakresleno {},{}..{},{}, maze se {},{}..{},{} (o {} px)", v->First()->unitnumber, to_underlying(v->direction),
				left, top, right, bottom, cl, ct, cr, cb, over);
	}
}

/** Rig (test3d dosah): what NoteCardReach() counted, started over. */
std::string TakeCardReachForRig()
{
	std::string s = fmt::format("auta kartou {}, pres obdelnik {}, nejvic o {} px{}{}", _card_reach_drawn, _card_reach_over, _card_reach_most,
			_card_reach_worst.empty() ? "" : "; ", _card_reach_worst);
	_card_reach_drawn = _card_reach_over = 0;
	_card_reach_most = 0;
	_card_reach_worst.clear();
	return s;
}

/**
 * Put a vehicle drawn as an object on the turned map (AddThreeDVehicleToViewport()), or facing north at night when
 * its model has its lights (DoDrawVehicle()): the object at the angle of the view (PlaceVehicleObject()).
 * @param pose where and at what angle to draw it instead (a round curve, round_track.h), or nullptr
 * @return whether the vehicle is drawn as an object (a piece drawn with its anchor piece counts)
 */
/**
 * The figures on a boat's deck that are there now (ForThreeDBoatFigures(): the colleague's sailing yacht, the girls at
 * its bow and its stern while it loads with studentky aboard) on the map, where the boat lies, twice as big as the
 * girls at the stops (the colleague's rule 12: twice outside a cab).
 */
static void AddThreeDBoatFiguresToViewport(const Vehicle *v, const ThreeDVehicleObject &obj, ZoomLevel zoom)
{
	ThreeDEyeVehicle ev;
	if (!GetThreeDEyeVehicle(v, ev) || ev.obj == nullptr) return;
	const double a = ev.facing * M_PI / 180.0, fx = std::cos(a), fy = std::sin(a);
	ForThreeDBoatFigures(v, obj, false, [&](const ThreeDBoatFigure &b) {
		const double mx = b.at[0] * ev.scale * ev.along * OBJECT_UNITS_PER_METRE, my = b.at[1] * ev.scale * OBJECT_UNITS_PER_METRE;
		const int x = static_cast<int>(std::lround(ev.x + mx * fx - my * fy)), y = static_cast<int>(std::lround(ev.y + mx * fy + my * fx));
		const int z = v->z_pos + static_cast<int>(std::lround(b.at[2] * ev.scale * OBJECT_HEIGHT_PER_METRE));
		AddThreeDFigureToViewport(b.figure, (b.girl ? 2.0f : 1.0f) * b.scale * ev.scale, x, y, z, ev.facing + b.facing, zoom);
	});
}

bool AddThreeDVehicleObjectToViewport(const Vehicle *v, ZoomLevel zoom, const RoundTrackPose *pose)
{
	/* What stands on the turned view's block laid by the card: the vehicle drawn by it, no picture (CardVehicle()). */
	const bool on_card = ViewportVehiclesOnCard();
	/* The moving layer's gathering by its steps for the diary (GatherSplit): every eighth piece of it timed. */
	struct TimedPiece {
		TimedPiece()
		{
			_gather_timed = _card_vehicles_as_kept && (++_gather_split.pieces & 7) == 0;
			if (_gather_timed) _gather_split.timed++;
		}
		~TimedPiece() { _gather_timed = false; }
	} timed_piece;
	GatherStep whole_step(0);
	int piece = 0;
	const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(v, &piece);
	if (obj == nullptr) return false;
	/* An object coupled to nothing (most: a car, a bus, a wagon): no article is drawn over another of it, and a piece of
	 * it that is not its anchor has nothing of its own -- every piece in sight went through all of it below each frame,
	 * only to find so (the rig's samples of the gathering of the moving layer). */
	const bool coupled = obj->has_couple_front || obj->has_couple_back;
	if (!coupled && piece != obj->anchor && (v->type != VehicleType::Ship || obj->boat_figures.empty())) return true;
	VehicleObjectPlace place;
	if (PlaceVehicleObject(v, zoom, pose, place, on_card) == nullptr) return false;
	/* Articles drawn over the ones they are coupled behind (DrawnOverBefore()): one entry with them, the first article's
	 * picture first, sorted by the box of all their pieces; once in the block, from whichever piece of them comes. */
	if (pose == nullptr && coupled) {
		/* Each article as its anchor piece takes it, the object it is drawn as (PlaceVehicleObject()). */
		const Vehicle *head = PieceAway(v, obj->anchor - piece);
		const ThreeDVehicleObject *head_obj = ThreeDVehicleObjectOf(head);
		for (int depth = 0; head_obj != nullptr && depth < 4; depth++) {
			const ThreeDVehicleObject *before = nullptr;
			const Vehicle *before_anchor = nullptr;
			if (!DrawnOverBefore(head_obj, head, before, before_anchor)) break;
			head = before_anchor;
			head_obj = ThreeDVehicleObjectOf(head);
		}
		/* The articles from it on, each drawn over the one before (five at most). */
		std::array<std::pair<const ThreeDVehicleObject *, const Vehicle *>, 5> group_of;
		size_t group_count = 0;
		if (head_obj != nullptr) group_of[group_count++] = {head_obj, head};
		while (group_count > 0 && group_count < group_of.size()) {
			const auto [a_obj, a] = group_of[group_count - 1];
			const Vehicle *last = PieceAway(a, static_cast<int>(a_obj->pieces.size()) - 1 - a_obj->anchor);
			const Vehicle *next_first = last != nullptr ? last->Next() : nullptr;
			if (next_first == nullptr) break;
			int next_piece = 0;
			const ThreeDVehicleObject *first_obj = ThreeDVehicleObjectOf(next_first, &next_piece);
			const Vehicle *next = first_obj != nullptr ? PieceAway(next_first, first_obj->anchor - next_piece) : nullptr;
			const ThreeDVehicleObject *next_obj = ThreeDVehicleObjectOf(next);
			const ThreeDVehicleObject *before = nullptr;
			const Vehicle *before_anchor = nullptr;
			if (next_obj == nullptr || !DrawnOverBefore(next_obj, next, before, before_anchor) || before_anchor != a) break;
			group_of[group_count++] = {next_obj, next};
		}
		const std::span<const std::pair<const ThreeDVehicleObject *, const Vehicle *>> group(group_of.data(), group_count);
		if (group.size() > 1) {
			extern bool VehicleDrawnFirstInBlock(VehicleID id);
			if (!VehicleDrawnFirstInBlock(head->index)) return true;
			static std::vector<TurnedVehiclePart> parts; // kept from one vehicle to the next (the main thread's): no memory taken for each
			parts.clear();
			int xmin = INT32_MAX, ymin = INT32_MAX, zmin = INT32_MAX, xmax = INT32_MIN, ymax = INT32_MIN, zmax = INT32_MIN;
			for (const auto &[a_obj, a] : group) {
				VehicleObjectPlace at;
				PlaceVehicleObject(a, zoom, nullptr, at, on_card);
				if (at.on_card ? at.card == nullptr : at.pic == nullptr) continue;
				parts.push_back({at.pic, at.ax, at.ay, at.az, at.card});
				if (at.card != nullptr) {
					GatherStep step(4);
					NoteCardReach(a, at.card.get(), at.ax, at.ay, at.az, zoom);
				}
				xmin = std::min(xmin, at.xmin); ymin = std::min(ymin, at.ymin); zmin = std::min(zmin, at.zmin);
				xmax = std::max(xmax, at.xmax); ymax = std::max(ymax, at.ymax); zmax = std::max(zmax, at.zmax);
			}
			GatherStep step(4);
			if (!parts.empty()) AddTurnedVehiclePictures(parts, xmin, ymin, zmin, xmax, ymax, zmax);
			parts.clear(); // (what the card draws of them held no longer than this)
			return true;
		}
	}
	if (place.on_card) {
		GatherStep step(4);
		NoteCardReach(v, place.card.get(), place.ax, place.ay, place.az, zoom);
		AddTurnedVehicleOnCard(place.card, place.ax, place.ay, place.az, place.xmin, place.ymin, place.zmin, place.xmax, place.ymax, place.zmax);
	} else if (place.pic != nullptr) {
		AddTurnedVehiclePicture(place.pic, place.ax, place.ay, place.az, place.xmin, place.ymin, place.zmin, place.xmax, place.ymax, place.zmax);
	}
	if (v->type == VehicleType::Ship && !obj->boat_figures.empty()) AddThreeDBoatFiguresToViewport(v, *obj, zoom);
	return true;
}

/**
 * Have what a vehicle just bought is drawn with on the map made in the background while it stands in its depot: the
 * shape of its object with the parts of its state on the map, its textures painted in its colour, its picture facing
 * out of the depot at the zoom of each view (the main one, its own window's) -- a sprite at 0 degrees, a picture
 * turned. It went out of its depot drawn as nothing a while, all of it made only as it was first drawn (the player,
 * 18. 10.: "load the cars after they are bought, not when they leave the depot"); what the preview of the purchase
 * window read of the object is kept and drawn from, not read again.
 * @param front the first piece of the vehicle
 */
void PrepareThreeDVehicleObjectOnMap(const Vehicle *front)
{
	if (!ThreeDEnabled() || front == nullptr) return;
	std::set<ZoomLevel> zooms;
	for (const Window *w : Window::Iterate()) {
		if (w->viewport != nullptr) zooms.insert(w->viewport->zoom);
	}
	for (const Vehicle *u = front; u != nullptr; u = u->Next()) {
		int piece = 0;
		const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(u, &piece);
		if (obj == nullptr || piece != obj->anchor) continue;
		obj->TryGetShape(0, obj->PartsOf(StateStep(obj, u->engine_type, u, EngineImageType::OnMap)));
		for (ZoomLevel zoom : zooms) {
			if (IsViewDrawnTurned()) {
				VehicleObjectPlace place;
				PlaceVehicleObject(u, zoom, nullptr, place);
				continue;
			}
			VehicleSpriteSeq seq;
			if (u->direction == Direction::Invalid || !GetThreeDVehicleObjectSprite(u->engine_type, u, u->direction, EngineImageType::OnMap, &seq)) continue;
			for (uint k = 0; k < seq.count; k++) PrepareThreeDObjectSprite(seq.seq[k].sprite);
		}
	}
}

/**
 * Whether a vehicle is drawn facing north from its object at night, not from its sprites: its model has its lights
 * (their glass lit, kept bright by the night, as only the pictures of the turned view keep them).
 */
bool ThreeDVehicleObjectLitAtNight(const Vehicle *v)
{
	if (!VehicleLightsOn(v)) return false;
	const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(v);
	if (obj == nullptr) return false;
	const ThreeDVehicleShape *shape = obj->GetShape();
	return shape != nullptr && shape->HasLights();
}

/**
 * The lights of a vehicle drawn as an object whose model has them, where its picture is drawn (the colleague's
 * hra/3d/PROSBA-SVETLA-VOZIDEL-UZLY.md: "the lights marked in the model as the windows of the houses").
 * @param pose its round curve, or nullptr
 * @param[out] lights the lights that are on, pixels of the zoom from the world point hung from
 * @param[out] ax,ay,az that point
 * @return whether its lights are its model's (none, for a piece drawn with its anchor piece); false: drawn about its box as always
 */
bool GetThreeDVehicleObjectLights(const Vehicle *v, ZoomLevel zoom, const RoundTrackPose *pose, std::vector<ThreeDPictureLight> &lights, int &ax, int &ay, int &az)
{
	lights.clear();
	int piece = 0;
	const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(v, &piece);
	if (obj == nullptr) return false;
	const ThreeDVehicleShape *shape = obj->TryGetShape();
	/* A piece not the anchor of a model with its lights: its lights are its anchor's, told from where the anchor is
	 * placed -- none of its own (its place is empty, PlaceVehicleObjectNow()); nothing more to find of it. */
	if (piece != obj->anchor && shape != nullptr && shape->HasLights()) return true;
	/* An object that draws nothing now has no lights either (not those about its box: a lorry's trailer it has not). */
	if (ObjectDrawsNothing(obj, v, piece, zoom)) return true;
	/* Not read yet (read in the background, not waited for): no lights of it now, not those about its box either. */
	if (shape == nullptr && !obj->ShapeTried()) return true;
	if (shape == nullptr || !shape->HasLights()) return false;
	VehicleObjectPlace place;
	PlaceVehicleObject(v, zoom, pose, place, ViewportVehiclesOnCard());
	if (place.on_card) {
		if (place.card_lights != nullptr) lights = *place.card_lights;
	} else if (place.pic != nullptr) {
		lights = place.pic->lights;
	} else {
		return true;
	}
	ax = place.ax;
	ay = place.ay;
	az = place.az;
	return true;
}


/**
 * The way a vehicle drawn from its object faces in the view from the eyes, finer than its eight directions (the player,
 * 16. 10.: "the car has the 45 degrees of the sprites although it is an object, it drives oddly"): an object over
 * several pieces from its last piece to its first, as a body on its bogies; one of a single piece as its way goes,
 * from where it was a few units back, turning to it smoothly. Never more than 60 degrees off its direction (a turn
 * in a depot, a vehicle that jumped): then its direction.
 * @param by_direction its direction's angle, radians (turned round when its object faces backwards)
 * @param squeezed whether it is foreshortened along itself (SqueezedType())
 */
static double EyeFacing(const Vehicle *v, const Vehicle *front, const Vehicle *last, double by_direction, bool squeezed, double &rolled, double &curvature)
{
	auto off = [&](double a) { return std::abs(std::remainder(a - by_direction, 2 * M_PI)); };
	auto ahead = [&](double a) { return off(a) > M_PI / 2 ? a + M_PI : a; };
	const uint64_t now = TimerGameTick::counter;
	EyeTrail &e = TrailOf(v, by_direction, squeezed);
	const std::pair<int, int> here{v->x_pos, v->y_pos};
	rolled = e.rolled;
	if (front != last) {
		/* Over several pieces: from its last to its first, as a body on its bogies. */
		const double dx = front->x_pos - last->x_pos, dy = front->y_pos - last->y_pos;
		curvature = 0;
		if (dx * dx + dy * dy < 4.0) return by_direction;
		const double a = ahead(std::atan2(dy, dx));
		return off(a) <= M_PI / 3 ? a : by_direction;
	}
	/* The heading from the newest place far enough back; how much the way turns, from how far the heading moved. */
	bool found = false;
	for (int i = e.count - 2; i >= 0; i--) {
		const double dx = here.first - e.at[i].first, dy = here.second - e.at[i].second;
		if (dx * dx + dy * dy < EYE_TRAIL_UNITS * EYE_TRAIL_UNITS) continue;
		const double a = ahead(std::atan2(dy, dx));
		const double was = e.target;
		e.target = off(a) <= M_PI / 3 ? a : by_direction;
		if (e.since_turn > 0.5) {
			const double bend = std::remainder(e.target - was, 2 * M_PI) / e.since_turn;
			e.curvature += (std::clamp(bend, -0.3, 0.3) - e.curvature) * 0.5;
			e.since_turn = 0;
		}
		found = true;
		break;
	}
	if (!found) e.curvature *= 0.5;
	curvature = e.curvature;
	if (!found && off(e.target) > M_PI / 3) e.target = by_direction;
	if (off(e.facing) > M_PI / 3) {
		e.facing = e.target;
	} else if (now != e.tick) {
		const double k = std::min(1.0, (now - e.tick) * EYE_TURN_A_TICK);
		e.facing = std::remainder(e.facing + std::remainder(e.target - e.facing, 2 * M_PI) * k, 2 * M_PI);
	}
	e.tick = now;
	return e.facing;
}

/**
 * The way a vehicle of sprites only faces in the view from the eyes (its likeness, GetThreeDEyeLikeness()): as its way
 * turns, smoothly, as a vehicle drawn from its object (EyeFacing()) -- not by its eight directions (the player, test3:
 * "the cars I look at from the first person drive the bend in the angles of the sprites, they can go round it rounder").
 * Each piece by its own way.
 * @param by_direction its direction's angle, radians
 * @return its heading, radians
 */
double ThreeDEyeLikenessFacing(const Vehicle *v, double by_direction)
{
	double rolled = 0, curvature = 0;
	return EyeFacing(v, v, v, by_direction, false, rolled, curvature);
}

/**
 * A vehicle drawn from its object in the view from the eyes: the object itself in its place, at its scale, facing
 * the way it goes (EyeFacing()), foreshortened along as the game spaces its vehicles (as the map draws it), its state
 * and its lights -- not its sprites of eight directions, which are only for what is drawn from them.
 * @param[out] out where and how; out.obj nullptr for a piece drawn with its anchor piece (nothing of its own)
 * @return whether the vehicle is drawn from its object
 */
/**
 * Where an object hung from its anchor piece is in the view from the eyes, and the way it faces (EyeFacing()): as on
 * the map (ObjectOriginOnMap()), its front coupling on the back one of the article before it, each at its own
 * heading, foreshortened along as it is drawn.
 * @param[out] x,y its origin, world units
 * @param[out] facing its heading, radians
 * @param depth how many articles before it are placed so (a few at most)
 */
static void EyeOrigin(const ThreeDVehicleObject *obj, const Vehicle *anchor, double &x, double &y, double &facing, double &rolled, double &curvature, int depth)
{
	const bool reversed = PieceReversed(anchor);
	const Vehicle *front, *last;
	ObjectEnds(obj, anchor, front, last);
	facing = EyeFacing(anchor, reversed ? last : front, reversed ? front : last, DirectionAngle(PieceDirection(anchor)), SqueezedType(obj->type), rolled, curvature);
	double ax = anchor->x_pos, ay = anchor->y_pos;
	/* Driven freely from its cab (cab_drive.h): where it is exactly and the way the player steers it, not its whole
	 * units and the way they step -- across the tiles they go by the eight directions in stairs, and the view from
	 * its cab swung its tail and its nose from side to side (the player 23. 11.: "když řídím vrtulník, mrská ocasem
	 * ... tatru, vrtí čumákem ... jedu rovně, ale napříč dlaždicí, tak od strany ke straně je to schodovitý"). The
	 * exact place of a piece only while it is the one of its whole units (the game may have moved it since); an
	 * object over several pieces (the fire Tatra) faces from the exact place of its last piece to its first's, one of
	 * a single piece the way it is steered. */
	auto exact = [](const Vehicle *u) { return u->cab_px / CAB_SUBUNIT == u->x_pos && u->cab_py / CAB_SUBUNIT == u->y_pos; };
	if (anchor->First()->cab_free && exact(anchor)) {
		ax = static_cast<double>(anchor->cab_px) / CAB_SUBUNIT;
		ay = static_cast<double>(anchor->cab_py) / CAB_SUBUNIT;
		const double dx = static_cast<double>(front->cab_px - last->cab_px) / CAB_SUBUNIT, dy = static_cast<double>(front->cab_py - last->cab_py) / CAB_SUBUNIT;
		if (front == last || !exact(front) || !exact(last) || dx * dx + dy * dy < 4.0) {
			facing = std::remainder(anchor->cab_yaw * 2 * M_PI / CAB_YAW_TURN + (reversed ? M_PI : 0.0), 2 * M_PI);
		} else {
			facing = std::atan2(reversed ? -dy : dy, reversed ? -dx : dx);
		}
	}
	/* Hung from the middle of its pieces, as on the map: from the anchor piece that many steps along. */
	const double along = MiddleOnMap(obj, anchor) * ChainStep(facing);
	x = ax + along * std::cos(facing);
	y = ay + along * std::sin(facing);
	const ThreeDVehicleObject *before = nullptr;
	const Vehicle *before_anchor = nullptr;
	if (depth >= 4 || !CoupledBehind(obj, anchor, before, before_anchor)) return;
	double bx, by, bf, br, bc;
	EyeOrigin(before, before_anchor, bx, by, bf, br, bc, depth + 1);
	const bool squeezed = SqueezedType(obj->type);
	const double back = before->couple_back[0] * ObjectScale(before) * UNITS_PER_METRE * (squeezed ? SqueezeAt(bf) : 1.0f);
	const double ahead = obj->couple_front[0] * ObjectScale(obj) * UNITS_PER_METRE * (squeezed ? SqueezeAt(facing) : 1.0f);
	x = bx + back * std::cos(bf) - ahead * std::cos(facing);
	y = by + back * std::sin(bf) - ahead * std::sin(facing);
}

bool GetThreeDEyeVehicle(const Vehicle *v, ThreeDEyeVehicle &out, bool no_wait)
{
	out = {};
	int piece = 0;
	const ThreeDVehicleObject *obj = ThreeDVehicleObjectOf(v, &piece);
	if (obj == nullptr) return false;
	if (no_wait && !_three_d_load_at_once) {
		/* The picture from the eyes waits for no shape (the player's #363, snimky.log from the eyes: "tvar 44x 2712 ms"
		 * read by the main thread, a hitch of 60 ms each): read in the background, nothing of the vehicle till then --
		 * not its sprites either, they are the stand-in the player does not want to see. */
		if (obj->TryGetShape() == nullptr) return obj->ShapeTried() ? false : true;
	} else if (obj->GetShape() == nullptr) {
		return false;
	}
	if (piece != obj->anchor) return true;
	const bool reversed = PieceReversed(v);
	const Vehicle *front, *last;
	ObjectEnds(obj, v, front, last);
	double x, y, facing, rolled = 0, curvature = 0;
	EyeOrigin(obj, v, x, y, facing, rolled, curvature);
	/* A train's piece on a round curve from the eyes as on the turned map (round_track.h, PlaceVehicleObject()): on the
	 * arc, along it. */
	if (RoundTrackPose pose; GetRoundTrackPose(v, pose)) {
		x = pose.x;
		y = pose.y;
		facing = (pose.azimuth + 135.0 + (reversed ? 180.0 : 0.0)) * M_PI / 180.0;
		facing = std::remainder(facing, 2 * M_PI);
	}
	out.rolled = reversed ? -rolled : rolled;
	out.curvature = curvature;

	out.obj = obj;
	out.scale = ObjectScale(obj);
	out.along = SqueezedType(obj->type) ? SqueezeAt(facing) : 1.0f;
	out.x = x;
	out.y = y;
	out.z = ThreeDVehicleEyeZ(v, x, y);
	out.facing = static_cast<float>(facing * 180.0 / M_PI);
	/* Up the slope as the eyes see it: a level 5 m (EYE_LEVEL_STRETCH), 19 degrees, not the map's 11. */
	out.pitch = VehicleSlopePitch(obj, v, x, y, facing, EYE_LEVEL_STRETCH);
	out.state = StateStep(obj, v->engine_type, v, EngineImageType::OnMap);
	out.walk = WalkCode(obj, out.state, WalkedOf(v, obj), out.scale, v);
	out.lights = VehicleObjectLightsOn(obj, front, last, reversed, ZoomLevel::Normal);
	/* A car of BeamNG into its diary (beamng.log) the first time it is seen from the eyes: which object, how big. */
	if (obj->file.starts_with("beamng:")) {
		static std::mutex seen_mutex;
		static std::set<const ThreeDVehicleObject *> seen;
		std::lock_guard lock(seen_mutex);
		if (seen.insert(obj).second) {
			BeamngDiary(fmt::format("z oci: vozidlo '{}' objekt '{}' ({}) meritko {:.3f} zkraceni {:.3f} delka hry {}", GetString(STR_ENGINE_NAME, v->engine_type),
					obj->name, obj->file, out.scale, out.along, CachedLength(v)));
		}
	}
	return true;
}

/**
 * The triangles of a vehicle object's shape by squares of its plan (ThreeDVehicleDeckZ(), ThreeDVehicleCeilingZ(),
 * ThreeDVehicleBlocks()): the yacht's rooms are 35 000 triangles, and each step of the walker on board asks a dozen
 * times -- each only those over its square. Made the first time a shape is asked, again when it is another.
 */
struct ShapePlan {
	size_t tris = 0;     ///< the triangles of the shape it was made for (made again when they change)
	double x0 = 0, y0 = 0;
	int nx = 0, ny = 0;
	std::vector<std::vector<uint32_t>> cells; ///< each square's triangles, their first corner's place in the shape's list
};
static constexpr double SHAPE_PLAN_CELL_M = 0.5;

static const ShapePlan &PlanOf(const ThreeDVehicleShape &shape)
{
	static std::map<const ThreeDVehicleShape *, ShapePlan> plans;
	ShapePlan &p = plans[&shape];
	if (p.tris == shape.tri.size() && !p.cells.empty()) return p;
	p = {};
	p.tris = shape.tri.size();
	double x1 = -1e9, y1 = -1e9;
	p.x0 = 1e9;
	p.y0 = 1e9;
	for (size_t i = 0; i + 2 < shape.pos.size(); i += 3) {
		p.x0 = std::min<double>(p.x0, shape.pos[i]);
		p.y0 = std::min<double>(p.y0, shape.pos[i + 1]);
		x1 = std::max<double>(x1, shape.pos[i]);
		y1 = std::max<double>(y1, shape.pos[i + 1]);
	}
	if (x1 < p.x0) return p;
	p.nx = static_cast<int>((x1 - p.x0) / SHAPE_PLAN_CELL_M) + 1;
	p.ny = static_cast<int>((y1 - p.y0) / SHAPE_PLAN_CELL_M) + 1;
	p.cells.resize(static_cast<size_t>(p.nx) * p.ny);
	for (size_t t = 0; t + 2 < shape.tri.size(); t += 3) {
		double lx = 1e9, ly = 1e9, hx = -1e9, hy = -1e9;
		for (size_t k = 0; k < 3; k++) {
			const float *c = &shape.pos[shape.tri[t + k] * 3];
			lx = std::min<double>(lx, c[0]);
			ly = std::min<double>(ly, c[1]);
			hx = std::max<double>(hx, c[0]);
			hy = std::max<double>(hy, c[1]);
		}
		const int cx0 = static_cast<int>((lx - p.x0) / SHAPE_PLAN_CELL_M), cx1 = static_cast<int>((hx - p.x0) / SHAPE_PLAN_CELL_M);
		const int cy0 = static_cast<int>((ly - p.y0) / SHAPE_PLAN_CELL_M), cy1 = static_cast<int>((hy - p.y0) / SHAPE_PLAN_CELL_M);
		for (int cy = cy0; cy <= cy1; cy++) {
			for (int cx = cx0; cx <= cx1; cx++) p.cells[static_cast<size_t>(cy) * p.nx + cx].push_back(static_cast<uint32_t>(t));
		}
	}
	return p;
}

/** The triangles of a shape whose plan may reach over a rectangle of its plan (PlanOf()), each square's in turn: f(first corner's place), true stops. */
static bool ForTrianglesOver(const ThreeDVehicleShape &shape, double ax, double ay, double bx, double by, const std::function<bool(size_t)> &f)
{
	const ShapePlan &p = PlanOf(shape);
	if (p.cells.empty()) return false;
	const int cx0 = std::max(0, static_cast<int>(std::floor((std::min(ax, bx) - p.x0) / SHAPE_PLAN_CELL_M)));
	const int cx1 = std::min(p.nx - 1, static_cast<int>(std::floor((std::max(ax, bx) - p.x0) / SHAPE_PLAN_CELL_M)));
	const int cy0 = std::max(0, static_cast<int>(std::floor((std::min(ay, by) - p.y0) / SHAPE_PLAN_CELL_M)));
	const int cy1 = std::min(p.ny - 1, static_cast<int>(std::floor((std::max(ay, by) - p.y0) / SHAPE_PLAN_CELL_M)));
	for (int cy = cy0; cy <= cy1; cy++) {
		for (int cx = cx0; cx <= cx1; cx++) {
			for (uint32_t t : p.cells[static_cast<size_t>(cy) * p.nx + cx]) {
				if (f(t)) return true;
			}
		}
	}
	return false;
}

/**
 * The decks of a vehicle object (the colleague's boats, the walker on board: first_person_gui.cpp): the highest of its
 * level faces over a point of its frame and not higher than so much -- its deck, the floor of its wheelhouse, a step.
 * Faces of either side count, the files have them either way.
 * @param x,y the point, metres in its frame (+x its front)
 * @param up_to metres: nothing higher counts (a roof over the walker's head)
 * @return the height of the deck there, metres in its frame; none when there is nothing under the point
 */
/** The height of a level face of a shape over a point of its plan, none when it is not level (a wall) or not over the point. */
static std::optional<double> LevelFaceZ(const ThreeDVehicleShape &shape, size_t t, double x, double y)
{
	const float *a = &shape.pos[shape.tri[t] * 3], *b = &shape.pos[shape.tri[t + 1] * 3], *c = &shape.pos[shape.tri[t + 2] * 3];
	const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2], vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
	const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
	const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
	if (len <= 0 || std::abs(nz) < THREE_D_DECK_LEVEL * len) return std::nullopt;
	const double px = x - a[0], py = y - a[1];
	const double s = (px * vy - py * vx) / nz, r = (ux * py - uy * px) / nz;
	if (s < 0 || r < 0 || s + r > 1) return std::nullopt;
	return a[2] + s * uz + r * vz;
}

std::optional<double> ThreeDVehicleDeckZ(const ThreeDVehicleObject &obj, double x, double y, double up_to)
{
	const ThreeDVehicleShape *shape = obj.GetShape();
	if (shape == nullptr) return std::nullopt;
	std::optional<double> best;
	ForTrianglesOver(*shape, x, y, x, y, [&](size_t t) {
		const std::optional<double> z = LevelFaceZ(*shape, t, x, y);
		if (z.has_value() && *z <= up_to && (!best.has_value() || *z > *best)) best = z;
		return false;
	});
	return best;
}

/**
 * The ceilings of a vehicle object (the walker in a boat's rooms, first_person_gui.cpp): the lowest of its level faces
 * over a point higher than so much -- the roof of its cabin, the floor of its cockpit over the space under it, a table.
 * @param x,y the point, metres in its frame (+x its front)
 * @param above metres: nothing lower counts (the floor the walker stands on)
 * @return the height of the ceiling there, metres in its frame; none when the sky is over the point
 */
std::optional<double> ThreeDVehicleCeilingZ(const ThreeDVehicleObject &obj, double x, double y, double above)
{
	const ThreeDVehicleShape *shape = obj.GetShape();
	if (shape == nullptr) return std::nullopt;
	std::optional<double> best;
	ForTrianglesOver(*shape, x, y, x, y, [&](size_t t) {
		const std::optional<double> z = LevelFaceZ(*shape, t, x, y);
		if (z.has_value() && *z > above && (!best.has_value() || *z < *best)) best = z;
		return false;
	});
	return best;
}

/** A boat's rooms (ThreeDVehicleObject::interior_figure, the colleague's sailing yacht): the figure of its whole hull with its cabins, its shape read; nullptr none. */
const ThreeDVehicleObject *ThreeDBoatRooms(const ThreeDVehicleObject &obj)
{
	if (obj.interior_figure.empty()) return nullptr;
	const ThreeDVehicleObject *rooms = GetThreeDFigure(obj.interior_figure, obj.package);
	return rooms != nullptr && rooms->GetShape() != nullptr ? rooms : nullptr;
}

/** A vehicle's cab from inside (ThreeDVehicleObject::cab_interior_figure, the Buran's cockpit): its figure, its shape read; nullptr none. */
const ThreeDVehicleObject *ThreeDCabInterior(const ThreeDVehicleObject &obj)
{
	if (obj.cab_interior_figure.empty()) return nullptr;
	const ThreeDVehicleObject *cockpit = GetThreeDFigure(obj.cab_interior_figure, obj.package);
	return cockpit != nullptr && cockpit->GetShape() != nullptr ? cockpit : nullptr;
}

/**
 * The figures on a boat and in its rooms that are there now (ThreeDVehicleObject::boat_figures): those of its deck while
 * it stands loading ("dvere_otevrene"), those of its saloon while it sails ("dvere_zavrene"), the girls only while it
 * carries studentky (the player, 7. 11.: "the yacht only when it carries studentky; the passengers are not seen").
 * @param inside those in its rooms too (the walker aboard, its rooms drawn)
 */
int _three_d_rig_boat = -1; ///< the rig ('testlod holky'): the boats with studentky sailing (0) or loading (1), -1 as they are

void ForThreeDBoatFigures(const Vehicle *v, const ThreeDVehicleObject &obj, bool inside, const std::function<void(const ThreeDBoatFigure &)> &f)
{
	if (obj.boat_figures.empty()) return;
	bool loading = v->current_order.IsType(OT_LOADING);
	bool studentky = false;
	for (const Vehicle *u = v->First(); u != nullptr && !studentky; u = u->Next()) {
		studentky = u->cargo_cap > 0 && IsValidCargoType(u->cargo_type) && CargoSpec::Get(u->cargo_type)->label == CT_STUDENTKY && u->cargo.StoredCount() > 0;
	}
	if (_three_d_rig_boat >= 0) {
		studentky = true;
		loading = _three_d_rig_boat == 1;
	}
	for (const ThreeDBoatFigure &b : obj.boat_figures) {
		if (b.inside && !inside) continue;
		if (b.girl && !studentky) continue;
		if (b.when == ThreeDBoatFigure::When::Loading && !loading) continue;
		if (b.when == ThreeDBoatFigure::When::Sailing && loading) continue;
		f(b);
	}
}

/**
 * Whether a vehicle object's steep faces stand across a way on it at a height (a wall of its wheelhouse, its railing,
 * its mast): the walker on board does not go through them (first_person_gui.cpp).
 * @param ax,ay,bx,by the way, metres in its frame
 * @param z the height it is tried at, metres in its frame
 * @param any_face any face of it across the way, a level or a slanting one too (a cabin's slanting window, its roof):
 *                 whether the way leads out through its hull (the walker's step over its side, MoveOnBoard())
 */
bool ThreeDVehicleBlocks(const ThreeDVehicleObject &obj, double ax, double ay, double bx, double by, double z, bool any_face)
{
	const ThreeDVehicleShape *shape = obj.GetShape();
	if (shape == nullptr) return false;
	const double dx = bx - ax, dy = by - ay;
	return ForTrianglesOver(*shape, ax, ay, bx, by, [&](size_t t) {
		const float *a = &shape->pos[shape->tri[t] * 3], *b = &shape->pos[shape->tri[t + 1] * 3], *c = &shape->pos[shape->tri[t + 2] * 3];
		const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2], vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
		const double nz = ux * vy - uy * vx;
		const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz;
		if (!any_face && std::abs(nz) >= THREE_D_DECK_LEVEL * std::sqrt(nx * nx + ny * ny + nz * nz)) return false;
		/* The way (a level segment) against the triangle (Möller and Trumbore). */
		const double hx = dy * vz, hy = -dx * vz, hz = dx * vy - dy * vx; // (dx, dy, 0) x v
		const double det = ux * hx + uy * hy + uz * hz;
		if (std::abs(det) < 1e-12) return false;
		const double sx = ax - a[0], sy = ay - a[1], sz = z - a[2];
		const double u = (sx * hx + sy * hy + sz * hz) / det;
		if (u < 0 || u > 1) return false;
		const double qx = sy * uz - sz * uy, qy = sz * ux - sx * uz, qz = sx * uy - sy * ux; // s x u
		const double v = (dx * qx + dy * qy) / det;
		if (v < 0 || u + v > 1) return false;
		const double along = (vx * qx + vy * qy + vz * qz) / det;
		return along >= 0 && along <= 1;
	});
}

/**
 * The lights of an object drawn in the view from the eyes, in the world (a vehicle of the game, GetThreeDEyeVehicle(),
 * or a car of the game's own driving about): where its lamps are, its object turned as it faces and as big as it is
 * drawn; the pool of its headlights on the way ahead.
 */
void GetThreeDEyeObjectLights(const ThreeDEyeVehicle &ev, std::vector<ThreeDWorldLight> &lights)
{
	lights.clear();
	const ThreeDVehicleShape *shape = ev.obj != nullptr ? ev.obj->GetShape() : nullptr;
	if (shape == nullptr || ev.lights == 0) return;
	/* The object's front and left in the world, as RasterObject() lights it; turned as its state has it. */
	const double wa = ev.facing * M_PI / 180.0;
	const double fx = std::cos(wa), fy = std::sin(wa), lx = -fy, ly = fx;
	const double ta = StateTurn(ev.obj, ev.state) * M_PI / 180.0, tc = std::cos(ta), ts = std::sin(ta);
	/* Its front in the world, turned as its state has it: where the headlights shine, the red lights the other way. */
	const double ahead_x = tc * fx + ts * lx, ahead_y = tc * fy + ts * ly;
	/* Raised up the hill as its model is drawn (CabDrawFigureModel(): turned by its state, sized, pitched, faced). */
	const double pa = ev.pitch * M_PI / 180.0, pc = std::cos(pa), ps = std::sin(pa);
	auto add = [&](float ox, float oy, float pz, ThreeDPictureLight::Kind kind, bool turned_round = false, float size = 1, float power = 1) {
		const double px = ox * tc - oy * ts, py = ox * ts + oy * tc;
		const double mx = px * ev.scale * ev.along, mz = pz * ev.scale;
		const double x = (pc * mx - ps * mz) * UNITS_PER_METRE, y = py * ev.scale * UNITS_PER_METRE, z = (ps * mx + pc * mz) * OBJECT_HEIGHT_PER_METRE;
		const double way = (kind == ThreeDPictureLight::Kind::Front ? 1.0 : kind == ThreeDPictureLight::Kind::Back ? -1.0 : 0.0) * (turned_round ? -1.0 : 1.0);
		lights.push_back({ev.x + x * fx + y * lx, ev.y + x * fy + y * ly, ev.z + z, kind, ahead_x * way, ahead_y * way, size, power});
	};
	/* The lamps of the parts its state shows only (the cab's on the cab shown). */
	const ThreeDParts parts = ev.obj->PartsOf(ev.state);
	auto shown = [&](const std::vector<uint8_t> &of, size_t i) { return ThreeDVehicleShape::Shown(i < of.size() ? of[i] : 0, parts); };
	if ((ev.lights & LIGHTS_FRONT) != 0 && !shape->front_lights.empty()) {
		float ahead = -std::numeric_limits<float>::infinity(), mid = 0;
		size_t n = 0;
		for (size_t i = 0; i < shape->front_lights.size() / 3; i++) n += shown(shape->front_part, i) ? 1 : 0;
		for (size_t i = 0; i < shape->front_lights.size() / 3; i++) {
			if (!shown(shape->front_part, i)) continue;
			add(shape->front_lights[i * 3], shape->front_lights[i * 3 + 1], shape->front_lights[i * 3 + 2], ThreeDPictureLight::Kind::Front);
			ahead = std::max(ahead, shape->front_lights[i * 3]);
			mid += shape->front_lights[i * 3 + 1] / n;
		}
		if (n > 0) {
			ForEachHeadlightPool([&](float on, float size, float power) { add(ahead + on, mid, 0.0f, ThreeDPictureLight::Kind::Pool, false, size, power); });
		}
	}
	if ((ev.lights & LIGHTS_BACK) != 0) {
		for (size_t i = 0; i * 3 + 2 < shape->back_lights.size(); i++) {
			if (shown(shape->back_part, i)) add(shape->back_lights[i * 3], shape->back_lights[i * 3 + 1], shape->back_lights[i * 3 + 2], ThreeDPictureLight::Kind::Back);
		}
	}
	/* Going back first: the headlights on its back end shine back, the red lights on its front end the other way. */
	if ((ev.lights & LIGHTS_FRONT_AT_BACK) != 0 && !shape->front_back_lights.empty()) {
		float behind = std::numeric_limits<float>::infinity(), mid = 0;
		const size_t n = shape->front_back_lights.size() / 3;
		for (size_t i = 0; i < n; i++) {
			add(shape->front_back_lights[i * 3], shape->front_back_lights[i * 3 + 1], shape->front_back_lights[i * 3 + 2], ThreeDPictureLight::Kind::Front, true);
			behind = std::min(behind, shape->front_back_lights[i * 3]);
			mid += shape->front_back_lights[i * 3 + 1] / n;
		}
		ForEachHeadlightPool([&](float on, float size, float power) { add(behind - on, mid, 0.0f, ThreeDPictureLight::Kind::Pool, false, size, power); });
	}
	if ((ev.lights & LIGHTS_BACK_AT_FRONT) != 0) {
		for (size_t i = 0; i * 3 + 2 < shape->back_front_lights.size(); i++) {
			add(shape->back_front_lights[i * 3], shape->back_front_lights[i * 3 + 1], shape->back_front_lights[i * 3 + 2], ThreeDPictureLight::Kind::Back, true);
		}
	}
}

/**
 * The lights of a vehicle drawn as an object whose model has them, in the world (the view from the eyes,
 * GetThreeDEyeObjectLights()).
 * @param[out] placed where its object stands (GetThreeDEyeVehicle()): the lights go up with it from the eyes, as its figure
 * @return whether its lights are its model's (none, for a piece drawn with its anchor piece); false: about its box as always
 */
bool GetThreeDVehicleObjectWorldLights(const Vehicle *v, std::vector<ThreeDWorldLight> &lights, ThreeDEyeVehicle &placed)
{
	lights.clear();
	ThreeDEyeVehicle &ev = placed;
	if (!GetThreeDEyeVehicle(v, ev)) return false;
	if (ev.obj == nullptr) return true;
	/* An empty trailer (ShowsNothing()): no lights, none about its box either. */
	if (ShowsNothing(ev.obj, ev.state)) return true;
	const ThreeDVehicleShape *shape = ev.obj->GetShape();
	if (shape == nullptr || !shape->HasLights()) return false;
	GetThreeDEyeObjectLights(ev, lights);
	return true;
}

/** The body's textures painted as their states have them, the add-ons' coloured, for the view from the eyes (GetThreeDEyeVehicleTexture()); made on either thread. */
static std::map<std::tuple<const ThreeDVehicleObject *, int, int, int>, ThreeDObjectTexture> _eye_painted;
static std::mutex _eye_painted_mutex;
/** Those asked to be made in the background and not made yet (TryGetThreeDEyeVehicleTexture()). */
static std::set<std::tuple<const ThreeDVehicleObject *, int, int, int>> _eye_painted_asked;
/** Those drawn since the last trimming (TrimThreeDEyePainted()). */
static std::set<std::tuple<const ThreeDVehicleObject *, int, int, int>> _eye_painted_seen;
/**
 * Those whose state paints nothing over them: the object's own texture is drawn. Without knowing it, the asking for
 * them went on for ever -- each frame another job for the thread in the background, the model never ready (its
 * billboard drawn, blocky and at the angle of another picture close by) and the pictures of the vehicles waiting
 * behind the jobs (the player, 17. 10.: "the cars are blocks now, strangely turned").
 */
static std::set<std::tuple<const ThreeDVehicleObject *, int, int, int>> _eye_painted_plain;

/** The objects are read anew: their painted textures go with them. */
static void ForgetEyePainted()
{
	std::lock_guard lock(_eye_painted_mutex);
	_eye_painted.clear();
	_eye_painted_asked.clear();
	_eye_painted_seen.clear();
	_eye_painted_plain.clear();
	_eye_trails.clear();
	ForgetGpuDetailColours();
}

/**
 * Between the frames (ForgetUnusedThreeDObjects()): the painted textures not drawn since the last time let go of -- a
 * texture of a lorry close is sixty four megabytes --, made again when drawn (the textures by need).
 */
void TrimThreeDEyePainted()
{
	std::lock_guard lock(_eye_painted_mutex);
	size_t freed = 0;
	for (auto it = _eye_painted.begin(); it != _eye_painted.end();) {
		if (_eye_painted_seen.contains(it->first)) {
			++it;
			continue;
		}
		freed += it->second.px.capacity() * sizeof(uint32_t);
		it = _eye_painted.erase(it);
	}
	_eye_painted_seen.clear();
	if (freed > 0) Debug(misc, 1, "3D textures: {:.1f} MB painted for the view from the eyes and not drawn let go of", freed / (1024.0 * 1024.0));
}

/**
 * The level of detail of an object's texture for the view from the eyes: about a texel to a pixel, a texture by its
 * own triangles of the shape (TextureLevelAt()), the body's (0) by all of them.
 */
static int EyeTextureLevel(const ThreeDVehicleObject *obj, const ThreeDVehicleShape *shape, double pixels_per_metre, int index = 0)
{
	return TextureLevelAt(*obj, *shape, index, pixels_per_metre);
}

/**
 * A texture of an object as the view from the eyes draws it by its triangles: the body's (0) painted as its state has
 * it -- its colour, faded, rusted, as RasterObject() paints it (ObjectPaintOfState) --, the others as they are; at the
 * level of detail of a texel to a pixel.
 * @param pixels_per_metre how big a metre of the object is on the picture
 */
const ThreeDObjectTexture *GetThreeDEyeVehicleTexture(const ThreeDVehicleObject *obj, int state, double pixels_per_metre, int index)
{
	const ThreeDVehicleShape *shape = obj->TextureShape(true);
	if (shape == nullptr) return nullptr;
	const int level = EyeTextureLevel(obj, shape, pixels_per_metre);
	const ThreeDObjectTexture *raw = obj->GetTexture(level, index);
	if ((state == 0 && !obj->paint.coloured) || raw == nullptr) return raw; // a colour of its record is painted without a state too
	const std::tuple<const ThreeDVehicleObject *, int, int, int> key(obj, state, level, index);
	{
		std::lock_guard lock(_eye_painted_mutex);
		auto it = _eye_painted.find(key);
		if (it != _eye_painted.end()) {
			_eye_painted_seen.insert(key);
			return &it->second;
		}
	}
	/* Made outside the lock (a texture of millions of texels), kept under it: whichever thread is first. */
	ThreeDObjectTexture t;
	auto keep = [&]() -> const ThreeDObjectTexture * {
		std::lock_guard lock(_eye_painted_mutex);
		_eye_painted_asked.erase(key);
		_eye_painted_seen.insert(key);
		return &_eye_painted.emplace(key, std::move(t)).first->second;
	};
	/* Nothing to paint: the object's own, and known so (TryGetThreeDEyeVehicleTexture()). */
	auto plain = [&]() {
		std::lock_guard lock(_eye_painted_mutex);
		_eye_painted_asked.erase(key);
		_eye_painted_plain.insert(key);
		return raw;
	};
	const ThreeDVehicleState *st = obj->State(state);
	/* The mask of details of the texture in the vehicle's colours of its set (callback 1C1), as RasterObject() paints it. */
	const ObjectDetailPaint details(*obj, *shape, st, std::max<size_t>(1, shape->pngs.size()));
	const ThreeDDetailMask *detail = details.MaskOf(static_cast<size_t>(index));
	if (index != 0) {
		/* An add-on's texture: the colour its state gives it over its mask, at the texture's lightness. */
		const int addon = static_cast<size_t>(index) < shape->tex_addon.size() ? shape->tex_addon[index] : -1;
		const bool coloured = addon >= 0 && st != nullptr && static_cast<size_t>(addon) < st->addon_colours.size() && st->addon_colours[addon] != 0;
		const ThreeDObjectTexture *mask = coloured ? obj->GetAddonMask(addon, level) : nullptr;
		if (mask == nullptr && detail == nullptr) return plain();
		const Colour colour(coloured ? st->addon_colours[addon] : 0);
		const float start = addon >= 0 && obj->addons[addon].start > 0 ? static_cast<float>(obj->addons[addon].start) : 255.0f;
		t.w = raw->w;
		t.h = raw->h;
		t.px = raw->px;
		for (int y = 0; y < raw->h; y++) {
			const float v = (y + 0.5f) / raw->h;
			const int my = mask != nullptr ? std::min(mask->h - 1, static_cast<int>(v * mask->h)) : 0;
			for (int x = 0; x < raw->w; x++) {
				uint32_t &texel = t.px[static_cast<size_t>(y) * raw->w + x];
				if (texel == 0) continue;
				const float u = (x + 0.5f) / raw->w;
				const Colour c(texel);
				float cr = c.r, cg = c.g, cb = c.b;
				if (detail != nullptr && details.Paint(detail, u, v, cr, cg, cb)) {
					texel = Colour(static_cast<uint8_t>(cr), static_cast<uint8_t>(cg), static_cast<uint8_t>(cb), c.a).data;
					continue;
				}
				if (mask == nullptr) continue;
				const int mx = std::min(mask->w - 1, static_cast<int>(u * mask->w));
				const float m = Colour(mask->px[static_cast<size_t>(my) * mask->w + mx]).r / 255.0f;
				if (m <= 0) continue;
				const float l = std::max({c.r, c.g, c.b}) / start;
				auto mix = [&](uint8_t from, uint8_t to) { return static_cast<uint8_t>(from + (std::min(255.0f, to * l) - from) * m); };
				texel = Colour(mix(c.r, colour.r), mix(c.g, colour.g), mix(c.b, colour.b), c.a).data;
			}
		}
		return keep();
	}
	const ObjectPaintOfState painted(*obj, *shape, level, FadeAmount(obj, state), RustTime(obj, state), PaletteColour(obj, state), SecondColour(obj, state), RustVariant(obj, state));
	if (painted.mask == nullptr && !painted.whole && painted.rust_mask == nullptr && detail == nullptr) return plain();
	t.w = raw->w;
	t.h = raw->h;
	t.px.resize(raw->px.size());
	for (int y = 0; y < raw->h; y++) {
		const float v = (y + 0.5f) / raw->h;
		for (int x = 0; x < raw->w; x++) {
			const size_t at = static_cast<size_t>(y) * raw->w + x;
			const uint32_t texel = raw->px[at];
			if (texel == 0) continue; // a hole in the texture
			const float u = (x + 0.5f) / raw->w;
			const Colour col(texel);
			float cr = col.r, cg = col.g, cb = col.b;
			if (detail == nullptr || !details.Paint(detail, u, v, cr, cg, cb)) painted.Paint(u, v, cr, cg, cb);
			painted.Rust(u, v, cr, cg, cb);
			t.px[at] = Colour(static_cast<uint8_t>(std::min(255.0f, cr)), static_cast<uint8_t>(std::min(255.0f, cg)), static_cast<uint8_t>(std::min(255.0f, cb)), col.a).data;
		}
	}
	return keep();
}

/**
 * A texture of an object for the view from the eyes (GetThreeDEyeVehicleTexture()) if it is made already; else
 * nullptr, and it is made in the background (ThreeDLoadInBackground()) -- its shape and its textures read, painted --
 * for the frames to come. The textures of a state that paints nothing are the object's own.
 */
const ThreeDObjectTexture *TryGetThreeDEyeVehicleTexture(const ThreeDVehicleObject *obj, int state, double pixels_per_metre, int index)
{
	const ThreeDVehicleShape *shape = obj->TextureShape(false);
	if (shape == nullptr) return nullptr;
	const int level = EyeTextureLevel(obj, shape, pixels_per_metre);
	const ThreeDObjectTexture *raw = obj->TryGetTexture(level, index);
	if (raw == nullptr) return nullptr;
	if (state == 0 && !obj->paint.coloured) return raw; // a colour of its record is painted without a state too
	const std::tuple<const ThreeDVehicleObject *, int, int, int> key(obj, state, level, index);
	{
		std::lock_guard lock(_eye_painted_mutex);
		auto it = _eye_painted.find(key);
		if (it != _eye_painted.end()) {
			_eye_painted_seen.insert(key);
			return &it->second;
		}
		if (_eye_painted_plain.contains(key)) return raw;
		if (!_eye_painted_asked.insert(key).second) return nullptr; // asked already
	}
	ThreeDLoadInBackground([obj, state, pixels_per_metre, index, key] {
		/* The painting may find nothing to paint: then the texture is the object's own, and the asking is over. */
		if (GetThreeDEyeVehicleTexture(obj, state, pixels_per_metre, index) != nullptr) {
			std::lock_guard lock(_eye_painted_mutex);
			_eye_painted_asked.erase(key);
		}
	});
	if (!_three_d_load_at_once) return nullptr;
	/* The rig: made now. The texture of a state that paints nothing is the object's own. */
	std::lock_guard lock(_eye_painted_mutex);
	auto it = _eye_painted.find(key);
	return it != _eye_painted.end() ? &it->second : raw;
}

/**
 * The textures of an object for the view from the eyes drawn by the graphics card: as they are, at the level of a texel
 * to a pixel, and how the card paints each as it draws it (GpuPaintOf()) -- the body as its state has it, the add-ons
 * coloured, the details in the colours of the set -- instead of a copy of each painted on the processor for each state
 * and level (GetThreeDEyeVehicleTexture()), a lorry close sixty four megabytes (the player, 29. 10.: "3 cars I see take
 * the last 750 MB"). Only what is made already (ThreeDLazyNoWait); what is not is made in the background.
 * @param count how many textures its shape draws by
 * @param used by index, whether a triangle drawn has it (ThreeDGpuTriangles::used): those not are not made (an add-on
 *             its state does not show); nullptr all
 * @param drawn the shape drawn, of the parts its state shows: each texture but the body's as fine as its own triangles
 *              of it need (EyeTextureLevel()) -- all as fine as the body's held the colleague's horse wagon at 160 MB
 *              close by, thirty pictures of 1024 x 1024 at their full size for the small parts they cover; nullptr all
 *              as the body's
 * @param[out] textures by index
 * @param[out] paints by index; empty when its state paints nothing
 * @param[out] held the colours of the details, kept till the card has drawn
 * @return false: something of it not made yet
 */
bool TryGetThreeDEyeVehiclePaints(const ThreeDVehicleObject *obj, int state, double pixels_per_metre, size_t count, std::vector<const ThreeDObjectTexture *> &textures, std::vector<ThreeDGpuPaint> &paints, std::vector<std::shared_ptr<const ThreeDObjectTexture>> &held, const std::vector<bool> *used, const ThreeDVehicleShape *drawn)
{
	ThreeDLazyNoWait no_wait;
	paints.clear();
	const ThreeDVehicleShape *shape = obj->TextureShape(true);
	if (shape == nullptr) return false;
	const int level = EyeTextureLevel(obj, shape, pixels_per_metre);
	textures.assign(count, nullptr);
	/* (Kept for the thread: a list made for every figure every frame, an allocation of memory dear under Wine and box64.) */
	thread_local std::vector<int> levels;
	levels.assign(count, level);
	for (size_t i = 0; i < textures.size(); i++) {
		if (used != nullptr && (i >= used->size() || !(*used)[i])) continue;
		if (i != 0 && drawn != nullptr) levels[i] = EyeTextureLevel(obj, drawn, pixels_per_metre, static_cast<int>(i));
		/* For the card alone (ThreeDTexturesForCard): a level whose pixels were let go of as the card holds it will do. */
		const ThreeDTexturesForCard for_card;
		textures[i] = obj->GetTexture(levels[i], static_cast<int>(i));
		if (textures[i] == nullptr) return false;
	}
	/* No state: as its textures are -- but one painted a colour of its record ("lak" "barva") is painted in it without
	 * a state too (the Tatra VB that drives by itself between the ÚV KSČ houses has no set's states: the player, 15. 11.:
	 * the one bought is coloured, the one that drives is not). */
	if (state == 0 && !obj->paint.coloured) return !no_wait.Missed();
	const ThreeDVehicleState *st = obj->State(state);
	const ObjectPaintOfState painted(*obj, *shape, level, FadeAmount(obj, state), RustTime(obj, state), PaletteColour(obj, state), SecondColour(obj, state), RustVariant(obj, state));
	const ObjectDetailPaint details(*obj, *shape, st, textures.size(), textures);
	paints.resize(textures.size());
	for (size_t i = 0; i < textures.size(); i++) {
		if (textures[i] != nullptr) paints[i] = GpuPaintOf(*obj, *shape, st, static_cast<int>(i), painted, details, 0, held, levels[i]);
	}
	return !no_wait.Missed();
}

/**
 * The picture of an object far in the view from the eyes, standing there as a billboard: at the angle the eye sees it
 * at (both angles in steps of 5 degrees, so that a few pictures serve a vehicle as it goes), foreshortened as it is
 * drawn near, in its state, its lights on.
 * @param yaw the angle the eye looks at it from, as GetThreeDFigurePicture() counts it
 */
const ThreeDModelPicture *GetThreeDEyeVehiclePicture(const ThreeDEyeVehicle &ev, ZoomLevel zoom, float yaw)
{
	if (ev.obj == nullptr) return nullptr;
	const float world_az = std::round((ev.facing - 135.0f) / 5.0f) * 5.0f;
	const float cam = std::round(yaw / 5.0f) * 5.0f;
	const float along = std::round(ev.along * 20.0f) / 20.0f;
	/* Up or down a hill leaning as near, in steps of 2 degrees as on the map. */
	const int pitch = static_cast<int>(std::lround(ev.pitch / 2.0f)) * 2;
	/* On the thread too (as the vehicles of the map): the view draws again every frame as it goes, and the nearest made
	 * stands in meanwhile. */
	_object_picture_may_wait = true;
	const ThreeDModelPicture *pic = ObjectPicture(ev.obj, ev.scale, zoom, world_az + cam, world_az, false, ev.state, 0, -1, 1.0f, 0, pitch, 0, ev.lights, along, ev.walk);
	_object_picture_may_wait = false;
	return pic;
}

/**
 * The picture of an engine drawn from its 3D object at an angle, for the turning preview beside the purchase window:
 * the object itself, as the turned map draws it (not the likeness made from its sprites); nullptr for an engine
 * without an object.
 * @param azimuth the angle, as the likeness counts it (ViewAzimuth())
 */
const ThreeDModelPicture *GetThreeDVehicleObjectPreviewPicture(EngineID engine, ZoomLevel zoom, float azimuth)
{
	const ThreeDVehicleObject *obj = GetThreeDVehicleObject(engine);
	if (obj == nullptr) return nullptr;
	return ObjectPicture(obj, ObjectScale(obj), zoom, azimuth, azimuth, SqueezedType(obj->type), StateStep(obj, engine, nullptr, EngineImageType::Purchase));
}

/** A frame of the turning preview beside the purchase window (GetThreeDVehicleObjectPreviewFit()). */
struct PreviewFrame {
	ThreeDModelPicture picture; ///< width 0: nothing of it seen
	int cx = 0, cy = 0;         ///< where the middle of its plan, half its height up, is on the picture, pixels from its top left
};
/** What a frame of the preview is of: the object, its state, the side of the square, the angle in whole degrees. */
using PreviewFrameKey = std::tuple<const ThreeDVehicleObject *, int, int, int>;
/**
 * The frames of the preview of the engine chosen, made on the thread in the background a few ahead of the turn (the
 * player, 17. 10.: "what has the preview got in common with the rest, it is only to turn there, no wonder it bites"),
 * and those asked: of the one engine only, they go when another is chosen. The main thread draws from them without
 * the lock: a frame stays where it is till the main thread lets it go. Under _preview_mutex.
 */
struct PreviewFrames {
	std::map<PreviewFrameKey, PreviewFrame> made;
	std::set<PreviewFrameKey> asked;
	bool by_height; ///< a figure: as tall as the square (MakePreviewFrame())
};
/** Of the vehicle beside the purchase window, and apart of the figure beside the company window: both open, they did not
 * take each other's frames away every tick. */
static PreviewFrames _preview_frames{{}, {}, false};
static PreviewFrames _figure_preview_frames{{}, {}, true};
/** The extent of an object in a state (the parts it shows), for its middle and its size in the square. Under _preview_mutex. */
static std::map<std::pair<const ThreeDVehicleObject *, int>, std::array<float, 6>> _preview_extents;
static std::mutex _preview_mutex;

/** The sprites for the windows and the frames of the previews go with the objects (ResetThreeDVehicleObjectSprites(), the thread stopped). */
static void ForgetGuiSpritesAndPreviews()
{
	{
		std::lock_guard lock(_bg_sprites_mutex);
		_bg_sprites_made.clear();
		_bg_sprites_asked.clear();
	}
	ForgetThreeDVehicleObjectPreviews();
	ForgetThreeDFigurePreviews();
	std::lock_guard lock(_preview_mutex);
	_preview_extents.clear();
}

/**
 * The blitter is about to be changed (RealChangeBlitter()): the thread of the pictures makes sprites ready with the
 * one there is (ThreeDVehicleObjectSpriteStandIn()), so it is stopped first, and what it made and was asked of the
 * sprites forgotten -- asked again when drawn, for the new one.
 */
void ThreeDVehicleObjectSpritesBeforeBlitterChange()
{
	StopThreeDPictureThread();
	ForgetGuiSpritesAndPreviews();
}

/** The frames of the previews made go: no preview of a vehicle is shown (three_d_preview_gui.cpp). */
void ForgetThreeDVehicleObjectPreviews()
{
	std::lock_guard lock(_preview_mutex);
	_preview_frames.made.clear();
	_preview_frames.asked.clear();
}

/** The frames of the preview of a figure made go: none shown (three_d_preview_gui.cpp). */
void ForgetThreeDFigurePreviews()
{
	std::lock_guard lock(_preview_mutex);
	_figure_preview_frames.made.clear();
	_figure_preview_frames.asked.clear();
}

/**
 * Make a frame of the preview (the thread): the object as big as the square beside the purchase window (the player,
 * 17. 10.: "imagine the window is there, the model as big as from one edge of that window to the other"), turning about
 * the middle of its plan, not its origin (a semi-trailer's is its kingpin at the front: it turned about its front);
 * drawn as it is, not foreshortened as the map spaces its vehicles. Its extent is that of the parts its state shows
 * (the colleague's lorries: the main file only their length, the cab, the body and the trailer add-ons).
 */
static void MakePreviewFrame(const PreviewFrameKey &key, float fade, float rust_time, uint32_t paint_colour, bool by_height, PreviewFrame &f)
{
	const auto [obj, state, side, step] = key;
	const ThreeDVehicleShape *shape = obj->GetShape(0, obj->PartsOf(state));
	if (shape == nullptr) return;
	std::array<float, 6> e;
	bool known = false;
	{
		std::lock_guard lock(_preview_mutex);
		auto it = _preview_extents.find({obj, state});
		if (it != _preview_extents.end()) {
			e = it->second;
			known = true;
		}
	}
	if (!known) {
		const ThreeDParts parts = obj->PartsOf(state);
		e = {std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()};
		for (size_t t = 0; t + 2 < shape->tri.size(); t += 3) {
			const uint8_t part = t / 3 < shape->tri_part.size() ? shape->tri_part[t / 3] : 0;
			if (part != ThreeDVehicleShape::PART_GLASS && !ThreeDVehicleShape::Shown(part, parts)) continue;
			for (int k = 0; k < 3; k++) {
				const float *v = &shape->pos[static_cast<size_t>(shape->tri[t + k]) * 3];
				for (int a = 0; a < 3; a++) {
					e[a * 2] = std::min(e[a * 2], v[a]);
					e[a * 2 + 1] = std::max(e[a * 2 + 1], v[a]);
				}
			}
		}
		if (!(e[0] <= e[1])) e = {shape->x0, shape->x1, shape->y0, shape->y1, shape->z0, shape->z1};
		std::lock_guard lock(_preview_mutex);
		_preview_extents[{obj, state}] = e;
	}
	const float diagonal = std::hypot(e[1] - e[0], e[3] - e[2]);
	if (diagonal <= 0.0f) return;
	constexpr ZoomLevel zoom = ZoomLevel::In4x;
	const float pxm = PXM_16X / (1 << to_underlying(zoom));
	/* The plan's diagonal fills the square, so that it fits at every angle; a figure (a player's, beside the company
	 * window) as tall as the square, as it is seen from above at the angle of the map. */
	const float reach = by_height ? std::max(diagonal, (e[5] - e[4]) * CAM_COS + diagonal * CAM_SIN) : diagonal;
	const float scale = std::max(0.001f, side * 0.94f / (reach * pxm));
	const float az = static_cast<float>(step);
	ObjectRaster r;
	if (!RasterObject(*obj, scale, az, az, 1.0f, pxm, fade, r, 0, rust_time, 0, paint_colour, 1.0f, 0.0f, 0.0f, 0.0f, 0, state, 0)) return;
	PictureOfRaster(f.picture, r);
	/* Its middle as RasterObject() places a point: turned by the angle, seen from above. */
	const float a = az * static_cast<float>(M_PI) / 180.0f, ca = std::cos(a), sa = std::sin(a);
	const float mx = (e[0] + e[1]) / 2 * scale, my = (e[2] + e[3]) / 2 * scale, mz = (e[4] + e[5]) / 2 * scale;
	const float xr = mx * ca - my * sa, yr = mx * sa + my * ca;
	f.cx = static_cast<int>(std::lround(xr * pxm)) - f.picture.left;
	f.cy = static_cast<int>(std::lround((-yr * CAM_SIN - mz * CAM_COS) * pxm)) - f.picture.top;
}

/** The frame of the preview of an object in a state at an angle (whole degrees): whether it is made; asked of the thread if not. */
static bool AskObjectPreviewFrame(PreviewFrames &frames, const ThreeDVehicleObject *obj, int state, int side, float azimuth, PreviewFrameKey &key)
{
	if (obj == nullptr || side <= 0) return false;
	key = PreviewFrameKey(obj, state, side, static_cast<int>(std::lround(std::fmod(azimuth + 720.0f, 360.0f))) % 360);
	{
		std::lock_guard lock(_preview_mutex);
		if (frames.made.contains(key)) return true;
		/* Another object, or the square another size: the frames of the one before go. */
		auto other = [&key](const PreviewFrameKey &k) { return std::get<0>(k) != std::get<0>(key) || std::get<1>(k) != std::get<1>(key) || std::get<2>(k) != std::get<2>(key); };
		if ((!frames.made.empty() && other(frames.made.begin()->first)) || (!frames.asked.empty() && other(*frames.asked.begin()))) {
			frames.made.clear();
			frames.asked.clear();
		}
		if (!frames.asked.insert(key).second) return false; // asked already
	}
	/* What the game's state gives it now (its paint faded by the date), for the thread. */
	const float fade = FadeAmount(obj, state), rust_time = RustTime(obj, state);
	const uint32_t paint_colour = PaletteColour(obj, state);
	PreviewFrames *of = &frames;
	ThreeDLoadInBackground([of, key, fade, rust_time, paint_colour] {
		{
			std::lock_guard lock(_preview_mutex);
			if (!of->asked.contains(key)) return; // another one chosen meanwhile
		}
		PreviewFrame f;
		MakePreviewFrame(key, fade, rust_time, paint_colour, of->by_height, f);
		std::lock_guard lock(_preview_mutex);
		if (of->asked.erase(key) == 0) return;
		of->made.emplace(key, std::move(f));
	});
	/* Without the thread it was made now. */
	std::lock_guard lock(_preview_mutex);
	return frames.made.contains(key);
}

/** The frame of the preview of an engine at an angle (whole degrees): whether it is made; asked of the thread if not. */
static bool AskPreviewFrame(EngineID engine, int side, float azimuth, PreviewFrameKey &key)
{
	const ThreeDVehicleObject *obj = GetThreeDVehicleObject(engine);
	if (obj == nullptr || side <= 0) return false;
	return AskObjectPreviewFrame(_preview_frames, obj, StateStep(obj, engine, nullptr, EngineImageType::Purchase), side, azimuth, key);
}

/** A frame of a preview made, its picture and middle (GetThreeDVehicleObjectPreviewFit()); nullptr while it is made. */
static const ThreeDModelPicture *PreviewFrameMade(PreviewFrames &frames, const PreviewFrameKey &key, int &cx, int &cy)
{
	std::lock_guard lock(_preview_mutex);
	auto it = frames.made.find(key);
	if (it == frames.made.end() || it->second.picture.width <= 0) return nullptr;
	cx = it->second.cx;
	cy = it->second.cy;
	return &it->second.picture;
}

/** Whether the frame of the turning preview of a figure (a player's, beside the company window) at an angle is made; asked if not. */
bool ThreeDFigurePreviewFitMade(const ThreeDVehicleObject *figure, int side, float azimuth)
{
	PreviewFrameKey key;
	return AskObjectPreviewFrame(_figure_preview_frames, figure, 0, side, azimuth, key);
}

/**
 * The picture of a figure for the turning preview beside the company window (the player, 28. 12.: "náhled postavy se
 * může otáčet vedle okna firmy jako se otáčí vlaky auta vedle okna nákupního menu"): as tall as the square, standing.
 * @param[out] cx,cy where its middle is on the picture, pixels from its top left
 * @return the picture; nullptr while it is being made
 */
const ThreeDModelPicture *GetThreeDFigurePreviewFit(const ThreeDVehicleObject *figure, int side, float azimuth, int &cx, int &cy)
{
	PreviewFrameKey key;
	if (!AskObjectPreviewFrame(_figure_preview_frames, figure, 0, side, azimuth, key)) return nullptr;
	return PreviewFrameMade(_figure_preview_frames, key, cx, cy);
}

/**
 * Whether the frame of the turning preview of an engine's 3D object at an angle is made (GetThreeDVehicleObjectPreviewFit());
 * if not, it is asked of the thread in the background: the preview asks a few ahead of its turn and turns on when the
 * next is there.
 * @param side the square's side, pixels
 * @param azimuth the angle, as the likeness counts it (ViewAzimuth())
 */
bool ThreeDVehicleObjectPreviewFitMade(EngineID engine, int side, float azimuth)
{
	PreviewFrameKey key;
	return AskPreviewFrame(engine, side, azimuth, key);
}

/**
 * The picture of an engine's 3D object for the turning preview beside the purchase window, as big as a square beside
 * it, turning about the middle of its plan (MakePreviewFrame()); made on the thread in the background.
 * @param side the square's side, pixels: the plan's diagonal fills it, so that it fits at every angle
 * @param azimuth the angle, as the likeness counts it (ViewAzimuth())
 * @param[out] cx,cy where the middle of its plan, half its height up, is on the picture, pixels from its top left
 * @return the picture; nullptr for an engine without an object, or while it is being made
 */
const ThreeDModelPicture *GetThreeDVehicleObjectPreviewFit(EngineID engine, int side, float azimuth, int &cx, int &cy)
{
	PreviewFrameKey key;
	if (!AskPreviewFrame(engine, side, azimuth, key)) return nullptr;
	return PreviewFrameMade(_preview_frames, key, cx, cy);
}

/** The huts whose fireworks this drawing of the turned view puts on (QueueThreeDFireworks()). */
static std::vector<TileIndex> _turned_fireworks;

/** A hut's fireworks to be drawn as the 3D object, after the tiles of the turned view (they would go with the hut's own sprites, left out where the hut is drawn from its renders). */
void QueueThreeDFireworks(TileIndex hut_front)
{
	if (std::ranges::find(_turned_fireworks, hut_front) == _turned_fireworks.end()) _turned_fireworks.push_back(hut_front);
}

/**
 * Put the fireworks over the huts of this drawing on the turned view, from the colleague's object (the player: "and
 * then fireworks 3D, use the changes of colour of one and the same object, let it be all colours"): the launch and the
 * three phases of the ball as its frames, the phase as the hut's sprites go (HutFireworkPhase()), each phase of each
 * firework its colour of the palette; over the middle of the hut's front tile, at true size, unlit (it glows).
 */
void AddThreeDEffectsToViewport(ZoomLevel zoom)
{
	const ThreeDVehicleObject *fx = _turned_fireworks.empty() ? nullptr : GetThreeDEffect("ohnostroj");
	for (TileIndex tile : _turned_fireworks) {
		if (fx == nullptr) break;
		uint part = 0;
		uint32_t hash = 0;
		if (!HutFireworkPhase(tile, TimerGameTick::counter, part, hash) || part >= 4) continue;
		int frame = fx->frames > 0 ? static_cast<int>(std::min<uint>(part, fx->frames - 1)) : 0;
		int tint = part == 0 || fx->tint_palette.empty() ? -1 : static_cast<int>(hash % fx->tint_palette.size());
		const ThreeDVehicleShape *shape = fx->GetShape(frame);
		if (shape == nullptr) continue;
		int x = TileX(tile) * TILE_SIZE + TILE_SIZE / 2, y = TileY(tile) * TILE_SIZE + TILE_SIZE / 2, z = GetTileMaxPixelZ(tile);
		int height = std::max(1, static_cast<int>(std::lround(shape->z1 * 8.0 / 3.0)));
		const PictureToMake p = PictureRequest(fx, 1.0f, zoom, GetViewYaw(), 0.0f, false, 0, frame, tint, 1.0f, 0, 0, 0, 0, 0.0f, 0);
		/* Drawn by the card with the block's vehicles (CardVehicle()); bigger than it draws one, its picture. */
		if (ViewportVehiclesOnCard()) {
			std::shared_ptr<const ThreeDGpuStandingVehicle> card;
			std::shared_ptr<const std::vector<ThreeDPictureLight>> lights;
			const CardMade made = CardVehicle(p, card, lights);
			if (made == CardMade::Drawn && card != nullptr) AddTurnedVehicleOnCard(std::move(card), x, y, z, x - 1, y - 1, z, x + 1, y + 1, z + height);
			if (made == CardMade::NotYet) OweCardPlace(x, y, z, height + TILE_SIZE / 2, height);
			if (made != CardMade::TooBig) continue;
		}
		const ThreeDModelPicture *pic = ObjectPictureOf(p);
		if (pic == nullptr) continue;
		AddTurnedVehiclePicture(pic, x, y, z, x - 1, y - 1, z, x + 1, y + 1, z + height);
	}
	_turned_fireworks.clear();
}

/** A figure that moves drawn on the map: its tile is drawn again when its frame changes (AddThreeDFigureToViewport()). */
struct MovingFigure {
	TileIndex tile;
	int ticks;     ///< the ticks a frame of it is held
	uint64_t step; ///< the frame's step it was drawn in: the game's tick counter / ticks
	int z0, z1;    ///< the heights it is between, units; z0 INT_MIN not known: its tile as high as a building may be
	double x0, y0, x1, y1; ///< the ground it is over, world units, when its heights are known
};
static std::vector<MovingFigure> _moving_figures;

/** Draw the tiles of the figures that move again when their frames change, every tick of the game (only the
 * screen, nothing of the game); a figure no longer drawn drops out. */
static const IntervalTimer<TimerGameTick> _moving_figures_timer({TimerGameTick::Priority::None, 1}, [](auto) {
	const DirtyWhyScope why(DirtyWhy::Figures);
	for (auto it = _moving_figures.begin(); it != _moving_figures.end();) {
		if (TimerGameTick::counter / it->ticks == it->step) {
			++it;
			continue;
		}
		if (it->z0 == INT_MIN) {
			MarkTileDirtyByTile(it->tile);
		} else {
			MarkWorldBoxDirty(it->x0, it->y0, it->x1, it->y1, it->z0, it->z1);
		}
		it = _moving_figures.erase(it);
	}
});

/**
 * A vehicle object of no vehicle on the turned map (a car of the game's own driving about, three_d_walkers.h): at a
 * place, facing a way (degrees, 0 along +x), sorted by a box about it as long as it is.
 * @param state its state drawn (its record's "stavy", ThreeDVehicleObject::StateNamed()), 0 as it is
 */
bool AddThreeDObjectToViewport(const ThreeDVehicleObject *obj, float scale, int x, int y, int z, float facing, ZoomLevel zoom, bool lit, int state)
{
	const ThreeDVehicleShape *shape = obj != nullptr ? obj->GetShape() : nullptr;
	if (shape == nullptr) return false;
	float world_az = facing - 135.0f;
	/* At night (lit) with its lights on, front and back, when its model has them. */
	const int lights = lit && shape->HasLights() ? LIGHTS_FRONT | LIGHTS_BACK : 0;
	const PictureToMake p = PictureRequest(obj, scale, zoom, world_az + GetViewYaw(), world_az, false, state, 0, -1, 1.0f, 0, 0, 0, lights, 0.0f, 0);
	int half = std::max(1, static_cast<int>(std::lround(std::max(shape->x1 - shape->x0, shape->y1 - shape->y0) * scale * OBJECT_UNITS_PER_METRE / 2)));
	int height = std::max(1, static_cast<int>(std::lround(shape->z1 * scale * 8.0 / 3.0)));
	/* Drawn by the card with the block's vehicles (CardVehicle()); bigger than it draws one, its picture. */
	if (ViewportVehiclesOnCard()) {
		std::shared_ptr<const ThreeDGpuStandingVehicle> card;
		std::shared_ptr<const std::vector<ThreeDPictureLight>> on;
		switch (CardVehicle(p, card, on)) {
			case CardMade::Drawn:
				if (card == nullptr) return false;
				AddTurnedVehicleOnCard(std::move(card), x, y, z, x - half, y - half, z, x + half, y + half, z + height);
				return true;
			case CardMade::NotYet:
				OweCardPlace(x, y, z, half + TILE_SIZE / 2, height);
				return true;
			case CardMade::TooBig:
				break;
		}
	}
	const ThreeDModelPicture *pic = ObjectPictureOf(p);
	if (pic == nullptr) return false;
	AddTurnedVehiclePicture(pic, x, y, z, x - half, y - half, z, x + half, y + half, z + height);
	return true;
}

/**
 * The lights of an object drawn by itself at night (AddThreeDObjectToViewport() lit, a car of the game's own), pixels of
 * the zoom from where it stands; nullptr when its model has none.
 */
const std::vector<ThreeDPictureLight> *GetThreeDObjectLights(const ThreeDVehicleObject *obj, float scale, float facing, ZoomLevel zoom)
{
	const ThreeDVehicleShape *shape = obj != nullptr ? obj->GetShape() : nullptr;
	if (shape == nullptr || !shape->HasLights()) return nullptr;
	float world_az = facing - 135.0f;
	const PictureToMake p = PictureRequest(obj, scale, zoom, world_az + GetViewYaw(), world_az, false, 0, 0, -1, 1.0f, 0, 0, 0, LIGHTS_FRONT | LIGHTS_BACK, 0.0f, 0);
	/* Drawn by the card (AddThreeDObjectToViewport()): its lights as the card's drawing has them, no picture made. */
	if (ViewportVehiclesOnCard()) {
		/* (Held till asked the next time, as the list given is the caller's only till then.) */
		static std::shared_ptr<const std::vector<ThreeDPictureLight>> on_card;
		static const std::vector<ThreeDPictureLight> none;
		std::shared_ptr<const ThreeDGpuStandingVehicle> card;
		if (CardVehicle(p, card, on_card) != CardMade::TooBig) return card != nullptr ? (on_card != nullptr ? on_card.get() : &none) : nullptr;
	}
	const ThreeDModelPicture *pic = ObjectPictureOf(p);
	return pic != nullptr ? &pic->lights : nullptr;
}

/** The poses of a round of a creature's animation on the map (ThreeDMapPose()). */
static constexpr int MAP_POSES = 4;

/**
 * The frame of a creature's animation drawn on the map: one of MAP_POSES poses of its round, evenly through it (one that
 * does not go round: its first and its last among them). Each pose at each angle is a picture of its own; with its bones
 * a frame a tick -- the brown dragon's rest 156 of them, its flight 36 -- the map made a new picture every tick (the
 * player, 24. 10.: "why does it draw a thousand pictures? four pictures are enough for the flight"). The view from the
 * eyes draws them all.
 * @param figure the figure of the animation (GetThreeDFigure())
 * @param frame the frame it is at
 */
int ThreeDMapPose(std::string_view figure, int frame)
{
	const ThreeDVehicleObject *fig = GetThreeDFigure(figure);
	if (fig == nullptr || fig->frames <= MAP_POSES || frame <= 0) return frame;
	const int frames = fig->frames;
	frame = std::min(frame, frames - 1);
	if (!fig->loop) {
		const int step = (frame * (MAP_POSES - 1) + (frames - 1) / 2) / (frames - 1);
		return step * (frames - 1) / (MAP_POSES - 1);
	}
	return frame * MAP_POSES / frames * frames / MAP_POSES;
}

/**
 * The picture of a figure of the turned map at the angle of the view (AddThreeDFigureToViewport(); a figure on a
 * building, drawn among its triangles): its frame of the game's tick when it moves, its tile then drawn again as the
 * frame changes.
 * @param[out] height how tall it is, units of height
 * @param frame the frame to draw (one walking: by the way walked, three_d_walkers.h); -1 by the game's tick
 * @param yaw the angle of the view it is seen from (the preview beside an industry's window), NaN the map's
 * @param z the height it stands at, units, INT_MIN not known: its tile drawn again as high as a building may be
 * @param x,y where it stands, world units, when z is known
 * @param[out] up nullptr: the picture at the zoom asked for; else made coarser when it would be too big
 *                (FigurePictureZoom()), how many times coarser -- for the map, which draws its pixels doubled
 * @return the picture, or nullptr when the figure is not there
 */
/**
 * A vehicle standing as a figure of a building ("vozidlo:<record>|<set>", the new stadium's event: the fire Tatra on
 * the pitch): the vehicle of its package by its record's name, in the state of the set so named, standing empty -- none
 * of its crew (the player, 18. 10.: "on the pitch stands an empty Tatra, without a driver"). "+<file>=<node>" its state
 * by its add-ons instead: the first of its states that shows that node of each add-on so named and nothing of the others
 * (the wheelbarrow of the Special by the cowshed: its frame, empty); "^<degrees>" its front raised so much, leaning.
 * Or a piece of the shared loads standing so ("naklad:<piece>|<part>=<RRGGBB>"), its part in that colour.
 * @param[out] ev its object and state; its place, size and facing are the caller's
 * @return false: not such a name, or its package is not there
 */
bool GetThreeDStandingVehicle(std::string_view name, ThreeDEyeVehicle &ev)
{
	if (name.starts_with("naklad:")) {
		/* A piece of the shared loads standing on a yard ("naklad:<piece>|<part>=<RRGGBB>", the colleague's pallets of
		 * drums on the refinery's yard): its figure as the lorries carry it, in the state of its colour (the reading of
		 * the indices made it, ThreeDLoadPiece::own_colours), still. */
		name.remove_prefix(std::string_view("naklad:").size());
		const size_t bar = name.find('|');
		const ThreeDLoadPiece *piece = GetThreeDLoadPiece(name.substr(0, bar));
		const ThreeDVehicleObject *fig = piece != nullptr ? GetThreeDFigure(piece->figure, piece->package) : nullptr;
		if (fig == nullptr) return false;
		ev.obj = fig;
		ev.state = 0;
		ev.walk = 0;
		ev.pitch = 0;
		for (size_t at = bar; at != std::string_view::npos;) {
			const size_t next = name.find('|', at + 1);
			const std::string_view token = name.substr(at + 1, next == std::string_view::npos ? std::string_view::npos : next - at - 1);
			/* "#<label>" (eight hex digits): its colour as its table gives that cargo (the cargo waiting on a loading bay,
			 * GetThreeDStationCargo()). */
			if (token.starts_with('#')) {
				const std::optional<uint32_t> label = ParseInteger<uint32_t>(token.substr(1), 16);
				for (const auto &[l, step] : piece->colours) {
					if (label.has_value() && l == *label) ev.state = step;
				}
				at = next;
				continue;
			}
			const size_t eq = token.find('=');
			if (eq != std::string_view::npos && token.substr(0, eq) == piece->paint_part) {
				const std::optional<uint32_t> colour = ParseIndexColour(token.substr(eq + 1));
				for (const auto &[c, step] : piece->own_colours) {
					if (colour.has_value() && c == *colour) ev.state = step;
				}
			}
			at = next;
		}
		return true;
	}
	if (!name.starts_with("vozidlo:")) return false;
	name.remove_prefix(std::string_view("vozidlo:").size());
	size_t bar = name.find('|');
	const ThreeDVehicleObject *obj = GetThreeDVehicleObjectNamed(name.substr(0, bar));
	if (obj == nullptr) return false;
	/* Its sets, one of each layer it shows (the cab, the grille, the body), made one state as the GRF's layers are. */
	std::vector<int> steps;
	ThreeDParts wanted, addon_parts;
	bool by_addons = false;
	uint16_t true_colours = 0;
	bool worn = false;
	uint32_t worn_colour = 0;
	float worn_rust = 0;
	ev.pitch = 0;
	while (bar != std::string_view::npos) {
		const size_t next = name.find('|', bar + 1);
		const std::string_view token = name.substr(bar + 1, next == std::string_view::npos ? std::string_view::npos : next - bar - 1);
		if (token.starts_with('+')) {
			/* An add-on's node: its part, "<file>/<node>" (ThreeDVehicleObject::part_names). */
			const size_t eq = token.find('=');
			if (eq != std::string_view::npos) {
				const std::string part = fmt::format("{}/{}", token.substr(1, eq - 1), token.substr(eq + 1));
				auto it = std::ranges::find(obj->part_names, part);
				if (it != obj->part_names.end()) wanted.Set(static_cast<int>(it - obj->part_names.begin()));
				by_addons = true;
			}
		} else if (token.starts_with('^')) {
			ev.pitch = static_cast<float>(std::atof(std::string(token.substr(1)).c_str()));
		} else if (token.starts_with('*')) {
			/* "*<RRGGBB>,<RRGGBB>": in these colours of its set, as its configurator would paint it (callback 1C1,
			 * true_colour.h): the first over the body's details of its masks (0x60), the second over the cab's (0xC6) --
			 * the rescue helicopter, red and yellow (the player, 25. 12.: "pestrý žluto červený výrazné barvy záchranářský"). */
			TrueColourSet set;
			const std::string_view list = token.substr(1);
			const size_t comma = list.find(',');
			const uint8_t firsts[2] = {0x60, 0xC6};
			for (int k = 0; k < 2; k++) {
				const std::string_view hex = k == 0 ? list.substr(0, comma) : (comma == std::string_view::npos ? std::string_view() : list.substr(comma + 1));
				const std::optional<uint32_t> c = ParseInteger<uint32_t>(hex, 16);
				if (!c.has_value()) continue;
				TrueColourRange r;
				r.first = firsts[k];
				r.r = static_cast<uint8_t>(*c >> 16);
				r.g = static_cast<uint8_t>(*c >> 8);
				r.b = static_cast<uint8_t>(*c);
				/* The colour itself at the light grey of the helicopter's body (200), not lightened to pink. */
				r.light_start = 200;
				set.push_back(r);
			}
			if (!set.empty()) true_colours = InternTrueColourSet(set);
		} else if (token.starts_with('~')) {
			/* "~<RRGGBB>@<rust>": painted and rusted so ("vozidla" "barva", "rez"; PaintedStateOf()). */
			const size_t at = token.find('@');
			worn_colour = ParseInteger<uint32_t>(token.substr(1, at == std::string_view::npos ? std::string_view::npos : at - 1), 16).value_or(0);
			if (at != std::string_view::npos) worn_rust = static_cast<float>(std::atof(std::string(token.substr(at + 1)).c_str()));
			worn = true;
		} else {
			const int step = obj->StateNamed(token);
			if (step > 0) steps.push_back(step);
		}
		bar = next;
	}
	int state = obj->ComposeState(steps);
	if (by_addons) {
		/* The add-ons' parts: all but the crew's. */
		for (size_t k = 0; k < obj->part_names.size(); k++) {
			if (!obj->part_names[k].empty() && !obj->part_names[k].starts_with("posadk")) addon_parts.Set(static_cast<int>(k));
		}
		for (size_t k = 0; k < obj->states.size(); k++) {
			const ThreeDParts &p = obj->states[k].parts;
			if ((p.bits[0] & addon_parts.bits[0]) == wanted.bits[0] && (p.bits[1] & addon_parts.bits[1]) == wanted.bits[1]) {
				state = static_cast<int>(k + 1);
				break;
			}
		}
	}
	if (true_colours != 0) state = obj->ComposeState(state > 0 ? std::vector<int>{state} : std::vector<int>{}, true_colours);
	ev.obj = obj;
	ev.state = obj->EmptyStateOf(state);
	if (worn) ev.state = obj->PaintedStateOf(ev.state, worn_colour != 0 ? Colour(static_cast<uint8_t>(worn_colour >> 16), static_cast<uint8_t>(worn_colour >> 8), static_cast<uint8_t>(worn_colour)).data : 0, worn_rust);
	/* An animal that is the vehicle stands in its frames (BodyCode()). */
	ev.walk = obj->body.empty() ? 0 : BodyCode(*obj, 0, 1.0f, nullptr);
	if (_debug_misc_level >= 2) {
		const ThreeDParts parts = obj->PartsOf(ev.state);
		Debug(misc, 2, "3D standing vehicle {}: {} sets found, state {}, parts {:x}.{:x}", obj->name, steps.size(), ev.state, parts.bits[1], parts.bits[0]);
	}
	return true;
}

/**
 * A figure drawn on its tile in a frame of the game's tick: its tile drawn again when the frame changes
 * (_moving_figures_timer), as far as it reaches about.
 * @param ticks the ticks a frame of it is held
 * @param tall how tall it is, units of height
 * @param x,y where it stands, world units, when z is known
 * @param z the height it stands at, units, INT_MIN not known: its tile drawn again as high as a building may be
 */
static void NoteMovingFigure(TileIndex tile, int ticks, const ThreeDVehicleShape &shape, float scale, int tall, int x, int y, int z)
{
	const uint64_t step = TimerGameTick::counter / ticks;
	bool known = false;
	/* Where it stands, as far as it reaches about (drawn bigger on the map than it is, its scale), a little below
	 * its feet and above its head: where it reaches over as it moves. */
	const double rx = std::max(std::abs(shape.x0), std::abs(shape.x1)), ry = std::max(std::abs(shape.y0), std::abs(shape.y1));
	const double reach = std::hypot(rx, ry) * scale * OBJECT_UNITS_PER_METRE + 2;
	MovingFigure f{tile, ticks, step, INT_MIN, INT_MIN, x - reach, y - reach, x + reach, y + reach};
	if (z != INT_MIN) {
		f.z0 = z - TILE_HEIGHT;
		f.z1 = z + tall + TILE_HEIGHT;
	}
	for (MovingFigure &m : _moving_figures) {
		if (m.tile != tile) continue;
		if (m.ticks != ticks) continue;
		m.step = step;
		/* Two figures on one tile: the box of both, or the tile as high as a building when one is not known. */
		if (m.z0 == INT_MIN || f.z0 == INT_MIN) {
			m.z0 = INT_MIN;
		} else {
			m.z0 = std::min(m.z0, f.z0);
			m.z1 = std::max(m.z1, f.z1);
			m.x0 = std::min(m.x0, f.x0);
			m.y0 = std::min(m.y0, f.y0);
			m.x1 = std::max(m.x1, f.x1);
			m.y1 = std::max(m.y1, f.y1);
		}
		known = true;
	}
	if (!known) _moving_figures.push_back(f);
}

/**
 * A thing on the map that changes by the game's ticks of itself, not by a frame of a figure (a level crossing's
 * blinking lights, DrawThreeDCrossingPosts() of rail_cmd.cpp): its box drawn again when the ticks' step changes, as a
 * moving figure's (_moving_figures_timer).
 * @param ticks the ticks a step of it is held
 * @param x0,y0,x1,y1 the ground it is over, world units
 * @param z0,z1 the heights it is between, units
 */
void NoteThreeDBlinking(TileIndex tile, int ticks, double x0, double y0, double x1, double y1, int z0, int z1)
{
	const uint64_t step = TimerGameTick::counter / ticks;
	for (MovingFigure &m : _moving_figures) {
		if (m.tile != tile || m.ticks != ticks) continue;
		m.step = step;
		if (m.z0 != INT_MIN) {
			m.z0 = std::min(m.z0, z0);
			m.z1 = std::max(m.z1, z1);
			m.x0 = std::min(m.x0, x0);
			m.y0 = std::min(m.y0, y0);
			m.x1 = std::max(m.x1, x1);
			m.y1 = std::max(m.y1, y1);
		}
		return;
	}
	_moving_figures.push_back({tile, ticks, step, z0, z1, x0, y0, x1, y1});
}

/**
 * What a figure of the turned map is drawn as (GetThreeDFigurePicture()): what its picture is asked for by -- or the
 * card's drawing of it --, how tall it is; its tile drawn again as it moves, as there.
 * @param[out] later its picture not waited for: asked of the thread, the nearest made meanwhile (_object_picture_may_wait)
 * @return nothing when the figure is not there (or its frame is not read yet)
 */
static std::optional<PictureToMake> FigureRequest(std::string_view name, float scale, float facing, ZoomLevel zoom, TileIndex tile, uint32_t phase, int *height, int frame, float yaw, int z, int x, int y, int *up, bool &later, float side = FIGURE_PICTURE_SIDE, int state = 0, bool for_card = false, bool *not_yet = nullptr, bool no_wait = false, float along = 0.0f, int pitch = 0, int roll = 0)
{
	if (up != nullptr) *up = 0;
	later = false;
	if (not_yet != nullptr) *not_yet = false;
	if (std::isnan(yaw)) yaw = GetViewYaw();
	/* Drawn by the card, its shape and its bones not waited for either: made in the background, its place drawn again
	 * when they come (not_yet). The main thread read a horse's skeleton for the map, 0.3 s in the rig, 0.8 s on the
	 * phone (the player's test2: the frames stood as the purchase window was opened by the farm). */
	auto missing = [&]() -> std::optional<PictureToMake> {
		if (not_yet != nullptr && (for_card || no_wait)) *not_yet = true;
		return std::nullopt;
	};
	if (name.starts_with("vozidlo:") || name.starts_with("naklad:")) {
		/* A vehicle standing as a figure (or a piece of the loads): at its true size against the building, empty, still. */
		ThreeDEyeVehicle ev;
		if (!GetThreeDStandingVehicle(name, ev)) return std::nullopt;
		const bool for_eye = ViewportDrawingEye();
		const ThreeDParts parts = ev.obj->PartsOf(ev.state);
		const ThreeDVehicleShape *shape = for_eye || for_card || no_wait ? ev.obj->TryGetShape(0, parts) : ev.obj->GetShape(0, parts);
		if (shape == nullptr) return missing();
		if (up != nullptr) zoom = FigurePictureZoom(*shape, scale, zoom, *up, side);
		const float world_az = facing - 135.0f;
		later = for_eye;
		const int tall = std::max(1, static_cast<int>(std::lround(shape->z1 * scale * 8.0 / 3.0)));
		if (height != nullptr) *height = tall;
		/* An animal that is the vehicle (the horses of the Special 3D v4 by the farm's house, the colleague's "stoji"):
		 * standing in its frames, its tile drawn again as they change. */
		uint64_t walk = 0;
		if (!ev.obj->body.empty()) {
			walk = BodyCode(*ev.obj, 0, scale, nullptr, phase);
			const ThreeDVehicleObject *standing = GetThreeDFigure(ev.obj->body + "/" + std::string(BODY_GAITS[0]), ev.obj->package);
			if (standing != nullptr && standing->frames > 1 && tile != INVALID_TILE) NoteMovingFigure(tile, std::max(1, standing->frame_ticks), *shape, scale, tall, x, y, z);
		}
		return PictureRequest(ev.obj, scale, zoom, world_az + yaw, world_az, false, ev.state, 0, -1, 1.0f, 0, static_cast<int>(std::lround(ev.pitch)), 0, 0, 0.0f, walk);
	}
	const ThreeDVehicleObject *fig = GetThreeDFigure(name);
	if (fig == nullptr) return std::nullopt;
	const bool by_tick = frame < 0;
	if (by_tick) frame = fig->FrameAt(TimerGameTick::counter, phase);
	/* For the view from the eyes nothing is read now: its frame draws without the figure till it is read (TryGetShape()).
	 * Nor for a witch flying (three_d_witches.h): drawn again every tick, she comes as her frame is read and her picture
	 * made on the thread (the colleague's Marisa has 41 000 triangles a frame). */
	const bool for_eye = ViewportDrawingEye();
	later = for_eye || fig->frame_lights;
	/* Drawn by the card, a figure on bones posed by it (ThreeDCardFrame()): of its frame only the extent of its pose,
	 * no shape of it posed by the processor. */
	std::shared_ptr<const ThreeDBonesFrame> bones;
	const ThreeDVehicleShape *shape = nullptr;
	if (for_card && fig->OnBones() && ThreeDGpuPosesBones()) {
		if (ThreeDCardFrame(*fig, frame, true, bones, shape) == nullptr) return missing();
	} else {
		shape = later || for_card || no_wait ? fig->TryGetShape(frame) : fig->GetShape(frame);
		/* A frame of its swaying by the tick not read yet (asked above): the nearest read stands in meanwhile, no place owed (NearestReadFrame()). */
		if (shape == nullptr && by_tick) {
			const int near = fig->NearestReadFrame(frame);
			if (near >= 0) {
				frame = near;
				shape = fig->TryGetShape(frame);
			}
		}
	}
	if (shape == nullptr) return missing();
	if (up != nullptr) zoom = FigurePictureZoom(*shape, scale, zoom, *up, side);
	/* A thing that turns: where in its turn it is, by the game's tick (its frames change after so many turns). */
	const int spin_step = fig->spin_ticks > 0 ? static_cast<int>((TimerGameTick::counter % fig->spin_ticks) * SPIN_STEPS / fig->spin_ticks) : 0;
	/* The angle as the vehicles count it: the front to the right of the picture at 0, along +x of the world at 135. */
	float world_az = facing - 135.0f;
	const int tall = std::max(1, static_cast<int>(std::lround(shape->z1 * scale * 8.0 / 3.0)));
	if (height != nullptr) *height = tall;
	if ((fig->spin_ticks > 0 || (by_tick && fig->frames > 1)) && tile != INVALID_TILE) {
		/* Its tile is drawn again as the picture changes: a frame, or a step of a turn (with a frame of its own too, the
		 * spit over the forest's fire with the animal chosen). */
		const int ticks = fig->spin_ticks > 0 ? std::max(1, fig->spin_ticks / SPIN_STEPS) : fig->frame_ticks;
		NoteMovingFigure(tile, ticks, *shape, scale, tall, x, y, z);
	}
	/* Its state: a tree's colours of its use (ThreeDVehicleObject::TreeState()). */
	return PictureRequest(fig, scale, zoom, world_az + yaw, world_az, false, state, frame, -1, 1.0f, spin_step, pitch, roll, 0, along, 0);
}

/** A picture asked for (PictureRequest()) as it is made: now, or not waited for (later, FigureRequest()). */
static const ThreeDModelPicture *RequestedPicture(PictureToMake p, bool later)
{
	_picture_asked_none = false;
	_object_picture_may_wait = later;
	const ThreeDModelPicture *pic = ObjectPictureOf(std::move(p));
	_object_picture_may_wait = false;
	return pic;
}

const ThreeDModelPicture *GetThreeDFigurePicture(std::string_view name, float scale, float facing, ZoomLevel zoom, TileIndex tile, uint32_t phase, int *height, int frame, float yaw, int z, int x, int y, int *up, int state)
{
	bool later = false, not_yet = false;
	/* Drawing the map its shape is not waited for: read in the background, a stand-in given (nothing), the building it
	 * stands on drawn again when it comes (ThreeDStandInsGiven()). The main thread read the shapes of the girls on the
	 * buildings of a view the card does not lay (a small view, the first frames: MakeThreeDPicturesAtOnce()). */
	const bool no_wait = _three_d_pictures_stand_in && !_three_d_load_at_once;
	std::optional<PictureToMake> p = FigureRequest(name, scale, facing, zoom, tile, phase, height, frame, yaw, z, x, y, up, later, FIGURE_PICTURE_SIDE, state, false, &not_yet, no_wait);
	if (not_yet) {
		_stand_ins_given++;
		return nullptr;
	}
	return p.has_value() ? RequestedPicture(std::move(*p), later) : nullptr;
}

/**
 * A figure of the turned map drawn by the card where the block's vehicles are (ViewportVehiclesOnCard(); the player,
 * 29. 10.: "go on with the GPU"): as GetThreeDFigurePicture() would have its picture, its shapes drawn there, no
 * picture made.
 * @param[out] card its shapes for the card; nullptr when not a pixel of it is seen, or something of it is not made yet
 *                  (a stand-in given, ThreeDStandInsGiven(): its place to be drawn again when it comes)
 * @return nothing: the figure is not there; false: bigger than the card draws one (its picture)
 */
std::optional<bool> GetThreeDFigureOnCard(std::string_view name, float scale, float facing, ZoomLevel zoom, TileIndex tile, uint32_t phase, int *height, int frame, float yaw, int z, int x, int y, int *up, std::shared_ptr<const ThreeDGpuStandingVehicle> &card)
{
	bool later = false, not_yet = false;
	card = nullptr;
	std::optional<PictureToMake> p = FigureRequest(name, scale, facing, zoom, tile, phase, height, frame, yaw, z, x, y, up, later, FIGURE_PICTURE_SIDE, 0, true, &not_yet);
	if (not_yet) {
		/* Its shape or its bones not read yet: nothing of it, the building drawn again when they come (a stand-in given). */
		_stand_ins_given++;
		OweUnknownFigurePlace(x, y, z);
		return true;
	}
	if (!p.has_value()) return std::nullopt;
	std::shared_ptr<const std::vector<ThreeDPictureLight>> lights;
	return CardVehicle(*p, card, lights) != CardMade::TooBig;
}

/**
 * A figure standing on the turned map (the girls at a bus stop): drawn from its object at the angle of the view,
 * lit as the vehicles, hung from where its feet stand, sorted by a small box about them. A figure that moves
 * ("animace") is drawn in its frame of the game's tick, and its tile is drawn again when the frame changes. Where the
 * card draws the block's vehicles it draws the figure too, from its shapes (CardVehicle()): what of it is not made yet
 * made in the background, nothing of it drawn till then, no picture.
 * @param name the figure's name in the index ("druh": "postava")
 * @param scale its size against true metres (the girls of a stop are drawn twice theirs, as their sprites are)
 * @param x,y,z where its feet stand, world units
 * @param facing the way it faces, degrees in the world: 0 along +x, 90 along +y (the colleague's renders' angles)
 * @param zoom the zoom of the view
 * @param tile the tile it stands on, drawn again when it moves
 * @param phase how many frames on it is from the others (a hash of its tile: the girls of a map do not all move at once)
 * @param state its state (a tree's colours of its use, ThreeDVehicleObject::TreeState()), 0 as it is
 * @return whether it was drawn so; else the caller draws its sprite
 */
bool AddThreeDFigureToViewport(std::string_view name, float scale, int x, int y, int z, float facing, ZoomLevel zoom, TileIndex tile, uint32_t phase, int frame, int state)
{
	return AddThreeDFigureToViewportInBox(name, scale, x, y, z, facing, zoom, tile, phase, frame, state, nullptr, 0.0f);
}

/**
 * A figure standing on the turned map as AddThreeDFigureToViewport(), in the box it fills -- not a small one about its
 * feet: each pixel of a thing long or wide (the wall of a lock, a leaf of its gate) laid by how near the box is there
 * (ThreeDGpuStandingItem::box), as the ship between the walls is by its own (the player, test3: "what is behind is
 * drawn on top, the gates, the ship through the lock's concrete").
 * @param box its box, world units, inclusive: xmin, ymin, zmin, xmax, ymax, zmax; nullptr the small one about its feet
 */
bool AddThreeDFigureToViewportInBox(std::string_view name, float scale, int x, int y, int z, float facing, ZoomLevel zoom, TileIndex tile, uint32_t phase, int frame, int state, const std::array<int, 6> *box, float along, int pitch, int roll)
{
	int height = 0, up = 0;
	bool later = false;
	/* Among the moving things of the turned view and far beside the piece drawn: nothing of it (TurnedMoverBesideFrame()
	 * of viewport.cpp), or its shapes were prepared for the card each frame it walked, the card laying nothing of it. */
	extern bool TurnedMoverBesideFrame(int x, int y, int z);
	if (box == nullptr && TurnedMoverBesideFrame(x, y, z)) return true;
	/* Drawn by the card with the block's vehicles, no picture of it (CardVehicle()), coarser a little sooner than a
	 * picture so that it is within what the card draws one in. */
	if (ViewportVehiclesOnCard()) {
		bool not_yet = false;
		std::optional<PictureToMake> p = FigureRequest(name, scale, facing, zoom, tile, phase, &height, frame, NAN, z, x, y, &up, later, THREE_D_GPU_VEHICLE_FRAME * 0.75f, state, true, &not_yet, false, along, pitch, roll);
		if (not_yet) {
			/* Its shape or its bones not read yet (read in the background): nothing of it till they come, its place drawn again then. */
			_stand_ins_given++;
			OweUnknownFigurePlace(x, y, z);
			return true;
		}
		if (!p.has_value()) return false;
		std::shared_ptr<const ThreeDGpuStandingVehicle> card;
		std::shared_ptr<const std::vector<ThreeDPictureLight>> lights;
		switch (CardVehicle(*p, card, lights)) {
			case CardMade::Drawn:
				if (card == nullptr) return false;
				if (box != nullptr) {
					AddTurnedVehicleOnCard(std::move(card), x, y, z, (*box)[0], (*box)[1], (*box)[2], (*box)[3], (*box)[4], (*box)[5], up);
				} else {
					AddTurnedVehicleOnCard(std::move(card), x, y, z, x - 1, y - 1, z, x + 1, y + 1, z + height, up);
				}
				return true;
			case CardMade::NotYet:
				/* A dragon's wings reach aside further than it is tall. */
				OweCardPlace(x, y, z, 2 * height + TILE_SIZE / 2, height);
				return true;
			case CardMade::TooBig:
				break;
		}
	}
	/* Its picture (bigger than the card draws one, or a pass without the card's vehicles): drawing the map its shape is
	 * not waited for either -- read in the background, its place drawn again when it comes. The main thread read the
	 * shapes of the trees and the figures itself (the player's test10, snimky.log: "tvar 70x 13381 ms", a frame of
	 * 14 s; the rig at night: FigureRequest() of DrawTile_Trees()). */
	bool shape_not_yet = false;
	std::optional<PictureToMake> p = FigureRequest(name, scale, facing, zoom, tile, phase, &height, frame, NAN, z, x, y, &up, later, FIGURE_PICTURE_SIDE, state, false, &shape_not_yet, _three_d_pictures_stand_in && !_three_d_load_at_once, along, pitch, roll);
	if (shape_not_yet) {
		_stand_ins_given++;
		OweUnknownFigurePlace(x, y, z);
		return true;
	}
	if (!p.has_value()) return false;
	const ThreeDModelPicture *pic = nullptr;
	{
		AutoRestoreBackup none_owed(_picture_none_owed, true);
		pic = RequestedPicture(std::move(*p), later);
	}
	if (pic == nullptr && _picture_asked_none) {
		/* Its first picture at the zoom made by the thread (ObjectPictureOf()): nothing of it till then, its place drawn again. */
		OweCardPlace(x, y, z, TILE_SIZE / 2 + height, height);
		return true;
	}
	if (pic == nullptr) return false;
	if (box != nullptr) {
		AddTurnedVehiclePicture(pic, x, y, z, (*box)[0], (*box)[1], (*box)[2], (*box)[3], (*box)[4], (*box)[5], up);
	} else {
		AddTurnedVehiclePicture(pic, x, y, z, x - 1, y - 1, z, x + 1, y + 1, z + height, up);
	}
	return true;
}

/**
 * The picture of a plant standing on a building or a field ("rostliny", three_d_objects.h) at the angle of the view:
 * a figure that never moves, its angles to the view and to the light in steps of PLANT_STEP degrees, so that the
 * hundreds of plants of a field share a few pictures (a plant looks about the same from a few degrees aside).
 * @param stretch its height against its width
 * @param[out] height how tall it is, units of height
 * @param yaw the angle of the view it is seen from, NaN the map's
 */
/**
 * What the picture of a plant is asked for by (GetThreeDPlantPicture()), and how tall it is; nothing when it is not there.
 * @param no_wait its shape not waited for (drawn by the card): read in the background, not_yet set till it is -- the
 *                main thread read the plants' shapes for the card itself (the rig on the player's save: the plants of
 *                the farms and the fields, "tvar" of the player's diary of 18. 11., 1.3 s in 45 minutes)
 * @param[out] not_yet its shape not read yet (no_wait)
 */
static std::optional<PictureToMake> PlantRequest(std::string_view name, float scale, float stretch, float facing, ZoomLevel zoom, int *height, float yaw, bool &later, const float *rise, bool no_wait = false, bool *not_yet = nullptr)
{
	static constexpr float PLANT_STEP = 10.0f;
	if (not_yet != nullptr) *not_yet = false;
	const ThreeDVehicleObject *plant = GetThreeDFigure(name);
	if (plant == nullptr) return std::nullopt;
	later = ViewportDrawingEye();
	const ThreeDVehicleShape *shape = later || no_wait ? plant->TryGetShape(0) : plant->GetShape(0);
	if (shape == nullptr) {
		if (no_wait && not_yet != nullptr && !plant->ShapeTried()) *not_yet = true;
		return std::nullopt;
	}
	if (std::isnan(yaw)) yaw = GetViewYaw();
	float world_az = std::round((facing - 135.0f) / PLANT_STEP) * PLANT_STEP;
	float cam_az = std::round((facing - 135.0f + yaw) / PLANT_STEP) * PLANT_STEP;
	/* Sizes in steps of a twentieth: the plants of a list are each a little other. */
	scale = std::max(0.05f, std::round(scale * 20.0f) / 20.0f);
	stretch = std::max(0.05f, std::round(stretch * 20.0f) / 20.0f);
	if (height != nullptr) *height = std::max(1, static_cast<int>(std::lround(shape->z1 * scale * stretch * 8.0 / 3.0)));
	/* On a slope leaning with it (ThreeDObjectFigure::rise): its front up as the ground rises along its facing, its left
	 * side down as it falls across, in steps of 2 degrees as the vehicles on the map (VehicleSlopePitch()). */
	int pitch = 0, roll = 0;
	if (rise != nullptr && (rise[0] != 0 || rise[1] != 0)) {
		const double a = facing * M_PI / 180.0;
		const double along = rise[0] * std::cos(a) + rise[1] * std::sin(a), across = -rise[0] * std::sin(a) + rise[1] * std::cos(a);
		pitch = 2 * static_cast<int>(std::lround(std::atan(along) * 180.0 / M_PI / 2.0));
		roll = -2 * static_cast<int>(std::lround(std::atan(across) * 180.0 / M_PI / 2.0));
	}
	return PictureRequest(plant, scale, zoom, cam_az, world_az, false, 0, 0, -1, stretch, 0, pitch, roll, 0, 0.0f, 0);
}

const ThreeDModelPicture *GetThreeDPlantPicture(std::string_view name, float scale, float stretch, float facing, ZoomLevel zoom, int *height, float yaw, const float *rise)
{
	bool later = false, not_yet = false;
	/* Drawing the map its shape is not waited for, as a figure's (GetThreeDFigurePicture()). */
	std::optional<PictureToMake> p = PlantRequest(name, scale, stretch, facing, zoom, height, yaw, later, rise, _three_d_pictures_stand_in && !_three_d_load_at_once, &not_yet);
	if (not_yet) {
		_stand_ins_given++;
		return nullptr;
	}
	return p.has_value() ? RequestedPicture(std::move(*p), later) : nullptr;
}

/**
 * A plant of the turned map drawn by the card (ViewportVehiclesOnCard()), as GetThreeDPlantPicture() would have its
 * picture: the hundreds of a field share a few, kept on the card by what they look like.
 * @param[out] card its shapes for the card; nullptr when not a pixel of it is seen, or something of it is not made yet
 *                  (a stand-in given, ThreeDStandInsGiven(): its place to be drawn again when it comes)
 * @return nothing: the plant is not there; false: bigger than the card draws one (its picture)
 */
std::optional<bool> GetThreeDPlantOnCard(std::string_view name, float scale, float stretch, float facing, ZoomLevel zoom, int *height, float yaw, std::shared_ptr<const ThreeDGpuStandingVehicle> &card, const float *rise)
{
	bool later = false, not_yet = false;
	card = nullptr;
	std::optional<PictureToMake> p = PlantRequest(name, scale, stretch, facing, zoom, height, yaw, later, rise, true, &not_yet);
	if (not_yet) {
		/* Its shape read in the background: nothing of it till then, its place drawn again when it comes. */
		_stand_ins_given++;
		return true;
	}
	if (!p.has_value()) return std::nullopt;
	std::shared_ptr<const std::vector<ThreeDPictureLight>> lights;
	return CardVehicle(*p, card, lights) != CardMade::TooBig;
}

/**
 * A thing in the hands of the walker of the view from the first person ("predmet" of the indices, the colleague's
 * hammer, hra/3d/PROSBA-PREDMETY-KLADIVO-TRUHLA.md; his bow, crossbow and swords, hra/3d/LUK-SIP-PRO-HRU.md; the
 * player: "the game swings it, we need only the models"): drawn over the picture from its eyes, in perspective and
 * lit from its normals, as it is held (ThreeDHold):
 *  - swung, a hammer or a sword: at the bottom right as a right hand holds it by its grip ("uchyt"), the handle along
 *    its +z leaning forward, a striking face or an edge ahead; a swing turns it about the line through the hand
 *    across the view: back and up as it is raised, forward and down as it strikes;
 *  - a bow: upright in the left hand a little left of the middle, its string to the eye (-x), the arrow on the string
 *    flying along +x ahead, the top of it leaning a little to the right;
 *  - a crossbow: at the right shoulder below the eye, along the look, its bolt in the groove.
 * The arrow or the bolt on it (loaded) is drawn with it, its origin at the nock. Its triangles on the picture, to be
 * drawn (DrawThreeDHeldThing(), or by the graphics card) where the thing is nearer, its depth kept there so that the
 * night's lights behind it stay behind it -- 1 over the distance ahead in world units.
 * @param held what is held and how
 * @param focal pixels of the picture across, for a unit across at a unit ahead
 * @param[out] out its triangles, added
 */
void ThreeDHeldThingTriangles(const ThreeDHeldThing &held, int width, int height, double focal, std::vector<ThreeDHeldTriangle> &out)
{
	if (held.raise <= 0.0f || held.thing.empty() || width <= 0 || height <= 0) return;
	const ThreeDVehicleObject *obj = GetThreeDFigure(held.thing);
	if (obj == nullptr) return;
	const ThreeDVehicleShape *shape = obj->GetShape(held.frame);
	if (shape == nullptr || shape->tri.empty()) return;

	/* The eye: x to the right, y up, z ahead, metres. A point of the thing's frame goes to the eye along its axes,
	 * ax, ay and az, from where its grip is held, at the hand. */
	struct V { float x, y, z; };
	auto unit = [](V v) {
		const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
		return V{v.x / l, v.y / l, v.z / l};
	};
	V ax{1, 0, 0}, ay{0, 1, 0}, az{0, 0, 1}, hand{0, 0, 0};
	const float lowered = 1.0f - held.raise; // lower while it is taken out or put away
	float swing_c = 1, swing_s = 0;          // a swing, about the hand's line across
	switch (held.hold) {
		case ThreeDHold::Swung: {
			/* At rest the handle leans forward and a little to the left, a striking face ahead; the hand at the
			 * bottom right. Striking, the arms go forward and up with it, so that the head comes down before the eyes. */
			az = unit({-0.12f, 0.62f, 0.75f});
			ax = V{0.1f, 0.0f, 1.0f};
			const float d = ax.x * az.x + ax.y * az.y + ax.z * az.z;
			ax = unit({ax.x - d * az.x, ax.y - d * az.y, ax.z - d * az.z});
			ay = V{az.y * ax.z - az.z * ax.y, az.z * ax.x - az.x * ax.z, az.x * ax.y - az.y * ax.x};
			const float reach = std::clamp(held.swing / 70.0f, 0.0f, 1.0f);
			hand = V{0.40f - 0.12f * reach, -0.50f - lowered * 0.7f + 0.22f * reach, 0.52f + 0.30f * reach};
			const float a = held.swing * static_cast<float>(M_PI) / 180.0f;
			swing_c = std::cos(a);
			swing_s = std::sin(a);
			break;
		}
		case ThreeDHold::Bow: {
			/* Its +x ahead, +z up leaning right by the cant, +y (the side the arrow passes the grip) to the left; held
			 * at the left, brought before the eye as it is drawn, so that the arrow points at the dot in the middle. */
			const float d = std::clamp(held.drawn, 0.0f, 1.0f);
			const float cant = (25.0f - 15.0f * d) * static_cast<float>(M_PI) / 180.0f;
			ax = V{0.0f, 0.0f, 1.0f};
			az = V{std::sin(cant), std::cos(cant), 0.0f};
			ay = V{-std::cos(cant), std::sin(cant), 0.0f};
			hand = V{-0.24f + 0.17f * d, -0.20f + 0.12f * d - lowered * 0.8f, 0.70f + 0.05f * d - 0.05f * held.kick};
			break;
		}
		case ThreeDHold::Crossbow: {
			/* Its +x ahead along the look, +z up, +y to the left; the right hand at its grip below and right of the eye. */
			ax = V{0.0f, 0.0f, 1.0f};
			az = V{0.0f, 1.0f, 0.0f};
			ay = V{-1.0f, 0.0f, 0.0f};
			hand = V{0.12f, -0.22f - lowered * 0.7f + 0.02f * held.kick, 0.25f - 0.06f * held.kick};
			break;
		}
		case ThreeDHold::Shoulder: {
			/* As the crossbow, only further down, right and ahead: the tube is wide and long, and at the shoulder it
			 * would fill the picture. */
			ax = V{0.0f, 0.0f, 1.0f};
			az = V{0.0f, 1.0f, 0.0f};
			ay = V{-1.0f, 0.0f, 0.0f};
			hand = V{0.24f, -0.36f - lowered * 0.7f + 0.03f * held.kick, 0.45f - 0.08f * held.kick};
			break;
		}
		case ThreeDHold::Left: {
			/* A light: upright, leaning a little in towards the middle, its flame (where it is held from, its "svetlo")
			 * before the eye's lower left. */
			az = unit({0.12f, 0.98f, 0.10f});
			ax = V{0.0f, 0.0f, 1.0f};
			const float d = ax.x * az.x + ax.y * az.y + ax.z * az.z;
			ax = unit({ax.x - d * az.x, ax.y - d * az.y, ax.z - d * az.z});
			ay = V{az.y * ax.z - az.z * ax.y, az.z * ax.x - az.x * ax.z, az.x * ax.y - az.y * ax.x};
			hand = V{-0.40f, -0.20f - lowered * 0.9f, 0.80f};
			break;
		}
		case ThreeDHold::Rod: {
			/* A fishing rod: from the hand at the bottom right forward and up, a little in towards the middle, so that
			 * its tip is seen above the middle; its reel (+x) under it, a fish bending it down that way. Cast, it is
			 * swung back and up, then forward and down as the hook flies (the swing as a hammer's). */
			az = unit({-0.10f, 0.40f, 0.91f});
			ax = V{0.0f, -1.0f, 0.3f};
			const float d = ax.x * az.x + ax.y * az.y + ax.z * az.z;
			ax = unit({ax.x - d * az.x, ax.y - d * az.y, ax.z - d * az.z});
			ay = V{az.y * ax.z - az.z * ax.y, az.z * ax.x - az.x * ax.z, az.x * ax.y - az.y * ax.x};
			hand = V{0.34f, -0.44f - lowered * 0.7f, 0.50f};
			const float a = held.swing * static_cast<float>(M_PI) / 180.0f;
			swing_c = std::cos(a);
			swing_s = std::sin(a);
			break;
		}
	}
	/* A point of the thing (or a direction, without the grip and the hand), offset by where the loaded one sits,
	 * turned about its handle. */
	const float tw = held.hold == ThreeDHold::Swung ? held.twist * static_cast<float>(M_PI) / 180.0f : 0.0f, twc = std::cos(tw), tws = std::sin(tw);
	auto place = [&](float px, float py, float pz, bool point, const float *offset) {
		if (offset != nullptr) {
			px += offset[0];
			py += offset[1];
			pz += offset[2];
		}
		if (point) {
			px -= held.grip[0];
			py -= held.grip[1];
			pz -= held.grip[2];
		}
		const float qx = px * twc - py * tws, qy = px * tws + py * twc;
		px = qx;
		py = qy;
		V v{ax.x * px + ay.x * py + az.x * pz, ax.y * px + ay.y * py + az.y * pz, ax.z * px + ay.z * py + az.z * pz};
		v = V{v.x, v.y * swing_c - v.z * swing_s, v.y * swing_s + v.z * swing_c};
		if (point) v = V{v.x + hand.x, v.y + hand.y, v.z + hand.z};
		return v;
	};

	/* The light from above, a little left and behind the eye. */
	const V sun = unit({-0.45f, 0.75f, -0.5f});
	const float cx = width / 2.0f, cy = height / 2.0f, f = static_cast<float>(focal);
	/* A shape put before the eye by `to_eye` (a point of it, or a direction without where it is); `state` its paint (a
	 * fish's colour of its palette, its texture at the detail it is seen at). */
	auto add_by = [&](const ThreeDVehicleObject *o, const ThreeDVehicleShape *sh, int state, bool glows, const auto &to_eye) {
		const size_t n = sh->pos.size() / 3;
		std::vector<float> sx(n), sy(n), iz(n), light(n, 1.0f);
		const bool lit = !glows && sh->nrm.size() == sh->pos.size();
		float nearest = 1e9f;
		for (size_t i = 0; i < n; i++) {
			const V p = to_eye(sh->pos[i * 3], sh->pos[i * 3 + 1], sh->pos[i * 3 + 2], true);
			iz[i] = p.z > 0.02f ? 1.0f / p.z : -1.0f;
			sx[i] = cx + f * p.x * std::max(iz[i], 0.0f);
			sy[i] = cy - f * p.y * std::max(iz[i], 0.0f);
			if (p.z > 0.02f) nearest = std::min(nearest, p.z);
			if (lit) {
				const V q = to_eye(sh->nrm[i * 3], sh->nrm[i * 3 + 1], sh->nrm[i * 3 + 2], false);
				light[i] = 0.45f + 0.55f * std::max(0.0f, std::abs(q.x * sun.x + q.y * sun.y + q.z * sun.z));
			}
		}
		for (size_t t = 0; t + 2 < sh->tri.size(); t += 3) {
			const uint32_t c[3] = {sh->tri[t], sh->tri[t + 1], sh->tri[t + 2]};
			if (iz[c[0]] <= 0 || iz[c[1]] <= 0 || iz[c[2]] <= 0) continue; // behind the eye
			const int ti = t / 3 < sh->tri_tex.size() ? sh->tri_tex[t / 3] : 0;
			const ThreeDObjectTexture *tex = state != 0 ? GetThreeDEyeVehicleTexture(o, state, f / std::max(0.1f, nearest), ti) : o->GetTexture(0, ti);
			if (tex == nullptr) continue;
			ThreeDHeldTriangle &h = out.emplace_back();
			h.tex = tex;
			/* A material's own light (a flame): unshaded, brighter by it. */
			const uint32_t glow = sh->Glow(static_cast<size_t>(ti));
			for (int k = 0; k < 3; k++) {
				h.sx[k] = sx[c[k]];
				h.sy[k] = sy[c[k]];
				h.iz[k] = iz[c[k]];
				h.u[k] = sh->uv[c[k] * 2];
				h.v[k] = sh->uv[c[k] * 2 + 1];
				h.light[k] = glow != 0 ? 1.0f + std::max({Colour(glow).r, Colour(glow).g, Colour(glow).b}) / 255.0f : light[c[k]];
			}
			h.glow = glow != 0;
		}
	};
	auto add = [&](const ThreeDVehicleObject *o, const ThreeDVehicleShape *sh, const float *offset) {
		add_by(o, sh, 0, false, [&](float px, float py, float pz, bool point) { return place(px, py, pz, point, point ? offset : nullptr); });
	};
	if (!held.only_hanging) {
		add(obj, shape, nullptr);
		/* The arrow on the string, the bolt in the groove. */
		if (!held.loaded.empty()) {
			const ThreeDVehicleObject *missile = GetThreeDFigure(held.loaded);
			const ThreeDVehicleShape *ms = missile != nullptr ? missile->GetShape(0) : nullptr;
			if (ms != nullptr && !ms->tri.empty()) add(missile, ms, held.nock);
		}
	}
	if (!held.line) return;

	/* The fishing rod's line from its tip: down to what hangs on it, or out to the hook on the water, sagging a little
	 * between; a thin dark band of a pixel or two, in pieces so that it bends. */
	const V tip = place(held.tip[0], held.tip[1], held.tip[2], true, nullptr);
	const bool out_there = held.hanging.empty();
	if (out_there && !held.line_to_seen) return;
	const V end = out_there ? V{held.line_to[0], held.line_to[1], held.line_to[2]} : V{tip.x, tip.y - held.hang_m, tip.z};
	static const ThreeDObjectTexture line_colour = [] {
		ThreeDObjectTexture t;
		t.w = t.h = 1;
		t.px = {0xFF262420};
		return t;
	}();
	const float sag = out_there ? 0.06f * std::sqrt((end.x - tip.x) * (end.x - tip.x) + (end.y - tip.y) * (end.y - tip.y) + (end.z - tip.z) * (end.z - tip.z)) : 0.0f;
	const int pieces = out_there ? 16 : 1;
	const float half = std::max(0.6f, width / 1100.0f);
	auto line_point = [&](float t) { return V{tip.x + (end.x - tip.x) * t, tip.y + (end.y - tip.y) * t - sag * 4 * t * (1 - t), tip.z + (end.z - tip.z) * t}; };
	for (int k = 0; k < (held.only_hanging ? 0 : pieces); k++) {
		const V a = line_point(static_cast<float>(k) / pieces), b = line_point(static_cast<float>(k + 1) / pieces);
		if (a.z <= 0.05f || b.z <= 0.05f) continue;
		const float ax0 = cx + f * a.x / a.z, ay0 = cy - f * a.y / a.z, bx0 = cx + f * b.x / b.z, by0 = cy - f * b.y / b.z;
		float nx = -(by0 - ay0), ny = bx0 - ax0;
		const float len = std::sqrt(nx * nx + ny * ny);
		if (len < 1e-3f) continue;
		nx *= half / len;
		ny *= half / len;
		const float qx[4] = {ax0 - nx, ax0 + nx, bx0 + nx, bx0 - nx}, qy[4] = {ay0 - ny, ay0 + ny, by0 + ny, by0 - ny};
		const float qz[4] = {1.0f / a.z, 1.0f / a.z, 1.0f / b.z, 1.0f / b.z};
		for (const auto &tri : {std::array<int, 3>{0, 1, 2}, std::array<int, 3>{0, 2, 3}}) {
			ThreeDHeldTriangle &h = out.emplace_back();
			h.tex = &line_colour;
			for (int c = 0; c < 3; c++) {
				h.sx[c] = qx[tri[c]];
				h.sy[c] = qy[tri[c]];
				h.iz[c] = qz[tri[c]];
				h.u[c] = 0.5f;
				h.v[c] = 0.5f;
				h.light[c] = 1.0f;
			}
		}
	}
	if (out_there || held.skip_hanging) return;

	/* What hangs on it before the eyes, the line holding it there: the hook upright as it is; a fish head up by its
	 * mouth, its side to the eye (its +x up, its top to the right); one glowing at night by its own light. */
	const ThreeDVehicleObject *hung = GetThreeDFigure(held.hanging);
	const ThreeDVehicleShape *hs = hung != nullptr ? hung->GetShape(0) : nullptr;
	if (hs == nullptr || hs->tri.empty()) return;
	const V hx = held.hanging_fish ? V{0, 1, 0} : V{1, 0, 0};
	const V hy = held.hanging_fish ? V{0, 0, 1} : V{0, 0, -1};
	const V hz = held.hanging_fish ? V{1, 0, 0} : V{0, 1, 0};
	const float s = held.hanging_scale;
	add_by(hung, hs, held.hanging_state, held.hanging_glows && held.only_hanging, [&](float px, float py, float pz, bool point) {
		if (point) {
			px = (px - held.hanging_at[0]) * s;
			py = (py - held.hanging_at[1]) * s;
			pz = (pz - held.hanging_at[2]) * s;
		}
		V v{hx.x * px + hy.x * py + hz.x * pz, hx.y * px + hy.y * py + hz.y * pz, hx.z * px + hy.z * py + hz.z * pz};
		if (point) v = V{v.x + end.x, v.y + end.y, v.z + end.z};
		return v;
	});
}

/**
 * Draw the thing in the walker's hand (ThreeDHeldThingTriangles()) into the view from the eyes, over what is farther:
 * each pixel its texel in perspective, lit by its corners' light straight across the picture.
 * @return whether anything of it was drawn
 */
bool DrawThreeDHeldThing(const ThreeDHeldThing &held, uint32_t *dst, float *zb, int width, int height, double focal)
{
	std::vector<ThreeDHeldTriangle> tris;
	ThreeDHeldThingTriangles(held, width, height, focal, tris);
	const float to_world = 1.0f / static_cast<float>(OBJECT_UNITS_PER_METRE);
	bool drawn = false;
	for (const ThreeDHeldTriangle &h : tris) {
		const ThreeDObjectTexture *tex = h.tex;
		const float ax0 = h.sx[0], ay0 = h.sy[0], bx = h.sx[1], by = h.sy[1], qx = h.sx[2], qy = h.sy[2];
		const float area = (bx - ax0) * (qy - ay0) - (by - ay0) * (qx - ax0);
		if (std::abs(area) < 1e-6f) continue;
		const int x0 = std::max(0, static_cast<int>(std::floor(std::min({ax0, bx, qx})))), x1 = std::min(width - 1, static_cast<int>(std::ceil(std::max({ax0, bx, qx}))));
		const int y0 = std::max(0, static_cast<int>(std::floor(std::min({ay0, by, qy})))), y1 = std::min(height - 1, static_cast<int>(std::ceil(std::max({ay0, by, qy}))));
		const float inv = 1.0f / area;
		for (int py = y0; py <= y1; py++) {
			const float ry = py + 0.5f;
			for (int px = x0; px <= x1; px++) {
				const float rx = px + 0.5f;
				const float w0 = ((qx - bx) * (ry - by) - (qy - by) * (rx - bx)) * inv;
				const float w1 = ((ax0 - qx) * (ry - qy) - (ay0 - qy) * (rx - qx)) * inv;
				const float w2 = 1.0f - w0 - w1;
				if (w0 < 0 || w1 < 0 || w2 < 0) continue;
				/* Perspective: 1/z goes evenly across the picture, the texture's place over z with it. */
				const float z_inv = w0 * h.iz[0] + w1 * h.iz[1] + w2 * h.iz[2];
				const float near = z_inv * to_world;
				const size_t at = static_cast<size_t>(py) * width + px;
				if (near <= zb[at]) continue;
				const float u = (w0 * h.u[0] * h.iz[0] + w1 * h.u[1] * h.iz[1] + w2 * h.u[2] * h.iz[2]) / z_inv;
				const float v = (w0 * h.v[0] * h.iz[0] + w1 * h.v[1] * h.iz[1] + w2 * h.v[2] * h.iz[2]) / z_inv;
				const float uu = u - std::floor(u), vv = v - std::floor(v);
				const int tx = std::min(tex->w - 1, static_cast<int>(uu * tex->w)), ty = std::min(tex->h - 1, static_cast<int>(vv * tex->h));
				const uint32_t texel = tex->px[static_cast<size_t>(ty) * tex->w + tx];
				if (texel == 0) continue; // a hole in the texture
				const float k = h.glow ? h.light[0] : w0 * h.light[0] + w1 * h.light[1] + w2 * h.light[2];
				const Colour c(texel);
				dst[at] = Colour(static_cast<uint8_t>(std::min(255.0f, c.r * k)), static_cast<uint8_t>(std::min(255.0f, c.g * k)), static_cast<uint8_t>(std::min(255.0f, c.b * k))).data;
				zb[at] = near;
				drawn = true;
			}
		}
	}
	return drawn;
}

/**
 * The rig ('test3d pamet'): how much memory the pictures made of the 3D objects take -- those of the turned view
 * (ObjectPicture()), the textures painted for the view from the eyes, and the sprites of the eight directions in the
 * sprite cache (the view facing north, the lists, the depots), of all the sprite cache.
 */
std::string DescribeThreeDPictureMemory()
{
	auto mb = [](size_t b) { return b / (1024.0 * 1024.0); };
	size_t turned = 0;
	for (const auto &[key, e] : _object_pictures) turned += e.picture.pixels.capacity() * sizeof(uint32_t) + e.picture.lit.capacity() * sizeof(uint32_t);
	size_t painted = 0;
	{
		std::lock_guard lock(_eye_painted_mutex);
		for (const auto &[key, t] : _eye_painted) painted += t.px.capacity() * sizeof(uint32_t);
	}
	extern size_t GetThreeDObjectSpriteBytes(size_t &count);
	extern size_t GetSpriteCacheBytesUsed();
	size_t sprite_count = 0;
	const size_t sprites = GetThreeDObjectSpriteBytes(sprite_count);
	return fmt::format("obrazky: otoceny pohled {:.1f} MB ({} obrazku), lakovane textury pohledu z oci {:.1f} MB ({}), sprity 8 smeru v cache spritu {:.1f} MB ({} nactenych z {} pozadanych), cache spritu celkem {:.1f} MB z {} MB",
			mb(turned), _object_pictures.size(), mb(painted), _eye_painted.size(), mb(sprites), sprite_count, _object_sprites.size(), mb(GetSpriteCacheBytesUsed()), _settings_client.gui.sprite_cache_size_mb);
}

/**
 * The rig ('test3d kresli'): how long drawing the object of the first vehicle drawn from one takes at each zoom of the
 * map (RasterObject() at 30 degrees, its shape and textures made by the first drawing, which is not counted).
 */
std::string RigTimeThreeDObjectRaster(int times)
{
	const Vehicle *found = nullptr;
	const ThreeDVehicleObject *obj = nullptr;
	for (const Vehicle *v : Vehicle::Iterate()) {
		int piece = 0;
		obj = v->IsPrimaryVehicle() ? ThreeDVehicleObjectOf(v, &piece) : nullptr;
		if (obj != nullptr) {
			found = v;
			break;
		}
	}
	if (found == nullptr) return "no vehicle drawn from a 3D object";
	const int state = StateStep(obj, found->engine_type, found, EngineImageType::OnMap);
	std::string out = obj->name;
	times = std::clamp(times, 1, 1000);
	for (ZoomLevel zoom : {ZoomLevel::In16x, ZoomLevel::In8x, ZoomLevel::In4x, ZoomLevel::In2x, ZoomLevel::Normal}) {
		const float pxm = PXM_16X / (1 << to_underlying(zoom));
		ObjectRaster r;
		RasterObject(*obj, ObjectScale(obj), 30.0f, 30.0f, 1.0f, pxm, FadeAmount(obj, state), r, 0, RustTime(obj, state), 0, PaletteColour(obj, state), 1.0f, 0.0f, 0.0f, 0.0f, 0, state);
		const auto start = std::chrono::steady_clock::now();
		for (int i = 0; i < times; i++) {
			RasterObject(*obj, ObjectScale(obj), 30.0f, 30.0f, 1.0f, pxm, FadeAmount(obj, state), r, 0, RustTime(obj, state), 0, PaletteColour(obj, state), 1.0f, 0.0f, 0.0f, 0.0f, 0, state);
		}
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / times;
		out += fmt::format(", zoom {} ({}x{} px) {:.2f} ms", to_underlying(zoom), r.width, r.height, ms);
		/* The picture too, over grey (kresli_<object>_<zoom>.ppm where the game runs): to look at what each zoom draws. */
		if (auto f = FileHandle::Open(fmt::format("kresli_{}_{}.ppm", obj->name, to_underlying(zoom)), "wb"); f.has_value() && r.width > 0) {
			const std::string head = fmt::format("P6\n{} {}\n255\n", r.width, r.height);
			fwrite(head.data(), 1, head.size(), *f);
			std::vector<uint8_t> rgb;
			rgb.reserve(r.px.size() * 3);
			for (const Colour &c : r.px) {
				for (uint8_t v : {c.r, c.g, c.b}) rgb.push_back(static_cast<uint8_t>((v * c.a + 128 * (255 - c.a)) / 255));
			}
			fwrite(rgb.data(), 1, rgb.size(), *f);
		}
	}
	return out;
}

/** The rig: the objects' sprites made. */
std::string DescribeThreeDVehicleObjectSprites()
{
	std::string out = fmt::format("{} sprites asked for, {} pictures of the turned view", _object_sprites.size(), _object_pictures.size());
	for (const auto &[key, sprite] : _object_sprites) {
		out += fmt::format("\n  {} piece {} direction {}: sprite {}", std::get<0>(key)->name, std::get<1>(key), std::get<2>(key), sprite);
	}
	return out;
}

/**
 * The rig: a vehicle's object as a picture of its own, big, written as a PPM over grey ('test3d kresli').
 * @param az the angle the camera sees it at (ViewAzimuth()), degrees
 * @param pxm pixels to a metre
 * @param state its state (StateStep()): 0 as it is; -1 the states of the layers the rig set ('test3d stav <n> <n> ...')
 * @param lights its lights on (LIGHTS_FRONT, LIGHTS_BACK)
 * @param walked_m the way gone, metres: its crew that walks at the frames of it (WalkCode())
 */
bool WriteThreeDVehicleObjectPPM(EngineID engine, float az, float pxm, int state, int lights, const std::string &path, double walked_m)
{
	int piece = 0;
	const ThreeDVehicleObject *obj = GetThreeDVehicleObject(engine, &piece);
	if (obj == nullptr) return false;
	if (state < 0) {
		state = StateStep(obj, engine, nullptr, EngineImageType::Purchase);
	} else if (const uint64_t load = LoadCode(obj, {state}, nullptr, engine); load != 0) {
		/* A state of a load piece with its bed full, as the purchase list has it. */
		state = obj->ComposeState({state}, 0, load);
	}
	const uint64_t walk = WalkCode(obj, state, walked_m * UNITS_PER_METRE, 1.0f);
	ObjectRaster r;
	if (!RasterObject(*obj, 1.0f, az, az, 1.0f, pxm, FadeAmount(obj, state), r, 0, RustTime(obj, state), 0, PaletteColour(obj, state), 1.0f, 0, 0, 0, lights, state, walk)) return false;
	auto f = FileHandle::Open(path, "wb");
	if (!f.has_value()) return false;
	std::string head = fmt::format("P6\n{} {}\n255\n", r.width, r.height);
	fwrite(head.data(), 1, head.size(), *f);
	std::vector<uint8_t> row;
	for (size_t i = 0; i < r.px.size(); i++) {
		const Colour c = r.px[i];
		const int a = c.a;
		row.push_back(static_cast<uint8_t>((c.r * a + 96 * (255 - a)) / 255));
		row.push_back(static_cast<uint8_t>((c.g * a + 96 * (255 - a)) / 255));
		row.push_back(static_cast<uint8_t>((c.b * a + 104 * (255 - a)) / 255));
	}
	fwrite(row.data(), 1, row.size(), *f);
	return true;
}
