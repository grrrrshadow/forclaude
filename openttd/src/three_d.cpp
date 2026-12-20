/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file three_d.cpp The angle the map view is turned to, the turn of a world point, and how the player turns it (three_d.h). */

#include "stdafx.h"
#include "three_d.h"
#include "orbit_view.h"
#include "settings_type.h"
#include "gfx_func.h"
#include "landscape.h"
#include "slope_func.h"
#include "map_func.h"
#include "tile_map.h"
#include "bridge_map.h"
#include "tunnelbridge_map.h"
#include "window_func.h"
#include "window_gui.h"
#include "viewport_type.h"
#include "blitter/factory.hpp"
#include "zoom_func.h"
#include "core/math_func.hpp"

#include <algorithm>
#include <cmath>

#include "table/three_d_houses.h"

#include "safeguards.h"

/**
 * The boxes of a house of the original graphics, if it has a hand table.
 * @param house the id of the house's north tile
 * @return its table, or nullptr for a house without one (drawn as a billboard)
 */
const ThreeDHouse *GetThreeDHouse(HouseID house)
{
	for (const ThreeDHouse &h : _three_d_houses) {
		if (h.id == house) return &h;
	}
	return nullptr;
}

/** The parts of a house from GetThreeDHouse(): house->count boxes. */
const ThreeDPart *GetThreeDHouseParts(const ThreeDHouse *house)
{
	return _three_d_house_parts + house->first;
}

/**
 * The angle the map view is turned to, in degrees, -180 to 180: 0 is north
 * up, the game as it was; positive to the right. Past 180 it goes on at -180:
 * the view turns round and round without a stop (the player: the stops at
 * 180 either way were in the way).
 */
static float _view_yaw = 0.0f;
/** Cosine and sine of the yaw, the turn of the world about the pivot. */
static double _turn_c = 1.0, _turn_s = 0.0;
/** The pivot: the world point (world units, a tile is TILE_SIZE) the world is turned about. */
static double _pivot_x = 0.0, _pivot_y = 0.0;
/** Pixels of a middle-button drag not yet turned into a whole degree. */
static int _drag_remainder = 0;
/**
 * How far down the map view looks, degrees over the horizon (the player, 18. 11.: "pohled shora otáčení nahoru dolu
 * aspoň kousek, žádný orbitview jinou kamerou"): the game's own THREE_D_PITCH_DEFAULT, or a few steps more or less --
 * the map itself tipped, its ground and our 3D pictures seen so; the GRFs' pictures standing up as they are drawn.
 */
static float _view_pitch = THREE_D_PITCH_DEFAULT;
/** The ground along the screen's height and the heights, against the game's 30 degrees (ProjectTurnedF()): sin / sin 30, cos / cos 30. */
static double _pitch_ground = 1.0, _pitch_height = 1.0;
/** The pixels of a drag up or down not made a step of the tilt yet (TiltViewByDrag()). */
static int _tilt_remainder = 0;
/** Whether the middle button dragged up or down tips the map ('test3d naklon 0|1', 0 as before 18. 11.). */
bool _view_tilt_on = true;

/** Whether the 3D of this game is switched on at all (gui.three_d). */
bool ThreeDEnabled()
{
	return _settings_client.gui.three_d;
}

/** The angle the map view is turned to, in degrees, 0 to 360 (the drawing counts it that way round). */
float GetViewYaw()
{
	return _view_yaw < 0.0f ? _view_yaw + 360.0f : _view_yaw;
}

/** The angle as the player sees it: -180 to 180, positive to the right. */
float GetViewYawSigned()
{
	return _view_yaw;
}

/** Whether the map view is turned away from north at all: if it is, the second renderer draws it. */
bool IsViewTurned()
{
	return _view_yaw != 0.0f || _view_pitch != THREE_D_PITCH_DEFAULT;
}

/**
 * The map view's camera as one number, for what is kept of a view to know it is of the same camera: its angle and how
 * far down it looks (a tilt is no move of the view -- the card's ground and pictures of the view drawn for the old one).
 */
