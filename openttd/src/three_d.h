/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file three_d.h The 3D of this game, ours: the map view turned to any angle
 * and the previews that turn (gui.three_d, "3D: turning previews and turning
 * the map view", Game Options > Graphics, on by default).
 *
 * The map view is turned by an angle, the yaw, about the point in the middle
 * of the screen: 0 is the game as it has always been, drawn by the usual path
 * to the pixel; any other angle is drawn by the second renderer (viewport.cpp,
 * ViewportDoDrawTurned()), which takes what the tiles and vehicles say to draw
 * and draws it turned. The angle is nobody's but this client's: it is not in
 * the savegame, not in the config, and the game starts facing north every
 * time. With the setting off nothing of this exists.
 *
 * How the turn is done: the world is turned, not the camera. A world point is
 * turned about the pivot (the ground point under the middle of the screen
 * when the turn began) by the yaw and then drawn by the game's own projection,
 * RemapCoords(). So the main viewport goes on being a plain viewport of a
 * world that happens to be turned: scrolling, zooming and the dirty blocks
 * all work as they did, and only the two directions world -> screen
 * (ProjectTurned()) and screen -> world (InverseRemapCoordsTurned()) know
 * about the angle. Turning changes the pivot to the point under the middle of
 * the screen and moves the scroll position so that this point stays put.
 *
 * The player turns the view with the middle mouse button held and dragged
 * sideways (RotateViewByDrag(), 4 pixels to a degree), or with the keys Y and
 * N (15 degrees, with Ctrl 45, the next of the eight directions the vehicles
 * and our buildings have pictures for); the right button scrolls as it always
 * has. Y and N are the only two letters no window of the game binds. The
 * middle button dragged up or down leaves the map for the camera going round
 * the place in the middle of it (orbit_view.cpp), the second axis.
 */

#ifndef THREE_D_H
#define THREE_D_H

#include "core/geometry_type.hpp"
#include "house_type.h"
#include "industry_type.h"
#include "engine_type.h"
#include "gfx_type.h"
#include "window_type.h"
#include "zoom_type.h"
#include "tile_type.h"
#include "slope_type.h"

#include <map>
#include <memory>
#include <span>

struct Viewport;

/** The roof of a box of a house drawn as boxes (ThreeDPart). */
enum class ThreeDRoof : uint8_t {
	Flat,   ///< a flat top at the box's height
	GableX, ///< a gable roof with the ridge along X, rising above the walls by the rise
	GableY, ///< a gable roof with the ridge along Y
	Hip,    ///< a hip roof, the same slope on all four sides
};

/** A box of a house: its footprint in tile units from the north corner of the house's north tile, its wall height in pixels, its roof. */
struct ThreeDPart {
	float x0, x1; ///< along X, 16 to a tile
	float y0, y1; ///< along Y
	float h;      ///< height of the walls, pixels
	ThreeDRoof roof;
	float rise;   ///< how far the ridge rises above the walls, pixels
};

/** A house of the original graphics as boxes, read off its one sprite by hand (table/three_d_houses.h). */
struct ThreeDHouse {
	HouseID id;         ///< the house's id (its north tile)
	uint8_t tiles_x;    ///< tiles along X
	uint8_t tiles_y;    ///< tiles along Y
	uint16_t first;     ///< first part in _three_d_house_parts
	uint16_t count;     ///< number of parts
};

const ThreeDHouse *GetThreeDHouse(HouseID house);
const ThreeDPart *GetThreeDHouseParts(const ThreeDHouse *house);

/** A light of a vehicle's picture at night (its "svetlo_predni_NN", "svetlo_zadni_NN"): where it is, pixels of the zoom from the model's origin. */
struct ThreeDPictureLight {
	enum class Kind : uint8_t {
		Front, ///< a headlight
		Back,  ///< a red light at the back
		PoolNear, ///< the pool of the headlights' light on the way, near
		Pool,     ///< and further on, on the ground
		PoolCone, ///< the headlights' light on the way as one cone, from x, y (its near end) to ex, ey (its far end): on the map
	};
	float x = 0, y = 0;
	Kind kind = Kind::Front;
	float ex = 0, ey = 0; ///< a PoolCone's far end
};

/**
 * How bright the cone of the headlights' light on the way is at t of its length from its near end (0) to its far end
 * (1), times its strength (HeadlightConeLight(); the player, 27. 12.: "the light of the cars on the road is of two
 * circles ... can you join them into a cone?"; "would one cone not be simpler for the GPU than 4 ellipses?"): brightest
 * two fifths of the way on, fading towards its wide far end. The card's (_frag_shader_three_d_glow) the same.
 */
inline float HeadlightConeAlong(float t)
{
	return 0.73f + 0.9f * t - 1.1f * t * t;
}

/**
 * The light of a cone of the headlights at a point (its distance from the axis by the radius there, the ellipse of the
 * map tipped made round: y divided by squash), 0 outside it.
 * @param px,py the point; x0, y0, x1, y1 the ends of its axis; r0, r1 its half widths there (x); squash its height by
 *        its width
 */
inline float HeadlightConeLight(float px, float py, float x0, float y0, float x1, float y1, float r0, float r1, float squash)
{
	const float ay = y0 / squash, by = y1 / squash, qy = py / squash;
	const float dx = x1 - x0, dy = by - ay;
	const float len2 = dx * dx + dy * dy;
	const float t = len2 > 0 ? std::clamp(((px - x0) * dx + (qy - ay) * dy) / len2, 0.0f, 1.0f) : 0.0f;
	const float r = r0 + (r1 - r0) * t;
	const float ox = px - (x0 + dx * t), oy = qy - (ay + dy * t);
	const float d2 = (ox * ox + oy * oy) / (r * r);
	if (d2 >= 1.0f) return 0.0f;
	return HeadlightConeAlong(t) * (1.0f - d2) * (1.0f - d2);
}

/**
 * The headlights' light on the way from the eyes, a cone from the lamps on (the player, 27. 12.: "the light of the cars
 * on the road is of two circles, a small one nearer the car, a big one further on; can you join them into a cone?"):
 * the card draws the glows of the view from the eyes at once, so pools along it (on the map one cone, PoolCone), from 5 to 11 units before the lamps, each bigger and brighter than the one before -- laid one over another their
 * light is one patch, brightest a third of the way on, widening and fading. Through each pool at so far, its size and
 * its brightness.
 */
template <typename F>
inline void ForEachHeadlightPool(F &&pool)
{
	static constexpr int POOLS = 4;
	/* Each pool's brightness by its size ^ 1.5, together as bright as the two of before where they lay together. */
	static constexpr float POWER[POOLS] = {0.22f, 0.33f, 0.47f, 0.61f};
	for (int i = 0; i < POOLS; i++) {
		const float t = i / static_cast<float>(POOLS - 1);
		pool(5.0f + 6.0f * t, 0.5f + 0.5f * t, POWER[i]);
	}
}

/** A light of a vehicle's model in the world (the view from the eyes): world units. */
struct ThreeDWorldLight {
	double x = 0, y = 0, z = 0;
	ThreeDPictureLight::Kind kind = ThreeDPictureLight::Kind::Front;
	double fx = 0, fy = 0; ///< the way its lamp shines in the world (a headlight ahead, a red light back), 0, 0 all round
	float size = 1, power = 1; ///< a pool's (ThreeDPictureLight::size, power)
};

/** A picture of the turned view at an angle and a zoom: a vehicle or a figure drawn from its object, the preview of an industry. */
struct ThreeDModelPicture {
	int width = 0;
	int height = 0;
	int left = 0; ///< where the top-left pixel goes from the model's origin (the north corner of its north tile at the ground, ProjectTurned()), pixels of the zoom
	int top = 0;
	std::vector<uint32_t> pixels; ///< Colour::data, alpha 0 where there is nothing
	std::vector<uint32_t> lit;    ///< at night the pixels of the lit glass of its lights (its "noc"): kept bright when the night darkens the map
	std::vector<ThreeDPictureLight> lights; ///< at night its lights that are on
	uint64_t uid = 0; ///< its own number, another for every picture made (the card keeps its pixels by it); 0 none
};

/**
 * A tile of the marijuana plantation as the turned view lays it from the parts
 * of the fields (GetThreeDFieldTile(), three_d_objects.h): the field's soil, the
 * plants of the stage, a girl at work; and from the field tile before the field
 * road, the road tile behind it with the shed, the haystack and the girls by the
 * road (GetThreeDPlantationTile() in industry_cmd.cpp, after DrawMarijuanaPlantationTile()).
 */
struct ThreeDPlantationTile {
	uint8_t stage;     ///< 0 bare, 1 small plants, 2 grown
	int8_t worker;     ///< the girl at work on this tile, 0 to 5, or -1
	bool girls;        ///< whether the girls are there at all
	bool road_behind;  ///< whether the tile behind this one (y + 1) is the field road this tile holds
	uint8_t x;         ///< the tile's place along X in the plantation
	bool shed;         ///< the road tile behind has the shed and the haystack
	bool girls_nw;     ///< the road tile behind has the pair of girls by its north-west edge
	bool girls_se;     ///< and by its south-east edge
	uint8_t crop = 0;  ///< what grows: 0 marijuana (the plantation), 1 potatoes (the potato field)
};
bool GetThreeDPlantationTile(TileIndex tile, ThreeDPlantationTile &out);
const char *ThreeDPlantationWorkerName(int worker);

/** How far down the map view looks as the game draws it, degrees over the horizon; and how far it may tip each way, in steps of so many degrees. */
static constexpr float THREE_D_PITCH_DEFAULT = 30.0f, THREE_D_PITCH_MIN = 20.0f, THREE_D_PITCH_MAX = 50.0f, THREE_D_PITCH_STEP = 5.0f;

/**
 * The 3D likeness of a vehicle made from its eight sprites (three_d_vehicle.cpp):
 * the surface of the visual hull of the eight outlines, each point with its colour
 * in every view, drawn at any angle for the preview beside the purchase window.
 */
struct ThreeDVehicleModel;
struct Vehicle;
const ThreeDVehicleModel *GetThreeDVehicleModel(EngineID engine, PaletteID pal, const Vehicle *veh = nullptr);
ZoomLevel ThreeDVehicleModelZoom(const ThreeDVehicleModel *model);
bool RenderThreeDVehicle(const ThreeDVehicleModel *model, ZoomLevel zoom, float azimuth, ThreeDModelPicture &out, bool on_track, int part = -1, float elevation = THREE_D_PITCH_DEFAULT);
const ThreeDModelPicture *GetThreeDVehiclePictureAt(const ThreeDVehicleModel *model, ZoomLevel zoom, float azimuth, bool on_track, int part = -1);
Rect ThreeDVehicleFrame(const ThreeDVehicleModel *model, ZoomLevel zoom);
std::string DescribeThreeDVehicleModel(const ThreeDVehicleModel *model);
void ClearThreeDVehicleModels();
struct Vehicle;
struct RoundTrackPose;
bool AddThreeDVehicleToViewport(const Vehicle *v, PaletteID pal, ZoomLevel zoom, const RoundTrackPose *pose = nullptr);

/* A vehicle of sprites only in the view from the eyes: its likeness as a solid (three_d_vehicle.cpp). */
struct ThreeDLikenessSolid;
/** Where a vehicle of sprites only stands in the view from the eyes as its likeness's solid (GetThreeDEyeLikeness()). */
struct ThreeDEyeLikeness {
	std::shared_ptr<const ThreeDLikenessSolid> solid; ///< the solid of the part of the likeness this piece hangs
	double x = 0, y = 0; ///< where it hangs, world units
	float facing = 0;    ///< the way its front faces, degrees as the figures count them (0 along +x, 90 along +y)
	float along = 1;     ///< its length foreshortened as the game spaces its vehicles
	float pitch = 0;     ///< degrees its front is raised over the level (a slope)
};
/** What a vehicle is in the view from the eyes as its likeness (GetThreeDEyeLikeness()). */
enum class EyeLikeness : uint8_t {
	None,      ///< no likeness of it: its sprites
	WithOther, ///< a piece drawn with the piece of its part that has a picture: nothing of its own
	Solid,     ///< the solid of its part
};
EyeLikeness GetThreeDEyeLikeness(const Vehicle *v, PaletteID pal, double cell_m, ThreeDEyeLikeness &out);

/* The previews that turn (three_d_preview_gui.cpp). */
void ShowThreeDVehiclePreview(WindowNumber parent_number);
void ShowThreeDFigurePreview(WindowNumber company);
void ShowThreeDIndustryPreview(IndustryID industry);
void DrawThreeDPreviews();
std::string DescribeThreeDPreviews();
void ThreeDPreviewsTick();
void SetThreeDPreviewYaw(float yaw);
EngineID GetBuildVehicleSelectedEngine(WindowNumber number);
bool SelectBuildVehicleEngine(WindowNumber number, EngineID engine);

/** A step of the keys: 15 degrees, a quarter of the way to the next of the eight directions. */
static constexpr int THREE_D_KEY_STEP_DEG = 15;
/** A step of the keys with Ctrl: the next of the eight directions. */
static constexpr int THREE_D_KEY_STEP_CTRL_DEG = 45;
/** The middle button dragged this many pixels turns the view by a degree. */
static constexpr int THREE_D_DRAG_PIXELS_PER_DEG = 4;
/** The middle button dragged up or down so many pixels tips the map view a step (THREE_D_PITCH_STEP). */
static constexpr int THREE_D_TILT_DRAG_PIXELS = 40;
/** Two clicks of the middle button within this many milliseconds, without a drag, put the view back to north. */
static constexpr int THREE_D_DOUBLE_CLICK_MS = 500;

/** How far past the edge of the map the turned view may go, in tiles: the void around the map the player may look at (the player: 42, not 64). */
static constexpr int THREE_D_VOID_TILES = 42;

bool ThreeDEnabled();
float GetViewYaw();
float GetViewYawSigned();
bool IsViewTurned();
bool IsViewDrawnTurned();
bool IsViewportTurned(const Viewport &vp);
bool IsViewportTurnedAway(const Viewport &vp);
int TurnedDirectionStep();
void RotateView(float degrees);
void SetViewYaw(float degrees);
void RotateViewByDrag(int pixels);
void ResetViewYaw();
void ThreeDViewForBuilding();
float GetViewPitch();
float GetViewCameraKey();
void GetViewPitchSinCos(float &s, float &c);
void GetViewTilt(double &ground, double &height);
void SetViewPitch(float degrees);
void TiltViewByDrag(int pixels);

/**
 * The camera facing north while this lives, the main view's turn back after: a small view (a vehicle window, an extra
 * view) drawn while the main view is turned. The small views keep facing north (IsViewportTurned()); the card draws
 * them as it draws the map facing north, whatever the main view's angle (the player, test3: "the car's window is drawn
 * by the processor, we must finish the move to the GPU").
 */
class ThreeDNorthCamera {
public:
	ThreeDNorthCamera();
	~ThreeDNorthCamera();
	ThreeDNorthCamera(const ThreeDNorthCamera &) = delete;
	ThreeDNorthCamera &operator=(const ThreeDNorthCamera &) = delete;
private:
	float yaw;           ///< the main view's angle
	float pitch;         ///< and how far down it looks (GetViewPitch())
	double c, s, px, py; ///< its turn (GetViewTurn())
	double ground, height; ///< its tilt's factors (ProjectTurnedF())
};

void TurnWorldPoint(double x, double y, double &xr, double &yr);
void GetViewTurn(double &c, double &s, double &px, double &py);
void UnturnWorldPoint(double xr, double yr, double &x, double &y);
void ProjectTurnedF(double x, double y, double z, double &vx, double &vy);
Point ProjectTurned(int x, int y, int z);
void InverseTurnedFlatF(double vx, double vy, double z, double &x, double &y);
void TurnDirtyRect(int &left, int &top, int &right, int &bottom);
/** Forget the turned view's kept picture of the ground (viewport.cpp): its sprites are made again. */
void ResetTurnedGround();
void ForgetTurnedSpritePictures();

/**
 * Where in the world the thing the game marks dirty is (DirtyPlaceScope): the rectangle of the view facing north
 * does not say how high it is, and turned, a place drawn higher or lower lands elsewhere on the screen. Known, the
 * turned view repaints only round it (TurnDirtyRect()); unknown, far round the rectangle, for anything up to the
 * heights aircraft fly at.
 */
struct DirtyPlace {
	enum class Kind : uint8_t {
		Unknown,  ///< not known: far round the rectangle
		Box,      ///< in a box of the world: a tile and what stands on it, a creature
		Anchored, ///< drawn round a point as in the view facing north: a vehicle at its position
	};
	Kind kind = Kind::Unknown;
	double x0 = 0, y0 = 0, x1 = 0, y1 = 0; ///< Box: the ground it is over, world units
	double z0 = 0, z1 = 0;                 ///< Box: the heights it is between, world units
	double ax = 0, ay = 0, az = 0;         ///< Anchored: the point, world units
	/** A thing that moves (a vehicle, a walker, a creature) and nothing about it: the turned main view lays such things
	 * over what stands each frame anyway (the moving layer, ThreeDGpuStanding::moving), what stands there stays. */
	bool mover = false;
	/** A mover whose lights at night are told to the card with the moving layer (TurnedMoverGlows() of viewport.cpp): a
	 * vehicle, a car of the game's own -- or one without lights at all (an animal, a dragon, smoke). The screen about it is
	 * not drawn again for them (a witch's lantern and beam, a lighthouse's beam are still the processor's: not set). */
	bool lights_told = false;
	/** Only the light of a thing on the ground before it (the pool of a vehicle's headlights), nothing standing nor moving:
	 * where the card lays the glows of the moving things over its picture of the view (TurnedMoverGlows() of
	 * viewport.cpp), nothing of the screen is drawn again for it. */
	bool light_only = false;
	/** Only what the processor draws over the card's picture of the turned view: a sign, a floating text -- nothing
	 * that stands is laid again for it, only the screen there drawn again. */
	bool screen_only = false;
};
bool DirtyPlaceIsMover();
bool DirtyPlaceLightsTold();
bool DirtyPlaceLightOnly();
bool DirtyPlaceIsScreenOnly();

/** While it lives, what the game marks dirty is at this place (DirtyPlace). */
class DirtyPlaceScope {
public:
	explicit DirtyPlaceScope(const DirtyPlace &place);
	~DirtyPlaceScope();
private:
	DirtyPlace was;
};
Point InverseRemapCoordsTurned(int x, int y, bool clamp_to_map = false);

/* The ground's height without the game's whole steps (three_d.cpp): the planes the ground is drawn by. */
double GetPartialZF(double x, double y, Slope corners);
double GroundZF(double x, double y, bool ground_vehicle = true);
double DrivenGroundZF(double x, double y, int at_z);

#endif /* THREE_D_H */
