/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file cab_view.h The view from the cab of a vehicle: the world ahead of it in perspective.
 *
 * The player (13. 10.) saw a video of someone's OpenTTD with a "cab view" window
 * -- the track ahead of a train drawn in 3D as it runs, trees and platforms
 * beside it, a panel with the speed, the next stop and the load -- and wants
 * the same in this game, for a train, a road vehicle, an aircraft and a ship.
 *
 * The picture is made by the same means as the turned map view (three_d.h):
 * the tiles ahead are asked what they draw, their ground sprites go north-up
 * into one texture (the rails, roads and platforms are ground), and every tile
 * is laid as four textured triangles in perspective from the eye at the front
 * of the vehicle; everything standing (trees, houses, signals, the other
 * vehicles) is a billboard of its sprite, facing the eye, sized as the sprite
 * is on the map. A z-buffer sorts it all. Docs: docs/decouple_three_d.md.
 */

#ifndef CAB_VIEW_H
#define CAB_VIEW_H

#include "vehicle_type.h"
#include "gfx_type.h"
#include "tile_type.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

/** The picture of the cab view: 32bpp, a pixel's alpha 255 where something is drawn. */
struct CabViewPicture {
	int width = 0;
	int height = 0;
	std::vector<uint32_t> pixels;
	uint32_t shown = 0; ///< drawn by the graphics card and shown straight from it: its texture there (pixels not of it; three_d_gpu.h)
};

/** The eye of the cab view, kept by the window between frames: the heading it has turned to so far. */
struct CabViewCamera {
	double heading = 0.0; ///< radians, the world direction the eye looks along (atan2 of the direction's y, x)
	bool valid = false;   ///< whether heading is set
	double head = 0.0;    ///< radians the head is turned from it by the right button, left positive (the player, 27. 10.: "look about with the right button, turn the head and look out of the right window")
	double pitch = 0.0;   ///< and up (positive) or down
	double eye_dz = -1.0; ///< how high the eye is over the vehicle, units of height: it bows under a low bridge; -1 not yet
	double ms = 0.0;      ///< rig: how long the last picture took, milliseconds: collecting and drawing
	double collect_ms = 0.0; ///< rig: of it, collecting what to draw, under the lock of the game (CollectEyeFrame())
	double draw_ms = 0.0; ///< rig: and drawing it, on the thread of the frames (EyeFrameThread())
	bool fresh = false;   ///< a picture drawn anew was taken by the last call (DrawCabView(), DrawFirstPersonView())
	uint64_t taken = 0;   ///< the number of the newest frame taken (EyeView()): one collected before it, drawn after it, is not shown
	int tiles = 0;        ///< rig: tiles drawn in the last picture
	int billboards = 0;   ///< rig: billboards drawn in the last picture
	double stage[7] = {}; ///< rig: the milliseconds of the stages of collecting the last picture (CollectEyeFrame())
	bool msts = false;    ///< the desk of a cab of MSTS is drawn over the picture (simtrains_cab.h): the eye where its cab has it, as wide as MSTS sees, the model not drawn about it
	/**
	 * The driver at the other end of the vehicle whose cab the eye is in, looking back along it (the player, test4: "we
	 * need to change the driver's stand to the front of the locomotive and to the back, by clicking one button"): the
	 * eye of its cab mirrored through its middle.
	 */
	bool rear = false;
	/**
	 * The passenger's seat beside the driver (the player, 29. 12.: "sedime oba za volantem. řídí první kdo nastoupil. druhý
	 * neřídí, druhýho dej na místo spolujezdce"): the eye of the model's cab mirrored across its middle, side to side.
	 */
	bool passenger = false;
	/**
	 * Over the roof (CabCamera::Roof): how much farther behind the vehicle the eye is than it starts, metres -- the
	 * wheel of the mouse (the player, 17. 11.: "the camera over the roof, scroll up and down to bring it nearer or
	 * farther"); so much higher with it.
	 */
	double roof_far = 0.0;
	/**
	 * Over the roof: how far round the vehicle the eye has gone from behind it, and how far up over it, radians -- the
	 * middle button held and dragged (the player, 17. 11.: "holding the middle one always round the thing with the
	 * camera, sideways and up and down; holding the right one always looking about, turning the head, the camera where
	 * it is").
	 */
	double orbit = 0.0, orbit_up = 0.0;
};

static constexpr double CAB_ROOF_FAR_MOST = 60.0; ///< the eye over the roof at its farthest (CabViewCamera::roof_far), metres

