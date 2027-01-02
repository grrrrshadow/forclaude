/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file walker_robot.cpp The robot photographer of the walker (the player, 30. 12.: "robot fitograf, vyndám ho z
 * inventáře, bude v inventaři, bude za mnou čumět a chodit. v noci bude osvětlovat mou postavu. když pujdu dál než půl
 * dlaždice pujde za mnou. jinak bude stát a otáčet hlavou, tělem za mnou. E u robota otevře okno a v okně bude pohled
 * jak mě vidí robot ... vyjde záblesk ve dne i v noci silnější světlo. E u robota přihlásí i ostatní hráče, taky jim
 * vyskočí okno pohledu, každý může potom fotit. robot sleduje mně, když druhy hrač pujde jinam tak robot sleduje
 * prioritně majitele, jinak se snaží zachytit oba. přihlášeným se uloží png do saves. decouplebykm_čas.png"; and "do
 * okna pohledu dej kliknutí na fotku nebo video. video jen tomu kdo spustí záznam. fotku všem přihlášeným k robotovi.
 * každý ma inventař, v inventaři ma robota").
 *
 * Every walker carries one (WalkerItem::Robot); the inventory takes it out and puts it away. Out, it stands in the world
 * by the walker: farther than half a tile it walks after it to some 3 m, else it stands and turns its head after it,
 * its body too when the head would turn too far. At night its lamp lights the walker. It is this computer's alone, not
 * of the game: moved here, sent to the others with the walker (NetworkWalkerState::robot), never in the savegame.
 *
 * E by a robot, one's own or another player's, opens its view (the window of this file): the walker as the robot sees
 * it, and logs the player in to it (NetworkWalkerState::robot_login) -- the robot then tries to have both in the
 * picture, its owner first. A photo taken there flashes the robot (on every computer that sees it) and each player
 * logged in to it saves its own view as a PNG into its saves folder, decouplebykm_<date>_<time>.png; a video (an
 * animated PNG, played by any web browser) is saved only by the one recording it.
 */

#include "stdafx.h"
#include "walker_robot.h"
#include "walker_inventory.h"
#include "cab_view.h"
#include "three_d_objects.h"
#include "three_d_witches.h"
#include "three_d_navigation.h"
#include "three_d_gpu.h"
#include "viewport_func.h"
#include "window_gui.h"
#include "window_func.h"
#include "strings_func.h"
#include "gfx_func.h"
#include "zoom_func.h"
#include "fileio_func.h"
#include "tile_type.h"
#include "timer/timer.h"
#include "timer/timer_window.h"
#include "network/network.h"
#include "network/network_func.h"
#include "network/network_walkers.h"
#include "video/video_driver.hpp"
#include "widgets/walker_robot_widget.h"
#include "3rdparty/fmt/chrono.h"

#include "table/strings.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <cmath>
#include <ctime>
#include <map>
#include <memory>
#include <unordered_map>

#if defined(WITH_ZLIB)
#	include <zlib.h>
#endif

#include "safeguards.h"

bool FirstPersonGroundWalkable(double x, double y);
bool FirstPersonOpen();
uint32_t FirstPersonCell();
void AddOwnWalkerToEye(const NetworkWalkerState &st, float scale);
bool DrawWalkerRobotView(double x, double y, double z, double up_m, double heading, double tip, int width, int height, CabViewCamera &camera, CabViewPicture &out);

static constexpr float ROBOT_SCALE = 1.0f;            ///< drawn at its size: 1.7 m (postavy/robot_fotograf.py)
static constexpr double ROBOT_NECK_M = 1.498;          ///< the ball of its neck over its feet, the head's origin
static constexpr double ROBOT_CAMERA_M = 1.6;          ///< its camera, the eyes of its view
static constexpr double ROBOT_CAMERA_AHEAD_M = 0.15;   ///< and so far before the neck
static constexpr double ROBOT_FOLLOW_UNITS = TILE_SIZE / 2.0; ///< farther than half a tile from the walker it walks after it (the player)
static constexpr double ROBOT_STOP_M = 3.0;            ///< and stops so near it
static constexpr double ROBOT_JUMP_M = 60.0;           ///< left so far behind (a vehicle, the view moved): put beside the walker anew
static constexpr double ROBOT_SPEED_MIN = 1.4, ROBOT_SPEED_MAX = 7.0; ///< metres a second walking: slow near, as a runner far
static constexpr double ROBOT_STUCK_S = 3.0;           ///< stuck so long far from the walker: put beside it anew
static constexpr double ROBOT_REACH_M = 3.5;           ///< E reaches a robot so near (its own one stands ROBOT_STOP_M off)
static constexpr double ROBOT_PAIR_M = 15.0;           ///< a player logged in so near the owner: both in the picture
static constexpr double ROBOT_PAIR_ANGLE = 0.9;        ///< if the two are no further apart as the robot sees them (the view is ~1.1 wide)
static constexpr double ROBOT_CHEST_M = 1.2;           ///< it looks at a walker's chest
static constexpr double ROBOT_HEAD_MAX = 80.0 * M_PI / 180; ///< the head turns from the body so far at most
/** The look further from the body than the head turns (the player, 30. 12.: "it does not turn its head after me, it
 * is to turn its body only when the head is not enough" -- at 45 degrees its body turned already, its head hardly
 * moved): only then the body turns after it, */
static constexpr double ROBOT_BODY_FROM = ROBOT_HEAD_MAX;
static constexpr double ROBOT_BODY_TO = 25.0 * M_PI / 180;   ///< till the look is so near its front (the head then easy)
static constexpr double ROBOT_HEAD_TURN = 240.0 * M_PI / 180, ROBOT_BODY_TURN = 150.0 * M_PI / 180; ///< radians a second
static constexpr uint64_t ROBOT_FLASH_MS = 300;        ///< a flash lasts
static constexpr uint64_t ROBOT_PHOTO_AFTER_MS = 120;  ///< a photo saved so long after its click: the flash's light in it at night
static constexpr double ROBOT_LAMP_REACH_M = 16.0;     ///< its lamp at night
static constexpr double ROBOT_FLASH_DAY_M = 8.0, ROBOT_FLASH_NIGHT_M = 18.0; ///< its flash lights so far about it
static constexpr uint64_t ROBOT_VIDEO_FRAME_MS = 100;  ///< a video's frames: ten a second
static constexpr uint64_t ROBOT_VIDEO_MAX_MS = 5 * 60 * 1000; ///< and five minutes at most
static constexpr int ROBOT_VIDEO_MAX_WIDTH = 640;      ///< pixels: a wider view is recorded smaller (a GIF: 640 keeps its file small)
static constexpr uint64_t ROBOT_GONE_MS = 3000;        ///< a robot not seen so long: its view shut

/** Its walk (the player, 30. 12.: "robot nehejbe nohama"): robot_fotograf_jde, 8 frames of two steps so long. */
static constexpr int ROBOT_WALK_FRAMES = 8;
static constexpr double ROBOT_WALK_ROUND_M = 1.4;
static constexpr uint64_t ROBOT_WALK_STILL_MS = 250; ///< another's robot not moved so long: standing
/** Its lens, the middle of the big square eye's blue glass (robot_fotograf_hlava, turned by ROBOT_HEAD_MODEL_TURN_DEG; its glass in the model 0.155 m before the neck,
 * 0.07 to its left, 0.13 over it), where its lamp and its flash shine from (the player, 30. 12.: "z toho má vyjít
 * záblesk, z čočky"). */
static constexpr double ROBOT_LENS_AHEAD_M = 0.17, ROBOT_LENS_LEFT_M = 0.0, ROBOT_LENS_M = ROBOT_NECK_M + 0.13;
/** The lens's glass in the head's model looks 22.4 degrees to the left of its +x (its normal 0.92, 0.38): the model
 * turned back by so much, the lens looks where the head does, as its view (the player, 31. 12.: "kouká mírně vedle mě
 * na stejný místo, kdyby robot koukal trochu víc doprava tak bude koukat na mě. ale v okně focení mně sleduje dobře").
 * Turned so, the glass's middle is 0.17 m before the neck and on its line (ROBOT_LENS_AHEAD_M, ROBOT_LENS_LEFT_M). */
static constexpr double ROBOT_HEAD_MODEL_TURN_DEG = -22.4;

/** Its lamp's beam at night: so wide, the whole walker in it from the head down at ROBOT_STOP_M (the player, 30. 12.:
 * "kužel světla udělej větší ať pokreje celou postavu od hlavy dolů"), and so far down at least. */
static constexpr double ROBOT_LAMP_HALF_ANGLE = 0.6, ROBOT_LAMP_TIP_MIN = 0.24;

static constexpr double UNITS = OBJECT_UNITS_PER_METRE;
static constexpr double HEIGHT = OBJECT_HEIGHT_PER_METRE;

/** Where a robot is and where it looks. */
struct RobotPose {
	double x = 0, y = 0; ///< world units
	double z = 0;        ///< its feet, units of height
	double body = 0;     ///< radians, the way its body faces
	double head = 0;     ///< radians, the way its head looks
	double tip = 0;      ///< radians its head looks down
	int frame = -1;      ///< walking: its frame of robot_fotograf_jde (ROBOT_WALK_FRAMES); -1 standing
};

/** Where a robot's lens is, a little before it (its glow on the glass); world units and units of height. */
static void RobotLens(const RobotPose &p, double before_m, double &x, double &y, double &z)
{
	const double ahead = (ROBOT_LENS_AHEAD_M + before_m) * UNITS, left = ROBOT_LENS_LEFT_M * UNITS;
	x = p.x + std::cos(p.head) * ahead - std::sin(p.head) * left;
	y = p.y + std::sin(p.head) * ahead + std::cos(p.head) * left;
	z = p.z + ROBOT_LENS_M * HEIGHT;
}

static bool _robot_out = false;       ///< taken out of the inventory (kept while the view from the first person is shut)
static bool _robot_placed = false;    ///< standing in the world by the walker
static bool _robot_following = false; ///< walking after the walker
static bool _robot_body_turning = false; ///< its body turning after its head
static double _robot_stuck = 0;       ///< seconds it could not step after the walker
static double _robot_walked_m = 0;    ///< metres it walked: its frame of the walk
static bool _robot_walking = false;   ///< it stepped the last step
/** The others' robots as last seen: where, how far they walked, when they last moved (their frames of the walk). */
struct RemoteRobotWalk { double x = 0, y = 0, walked_m = 0; uint64_t moved_ms = 0; };
static std::map<ClientID, RemoteRobotWalk> _remote_walks;
static RobotPose _robot;              ///< this player's robot
static NetworkWalkerState _me;        ///< this player's walker as last stepped (WalkerRobotStep())

/** This player's own walker as last stepped, out in the world on foot (not in a vehicle, nor a cell): its map figure (three_d_walkers.cpp). */
bool OwnWalkerOnFoot(NetworkWalkerState &st)
{
	if (!FirstPersonOpen() || _me.riding != UINT32_MAX || _me.cell != UINT32_MAX) return false;
	st = _me;
	return true;
}
static uint64_t _own_flash_ms = 0;    ///< when this player's robot last flashed
static std::map<ClientID, uint64_t> _remote_flash_ms; ///< and the other players' robots, by their owners
static std::map<ClientID, uint8_t> _photo_seen; ///< the photo counts of the others last heard (NetworkWalkerState::photo_seq)
static uint8_t _photo_seq = 0;        ///< this player's photos
static ClientID _photo_robot = ClientID::Invalid; ///< of whose robot its last one was
static bool _view_drawing = false;    ///< a robot's view is being collected now (WalkerRobotViewDrawing())
static ClientID _view_drawing_owner = ClientID::Invalid; ///< and whose robot it is, not drawn in it

static uint64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/** Turn an angle toward another, at most so far; radians. */
static double TurnToward(double from, double to, double most)
{
	const double d = std::remainder(to - from, 2 * M_PI);
	return std::remainder(from + std::clamp(d, -most, most), 2 * M_PI);
}

/** Whether this player's robot stands in the world now, where this player's walker is (not in a cell). */
static bool OwnRobotShown()
{
	return _robot_out && _robot_placed && FirstPersonOpen() && FirstPersonCell() == UINT32_MAX;
}

/** Whether the robot photographer is taken out. */
bool WalkerRobotOut()
{
	return _robot_out;
}

/** Take the robot photographer out (it stands by the walker the next step), or put it away. */
void WalkerRobotTakeOut(bool out)
{
	_robot_out = out;
	_robot_placed = false;
	_robot_following = false;
	if (!out) CloseWindowById(WindowClass::WalkerRobotView, OwnClientID());
}

/** The walker is gone from the world (the view from the first person shut, flying): its robot with it till it is back. */
void WalkerRobotGone()
{
	_robot_placed = false;
	CloseWindowById(WindowClass::WalkerRobotView, OwnClientID());
}

/** Put the robot beside the walker, behind it, looking at it. */
static void PlaceRobot(const NetworkWalkerState &me)
{
	_robot.x = me.x - std::cos(me.heading) * ROBOT_STOP_M * UNITS;
	_robot.y = me.y - std::sin(me.heading) * ROBOT_STOP_M * UNITS;
	if (!FirstPersonGroundWalkable(_robot.x, _robot.y) && !NavNearestWalkable(_robot.x, _robot.y, 1)) {
		_robot.x = me.x;
		_robot.y = me.y;
	}
	_robot.z = FirstPersonGroundZ(_robot.x, _robot.y);
	_robot.body = _robot.head = std::atan2(me.y - _robot.y, me.x - _robot.x);
	_robot.tip = 0;
	_robot_placed = true;
	_robot_following = false;
	_robot_stuck = 0;
}

/** Where a remote walker is now, if it is in the world (not riding, not in a cell). */
static bool RemoteWalkerInWorld(const NetworkRemoteWalker &w, NetworkWalkerState &st)
{
	return NetworkRemoteWalkerNow(w, st, true) && st.cell == UINT32_MAX;
}

/**
 * The robot's step after this player's walker (the view from the first person, every picture): it walks after it when
 * the walker is farther than half a tile, to some 3 m; it turns its head after it, its body when the head would turn
 * too far; a player logged in to it near the walker, it looks between the two.
 * @param me the walker as it is now (its feet, its heading; a vehicle it rides)
 * @param dt seconds since the last step
 * @param riding in a vehicle: the robot stands and looks after it
 */
void WalkerRobotStep(const NetworkWalkerState &me, double dt, bool riding)
{
	_me = me;
	if (!_robot_out) return;
	const bool in_world = me.cell == UINT32_MAX;
	if (!_robot_placed) {
		if (!in_world || riding) return;
		PlaceRobot(me);
	}
	if (!in_world) return; // in a cell: it waits outside where it is
	double d = std::hypot(me.x - _robot.x, me.y - _robot.y);
	bool walking = false;
	double walk_dir = _robot.body;
	if (!riding) {
		if (d > ROBOT_JUMP_M * UNITS) {
			PlaceRobot(me);
			d = std::hypot(me.x - _robot.x, me.y - _robot.y);
		}
		if (!_robot_following && d > ROBOT_FOLLOW_UNITS) _robot_following = true;
		if (_robot_following && d < ROBOT_STOP_M * UNITS) _robot_following = false;
		if (_robot_following) {
			const double speed = std::clamp((d / UNITS - ROBOT_STOP_M) * 1.2, ROBOT_SPEED_MIN, ROBOT_SPEED_MAX);
			const double step = std::min(speed * dt * UNITS, d - ROBOT_STOP_M * UNITS);
			const double dir = std::atan2(me.y - _robot.y, me.x - _robot.x);
			bool stepped = false;
			/* Straight at the walker, or round what stands between a little to either side. */
			for (double off : {0.0, 0.6, -0.6, 1.2, -1.2}) {
				const double nx = _robot.x + std::cos(dir + off) * step, ny = _robot.y + std::sin(dir + off) * step;
				if (!FirstPersonGroundWalkable(nx, ny)) continue;
				_robot.x = nx;
				_robot.y = ny;
				walk_dir = dir + off;
				stepped = true;
				break;
			}
			walking = stepped && step > 0;
			if (walking) _robot_walked_m += step / UNITS;
			_robot_stuck = stepped ? 0 : _robot_stuck + dt;
			if (_robot_stuck > ROBOT_STUCK_S && d > 2 * ROBOT_FOLLOW_UNITS) PlaceRobot(me);
		}
		_robot.z = FirstPersonGroundZ(_robot.x, _robot.y);
	}
	/* Where it looks: the walker's chest; a player logged in to it near, between the two -- only if both fit in its
	 * view, else the owner alone (the owner first: not followed). */
	double ax = me.x, ay = me.y, az = me.z + ROBOT_CHEST_M * HEIGHT;
	if (_networking) {
		double best = ROBOT_PAIR_M * UNITS;
		const double to_me = std::atan2(me.y - _robot.y, me.x - _robot.x);
		for (const NetworkRemoteWalker &w : NetworkRemoteWalkers()) {
			NetworkWalkerState st;
			if (!RemoteWalkerInWorld(w, st) || st.robot_login != OwnClientID()) continue;
			const double g = std::hypot(st.x - me.x, st.y - me.y);
			if (g >= best) continue;
			if (std::abs(std::remainder(std::atan2(st.y - _robot.y, st.x - _robot.x) - to_me, 2 * M_PI)) > ROBOT_PAIR_ANGLE) continue;
			best = g;
			ax = (me.x + st.x) / 2;
			ay = (me.y + st.y) / 2;
			az = (me.z + st.z) / 2 + ROBOT_CHEST_M * HEIGHT;
		}
	}
	_robot_walking = walking;
	_robot.frame = walking ? static_cast<int>(_robot_walked_m / ROBOT_WALK_ROUND_M * ROBOT_WALK_FRAMES) % ROBOT_WALK_FRAMES : -1;
	const double want = std::atan2(ay - _robot.y, ax - _robot.x);
	if (walking) {
		_robot.body = TurnToward(_robot.body, walk_dir, ROBOT_BODY_TURN * 2 * dt);
		_robot_body_turning = false;
	} else {
		const double rel = std::abs(std::remainder(want - _robot.body, 2 * M_PI));
		if (rel > ROBOT_BODY_FROM) _robot_body_turning = true;
		if (_robot_body_turning) {
			_robot.body = TurnToward(_robot.body, want, ROBOT_BODY_TURN * dt);
			if (std::abs(std::remainder(want - _robot.body, 2 * M_PI)) < ROBOT_BODY_TO) _robot_body_turning = false;
		}
	}
	const double head_rel = std::remainder(_robot.head - _robot.body, 2 * M_PI);
	const double want_rel = std::clamp(std::remainder(want - _robot.body, 2 * M_PI), -ROBOT_HEAD_MAX, ROBOT_HEAD_MAX);
	_robot.head = std::remainder(_robot.body + head_rel + std::clamp(want_rel - head_rel, -ROBOT_HEAD_TURN * dt, ROBOT_HEAD_TURN * dt), 2 * M_PI);
	const double level_m = std::max(0.3, std::hypot(ax - _robot.x, ay - _robot.y) / UNITS);
	const double down_m = (_robot.z + ROBOT_CAMERA_M * HEIGHT - az) / HEIGHT;
	_robot.tip = std::clamp(std::atan2(down_m, level_m), -0.6, 1.2);
}

/** This player's robot and the photos it took, for the others (NetworkWalkerState). */
void WalkerRobotForNetwork(NetworkWalkerState &st)
{
	st.robot = OwnRobotShown();
	if (st.robot) {
		st.robot_x = _robot.x;
		st.robot_y = _robot.y;
		st.robot_z = _robot.z;
		st.robot_body = static_cast<float>(_robot.body * 180.0 / M_PI);
		st.robot_head = static_cast<float>(_robot.head * 180.0 / M_PI);
		st.robot_tip = static_cast<float>(_robot.tip);
	}
	st.robot_login = ClientID::Invalid;
	if (const Window *w = FindWindowByClass(WindowClass::WalkerRobotView); w != nullptr && static_cast<ClientID>(w->window_number) != OwnClientID()) {
		st.robot_login = static_cast<ClientID>(w->window_number);
	}
	st.photo_seq = _photo_seq;
	st.photo_robot = _photo_robot;
}

/** Another player's robot as it is now (its owner's state); false not seen. */
static bool RemoteRobot(const NetworkRemoteWalker &w, RobotPose &p)
{
	NetworkWalkerState st;
	if (!NetworkRemoteWalkerNow(w, st, true) || !st.robot) return false;
	p.x = st.robot_x;
	p.y = st.robot_y;
	p.z = st.robot_z;
	p.body = st.robot_body * M_PI / 180.0;
	p.head = st.robot_head * M_PI / 180.0;
	p.tip = st.robot_tip;
	/* Walking while it moves (its owner's frame is not sent): by how far it went. */
	RemoteRobotWalk &rw = _remote_walks[w.client_id];
	const double moved = std::hypot(p.x - rw.x, p.y - rw.y) / UNITS;
	const uint64_t now = NowMs();
	if (moved > 0.5) {
		rw = {p.x, p.y, rw.walked_m, 0}; // put somewhere anew, not walked
	} else if (moved > 0.001) {
		rw.walked_m += moved;
		rw.x = p.x;
		rw.y = p.y;
		rw.moved_ms = now;
	}
	p.frame = rw.moved_ms != 0 && now - rw.moved_ms < ROBOT_WALK_STILL_MS ? static_cast<int>(rw.walked_m / ROBOT_WALK_ROUND_M * ROBOT_WALK_FRAMES) % ROBOT_WALK_FRAMES : -1;
	return true;
}

/** A robot as it is now, by its owner; false not seen. */
static bool RobotOf(ClientID owner, RobotPose &p)
{
	if (owner == OwnClientID()) {
		if (!OwnRobotShown()) return false;
		p = _robot;
		return true;
	}
	if (!_networking) return false;
	for (const NetworkRemoteWalker &w : NetworkRemoteWalkers()) {
		if (w.client_id == owner) return RemoteRobot(w, p);
	}
	return false;
}

/** The robot nearest a point within the reach of E, its owner; none. */
std::optional<ClientID> WalkerRobotNear(double x, double y)
{
	if (FirstPersonCell() != UINT32_MAX) return std::nullopt;
	std::optional<ClientID> best;
	double best_d = ROBOT_REACH_M * UNITS;
	auto consider = [&](ClientID owner, const RobotPose &p) {
		const double d = std::hypot(p.x - x, p.y - y);
		if (d > best_d) return;
		best_d = d;
		best = owner;
	};
	if (OwnRobotShown()) consider(OwnClientID(), _robot);
	if (_networking) {
		for (const NetworkRemoteWalker &w : NetworkRemoteWalkers()) {
			if (RobotPose p; RemoteRobot(w, p)) consider(w.client_id, p);
		}
	}
	return best;
}

/** A robot in the view from the eyes: its body, and its head on its neck turned its own way. */
static void AddRobotToEye(const RobotPose &p)
{
	if (p.frame >= 0) {
		AddCabFigureWhole("robot_fotograf_jde", ROBOT_SCALE, p.x, p.y, p.z, static_cast<float>(p.body * 180.0 / M_PI), p.frame);
	} else {
		AddCabFigureWhole("robot_fotograf", ROBOT_SCALE, p.x, p.y, p.z, static_cast<float>(p.body * 180.0 / M_PI));
	}
	AddCabFigureWhole("robot_fotograf_hlava", ROBOT_SCALE, p.x, p.y, p.z + ROBOT_NECK_M * HEIGHT * ROBOT_SCALE, static_cast<float>(p.head * 180.0 / M_PI + ROBOT_HEAD_MODEL_TURN_DEG));
}

/** The robots in the view from the eyes: this player's and the others'; not the one whose view it is. */
void AddWalkerRobotsToEye()
{
	if (FirstPersonCell() != UINT32_MAX) return;
	if (OwnRobotShown() && !(_view_drawing && _view_drawing_owner == OwnClientID())) AddRobotToEye(_robot);
	if (!_networking) return;
	for (const NetworkRemoteWalker &w : NetworkRemoteWalkers()) {
		if (_view_drawing && _view_drawing_owner == w.client_id) continue;
		if (RobotPose p; RemoteRobot(w, p)) AddRobotToEye(p);
	}
}

/** A robot's lights about it: its lamp on the walker at night, its flash a moment. */
static void AddRobotLights(const RobotPose &p, uint64_t flash_ms, bool night, std::vector<ThreeDWitchLight> &out)
{
	double hx, hy, hz;
	RobotLens(p, 0.05, hx, hy, hz);
	const double tip = std::max(p.tip, ROBOT_LAMP_TIP_MIN);
	if (night) {
		ThreeDWitchLight &l = out.emplace_back();
		l.torch = true;
		l.x = hx;
		l.y = hy;
		l.z = hz;
		l.dx = std::cos(p.head) * std::cos(tip);
		l.dy = std::sin(p.head) * std::cos(tip);
		l.dz = -std::sin(tip);
		l.reach = ROBOT_LAMP_REACH_M * UNITS;
		l.half_angle = ROBOT_LAMP_HALF_ANGLE;
		/* Where the beam falls on the ground, looking down. */
		{
			const double along = ROBOT_LENS_M / std::sin(tip) * UNITS;
			l.ground = along <= l.reach ? along : 0;
		}
		l.colour = Colour(235, 235, 220);
	}
	const uint64_t now = NowMs();
	if (flash_ms != 0 && now - flash_ms < ROBOT_FLASH_MS) {
		const double fade = 1.0 - static_cast<double>(now - flash_ms) / ROBOT_FLASH_MS;
		ThreeDWitchLight &l = out.emplace_back();
		l.x = hx;
		l.y = hy;
		l.z = hz;
		l.reach = (night ? ROBOT_FLASH_NIGHT_M : ROBOT_FLASH_DAY_M) * fade * UNITS;
		l.colour = Colour(255, 255, 255);
	}
}

/** The robots' lights in the view from the eyes (DrawEyeWitchLight()), z as the game's heights. */
void AddWalkerRobotLights(std::vector<ThreeDWitchLight> &out)
{
	if (FirstPersonCell() != UINT32_MAX) return;
	const bool night = IsNightNow();
	if (OwnRobotShown()) AddRobotLights(_robot, _own_flash_ms, night, out);
	if (!_networking) return;
	for (const NetworkRemoteWalker &w : NetworkRemoteWalkers()) {
		RobotPose p;
		if (!RemoteRobot(w, p)) continue;
		const auto it = _remote_flash_ms.find(w.client_id);
		AddRobotLights(p, it != _remote_flash_ms.end() ? it->second : 0, night, out);
	}
}

/** A robot's lens glowing: its lamp at night, its flash a moment, seen from the eyes. */
static void AddRobotGlows(const RobotPose &p, uint64_t flash_ms, bool night, std::vector<ThreeDBlast> &out)
{
	ThreeDBlast g;
	RobotLens(p, 0.02, g.x, g.y, g.z);
	g.light = true;
	g.lights_about = false; // its lamp and its flash light about it (AddRobotLights())
	const uint64_t now = NowMs();
	if (flash_ms != 0 && now - flash_ms < ROBOT_FLASH_MS) {
		const double fade = 1.0 - static_cast<double>(now - flash_ms) / ROBOT_FLASH_MS;
		g.radius_m = 0.15 + 0.45 * fade;
		g.alpha = static_cast<float>(0.4 + 0.6 * fade);
		g.colour = 0xFFFFFF;
		out.push_back(g);
	} else if (night) {
		g.radius_m = 0.05;
		g.alpha = 0.9f;
		g.colour = 0xDDEEFF;
		out.push_back(g);
	}
}

/** The robots' lenses glowing in the view from the eyes (DrawEyeBlasts()); not the one whose view it is. */
void AddWalkerRobotGlows(std::vector<ThreeDBlast> &out)
{
	if (FirstPersonCell() != UINT32_MAX) return;
	const bool night = IsNightNow();
	if (OwnRobotShown() && !(_view_drawing && _view_drawing_owner == OwnClientID())) AddRobotGlows(_robot, _own_flash_ms, night, out);
	if (!_networking) return;
	for (const NetworkRemoteWalker &w : NetworkRemoteWalkers()) {
		if (_view_drawing && _view_drawing_owner == w.client_id) continue;
		RobotPose p;
		if (!RemoteRobot(w, p)) continue;
		const auto it = _remote_flash_ms.find(w.client_id);
		AddRobotGlows(p, it != _remote_flash_ms.end() ? it->second : 0, night, out);
	}
}

/** Whether a robot's view is being collected now: this player's walker drawn in it (AddWalkerRobotViewOwnWalker()). */
bool WalkerRobotViewDrawing()
{
	return _view_drawing;
}

/** This player's walker in a robot's view, seen from aside as the others see it. */
void AddWalkerRobotViewOwnWalker(float scale)
{
	if (!_view_drawing || !FirstPersonOpen() || _me.riding != UINT32_MAX || _me.cell != UINT32_MAX) return;
	AddOwnWalkerToEye(_me, scale);
}

/* ---- PNG and animated PNG, written here (zlib): the photos and the videos ---- */

#if defined(WITH_ZLIB)
static void PngPut32(std::string &s, uint32_t v)
{
	for (int sh = 24; sh >= 0; sh -= 8) s += static_cast<char>((v >> sh) & 0xFF);
}

static void PngPut16(std::string &s, uint16_t v)
{
	s += static_cast<char>(v >> 8);
	s += static_cast<char>(v & 0xFF);
}

/** A chunk of a PNG: its length, its type and data, their CRC. */
static std::string PngChunk(std::string_view type, std::string_view data)
{
	std::string out;
	PngPut32(out, static_cast<uint32_t>(data.size()));
	out += type;
	out += data;
	const uLong crc = crc32(0, reinterpret_cast<const Bytef *>(out.data() + 4), static_cast<uInt>(out.size() - 4));
	PngPut32(out, static_cast<uint32_t>(crc));
	return out;
}

/** The signature and the header of a PNG of RGB pixels. */
static std::string PngStart(int w, int h)
{
	std::string ihdr;
	PngPut32(ihdr, static_cast<uint32_t>(w));
	PngPut32(ihdr, static_cast<uint32_t>(h));
	ihdr += static_cast<char>(8); // bits
	ihdr += static_cast<char>(2); // RGB
	ihdr += std::string(3, '\0'); // deflate, no filter method, no interlace
	return std::string("\x89PNG\r\n\x1a\n", 8) + PngChunk("IHDR", ihdr);
}

/** The pixels (Colour::data) as a PNG's compressed rows: each row its filter (none) and its RGB. */
static std::string PngImageData(const std::vector<uint32_t> &px, int w, int h, int level)
{
	std::string raw;
	raw.reserve(static_cast<size_t>(h) * (1 + 3 * w));
	for (int y = 0; y < h; y++) {
		raw += '\0';
		const uint32_t *row = px.data() + static_cast<size_t>(y) * w;
		for (int x = 0; x < w; x++) {
			const Colour c(row[x]);
			raw += static_cast<char>(c.r);
			raw += static_cast<char>(c.g);
			raw += static_cast<char>(c.b);
		}
	}
	uLongf n = compressBound(static_cast<uLong>(raw.size()));
	std::string out(n, '\0');
	if (compress2(reinterpret_cast<Bytef *>(out.data()), &n, reinterpret_cast<const Bytef *>(raw.data()), static_cast<uLong>(raw.size()), level) != Z_OK) return {};
	out.resize(n);
	return out;
}

/** A photo into a PNG file. */
static bool WritePng(const std::string &path, const std::vector<uint32_t> &px, int w, int h)
{
	const std::string data = PngImageData(px, w, h, 6);
	if (data.empty()) return false;
	auto f = FileHandle::Open(path, "wb");
	if (!f.has_value()) return false;
	const std::string out = PngStart(w, h) + PngChunk("IDAT", data) + PngChunk("IEND", {});
	return fwrite(out.data(), 1, out.size(), *f) == out.size();
}

#else
static bool WritePng(const std::string &, const std::vector<uint32_t> &, int, int) { return false; }
#endif

/**
 * A video into an animated GIF (the player, 31. 12.: "u mě to má blbou koncovku obrázku png, mužem mít nějaký běžný
 * formát?" -- the animated PNG played only in a web browser, a GIF in any viewer), frame by frame, ten a second, played
 * over and over. One palette of 6 x 7 x 6 colours for all frames, ordered dithering so that the shades hold.
 */
struct RobotVideo {
	std::optional<FileHandle> f;
	int w = 0, h = 0;
	uint32_t frames = 0;
	bool ok = true;

	void Put(const std::string &s)
	{
		if (this->ok && fwrite(s.data(), 1, s.size(), *this->f) != s.size()) this->ok = false;
	}

	static void Put16(std::string &s, int v)
	{
		s += static_cast<char>(v & 0xFF);
		s += static_cast<char>((v >> 8) & 0xFF);
	}

	bool Open(const std::string &path, int width, int height)
	{
		this->f = FileHandle::Open(path, "wb");
		if (!this->f.has_value()) return false;
		this->w = std::min(width, 0xFFFF);
		this->h = std::min(height, 0xFFFF);
		std::string head = "GIF89a";
		Put16(head, this->w);
		Put16(head, this->h);
		head += static_cast<char>(0xF7); // a global palette of 256
		head += '\0';
		head += '\0';
		for (int i = 0; i < 256; i++) {
			const int r = i / 42, g = (i / 6) % 7, b = i % 6;
			const bool used = i < 252;
			head += static_cast<char>(used ? r * 255 / 5 : 0);
			head += static_cast<char>(used ? g * 255 / 6 : 0);
			head += static_cast<char>(used ? b * 255 / 5 : 0);
		}
		/* Played over and over (NETSCAPE2.0). */
		head += std::string("\x21\xFF\x0BNETSCAPE2.0\x03\x01\x00\x00\x00", 19);
		this->Put(head);
		return this->ok;
	}

	/** The pixels as the palette's numbers, dithered (Bayer 4 x 4). */
	std::vector<uint8_t> Indices(const std::vector<uint32_t> &px) const
	{
		static constexpr int BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
		std::vector<uint8_t> out(static_cast<size_t>(this->w) * this->h);
		for (int y = 0; y < this->h; y++) {
			for (int x = 0; x < this->w; x++) {
				const Colour c(px[static_cast<size_t>(y) * this->w + x]);
				const double t = (BAYER[y & 3][x & 3] + 0.5) / 16.0;
				auto level = [t](int v, int levels) { return std::clamp(static_cast<int>(v * (levels - 1) / 255.0 + t), 0, levels - 1); };
				out[static_cast<size_t>(y) * this->w + x] = static_cast<uint8_t>(level(c.r, 6) * 42 + level(c.g, 7) * 6 + level(c.b, 6));
			}
		}
		return out;
	}

	/** The numbers compressed as GIF's LZW, codes of 9 to 12 bits, in sub-blocks of 255 bytes. */
	static std::string Lzw(const std::vector<uint8_t> &in)
	{
		constexpr int CLEAR = 256, END = 257;
		std::string bytes;
		uint32_t acc = 0;
		int bits = 0, size = 9, next = 258;
		auto emit = [&](int code) {
			acc |= static_cast<uint32_t>(code) << bits;
			bits += size;
			while (bits >= 8) {
				bytes += static_cast<char>(acc & 0xFF);
				acc >>= 8;
				bits -= 8;
			}
		};
		std::unordered_map<uint32_t, uint16_t> dict;
		emit(CLEAR);
		int prefix = -1;
		for (uint8_t k : in) {
			if (prefix < 0) {
				prefix = k;
				continue;
			}
			const uint32_t key = (static_cast<uint32_t>(prefix) << 8) | k;
			auto it = dict.find(key);
			if (it != dict.end()) {
				prefix = it->second;
				continue;
			}
			emit(prefix);
			if (next < 4096) {
				dict.emplace(key, static_cast<uint16_t>(next));
				if (next == (1 << size) && size < 12) size++;
				next++;
			} else {
				emit(CLEAR);
				dict.clear();
				size = 9;
				next = 258;
			}
			prefix = k;
		}
		if (prefix >= 0) emit(prefix);
		emit(END);
		if (bits > 0) bytes += static_cast<char>(acc & 0xFF);
		std::string out;
		out += static_cast<char>(8); // the least code size
		for (size_t at = 0; at < bytes.size(); at += 255) {
			const size_t n = std::min<size_t>(255, bytes.size() - at);
			out += static_cast<char>(n);
			out.append(bytes, at, n);
		}
		out += '\0';
		return out;
	}

	void Frame(const std::vector<uint32_t> &px)
	{
		if (px.size() < static_cast<size_t>(this->w) * this->h) return;
		std::string fr = "\x21\xF9\x04";
		fr += '\0'; // no transparency, dispose none
		Put16(fr, static_cast<int>(ROBOT_VIDEO_FRAME_MS / 10));
		fr += '\0';
		fr += '\0';
		fr += '\x2C';
		Put16(fr, 0);
		Put16(fr, 0);
		Put16(fr, this->w);
		Put16(fr, this->h);
		fr += '\0'; // the global palette, not interlaced
		fr += Lzw(this->Indices(px));
		this->Put(fr);
		this->frames++;
	}

	bool Close()
	{
		if (!this->f.has_value()) return false;
		this->Put(";");
		this->f.reset();
		return this->ok && this->frames > 0;
	}
};

/** A new file in the saves folder: decouplebykm_<date>_<time><what>.png (a video .gif), a number after it when there is one already. */
static std::string RobotFileName(std::string_view what, std::string_view ext = ".png")
{
	const std::string dir = FioFindDirectory(Subdirectory::Save);
	const std::string stamp = fmt::format("{:%Y-%m-%d_%H-%M-%S}", fmt::localtime(std::time(nullptr)));
	for (int n = 1;; n++) {
		std::string path = n == 1 ? fmt::format("{}decouplebykm_{}{}{}", dir, stamp, what, ext) : fmt::format("{}decouplebykm_{}{}_{}{}", dir, stamp, what, n, ext);
		if (!FileExists(path)) return path;
	}
}

/** The name of a file without its folder. */
static std::string FileNameOf(const std::string &path)
{
	const size_t at = path.find_last_of("/\\");
	return at == std::string::npos ? path : path.substr(at + 1);
}

/* ---- The robot's view ---- */

static constexpr NWidgetPart _nested_walker_robot_view_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_WRV_CAPTION), SetToolTip(STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey),
		NWidget(WWT_EMPTY, Colours::Invalid, WID_WRV_CANVAS), SetMinimalSize(320, 200), SetResize(1, 1), SetFill(1, 1),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_WRV_PHOTO), SetStringTip(STR_WALKER_ROBOT_PHOTO, STR_WALKER_ROBOT_PHOTO_TOOLTIP), SetFill(1, 0), SetResize(1, 0),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_WRV_VIDEO), SetToolTip(STR_WALKER_ROBOT_VIDEO_TOOLTIP), SetFill(1, 0), SetResize(1, 0),
		NWidget(WWT_PANEL, Colours::Grey),
			NWidget(WWT_TEXT, Colours::Invalid, WID_WRV_STATUS), SetMinimalSize(240, 0), SetFill(1, 1), SetResize(1, 0), SetPadding(WidgetDimensions::unscaled.framerect),
		EndContainer(),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