float GetViewCameraKey()
{
	return _view_yaw + 1000.0f * _view_pitch;
}

/** How far down the map view looks, degrees over the horizon (_view_pitch). */
float GetViewPitch()
{
	return _view_pitch;
}

/** The tilt of the map view as ProjectTurnedF() takes it: the ground along the screen's height and the heights, against the game's 30 degrees. */
void GetViewTilt(double &ground, double &height)
{
	ground = _pitch_ground;
	height = _pitch_height;
}

/** The sine and cosine of how far down the map view looks: the camera of the 3D pictures of the map (0.5 and 0.866 as the game draws). */
void GetViewPitchSinCos(float &s, float &c)
{
	const double a = _view_pitch * 3.14159265358979323846 / 180.0;
	s = static_cast<float>(std::sin(a));
	c = static_cast<float>(std::cos(a));
}

/**
 * Whether the main view is drawn by the second renderer: with the 3D on, at every angle, north too (the player,
 * 28. 10.: angle 0 is only another camera, "3D without the choice of the old way"). Not on 8 bpp, where the view
 * does not turn (SetViewYaw()).
 */
bool IsViewDrawnTurned()
{
	return ThreeDEnabled() && BlitterFactory::GetCurrentBlitter()->GetScreenDepth() == 32;
}

/**
 * Whether this viewport is drawn by the second renderer (IsViewDrawnTurned()): only the main view, the extra
 * viewports and the ones in vehicle windows keep facing north, drawn as the game drew them.
 * @param vp the viewport about to be drawn
 */
bool IsViewportTurned(const Viewport &vp)
{
	if (!IsViewDrawnTurned()) return false;
	const Window *w = FindWindowById(WindowClass::MainWindow, 0);
	return w != nullptr && w->viewport != nullptr && w->viewport.get() == &vp;
}

/**
 * Whether this viewport is turned away from north (IsViewportTurned() and IsViewTurned()): its points elsewhere on
 * the screen. Facing north the second renderer draws them where the game always did, so finding the tile under the
 * mouse, keeping the view on the map and marking what to repaint stay as they were.
 * @param vp the viewport
 */
bool IsViewportTurnedAway(const Viewport &vp)
{
	return IsViewTurned() && IsViewportTurned(vp);
}

/**
 * How many of the eight directions the view is turned by: a vehicle facing
 * direction d is drawn with its picture for direction (d - step) & 7.
 */
int TurnedDirectionStep()
{
	if (!IsViewTurned()) return 0;
	return static_cast<int>(std::lround(_view_yaw / 45.0f)) & 7;
}

/**
 * Turn a world point about the pivot by the yaw.
 * @param x,y the world point
 * @param[out] xr,yr the point of the turned world the game draws at the same place
 */
void TurnWorldPoint(double x, double y, double &xr, double &yr)
{
	double dx = x - _pivot_x, dy = y - _pivot_y;
	xr = _pivot_x + _turn_c * dx - _turn_s * dy;
	yr = _pivot_y + _turn_s * dx + _turn_c * dy;
}

/** The turn of the view: its cosine and sine, and the world point it turns about (TurnWorldPoint()). */
void GetViewTurn(double &c, double &s, double &px, double &py)
{
	c = _turn_c;
	s = _turn_s;
	px = _pivot_x;
	py = _pivot_y;
}

/** Facing north now: no turn, about the world's corner (what is kept of a small view does not change with the main view's pivot). */
ThreeDNorthCamera::ThreeDNorthCamera() : yaw(_view_yaw), pitch(_view_pitch), c(_turn_c), s(_turn_s), px(_pivot_x), py(_pivot_y), ground(_pitch_ground), height(_pitch_height)
{
	_view_yaw = 0.0f;
	_view_pitch = THREE_D_PITCH_DEFAULT;
	_pitch_ground = 1.0;
	_pitch_height = 1.0;
	_turn_c = 1.0;
	_turn_s = 0.0;
	_pivot_x = 0.0;
	_pivot_y = 0.0;
}