/** The tangent of half the field of view up and down of a cab of MSTS: 45 degrees, as MSTS and Open Rails see (its desk of 640 by 480 fills it). */
static constexpr double MSTS_CAB_TAN = 0.41421356;

/**
 * Pixels a unit across at a unit of depth in the view from a cab: 90 degrees across; a cab of MSTS 45 degrees up and down,
 * not wider than 90 degrees across.
 */
inline double CabFocal(const CabViewCamera &camera, int width, int height)
{
	return camera.msts ? std::max((height / 2.0) / MSTS_CAB_TAN, width / 2.0) : width / 2.0;
}

/*
 * The pictures are collected under the lock of the game and drawn on a thread of their own, one frame behind
 * (viewport.cpp, EyeFrame): what a window holds is the last one drawn, taken as it asks for the next.
 */
bool EyeFrameDrawing();                ///< a frame is being drawn: what it draws from must stay as it is
void WaitEyeFrame();                   ///< wait for it (the objects are read anew)
void StopEyeFrameThread();             ///< at the end of the game
void DropEyeFrame(const void *client); ///< a window closes: its frame goes
extern bool _eye_synchronous;          ///< the rig: drawn at once on the thread that asked, as before

struct Vehicle;
struct Window;
void BlitEyePicture(const Window &w, const CabViewPicture &pic, int px, int py, uint32_t tint = 0);
bool DrawCabView(const Vehicle *v, int width, int height, CabViewCamera &camera, CabViewPicture &out);
Window *ArrowsWindow();

/* What the cab does to its vehicle (cab_view_gui.cpp): its buttons, its arrows, the walker riding in it. */
bool CabTurn(const Vehicle *v, bool left);
void CabSpeed(const Vehicle *v, bool faster);
void CabStartStop(const Vehicle *v);
void CabLetGo(const Vehicle *v);
void CabHorn(const Vehicle *v);
void CabToggleLights(const Vehicle *v);

/**
 * At the wheel of a vehicle from its cab (the player, 17. 10.: "while the cab view is open the arrows are for driving,
 * as in the view from the first person"; 27. 10.: "off road by default as soon as the player touches the arrows; he
 * can go back to the route at any time"): the vehicle goes its route till an arrow is pressed, then it is driven
 * freely as soon as it can be (CmdCabDrive()), till the player asks for its route again. Left and right turn it by a
 * small angle, up is the throttle (and off, a vehicle that stands), down the brake; an aircraft's up and down its
 * height. Held, again every so often. Up twice in a row: full speed, on by itself till braked (the player, 22. 10.:
 * "and the driving on by itself too"). The view from the cab and the walker riding in the view from the first person
 * each have one.
 */
struct CabArrows {
	DirectionKeys held{};           ///< the arrows held at the last look
	std::array<int, 4> repeat_in{}; ///< for each arrow held, milliseconds till it does it again
	bool route = true;              ///< it goes its route (CabToggleRoute()): an arrow pressed takes the wheel
	int free_wait = 0;              ///< milliseconds till the wheel is taken again, as the command takes its time
	int up_tapped = INT_MAX;        ///< milliseconds since Up was last pressed (its record of standing, Drive())
	bool full_asked = false;        ///< Ctrl+Up pressed: full speed, kept with the arrow let go, till braked (Drive())
	int still_ms = 0;               ///< milliseconds it has stood since Up was pressed (its record, jizda.log)
	bool still_told = false;        ///< that standing written down, till it moves
	int down_still_ms = 0;          ///< milliseconds Down has been held with the vehicle stopped (long enough: backwards)
	int backwards_wait = 0;         ///< milliseconds till backwards or forwards is asked again, as the command takes its time
	std::string done;               ///< what the arrows did last, and how it came out, for that record
	void Drive(const Vehicle *v, DirectionKeys now, int ms);
};
void CabToggleRoute(const Vehicle *v, CabArrows &arrows);
void CabCargo(const Vehicle *v, bool unload);
bool CabShowsDrop(const Vehicle *v);
bool CabCanDrop(const Vehicle *v);
void CabDrop(const Vehicle *v);
bool CabFire(const Vehicle *v);

/**
 * The camera of the cab, the same in the cab view and in a vehicle boarded with E in the view from the first person
 * (the player, 28. 10.: "the 1203 has a nice interior, when we draw it the eye of the cab view can see the interior
 * about it ... switches of the camera so that everyone chooses between the interior about and without the interior or
 * the view on the roof of the car; give a button camera, it will change the view"): the setting gui.cab_camera.
 */