/** The view of a robot photographer, this player's or another's; its number is the robot's owner. */
struct WalkerRobotViewWindow : Window {
	mutable CabViewCamera camera;
	mutable CabViewPicture picture;
	mutable bool picture_ok = false;
	uint64_t flash_ms = 0;   ///< the flash seen over the picture
	uint64_t save_at = 0;    ///< a photo to be saved then, 0 none
	std::string status;      ///< what was saved last
	std::unique_ptr<RobotVideo> video; ///< the video recorded, none
	std::string video_path;
	uint64_t video_start = 0, video_next = 0;
	int video_step = 1;      ///< a pixel of the video so many of the view
	uint64_t gone_since = 0; ///< the robot not seen since then, 0 seen

	WalkerRobotViewWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->InitNested(number);
	}

	ClientID Owner() const
	{
		return static_cast<ClientID>(this->window_number);
	}

	void Close(int data = 0) override
	{
		this->StopVideo();
		DropEyeFrame(&this->camera);
		VideoDriver::GetInstance()->HideThreeDPicture(this);
		this->Window::Close(data);
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		switch (widget) {
			case WID_WRV_CAPTION: {
				if (this->Owner() == OwnClientID()) return GetString(STR_WALKER_ROBOT_VIEW_CAPTION_OWN);
				const std::string name = NetworkWalkerName(this->Owner());
				return GetString(STR_WALKER_ROBOT_VIEW_CAPTION, name.empty() ? std::string("-") : name);
			}
			case WID_WRV_VIDEO:
				return GetString(this->video != nullptr ? STR_WALKER_ROBOT_VIDEO_STOP : STR_WALKER_ROBOT_VIDEO);
			case WID_WRV_STATUS:
				if (this->video != nullptr) return GetString(STR_WALKER_ROBOT_RECORDING, (NowMs() - this->video_start) / 1000);
				return this->status;
			default:
				return this->Window::GetWidgetString(widget, stringid);
		}
	}

	/** The picture from the robot's camera, as big as the canvas is now; false the robot not seen. */
	bool MakePicture() const
	{
		RobotPose p;
		if (!RobotOf(this->Owner(), p)) return false;
		const NWidgetBase *canvas = this->GetWidget<NWidgetBase>(WID_WRV_CANVAS);
		const int w = canvas->current_x, h = canvas->current_y;
		if (w <= 0 || h <= 0) return true;
		const double cx = p.x + std::cos(p.head) * ROBOT_CAMERA_AHEAD_M * UNITS, cy = p.y + std::sin(p.head) * ROBOT_CAMERA_AHEAD_M * UNITS;
		_view_drawing = true;
		_view_drawing_owner = this->Owner();
		this->picture_ok = DrawWalkerRobotView(cx, cy, p.z, ROBOT_CAMERA_M * ROBOT_SCALE, p.head, p.tip, w, h, this->camera, this->picture);
		_view_drawing = false;
		_view_drawing_owner = ClientID::Invalid;
		return true;
	}

	/** The picture's pixels (Colour::data), read back from the graphics card when it shows it. */
	bool Grab(std::vector<uint32_t> &px, int &w, int &h) const
	{
		if (!this->picture_ok) return false;
		w = this->picture.width;
		h = this->picture.height;
		if (w <= 0 || h <= 0) return false;
		if (this->picture.shown != 0) return ThreeDGpuReadShown(this->picture.shown, w, h, px) && px.size() == static_cast<size_t>(w) * h;
		if (this->picture.pixels.size() != static_cast<size_t>(w) * h) return false;
		px = this->picture.pixels;
		return true;
	}

	/** The view now into a PNG of the saves folder; its path, empty not saved. */
	std::string SavePhoto()
	{
		std::vector<uint32_t> px;
		int w = 0, h = 0;
		if (!this->Grab(px, w, h)) return {};
		const std::string path = RobotFileName("");
		if (!WritePng(path, px, w, h)) return {};
		this->status = GetString(STR_WALKER_ROBOT_SAVED, FileNameOf(path));
		this->SetWidgetDirty(WID_WRV_STATUS);
		return path;
	}

	/** A photo taken at this robot (by this player or another logged in): the flash, and the view saved a moment after. */
	void PhotoTaken()
	{
		this->flash_ms = NowMs();
		this->save_at = this->flash_ms + ROBOT_PHOTO_AFTER_MS;
	}

	bool StartVideo()
	{
		if (this->video != nullptr || !this->picture_ok) return false;
		const int w = this->picture.width, h = this->picture.height;
		if (w <= 0 || h <= 0) return false;
		this->video_step = (w + ROBOT_VIDEO_MAX_WIDTH - 1) / ROBOT_VIDEO_MAX_WIDTH;
		this->video_path = RobotFileName("_video", ".gif");
		auto v = std::make_unique<RobotVideo>();
		if (!v->Open(this->video_path, w / this->video_step, h / this->video_step)) return false;
		this->video = std::move(v);
		this->video_start = this->video_next = NowMs();
		this->SetWidgetDirty(WID_WRV_VIDEO);
		return true;
	}

	/** The video ended and its file finished; its path, empty none. */
	std::string StopVideo()
	{
		if (this->video == nullptr) return {};
		const bool ok = this->video->Close();
		this->video.reset();
		if (this->window_class == WindowClass::WalkerRobotView) {
			this->status = ok ? GetString(STR_WALKER_ROBOT_SAVED, FileNameOf(this->video_path)) : std::string{};
			this->SetWidgetDirty(WID_WRV_VIDEO);
			this->SetWidgetDirty(WID_WRV_STATUS);
		}
		return ok ? this->video_path : std::string{};
	}

	/** A frame of the video, the view now made as small as the video is (each its nearest pixel). */
	void VideoFrame()
	{
		std::vector<uint32_t> px;
		int w = 0, h = 0;
		if (!this->Grab(px, w, h)) return;
		const int vw = w / this->video_step, vh = h / this->video_step;
		if (vw <= 0 || vh <= 0) return;
		if (vw != this->video->w || vh != this->video->h) {
			/* The window resized meanwhile: the view into the video's size. */
			std::vector<uint32_t> out(static_cast<size_t>(this->video->w) * this->video->h);
			for (int y = 0; y < this->video->h; y++) {
				for (int x = 0; x < this->video->w; x++) out[static_cast<size_t>(y) * this->video->w + x] = px[static_cast<size_t>(y * h / this->video->h) * w + x * w / this->video->w];
			}
			this->video->Frame(out);
			return;
		}
		if (this->video_step == 1) {
			this->video->Frame(px);
			return;
		}
		std::vector<uint32_t> out(static_cast<size_t>(vw) * vh);
		for (int y = 0; y < vh; y++) {
			for (int x = 0; x < vw; x++) out[static_cast<size_t>(y) * vw + x] = px[static_cast<size_t>(y * this->video_step) * w + x * this->video_step];
		}
		this->video->Frame(out);
	}

	/** Twenty-five times a second: the photos of the others heard, the picture anew, a photo or a frame saved. */
	IntervalTimer<TimerWindow> step{std::chrono::milliseconds(40), [this](uint) {
		WalkerRobotPoll();
		const uint64_t now = NowMs();
		if (!this->MakePicture()) {
			if (this->gone_since == 0) this->gone_since = now;
			if (now - this->gone_since > ROBOT_GONE_MS) this->Close();
			return;
		}
		this->gone_since = 0;
		if (this->save_at != 0 && now >= this->save_at) {
			this->save_at = 0;
			this->SavePhoto();
		}
		if (this->video != nullptr) {
			if (now >= this->video_next) {
				this->VideoFrame();
				this->video_next += ROBOT_VIDEO_FRAME_MS;
				if (this->video_next < now) this->video_next = now + ROBOT_VIDEO_FRAME_MS;
			}
			if (now - this->video_start > ROBOT_VIDEO_MAX_MS) this->StopVideo();
			this->SetWidgetDirty(WID_WRV_STATUS);
		}
		this->SetWidgetDirty(WID_WRV_CANVAS);
	}};

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_WRV_CANVAS) return;
		const int w = r.Width(), h = r.Height();
		if (w <= 0 || h <= 0) return;
		if (this->picture.width != w || this->picture.height != h) this->MakePicture();
		if (!this->picture_ok) {
			GfxFillRect(r, GetColourGradient(Colours::Grey, Shade::Darkest));
			return;
		}
		/* The flash: white over the picture, fading. */
		const uint64_t age = NowMs() - this->flash_ms;
		const uint32_t tint = this->flash_ms != 0 && age < ROBOT_FLASH_MS ? Colour(255, 255, 255, static_cast<uint8_t>(220 * (ROBOT_FLASH_MS - age) / ROBOT_FLASH_MS)).data : 0;
		BlitEyePicture(*this, this->picture, r.left, r.top, tint);
		/* Recording: a red dot in the corner. */
		if (this->video != nullptr && (NowMs() / 500) % 2 == 0) {
			const int d = ScaleGUITrad(6);
			GfxFillRect(r.left + d, r.top + d, r.left + 3 * d, r.top + 3 * d, GetColourGradient(Colours::Red, Shade::Lightest));
		}
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_WRV_PHOTO:
				/* To everyone logged in to this robot: the others save their views when they hear of it. */
				_photo_seq++;
				_photo_robot = this->Owner();
				if (this->Owner() == OwnClientID()) {
					_own_flash_ms = NowMs();
				} else {
					_remote_flash_ms[this->Owner()] = NowMs();
				}
				this->PhotoTaken();
				break;
			case WID_WRV_VIDEO:
				/* Only for this player. */
				if (this->video != nullptr) {
					this->StopVideo();
				} else {
					this->StartVideo();
				}
				break;
			default:
				break;
		}
	}
};