/** The main view's turn again. */
ThreeDNorthCamera::~ThreeDNorthCamera()
{
	_view_yaw = this->yaw;
	_view_pitch = this->pitch;
	_pitch_ground = this->ground;
	_pitch_height = this->height;
	_turn_c = this->c;
	_turn_s = this->s;
	_pivot_x = this->px;
	_pivot_y = this->py;
}

/**
 * Turn a point of the turned world back: the inverse of TurnWorldPoint().
 * @param xr,yr the point of the turned world
 * @param[out] x,y the world point
 */
void UnturnWorldPoint(double xr, double yr, double &x, double &y)
{
	double dx = xr - _pivot_x, dy = yr - _pivot_y;
	x = _pivot_x + _turn_c * dx + _turn_s * dy;
	y = _pivot_y - _turn_s * dx + _turn_c * dy;
}

/**
 * Where a world point is drawn in the turned view, in virtual screen
 * coordinates (RemapCoords() of the turned point), not rounded.
 */
void ProjectTurnedF(double x, double y, double z, double &vx, double &vy)
{
	double xr, yr;
	TurnWorldPoint(x, y, xr, yr);
	vx = (yr - xr) * 2 * ZOOM_BASE;
	vy = ((yr + xr) * _pitch_ground - z * _pitch_height) * ZOOM_BASE;
}

/** RemapCoords() of the turned view: where a world point is drawn. */
Point ProjectTurned(int x, int y, int z)
{
	double vx, vy;
	ProjectTurnedF(x, y, z, vx, vy);
	return {static_cast<int>(std::lround(vx)), static_cast<int>(std::lround(vy))};
}

/**
 * The world point at height z drawn at a virtual screen coordinate of the
 * turned view: the inverse of ProjectTurnedF() for a given z.
 */
void InverseTurnedFlatF(double vx, double vy, double z, double &x, double &y)
{
	double sum = (vy / ZOOM_BASE + z * _pitch_height) / _pitch_ground; // xr + yr
	double diff = vx / (2.0 * ZOOM_BASE);  // yr - xr
	double xr = (sum - diff) / 2, yr = (sum + diff) / 2;
	UnturnWorldPoint(xr, yr, x, y);
}

/** Where what is being marked dirty is (DirtyPlaceScope). */
static DirtyPlace _dirty_place;
/** For the rig (test3d smycka): how many places of each kind were marked dirty turned, and how big (pixels at the usual zoom). */
uint64_t _turned_dirty_count[3] = {};
double _turned_dirty_area[3] = {};

DirtyPlaceScope::DirtyPlaceScope(const DirtyPlace &place) : was(_dirty_place)
{
	_dirty_place = place;
}

DirtyPlaceScope::~DirtyPlaceScope()
{
	_dirty_place = this->was;
}

/** Whether what the game marks dirty now is a thing that moves and nothing about it (DirtyPlace::mover). */
bool DirtyPlaceIsMover()
{
	return _dirty_place.mover;
}

/** Whether what the game marks dirty now is a mover whose lights at night the card has (DirtyPlace::lights_told). */
bool DirtyPlaceLightsTold()
{
	return _dirty_place.lights_told;
}

/** Whether what the game marks dirty now is only a light on the ground (DirtyPlace::light_only). */
bool DirtyPlaceLightOnly()
{
	return _dirty_place.light_only;
}

/** Whether what the game marks dirty now is only what the processor draws over the card's picture (DirtyPlace::screen_only). */
bool DirtyPlaceIsScreenOnly()
{
	return _dirty_place.screen_only;
}

/**
 * Where a rectangle of the view facing north lands in the turned view: the
 * game marks what to repaint in the coordinates of the view facing north
 * (MarkAllViewportsDirty(): a vehicle that moved, a tile that changed), and
 * turned, those places are drawn elsewhere on the screen -- without this a
 * vehicle far from the pivot moved out of its old picture and was not drawn
 * at its new place until something else repainted it.
 *
 * Where the thing is in the world is known (DirtyPlaceScope): a box of the
 * world, its corners turned and projected; or a point it is drawn round, the
 * rectangle moved with the point. Not known: a point of the north view, taken
 * as a point of the ground, turned about the pivot and projected again. Its
 * height is not known then; it moves a point by at most twice its height either
 * way under the turn, so the rectangle grows by that much for anything up to
 * the heights vehicles fly at -- most of the screen at the usual zoom (the
 * player: the mouse jerky and everything slow while something moved).
 * @param[in,out] left,top,right,bottom the rectangle, virtual screen coordinates (ZoomLevel::Min)
 */
