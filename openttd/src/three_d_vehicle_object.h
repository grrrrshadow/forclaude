/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file three_d_vehicle_object.h Vehicles drawn from 3D objects (three_d_objects.h) instead of their sets' sprites.
 *
 * The player (14. 10.): "we will never render anything again"; vehicles go into the game as .glb objects, the
 * colleague's Sergej first (grrrrf hra/3d/PROSBA-VOZIDLA-3D.md). For an engine with an object the game makes the
 * sprites itself: when one is first drawn, the object is drawn with the camera of the sprites (30 degrees above
 * the horizon, 48.8 pixels to a metre at 16x, foreshortened 1/sqrt 2 along the vehicle in the four directions of
 * straight track, as the sets draw) and lit from its normals, into a sprite of the sprite cache of the direction;
 * so the map facing north, the depot, the lists and the purchase window draw it as any sprite. In the turned view
 * it is drawn at the angle of the view directly. One rigid object over the pieces of an articulated vehicle,
 * hung from the middle one; the other pieces draw nothing.
 */

#ifndef THREE_D_VEHICLE_OBJECT_H
#define THREE_D_VEHICLE_OBJECT_H

#include "engine_type.h"
#include "direction_type.h"
#include "vehicle_type.h"
#include "zoom_type.h"
#include "tile_type.h"
#include "spriteloader/spriteloader.hpp"

#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

struct VehicleSpriteSeq;
struct Vehicle;
struct RoundTrackPose;

int ThreeDVehicleObjectPieceLength(EngineID engine, int set_length);
int ThreeDVehicleObjectPieceLengthOf(const Vehicle *v, int set_length);
bool GetThreeDVehicleObjectSprite(EngineID engine, const Vehicle *v, Direction direction, EngineImageType image_type, VehicleSpriteSeq *result);
void NoteThreeDVehicleWithoutObject(EngineID engine, const Vehicle *v, EngineImageType image_type, const VehicleSpriteSeq &seq);
bool WriteThreeDVehicleObjectPPM(EngineID engine, float az, float pxm, int state, int lights, const std::string &path, double walked_m = 0);
uint32_t GetVehicleSetSpriteLocalID(EngineID engine, const Vehicle *v, EngineImageType image_type);
void GetVehicleSetSpriteLocalIDs(EngineID engine, const Vehicle *v, EngineImageType image_type, std::vector<uint32_t> &ids);
ZoomLevels MakeThreeDVehicleObjectSprite(uint32_t request, SpriteLoader::SpriteCollection &sprite);
bool ThreeDVehicleObjectSpriteBounds(uint32_t request, Rect &bounds);
SpriteID ThreeDVehicleObjectSpriteStandIn(uint32_t request);
bool TakeThreeDVehicleObjectSpriteEncoded(uint32_t request, const SpriteEncoder *encoder, std::unique_ptr<std::byte[]> &data, size_t &size);
void ThreeDVehicleObjectSpritesBeforeBlitterChange();
void TrimThreeDEyePainted();
void TrimThreeDPictures();
void ResetThreeDVehicleObjectSprites();
bool AddThreeDVehicleObjectToViewport(const Vehicle *v, ZoomLevel zoom, const RoundTrackPose *pose);
void PrepareThreeDVehicleObjectOnMap(const Vehicle *front);
bool ThreeDVehicleObjectLitAtNight(const Vehicle *v);
struct ThreeDPictureLight;
bool GetThreeDVehicleObjectLights(const Vehicle *v, ZoomLevel zoom, const RoundTrackPose *pose, std::vector<ThreeDPictureLight> &lights, int &ax, int &ay, int &az);
struct ThreeDWorldLight;
struct ThreeDEyeVehicle;
bool GetThreeDVehicleObjectWorldLights(const Vehicle *v, std::vector<ThreeDWorldLight> &lights, ThreeDEyeVehicle &placed);