static WindowDesc _walker_robot_view_desc(
	WindowPosition::Automatic, "walker_robot_view", 0, 0,
	WindowClass::WalkerRobotView, WindowClass::None,
	{},
	_nested_walker_robot_view_widgets
);

/**
 * The photos the others took heard of (NetworkWalkerState::photo_seq): their robots flash, and one taken at the robot
 * whose view this player has open is saved here too. Each step of the view from the first person and of the robot's
 * view.
 */
void WalkerRobotPoll()
{
	if (!_networking) return;
	for (const NetworkRemoteWalker &w : NetworkRemoteWalkers()) {
		auto [it, fresh] = _photo_seen.try_emplace(w.client_id, w.cur.photo_seq);
		if (fresh || it->second == w.cur.photo_seq) continue;
		it->second = w.cur.photo_seq;
		const ClientID robot = w.cur.photo_robot;
		if (robot == ClientID::Invalid) continue;
		if (robot == OwnClientID()) {
			_own_flash_ms = NowMs();
		} else {
			_remote_flash_ms[robot] = NowMs();
		}
		if (WalkerRobotViewWindow *v = static_cast<WalkerRobotViewWindow *>(FindWindowById(WindowClass::WalkerRobotView, robot)); v != nullptr) v->PhotoTaken();
	}
}