void TurnDirtyRect(int &left, int &top, int &right, int &bottom)
{
	double nl = std::numeric_limits<double>::infinity(), nt = nl, nr = -nl, nb = -nl;
	auto take = [&](double tx, double ty) {
		nl = std::min(nl, tx); nr = std::max(nr, tx);
		nt = std::min(nt, ty); nb = std::max(nb, ty);
	};
	const DirtyPlace &p = _dirty_place;
	double margin;
	if (p.kind == DirtyPlace::Kind::Box) {
		for (double x : {p.x0, p.x1}) {
			for (double y : {p.y0, p.y1}) {
				for (double z : {p.z0, p.z1}) {
					double tx, ty;
					ProjectTurnedF(x, y, z, tx, ty);
					take(tx, ty);
				}
			}
		}
		margin = 2 * ZOOM_BASE;
	} else if (p.kind == DirtyPlace::Kind::Anchored) {
		/* Drawn round its point in the turned view as round it in the north view (RemapCoords()). */
		const double nx = (p.ay - p.ax) * 2 * ZOOM_BASE, ny = (p.ax + p.ay - p.az) * ZOOM_BASE;
		double tx, ty;
		ProjectTurnedF(p.ax, p.ay, p.az, tx, ty);
		take(left + tx - nx, top + ty - ny);
		take(right + tx - nx, bottom + ty - ny);
		/* A step it made since it was drawn, and a round curve drawing it beside its point (round_track.cpp). */
		margin = 16 * ZOOM_BASE;
	} else {
		const double max_height = 256.0; // world units: higher than the ground and the aircraft go
		const double xs[2] = {static_cast<double>(left), static_cast<double>(right)};
		const double ys[2] = {static_cast<double>(top), static_cast<double>(bottom)};
		for (double vx : xs) {
			for (double vy : ys) {
				/* The ground point the north view draws here (the inverse of RemapCoords() at z = 0). */
				double sum = vy / ZOOM_BASE, diff = vx / (2.0 * ZOOM_BASE);
				double x = (sum - diff) / 2, y = (sum + diff) / 2;
				double tx, ty;
				ProjectTurnedF(x, y, 0, tx, ty);
				take(tx, ty);
			}
		}
		margin = 2 * max_height * ZOOM_BASE * std::max({1.0, _pitch_ground, _pitch_height});
	}
	left = static_cast<int>(std::floor(nl - margin));
	right = static_cast<int>(std::ceil(nr + margin));
	top = static_cast<int>(std::floor(nt - margin));
	bottom = static_cast<int>(std::ceil(nb + margin));
	_turned_dirty_count[to_underlying(p.kind)]++;
	_turned_dirty_area[to_underlying(p.kind)] += static_cast<double>(right - left) * (bottom - top) / (ZOOM_BASE * ZOOM_BASE);
}

/**
 * The world point under a virtual screen coordinate of the turned view, with
 * the height of the ground taken in, the way InverseRemapCoords2() does it for
 * the view facing north: walk down from the top of the world and stop where
 * the line of sight first meets the ground.
 * @param x,y the virtual screen coordinate
 * @param clamp_to_map clamp the result to the map
 */