enum class CabCamera : uint8_t {
	Inside, ///< the eye in the driver's head, the vehicle's model drawn about it
	Bare,   ///< the same eye, the model not drawn
	Roof,   ///< the eye over the roof and behind, the vehicle seen from above; the head turned goes round it
};
CabCamera CabCameraChosen();
void CabNextCamera(CabViewCamera &camera);
std::string CabCameraText();
Dimension CabCameraTextSize();

/**
 * Looking about from the cab with the right button held, the same in the cab view and in a vehicle boarded with E
 * (the player, 27. 10.: "look out of the right window"; 28. 10.: "the turning of the head works only in the cab view
 * of the icon from the vehicle's window, and boarding with E has no turning of the head ... why do we build two cab
 * views"): the pointer pinned where the button went down, each move only how far the hand went. Two clicks without a
 * look between, or the button Camera, look ahead again.
 */
struct CabLook {
	bool looked = false;                             ///< the head turned since the right button went down
	std::chrono::steady_clock::time_point clicked{}; ///< when it went down last, for two clicks
	void Press(CabViewCamera &camera);
	void Move(CabViewCamera &camera, int dx, int dy);
};

/**
 * The walker of the view from the first person (first_person_gui.cpp; the player, 15. 10.: "let's make Morrowind,
 * the inventory, the first person view"): where it stands and where it looks. Only the picture: nothing of the game.
 */
/** How a thing is held in the walker's hands (DrawThreeDHeldThing()). */
enum class ThreeDHold : uint8_t {
	Swung,    ///< a hammer, a sword: in the right hand by its handle, swung
	Bow,      ///< a bow: upright in the left hand, its string to the eye
	Crossbow, ///< a crossbow: at the right shoulder, along the look
	Shoulder, ///< a rocket launcher: its tube along the look, low at the right, so that all of it is seen
	Left,     ///< a light (the torch, the lantern): upright in the left hand, low at the left
	Rod,      ///< a fishing rod: from the right hand at the bottom right forward and up, its reel under it; cast as it is swung
};

/** The thing in the walker's hands, as it is drawn over the picture from its eyes (DrawThreeDHeldThing()). */
struct ThreeDHeldThing {
	std::string thing;   ///< the thing of the indices ("predmet": "kladivo", a state of it: "luk/napnuto"), empty for none
	ThreeDHold hold = ThreeDHold::Swung; ///< how it is held
	float grip[3] = {0, 0, 0.22f}; ///< where the hand holds it, metres in its frame (its node "uchyt")
	std::string loaded;  ///< the arrow on its string, the bolt in its groove ("sip", "sipka"), empty for none
	float nock[3] = {};  ///< where the loaded one's origin (its nock) is, metres in the thing's frame (its "zarez_<stav>")
	float swing = 0;     ///< how far it is swung, degrees: 0 at rest, below 0 raised back, above 0 struck forward and down
	float raise = 0;     ///< how far up in the hand it is: 0 put away under the picture, 1 held
	float kick = 0;      ///< a shot's kick, 1 as it is shot to 0
	float drawn = 0;     ///< a bow: how far it is drawn, 0 to 1 (brought before the eye, the arrow at the dot)
	float twist = 0;     ///< swung: degrees it is turned about its handle (a sword's flat to the eye)
	int frame = 0;       ///< its frame (a torch's flame, "plamen")
	/*
	 * The fishing rod's line (first_person_gui.cpp; the player, 7. 11.: "a thin dark line from the tip to the hook"): from
	 * the rod's tip down to what hangs on it before the eyes -- the hook with its worm, a fish caught by its mouth -- or
	 * out to the hook floating on the water.
	 */
	bool line = false;          ///< a line from its tip
	float tip[3] = {};          ///< its tip, metres in its frame (its node "spicka")
	float hang_m = 0;           ///< the line hangs so long from the tip down to what hangs on it
	std::string hanging;        ///< what hangs on it, a figure ("hacek_zizala", a fish); empty for the line out to line_end
	float hanging_at[3] = {};   ///< the point of it the line holds, metres in its frame (the hook's eyelet, its origin; a fish's "usta")
	float hanging_scale = 1.0f; ///< its size against its true metres
	int hanging_state = 0;      ///< its state (a fish's colour of its palette)
	bool hanging_fish = false;  ///< a fish: head up by its mouth, its side to the eye; else upright as it is
	bool hanging_glows = false; ///< it glows at night (the fish of the sea): unshaded, drawn after the dark
	bool skip_hanging = false;  ///< drawn without what hangs on the line (it is drawn by itself after the dark)
	bool only_hanging = false;  ///< only what hangs on the line drawn
	double line_end[3] = {NAN, NAN, NAN}; ///< the line's end out in the world (the hook on the water), world units and units of height, NaN none
	float line_to[3] = {};      ///< that end as the thing is drawn (set by the view as it draws it): metres, x to the right, y up, z ahead
	bool line_to_seen = false;  ///< whether line_to is set: that end ahead of the eye
};