/** Open the view of a robot, logged in to it; the view of another robot shut (logged in to one at a time). */
void ShowWalkerRobotView(ClientID owner)
{
	if (Window *w = FindWindowByClass(WindowClass::WalkerRobotView); w != nullptr && static_cast<ClientID>(w->window_number) != owner) w->Close();
	AllocateWindowDescFront<WalkerRobotViewWindow>(_walker_robot_view_desc, owner);
}

/** Whether a robot's view is open. */
bool WalkerRobotViewOpen()
{
	return FindWindowByClass(WindowClass::WalkerRobotView) != nullptr;
}

/** The rig: this player's robot, where it is and where it looks. */
std::string DescribeWalkerRobot()
{
	if (!_robot_out) return "robot schovany";
	if (!OwnRobotShown()) return "robot vyndany, neni ve svete";
	const double d = std::hypot(_me.x - _robot.x, _me.y - _robot.y) / UNITS;
	return fmt::format("robot {:.2f},{:.2f} z{:.1f} telo {:.0f} hlava {:.0f} sklon {:.0f} od chodce {:.2f} m{}", _robot.x / TILE_SIZE, _robot.y / TILE_SIZE, _robot.z,
			_robot.body * 180 / M_PI, _robot.head * 180 / M_PI, _robot.tip * 180 / M_PI, d, _robot_following ? " jde" : " stoji");
}