Point InverseRemapCoordsTurned(int x, int y, bool clamp_to_map)
{
	const int max_x = Map::MaxX() * TILE_SIZE - 1;
	const int max_y = Map::MaxY() * TILE_SIZE - 1;
	int top = _settings_game.construction.map_height_limit * TILE_HEIGHT;
	Point pt{};
	for (int z = top; ; z -= TILE_HEIGHT / 2) {
		if (z < 0) z = 0;
		double wx, wy;
		InverseTurnedFlatF(x, y, z, wx, wy);
		pt.x = static_cast<int>(std::floor(wx));
		pt.y = static_cast<int>(std::floor(wy));
		int ground;
		if (pt.x >= 0 && pt.x <= max_x && pt.y >= 0 && pt.y <= max_y) {
			ground = GetSlopePixelZ(pt.x, pt.y);
		} else {
			ground = GetSlopePixelZOutsideMap(pt.x, pt.y);
		}
		if (ground >= z || z == 0) break;
	}
	if (clamp_to_map) {
		pt.x = Clamp(pt.x, 0, max_x);
		pt.y = Clamp(pt.y, 0, max_y);
	}
	return pt;
}

/**
 * How high over its lowest corner the ground of a tile of a slope is at a point of it: the game's GetPartialPixelZ()
 * without its whole steps. The game counts heights in whole units, so a slope is stairs to it, a step each two units
 * along (0.6 m from the eyes): what took its height walked up them -- the dog in the air and in the ground by turns, the
 * cars rocking and half a tyre deep, our grass on a field in strips (the player, test4: "the stairs are on the slope of
 * the field too, the field is of strips"). These are the planes the ground is drawn by (its corners, and its middle
 * where it folds).
 * @param x,y the point within the tile, 0 to TILE_SIZE
 * @param corners its slope
 */
double GetPartialZF(double x, double y, Slope corners)
{
	static constexpr double T = TILE_SIZE, H = TILE_HEIGHT;
	if (IsHalftileSlope(corners)) {
		/* A foundation on half the tile at a corner: that half at the top (GetPartialPixelZ()). */
		bool top = false;
		switch (GetHalftileSlopeCorner(corners)) {
			case CORNER_W: top = x > y; break;
			case CORNER_S: top = x + y >= T; break;
			case CORNER_E: top = x <= y; break;
			case CORNER_N: top = x + y < T; break;
			default: break;
		}
		if (top) return GetSlopeMaxPixelZ(corners);
	}
	switch (RemoveHalftileSlope(corners)) {
		case SLOPE_FLAT: return 0;
		/* One corner up. */
		case SLOPE_N: return std::max(0.0, (T - x - y) / 2);
		case SLOPE_E: return std::max(0.0, (y - x) / 2);
		case SLOPE_S: return std::max(0.0, (x + y - T) / 2);
		case SLOPE_W: return std::max(0.0, (x - y) / 2);
		/* Two corners next to each other. */
		case SLOPE_NE: return (T - x) / 2;
		case SLOPE_SE: return y / 2;
		case SLOPE_SW: return x / 2;
		case SLOPE_NW: return (T - y) / 2;
		/* Three corners. */
		case SLOPE_ENW: return H - std::max(0.0, (x + y - T) / 2);
		case SLOPE_SEN: return H - std::max(0.0, (x - y) / 2);
		case SLOPE_WSE: return H - std::max(0.0, (T - x - y) / 2);
		case SLOPE_NWS: return H - std::max(0.0, (y - x) / 2);
		/* Two corners across. */
		case SLOPE_NS: return std::abs(T - x - y) / 2;
		case SLOPE_EW: return std::abs(x - y) / 2;
		case SLOPE_ELEVATED: return H;
		/* Steep: the top two levels up. */
		case SLOPE_STEEP_N: return (2 * T - x - y) / 2;
		case SLOPE_STEEP_E: return (T + y - x) / 2;
		case SLOPE_STEEP_S: return (x + y) / 2;
		case SLOPE_STEEP_W: return (T + x - y) / 2;
		default: return 0;
	}
}

/**
 * The height of the ground at a world point, units of height, without the game's whole steps: its tile's slope on its
 * foundation (GetFoundationPixelSlope(): a road's or a track's, a house's levelled) as its plane (GetPartialZF()).
 * Where the game has it otherwise by more than its rounding (a bridge's ramp, a tunnel's mouth, what a tile's own
 * rules say), the game's (GetSlopePixelZ()).
 * @param ground_vehicle as GetSlopePixelZ()'s: the way a vehicle on the ground goes
 */