/** A vehicle (or a car of the game's own) drawn from its object in the view from the eyes (GetThreeDEyeVehicle()). */
struct ThreeDEyeVehicle {
	const struct ThreeDVehicleObject *obj = nullptr; ///< nullptr: a piece drawn with its anchor piece, nothing of its own
	float scale = 1.0f;         ///< its metres to the game's
	float along = 1.0f;         ///< its length foreshortened as the game spaces its vehicles
	double x = 0, y = 0, z = 0; ///< its origin, world units
	float facing = 0;           ///< degrees in the world, 0 along +x, 90 along +y, finer than the eight directions
	float pitch = 0;            ///< degrees its front is raised over its back: up a hill (VehicleSlopePitch())
	int state = 0;              ///< its state its GRF picks (paint, fading, rust), 0 none
	int lights = 0;             ///< its lights on at night (front 1, back 2)
	double rolled = 0;          ///< how far it has gone, world units: its wheels turn by it ("kola_v_modelu")
	uint64_t walk = 0;          ///< the frames of its crew that walks (WalkCode() of three_d_vehicle_object.cpp)
	double curvature = 0;       ///< how much its way turns, radians a world unit to the left: its front wheels steer by it
};
bool GetThreeDEyeVehicle(const Vehicle *v, ThreeDEyeVehicle &out, bool no_wait = false);
/** How level a face is to be stood on (ThreeDVehicleDeckZ()): its normal's up at least so much of it; steeper ones are walls (ThreeDVehicleBlocks()). */
static constexpr double THREE_D_DECK_LEVEL = 0.7;
std::optional<double> ThreeDVehicleDeckZ(const struct ThreeDVehicleObject &obj, double x, double y, double up_to);
bool ThreeDVehicleBlocks(const struct ThreeDVehicleObject &obj, double ax, double ay, double bx, double by, double z, bool any_face = false);
std::optional<double> ThreeDVehicleCeilingZ(const struct ThreeDVehicleObject &obj, double x, double y, double above);
const struct ThreeDVehicleObject *ThreeDBoatRooms(const struct ThreeDVehicleObject &obj);
const struct ThreeDVehicleObject *ThreeDCabInterior(const struct ThreeDVehicleObject &obj);
struct ThreeDBoatFigure;
void ForThreeDBoatFigures(const Vehicle *v, const struct ThreeDVehicleObject &obj, bool inside, const std::function<void(const ThreeDBoatFigure &)> &f);
double ThreeDVehicleEyeZ(const Vehicle *v, double x, double y);
double ShipDiveRoomM(const Vehicle *v);
/**
 * How high a boat may stand over the water to go through a ship tunnel, metres: its vault 4.6 m over the water (the 3D
 * tunnel's), a little spare (the player, 10. 11.: only the low boats through, "co výška plachet?").
 */
static constexpr double SHIP_TUNNEL_ROOM_M = 4.0;
bool ShipFitsTunnel(const Vehicle *v);
double ShipDiveM(const Vehicle *v);
double ThreeDEyeLikenessFacing(const Vehicle *v, double by_direction);
bool GetThreeDStandingVehicle(std::string_view name, ThreeDEyeVehicle &ev);