/** The rig: a photo of this player's robot's view now (the view opened, its picture made at once); its path. */
bool WalkerRobotRigPhoto(std::string &path)
{
	if (!OwnRobotShown()) return false;
	ShowWalkerRobotView(OwnClientID());
	WalkerRobotViewWindow *v = static_cast<WalkerRobotViewWindow *>(FindWindowById(WindowClass::WalkerRobotView, OwnClientID()));
	if (v == nullptr || !v->MakePicture() || !v->picture_ok) return false;
	path = v->SavePhoto();
	return !path.empty();
}

/** The rig ('robot klik'): the photo button of the robot's view open clicked, as the player does; whose robot it is. */
std::string WalkerRobotRigClickPhoto()
{
	Window *w = FindWindowByClass(WindowClass::WalkerRobotView);
	if (w == nullptr) return {};
	w->OnClick({0, 0}, WID_WRV_PHOTO, 1);
	return fmt::format("robot klienta {} (ja {}), fotek {}", to_underlying(static_cast<ClientID>(w->window_number)), to_underlying(OwnClientID()), _photo_seq);
}

/** The rig: a video of this player's robot's view begun, or ended (its path). */
bool WalkerRobotRigVideo(bool start, std::string &path)
{
	WalkerRobotViewWindow *v = static_cast<WalkerRobotViewWindow *>(FindWindowById(WindowClass::WalkerRobotView, OwnClientID()));
	if (start) {
		if (!OwnRobotShown()) return false;
		ShowWalkerRobotView(OwnClientID());
		v = static_cast<WalkerRobotViewWindow *>(FindWindowById(WindowClass::WalkerRobotView, OwnClientID()));
		return v != nullptr && v->MakePicture() && v->StartVideo();
	}
	if (v == nullptr) return false;
	path = v->StopVideo();
	return !path.empty();
}