double GroundZF(double x, double y, bool ground_vehicle)
{
	const int max_x = static_cast<int>(Map::SizeX() * TILE_SIZE) - 1, max_y = static_cast<int>(Map::SizeY() * TILE_SIZE) - 1;
	x = std::clamp(x, 0.0, max_x + 0.999);
	y = std::clamp(y, 0.0, max_y + 0.999);
	const int ix = std::min(static_cast<int>(x), max_x), iy = std::min(static_cast<int>(y), max_y);
	const double game = GetSlopePixelZ(ix, iy, ground_vehicle);
	const TileIndex tile = TileVirtXY(ix, iy);
	auto [slope, z] = GetFoundationPixelSlope(tile);
	/* The ramp of a bridge's end on level land, as a vehicle goes up it (GetSlopePixelZ_TunnelBridge()): its plane over
	 * the whole tile. The land's own plane is level, the game's goes up by whole units -- level till it differed by
	 * more than one, then the game's at once, two units up: the walker steps up at most one and a half, it stood at
	 * the foot of the ramp (the player, 20. 12.: "on a bridge built on the level I cannot walk, I do not get up on
	 * it"; between slopes the end is levelled on a foundation, there it walked). */
	if (ground_vehicle && IsTileType(tile, TileType::TunnelBridge) && IsBridge(tile) && GetTileSlope(tile) == SLOPE_FLAT) {
		switch (GetTunnelBridgeDirection(tile)) {
			case DiagDirection::NE: slope = SLOPE_NE; break;
			case DiagDirection::SE: slope = SLOPE_SE; break;
			case DiagDirection::SW: slope = SLOPE_SW; break;
			case DiagDirection::NW: slope = SLOPE_NW; break;
			default: break;
		}
	}
	const double own = z + GetPartialZF(x - TileX(tile) * static_cast<double>(TILE_SIZE), y - TileY(tile) * static_cast<double>(TILE_SIZE), slope);
	return std::abs(own - game) <= 1.0 ? own : game;
}

/**
 * The surface a vehicle at a height drives on at a world point: the deck of a bridge over the point when the vehicle is
 * up on it or on its ramp (over a level under the deck), else the ground (GroundZF()). A car's front over the bridge's
 * first tile, its back still on the ramp, was tipped by the land under the bridge (the player, test5: "the car falls
 * through on the first tile of the bridge, goes down the slope, on the next tile it goes on the bridge").
 * @param at_z the vehicle's height, units (Vehicle::z_pos)
 */
double DrivenGroundZF(double x, double y, int at_z)
{
	const int max_x = static_cast<int>(Map::SizeX() * TILE_SIZE) - 1, max_y = static_cast<int>(Map::SizeY() * TILE_SIZE) - 1;
	const TileIndex tile = TileVirtXY(std::clamp(static_cast<int>(x), 0, max_x), std::clamp(static_cast<int>(y), 0, max_y));
	if (IsBridgeAbove(tile)) {
		const int deck = GetBridgePixelHeight(GetSouthernBridgeEnd(tile));
		if (at_z > deck - static_cast<int>(TILE_HEIGHT)) return deck;
	}
	return GroundZF(x, y, true);
}

/**
 * The ground point drawn at a virtual screen coordinate of the turned view, not rounded, and its height: the line of
 * sight walked down from the top of the world to where it first meets the ground (InverseRemapCoordsTurned()), then the
 * height of the ground there taken a few times over.
 * @param vx,vy the virtual screen coordinate
 * @param[out] x,y,z the ground point
 */