/** Pieces of a kind of the shared loads a state of a vehicle object carries (ThreeDLoadPiece): the figure, its frame and colour, and where each lies. */
struct ThreeDLoadPieces {
	const struct ThreeDVehicleObject *fig = nullptr;
	int frame = 0;                       ///< the figure's frame (an animal standing)
	int state = 0;                       ///< the figure's state in the colour of the cargo, 0 its own
	std::vector<struct ThreeDLoadPlace> places;
};
bool GetThreeDLoadPieces(const struct ThreeDVehicleState *st, std::vector<ThreeDLoadPieces> &out);
void GetThreeDEyeObjectLights(const ThreeDEyeVehicle &ev, std::vector<ThreeDWorldLight> &lights);
struct ThreeDObjectTexture;
struct ThreeDVehicleShape;
struct ThreeDBonesFrame;
const ThreeDVehicleShape *ThreeDCardFrame(const struct ThreeDVehicleObject &fig, int frame, bool try_only, std::shared_ptr<const ThreeDBonesFrame> &bones, const ThreeDVehicleShape *&posed);
const ThreeDObjectTexture *GetThreeDEyeVehicleTexture(const struct ThreeDVehicleObject *obj, int state, double pixels_per_metre, int index);
const ThreeDObjectTexture *TryGetThreeDEyeVehicleTexture(const struct ThreeDVehicleObject *obj, int state, double pixels_per_metre, int index);
bool TryGetThreeDEyeVehiclePaints(const struct ThreeDVehicleObject *obj, int state, double pixels_per_metre, size_t count, std::vector<const ThreeDObjectTexture *> &textures, std::vector<struct ThreeDGpuPaint> &paints, std::vector<std::shared_ptr<const ThreeDObjectTexture>> &held, const std::vector<bool> *used = nullptr, const struct ThreeDVehicleShape *drawn = nullptr);
struct ThreeDModelPicture;
const ThreeDModelPicture *GetThreeDVehicleObjectPreviewPicture(EngineID engine, ZoomLevel zoom, float azimuth);
const ThreeDModelPicture *GetThreeDVehicleObjectPreviewFit(EngineID engine, int side, float azimuth, int &cx, int &cy);
bool ThreeDVehicleObjectPreviewFitMade(EngineID engine, int side, float azimuth);
void ForgetThreeDVehicleObjectPreviews();
void ForgetThreeDFigurePreviews();
bool ThreeDFigurePreviewFitMade(const ThreeDVehicleObject *figure, int side, float azimuth);
const ThreeDModelPicture *GetThreeDFigurePreviewFit(const ThreeDVehicleObject *figure, int side, float azimuth, int &cx, int &cy);
const ThreeDModelPicture *GetThreeDEyeVehiclePicture(const ThreeDEyeVehicle &ev, ZoomLevel zoom, float yaw);
std::string DescribeThreeDVehicleObjectSprites();
std::string DescribeThreeDVehicleWear(const Vehicle *v);
std::string DescribeThreeDObjectWear(std::string_view name);
void QueueThreeDFireworks(TileIndex hut_front);
void AddThreeDEffectsToViewport(ZoomLevel zoom);
bool AddThreeDObjectToViewport(const struct ThreeDVehicleObject *obj, float scale, int x, int y, int z, float facing, ZoomLevel zoom, bool lit = false, int state = 0);
const std::vector<ThreeDPictureLight> *GetThreeDObjectLights(const struct ThreeDVehicleObject *obj, float scale, float facing, ZoomLevel zoom);
bool AddThreeDFigureToViewport(std::string_view name, float scale, int x, int y, int z, float facing, ZoomLevel zoom, TileIndex tile = INVALID_TILE, uint32_t phase = 0, int frame = -1, int state = 0);
bool AddThreeDFigureToViewportInBox(std::string_view name, float scale, int x, int y, int z, float facing, ZoomLevel zoom, TileIndex tile, uint32_t phase, int frame, int state, const std::array<int, 6> *box, float along = 0.0f, int pitch = 0, int roll = 0);
void NoteThreeDBlinking(TileIndex tile, int ticks, double x0, double y0, double x1, double y1, int z0, int z1);
struct ThreeDModelPicture;
const ThreeDModelPicture *GetThreeDFigurePicture(std::string_view name, float scale, float facing, ZoomLevel zoom, TileIndex tile, uint32_t phase, int *height = nullptr, int frame = -1, float yaw = NAN, int z = INT_MIN, int x = 0, int y = 0, int *up = nullptr, int state = 0);
struct ThreeDGpuStandingVehicle;
std::optional<bool> GetThreeDFigureOnCard(std::string_view name, float scale, float facing, ZoomLevel zoom, TileIndex tile, uint32_t phase, int *height, int frame, float yaw, int z, int x, int y, int *up, std::shared_ptr<const ThreeDGpuStandingVehicle> &card);
uint64_t PinThreeDPictures();
void UnpinThreeDPictures(uint64_t pin);
void KeepThreeDPicturesOfBlock();
int ThreeDMapPose(std::string_view figure, int frame);
bool ThreeDPicturesBeingMade();
size_t ThreeDPicturesWaiting();
void MakeThreeDPicturesAtOnce(const std::function<void()> &ask);
extern bool _three_d_pictures_stand_in; ///< drawing the map: pictures not made yet stand in for by the nearest made, made on the thread
uint64_t ThreeDStandInsGiven();
bool ThreeDPictureStandsIn(const ThreeDModelPicture *pic);
void OweThreeDPictureBox(double x0, double y0, double x1, double y1, int z0, int z1, bool mover = false);
void StopThreeDPictureThread();
const ThreeDModelPicture *GetThreeDPlantPicture(std::string_view name, float scale, float stretch, float facing, ZoomLevel zoom, int *height = nullptr, float yaw = NAN, const float *rise = nullptr);
std::optional<bool> GetThreeDPlantOnCard(std::string_view name, float scale, float stretch, float facing, ZoomLevel zoom, int *height, float yaw, std::shared_ptr<const ThreeDGpuStandingVehicle> &card, const float *rise = nullptr);
struct ThreeDHeldThing;
/** A triangle of a thing in the walker's hand on the picture of its eyes (ThreeDHeldThingTriangles()). */
struct ThreeDHeldTriangle {
	const ThreeDObjectTexture *tex = nullptr;
	float sx[3], sy[3];  ///< its corners on the picture, pixels
	float iz[3];         ///< 1 / metres ahead
	float u[3], v[3];    ///< their place in the texture, repeated beyond it
	float light[3];      ///< multiplied in, straight across the picture between them
	bool glow = false;   ///< a material's own light: its light all over it, the first
};
void ThreeDHeldThingTriangles(const ThreeDHeldThing &held, int width, int height, double focal, std::vector<ThreeDHeldTriangle> &out);
bool DrawThreeDHeldThing(const ThreeDHeldThing &held, uint32_t *dst, float *zb, int width, int height, double focal);

/* three_d_vehicle.cpp */
int ThreeDEngineLength(EngineID engine);
Point ThreeDSpriteAnchor(VehicleType type, int length, Direction dir);
double ThreeDChainPositions(VehicleType type, const std::vector<int> &lengths, std::vector<double> &pos);

/* spritecache.cpp */
bool SetThreeDVehicleObjectSprite(SpriteID sprite, uint32_t request);

#endif /* THREE_D_VEHICLE_OBJECT_H */