/* ---- The cinema: a robot's video on its screen (the player, 1. 1.: "v kině si na podiu E pustim video z foticiho robota") ---- */

/** A video played on a cinema's screen: the frames of the GIF, for this player alone (the file is its own). */
struct CinemaFilm {
	TileIndex origin = INVALID_TILE; ///< the cinema's north tile, INVALID_TILE none playing
	int w = 0, h = 0;
	std::vector<std::vector<uint32_t>> frames;
	std::vector<uint32_t> until_ms; ///< each frame's end from the start
	uint64_t start = 0;
	std::string name;
};
static CinemaFilm _cinema_film;

/**
 * An animated GIF's frames as whole pictures (each drawn over the one before, as a viewer shows them): the robot's
 * videos (RobotVideo), any other GIF too (interlace and transparency read).
 */
static bool ReadGifFrames(const std::vector<uint8_t> &d, CinemaFilm &film)
{
	size_t p = 0;
	auto need = [&](size_t n) { return p + n <= d.size(); };
	const std::string_view sign(reinterpret_cast<const char *>(d.data()), std::min<size_t>(6, d.size()));
	if (!need(13) || (sign != "GIF87a" && sign != "GIF89a")) return false;
	const int w = d[6] | (d[7] << 8), h = d[8] | (d[9] << 8);
	if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return false;
	const uint8_t flags = d[10];
	p = 13;
	std::vector<uint32_t> global;
	auto read_palette = [&](int bits, std::vector<uint32_t> &pal) {
		const size_t n = size_t{1} << bits;
		if (!need(n * 3)) return false;
		pal.resize(n);
		for (size_t i = 0; i < n; i++) pal[i] = Colour(d[p + i * 3], d[p + i * 3 + 1], d[p + i * 3 + 2]).data;
		p += n * 3;
		return true;
	};
	if ((flags & 0x80) != 0 && !read_palette((flags & 7) + 1, global)) return false;
	std::vector<uint32_t> canvas(static_cast<size_t>(w) * h, Colour(0, 0, 0).data);
	int delay = 10, transparent = -1;
	uint32_t at_ms = 0;
	while (need(1)) {
		const uint8_t kind = d[p++];
		if (kind == 0x3B) break;
		if (kind == 0x21) {
			if (!need(1)) return false;
			const uint8_t label = d[p++];
			bool first = true;
			while (need(1)) {
				const uint8_t n = d[p++];
				if (n == 0) break;
				if (!need(n)) return false;
				if (label == 0xF9 && first && n >= 4) {
					delay = d[p + 1] | (d[p + 2] << 8);
					transparent = (d[p] & 1) != 0 ? d[p + 3] : -1;
				}
				first = false;
				p += n;
			}
			continue;
		}
		if (kind != 0x2C || !need(9)) return false;
		const int fx = d[p] | (d[p + 1] << 8), fy = d[p + 2] | (d[p + 3] << 8), fw = d[p + 4] | (d[p + 5] << 8), fh = d[p + 6] | (d[p + 7] << 8);
		const uint8_t fflags = d[p + 8];
		p += 9;
		std::vector<uint32_t> local;
		if ((fflags & 0x80) != 0 && !read_palette((fflags & 7) + 1, local)) return false;
		const std::vector<uint32_t> &pal = local.empty() ? global : local;
		if (!need(1)) return false;
		const int min_size = d[p++];
		if (min_size < 2 || min_size > 11) return false;
		/* The sub-blocks together, then LZW. */
		std::vector<uint8_t> data;
		while (need(1)) {
			const uint8_t n = d[p++];
			if (n == 0) break;
			if (!need(n)) return false;
			data.insert(data.end(), d.begin() + p, d.begin() + p + n);
			p += n;
		}
		const int clear = 1 << min_size, end = clear + 1;
		std::vector<uint16_t> prefix(4096);
		std::vector<uint8_t> suffix(4096), stack;
		std::vector<uint8_t> out;
		out.reserve(static_cast<size_t>(fw) * fh);
		int size = min_size + 1, next = end + 1, old = -1;
		uint8_t first_of_old = 0;
		uint32_t acc = 0;
		int bits = 0;
		for (size_t i = 0; i < data.size() || bits >= size;) {
			while (bits < size && i < data.size()) {
				acc |= static_cast<uint32_t>(data[i++]) << bits;
				bits += 8;
			}
			if (bits < size) break;
			const int code = acc & ((1 << size) - 1);
			acc >>= size;
			bits -= size;
			if (code == clear) {
				size = min_size + 1;
				next = end + 1;
				old = -1;
				continue;
			}
			if (code == end) break;
			int c = code;
			stack.clear();
			if (code >= next) {
				if (old < 0 || code > next) break;
				stack.push_back(first_of_old);
				c = old;
			}
			while (c >= clear) {
				stack.push_back(suffix[c]);
				c = prefix[c];
			}
			stack.push_back(static_cast<uint8_t>(c));
			first_of_old = static_cast<uint8_t>(c);
			for (auto it = stack.rbegin(); it != stack.rend(); ++it) out.push_back(*it);
			if (old >= 0 && next < 4096) {
				prefix[next] = static_cast<uint16_t>(old);
				suffix[next] = static_cast<uint8_t>(c);
				next++;
				if (next == (1 << size) && size < 12) size++;
			}
			old = code;
		}
		/* Onto the picture so far, its rows in order or interlaced. */
		const bool interlaced = (fflags & 0x40) != 0;
		std::vector<int> rows;
		if (interlaced) {
			static constexpr int PASSES[4][2] = {{0, 8}, {4, 8}, {2, 4}, {1, 2}};
			for (const auto &pass : PASSES) {
				for (int y = pass[0]; y < fh; y += pass[1]) rows.push_back(y);
			}
		} else {
			for (int y = 0; y < fh; y++) rows.push_back(y);
		}
		for (size_t k = 0; k < rows.size(); k++) {
			const int y = fy + rows[k];
			if (y < 0 || y >= h) continue;
			for (int x = 0; x < fw; x++) {
				const size_t s = k * fw + x;
				if (s >= out.size()) break;
				if (out[s] == transparent || out[s] >= pal.size() || fx + x >= w) continue;
				canvas[static_cast<size_t>(y) * w + fx + x] = pal[out[s]];
			}
		}
		at_ms += static_cast<uint32_t>(std::max(2, delay) * 10);
		film.frames.push_back(canvas);
		film.until_ms.push_back(at_ms);
		delay = 10;
		transparent = -1;
		if (film.frames.size() >= 3000) break; // five minutes at ten a second
	}
	film.w = w;
	film.h = h;
	return !film.frames.empty();
}