static void InverseTurnedGroundF(double vx, double vy, double &x, double &y, double &z)
{
	const int max_x = Map::MaxX() * TILE_SIZE - 1;
	const int max_y = Map::MaxY() * TILE_SIZE - 1;
	auto ground = [&](double wx, double wy) {
		const int ix = static_cast<int>(std::floor(wx)), iy = static_cast<int>(std::floor(wy));
		return ix >= 0 && ix <= max_x && iy >= 0 && iy <= max_y ? GetSlopePixelZ(ix, iy) : GetSlopePixelZOutsideMap(ix, iy);
	};
	for (int top = _settings_game.construction.map_height_limit * TILE_HEIGHT, level = top; ; level -= TILE_HEIGHT / 2) {
		z = std::max(level, 0);
		InverseTurnedFlatF(vx, vy, z, x, y);
		if (ground(x, y) >= z || z == 0) break;
	}
	for (int i = 0; i < 4; i++) {
		z = ground(x, y);
		InverseTurnedFlatF(vx, vy, z, x, y);
	}
}

/**
 * Turn the map view to an angle. An angle within a tenth of a degree of north
 * is north: the usual drawing path, to the pixel. The ground point under the
 * middle of the main view becomes the pivot and stays under the middle -- the
 * point of the ground seen there, at its height (the player, test3: "the middle
 * of the turn does not change with the zoom, then it turns badly zoomed in, the
 * middle is somewhere far"): the point at height 0 under the middle was the
 * ground's height / sqrt 2 off it, tiles on hills, out of a view zoomed in.
 * @param degrees the angle, any value; taken modulo 360
 */
void SetViewYaw(float degrees)
{
	if (!ThreeDEnabled() || BlitterFactory::GetCurrentBlitter()->GetScreenDepth() != 32) degrees = 0.0f;
	float yaw = std::fmod(degrees, 360.0f);
	if (yaw > 180.0f) yaw -= 360.0f;
	if (yaw < -180.0f) yaw += 360.0f;
	if (std::abs(yaw) < 0.1f) yaw = 0.0f;
	if (yaw == _view_yaw) return;

	Window *w = FindWindowById(WindowClass::MainWindow, 0);
	ViewportData *vp = (w != nullptr) ? w->viewport.get() : nullptr;
	double wx = _pivot_x, wy = _pivot_y, wz = 0;
	if (vp != nullptr) {
		/* The ground point under the middle of the screen, in the turn so far, at the height of the ground there. */
		InverseTurnedGroundF(vp->dest_scrollpos_x + vp->virtual_width / 2, vp->dest_scrollpos_y + vp->virtual_height / 2, wx, wy, wz);
	}

	_view_yaw = yaw;
	double a = yaw * 3.14159265358979323846 / 180.0;
	_turn_c = std::cos(a);
	_turn_s = std::sin(a);
	_pivot_x = wx;
	_pivot_y = wy;

	if (vp != nullptr) {
		/* The pivot is drawn where it always was; put it back under the middle. */
		double vx, vy;
		ProjectTurnedF(wx, wy, wz, vx, vy);
		int mask = ScaleByZoom(-1, vp->zoom);
		vp->dest_scrollpos_x = vp->scrollpos_x = (static_cast<int>(std::lround(vx)) - vp->virtual_width / 2) & mask;
		vp->dest_scrollpos_y = vp->scrollpos_y = (static_cast<int>(std::lround(vy)) - vp->virtual_height / 2) & mask;
	}
	MarkWholeScreenDirty();
}

/**
 * Turn the map view on by an angle.
 * @param degrees how far, positive to the right (clockwise seen from above)
 */
void RotateView(float degrees)
{
	if (!ThreeDEnabled()) return;
	SetViewYaw(_view_yaw + degrees);
}

/**
 * Turn the map view by a drag of the middle mouse button: THREE_D_DRAG_PIXELS_PER_DEG
 * pixels sideways make a degree, the rest is kept for the next move.
 * @param pixels how far the mouse moved sideways since the last call
 */
void RotateViewByDrag(int pixels)
{
	if (!ThreeDEnabled()) return;
	_drag_remainder += pixels;
	int degrees = _drag_remainder / THREE_D_DRAG_PIXELS_PER_DEG;
	if (degrees == 0) return;
	_drag_remainder -= degrees * THREE_D_DRAG_PIXELS_PER_DEG;
	RotateView(static_cast<float>(degrees));
}