/** A puff of the smoke of a rocket, or its blast, seen from the eyes (first_person_gui.cpp): a soft ball of colour. */
struct ThreeDBlast {
	double x = 0, y = 0, z = 0; ///< its middle, world units and units of height
	double radius_m = 0;        ///< how big, metres
	float alpha = 0;            ///< how much of what is behind it hides, at its middle
	uint32_t colour = 0;        ///< 0xRRGGBB
	bool light = false;         ///< a blast: it lights what is about it at night
	bool lights_about = true;   ///< a blast (light): it does light what is about it -- of a dragon's fire's many flames only a few do
};

struct FirstPersonEye {
	double x = 0, y = 0;  ///< where it stands, world units
	double heading = 0;   ///< radians, the world direction it looks along (atan2 of y, x)
	double pitch = 0;     ///< radians, looking up (positive) or down
	double eye_z = 0;     ///< its eyes over the ground, units of height
	double stand_z = 0;   ///< the height it stands at, units of height (FirstPersonStandZ()): up the stairs of the dragon castle, on a bridge
	double stand_x = -1, stand_y = -1; ///< where it stood at that height; anywhere else, on the ground storey (FirstPersonFeetZ())
	bool swimming = false; ///< in the water (EyeWaterSurfaceZ()): its feet at stand_z, at the surface or under it as deep as the bed lets it
	ThreeDHeldThing held; ///< the thing in its hands
	ThreeDHeldThing left; ///< the light in its left hand (the torch, the lantern), lighting about it at night
	uint32_t light_colour = 0; ///< that light's colour (Colour::data), 0 none
	double light_reach_m = 0;  ///< and how far it lights, metres
	std::vector<ThreeDBlast> blasts; ///< the smoke of its rockets and their blasts
	/** Not a walker but the camera going round a place over the map (orbit_view.cpp): eye_z the height of the eyes
	 * itself (as EyeStandZ() gives it), over nothing; never in the water or a tunnel. */
	bool fly = false;
	double tip = 0;       ///< radians its look is tipped down for real (CabEye::sp, cp), 0 level; the walker's pitch shears instead
	/** In an industry's cell (the pub's club, ThreeDObject::cell): the industry (IndustryID), UINT32_MAX in the world.
	 * In one x, y and stand_z are the cell's own, from its north corner and its floor 0; nothing of the world about it. */
	uint32_t cell = UINT32_MAX;
};
bool DrawFirstPersonView(const FirstPersonEye &walker, int width, int height, CabViewCamera &camera, CabViewPicture &out);
bool FirstPersonPointOnScreen(const FirstPersonEye &walker, const CabViewCamera &camera, int width, int height, double x, double y, double z, double &sx, double &sy);
double FirstPersonStandDrawnZ(double x, double y, double feet_z);
double FirstPersonGroundZ(double x, double y);
std::optional<double> EyeWaterSurfaceZ(double x, double y);
/**
 * How wide the bank a tile of a river or a canal has drawn along its edges by the land is, world units (its sprite's
 * strip of grass and sand, about an eighth of the tile): there the water is shallow, its bed goes down only past it
 * (EyeWaterDepth()), and the cattails stand in the water beyond it (the player, test3: "the cattail grows in the grass,
 * it is to grow in the water").
 */
static constexpr double EYE_RIVER_BANK = 2.0;

/** How far up the walker steps onto what stands on the land (ThreeDLandThingTopAt()), metres: a platform 0.75 m over the track, as onto a boat's deck; a lighthouse's base. */
static constexpr double CAB_THING_STEP_UP_M = 0.8;
bool EyeOnRiverBank(double x, double y);
double EyeWaterDepth(double x, double y);
std::optional<double> EyeWaterBedZ(double x, double y);
double FirstPersonStandZ(double x, double y, double from);
bool FirstPersonThingsBlock(double x, double y, double stand);
bool FirstPersonOnThing(double x, double y, double stand);
std::optional<double> FirstPersonTunnelFloor(double x, double y, double z);
double FirstPersonFeetZ(const FirstPersonEye &walker);
void ShowFirstPersonWindow();
void ShowFirstPersonWindowAt(TileIndex tile, std::optional<Point> fract = std::nullopt);

#endif /* CAB_VIEW_H */