/** The newest of this player's robot videos in its saves folder (RobotFileName()), empty none. */
static std::string NewestRobotVideo()
{
	const std::string dir = FioFindDirectory(Subdirectory::Save);
	std::error_code ec;
	std::string best;
	std::filesystem::file_time_type best_time{};
	for (const auto &entry : std::filesystem::directory_iterator(OTTD2FS(dir), ec)) {
		const std::string name = FS2OTTD(entry.path().filename().native());
		if (!name.starts_with("decouplebykm_") || !name.ends_with(".gif") || name.find("_video") == std::string::npos) continue;
		const auto t = entry.last_write_time(ec);
		if (ec) continue;
		if (best.empty() || t > best_time) {
			best = FS2OTTD(entry.path().native());
			best_time = t;
		}
	}
	return best;
}

/**
 * E on a cinema's stage: its newest robot video played on the screen, over and over, or the one playing stopped.
 * For this player alone: the video is its own file, nothing goes over the network.
 * @return the file's name playing now, empty stopped; std::nullopt no video to play
 */
std::optional<std::string> ToggleCinemaFilm(TileIndex origin)
{
	if (_cinema_film.origin == origin) {
		_cinema_film = {};
		return std::string{};
	}
	const std::string path = NewestRobotVideo();
	if (path.empty()) return std::nullopt;
	std::optional<FileHandle> f = FileHandle::Open(path, "rb");
	if (!f.has_value()) return std::nullopt;
	std::vector<uint8_t> bytes;
	uint8_t buf[65536];
	for (size_t n; (n = fread(buf, 1, sizeof(buf), *f)) > 0;) {
		bytes.insert(bytes.end(), buf, buf + n);
		if (bytes.size() > (size_t{256} << 20)) return std::nullopt;
	}
	CinemaFilm film;
	if (!ReadGifFrames(bytes, film)) return std::nullopt;
	film.origin = origin;
	film.start = NowMs();
	film.name = FileNameOf(path);
	_cinema_film = std::move(film);
	return _cinema_film.name;
}