/**
 * Tip the map view up or down (_view_pitch): to a step of THREE_D_PITCH_STEP between THREE_D_PITCH_MIN and
 * THREE_D_PITCH_MAX. The ground point under the middle of the main view stays under it, as SetViewYaw() keeps it;
 * what is kept of the view knows its camera (GetViewCameraKey()) and is drawn again.
 * @param degrees how far down it looks, degrees over the horizon
 */
void SetViewPitch(float degrees)
{
	if (!ThreeDEnabled() || BlitterFactory::GetCurrentBlitter()->GetScreenDepth() != 32) degrees = THREE_D_PITCH_DEFAULT;
	float pitch = std::round(std::clamp(degrees, THREE_D_PITCH_MIN, THREE_D_PITCH_MAX) / THREE_D_PITCH_STEP) * THREE_D_PITCH_STEP;
	if (pitch == _view_pitch) return;

	Window *w = FindWindowById(WindowClass::MainWindow, 0);
	ViewportData *vp = (w != nullptr) ? w->viewport.get() : nullptr;
	double wx = _pivot_x, wy = _pivot_y, wz = 0;
	if (vp != nullptr) InverseTurnedGroundF(vp->dest_scrollpos_x + vp->virtual_width / 2, vp->dest_scrollpos_y + vp->virtual_height / 2, wx, wy, wz);

	_view_pitch = pitch;
	const double a = pitch * 3.14159265358979323846 / 180.0;
	_pitch_ground = std::sin(a) / 0.5;
	_pitch_height = std::cos(a) / std::cos(3.14159265358979323846 / 6.0);
	if (pitch == THREE_D_PITCH_DEFAULT) _pitch_ground = _pitch_height = 1.0;

	if (vp != nullptr) {
		double vx, vy;
		ProjectTurnedF(wx, wy, wz, vx, vy);
		int mask = ScaleByZoom(-1, vp->zoom);
		vp->dest_scrollpos_x = vp->scrollpos_x = (static_cast<int>(std::lround(vx)) - vp->virtual_width / 2) & mask;
		vp->dest_scrollpos_y = vp->scrollpos_y = (static_cast<int>(std::lround(vy)) - vp->virtual_height / 2) & mask;
	}
	/* What is kept of the view knows its camera (GetViewCameraKey(), the pictures' elevation): drawn again for this one;
	 * the pictures of the ground's sprites face north whatever the tilt (TurnedGround of viewport.cpp), kept. */
	MarkWholeScreenDirty();
}

/**
 * Tip the map view by a drag of the middle mouse button up or down: THREE_D_TILT_DRAG_PIXELS make a step
 * (SetViewPitch()), the rest is kept for the next move.
 * @param pixels how far the mouse moved up since the last call (up: looking more from above)
 */
void TiltViewByDrag(int pixels)
{
	if (!ThreeDEnabled() || !_view_tilt_on) return;
	_tilt_remainder += pixels;
	const int steps = _tilt_remainder / THREE_D_TILT_DRAG_PIXELS;
	if (steps == 0) return;
	_tilt_remainder -= steps * THREE_D_TILT_DRAG_PIXELS;
	SetViewPitch(_view_pitch + steps * THREE_D_PITCH_STEP);
}

/** North up again, looking down as the game does: a new game, the setting switched off, two clicks of the middle button. */
void ResetViewYaw()
{
	/* The camera going round a place goes off by centring the view (orbit_view.cpp; the player, 19. 11.). */
	OrbitViewSet(false, 0, 0);
	_drag_remainder = 0;
	_tilt_remainder = 0;
	if (_view_pitch != THREE_D_PITCH_DEFAULT) SetViewPitch(THREE_D_PITCH_DEFAULT);
	if (_view_yaw == 0.0f) return;
	SetViewYaw(0.0f);
}

/**
 * A construction toolbar opened or one of its tools picked: the view goes back to north, where the player builds
 * (the player, 15. 10.: "when he clicks construction, put the view straight to 0 so he can build"; angle 0 is for
 * building, turning is for looking). Nothing when the view faces north already.
 */
void ThreeDViewForBuilding()
{
	if (IsViewTurned() || OrbitViewOn()) ResetViewYaw();
}