/**
 * The frame of the video playing on the screen of the cinema on a tile now, as a picture of w x h, or nullptr.
 * @param[out] w,h its size
 */
const uint32_t *CinemaFilmFrame(TileIndex origin, int &w, int &h)
{
	const CinemaFilm &f = _cinema_film;
	if (f.origin != origin || f.frames.empty()) return nullptr;
	const uint32_t at = static_cast<uint32_t>((NowMs() - f.start) % std::max<uint32_t>(1, f.until_ms.back()));
	const size_t k = std::upper_bound(f.until_ms.begin(), f.until_ms.end(), at) - f.until_ms.begin();
	w = f.w;
	h = f.h;
	return f.frames[std::min(k, f.frames.size() - 1)].data();
}

/** Whether a video is playing in a cinema (the picture from the eyes drawn anew as it goes). */
bool CinemaFilmPlaying()
{
	return _cinema_film.origin != INVALID_TILE;
}

/** The rig: a GIF read as the cinema reads it ('test3d kino <file>'): its size and frames. */
std::string RigReadGif(const std::string &path)
{
	std::optional<FileHandle> f = FileHandle::Open(path, "rb");
	if (!f.has_value()) return "nelze otevrit";
	std::vector<uint8_t> bytes;
	uint8_t buf[65536];
	for (size_t n; (n = fread(buf, 1, sizeof(buf), *f)) > 0;) bytes.insert(bytes.end(), buf, buf + n);
	CinemaFilm film;
	if (!ReadGifFrames(bytes, film)) return "neni GIF";
	auto at = [&](int x, int y) { const Colour c(film.frames[0][static_cast<size_t>(y * film.h / 100) * film.w + x * film.w / 100]); return fmt::format("{} {} {}", c.r, c.g, c.b); };
	return fmt::format("{}x{}, {} snimku, {} ms, prvni: prostredek {}, vlevo nahore {}, vpravo dole {}", film.w, film.h, film.frames.size(), film.until_ms.back(), at(50, 50), at(5, 5), at(95, 95));
}
