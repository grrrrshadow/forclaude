/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file viewport_func.h Functions related to (drawing on) viewports. */

#ifndef VIEWPORT_FUNC_H
#define VIEWPORT_FUNC_H

#include <memory>
#include "gfx_type.h"
#include "sprite.h"
#include "viewport_type.h"
#include "window_type.h"
#include "tile_map.h"
#include "station_type.h"
#include "vehicle_type.h"

static const int TILE_HEIGHT_STEP = 50; ///< One Z unit tile height difference is displayed as 50m.

void SetSelectionRed(bool);

ZoomLevel ViewportZoomMax();

void InitializeWindowViewport(Window *w, int x, int y, int width, int height, std::variant<TileIndex, VehicleID> focus, ZoomLevel zoom);
Viewport *IsPtInWindowViewport(const Window *w, int x, int y);
Point TranslateXYToTileCoord(const Viewport &vp, int x, int y, bool clamp_to_map = true);
Point GetTileBelowCursor();
void UpdateViewportPosition(Window *w, uint32_t delta_ms);
bool ViewportMovesBeforeDrawing(const Window &w);

bool MarkAllViewportsDirty(int left, int top, int right, int bottom);

bool DoZoomInOutWindow(ZoomStateChange how, Window *w);
void ZoomInOrOutToCursorWindow(bool in, Window * w);
bool SmoothZoomTakes(bool in, bool to_cursor, Window *w);
void SmoothZoomStep();
void ConstrainAllViewportsZoom();
Point GetTileZoomCenterWindow(bool in, Window * w);
void FixTitleGameZoom(int zoom_adjust = 0);
void HandleZoomMessage(Window *w, const Viewport &vp, WidgetID widget_zoom_in, WidgetID widget_zoom_out);

/**
 * Zoom a viewport as far as possible in the given direction.
 * @param how Zooming direction.
 * @param w   Window owning the viewport.
 * @pre \a how should not be #ZOOM_NONE.
 */
inline void MaxZoomInOut(ZoomStateChange how, Window *w)
{
	while (DoZoomInOutWindow(how, w)) {};
}

void OffsetGroundSprite(int x, int y);

void DrawGroundSprite(SpriteID image, PaletteID pal, const SubSprite *sub = nullptr, int extra_offs_x = 0, int extra_offs_y = 0);
void DrawGroundSpriteAt(SpriteID image, PaletteID pal, int32_t x, int32_t y, int z, const SubSprite *sub = nullptr, int extra_offs_x = 0, int extra_offs_y = 0);
void AddSortableSpriteToDraw(SpriteID image, PaletteID pal, int x, int y, int z, const SpriteBounds &bounds, bool transparent = false, const SubSprite *sub = nullptr, Point pixel_offset = {});
struct ThreeDModelPicture;
struct ThreeDGpuStandingVehicle;
void AddTurnedVehiclePicture(const ThreeDModelPicture *pic, int ax, int ay, int az, int xmin, int ymin, int zmin, int xmax, int ymax, int zmax, int up = 0);
void AddTurnedVehicleOnCard(std::shared_ptr<const ThreeDGpuStandingVehicle> card, int ax, int ay, int az, int xmin, int ymin, int zmin, int xmax, int ymax, int zmax, int up = 0);
/** A picture of a vehicle drawn in one entry with others (AddTurnedVehiclePictures()), and the world point it hangs from. */
struct TurnedVehiclePart {
	const ThreeDModelPicture *pic;
	int ax, ay, az;
	std::shared_ptr<const ThreeDGpuStandingVehicle> card = nullptr; ///< drawn by the card instead, no picture (ViewportVehiclesOnCard())
};
void AddTurnedVehiclePictures(std::span<const TurnedVehiclePart> parts, int xmin, int ymin, int zmin, int xmax, int ymax, int zmax);
bool ViewportVehiclesOnCard();
bool ViewportDrawingTurned();
bool ViewportDrawingNorthObjects();
bool ViewportDrawingEye();
bool OurGrassDrawsGround(bool eyes);
bool ViewportDrawing3D();
struct TileInfo;
bool ThreeDRocksStandOn(const TileInfo *ti);
bool ThreeDStationStandsOn(const TileInfo *ti);
bool ThreeDDepotStandsOn(const TileInfo *ti);
bool ThreeDLighthouseStandsOn(const TileInfo *ti);
bool ThreeDTransmitterStandsOn(const TileInfo *ti);
bool ThreeDCompanyHQStandsOn(const TileInfo *ti);
bool ThreeDGrfObjectStandsOn(const TileInfo *ti);
void AddCabFigure(std::string_view name, float size, double x, double y, double z, float facing, int frame = 0, int state = 0);
void AddCabFigureWhole(std::string_view name, float size, double x, double y, double z, float facing, int frame = 0);
void AddCabGroundFigure(std::string_view name, double x, double y, double z, float facing);
void AddCabGroundPlant(std::string_view name, float scale, double x, double y, double z, float facing);
struct ThreeDObject;
void AddThreeDTileObject(const ThreeDObject *obj, TileIndex origin, int z);
void AddCabWire(double x0, double y0, double ground0, double x1, double y1, double ground1, double metres, uint32_t colour);
void AddCabMissile(std::string_view name, double x, double y, double z, float facing, float pitch);
void AddCabTumbler(std::string_view name, float size, double x, double y, double z, float facing, int frame, float pitch, float roll);
void AddCabWaterFigure(std::string_view name, float size, double x, double y, double z, double base, float facing, int frame, int state, bool glows, float pitch = 0);
void AddFirstPersonMissilesToEye();
struct ThreeDVehicleObject;
void AddCabCar(const ThreeDVehicleObject *obj, float scale, double x, double y, double z, float facing, bool lit, int state = 0);
bool AddVehicleHullToDraw(int xmin, int ymin, int zmin, int xmax, int ymax, int zmax, int ax, int ay, int az, Point anchor, const Rect &screen);
void AddChildSpriteScreen(SpriteID image, PaletteID pal, int x, int y, bool transparent = false, const SubSprite *sub = nullptr, bool scale = true, bool relative = true);
std::string *ViewportAddString(const DrawPixelInfo *dpi, const ViewportSign *sign, ViewportStringFlags flags, Colours colour);

inline void AddSortableSpriteToDraw(SpriteID image, PaletteID pal, const Coord3D<int32_t> &world, const SpriteBounds &bounds, bool transparent = false, const SubSprite *sub = nullptr)
{
	AddSortableSpriteToDraw(image, pal, world.x, world.y, world.z, bounds, transparent, sub);
}

void StartSpriteCombine();
void EndSpriteCombine();

bool HandleViewportClicked(const Viewport &vp, int x, int y);
void SetRedErrorSquare(TileIndex tile);
void SetTileSelectSize(int w, int h);
void SetTileSelectBigSize(int ox, int oy, int sx, int sy);

void ViewportDoDraw(const Viewport &vp, int left, int top, int right, int bottom);

bool ScrollWindowToTile(TileIndex tile, Window *w, bool instant = false);
bool ScrollWindowTo(int x, int y, int z, Window *w, bool instant = false);

void RebuildViewportOverlay(Window *w);

bool ScrollMainWindowToTile(TileIndex tile, bool instant = false);
bool ScrollMainWindowTo(int x, int y, int z = -1, bool instant = false);

void UpdateAllVirtCoords();
void ClearAllCachedNames();

extern Point _tile_fract_coords;

void MarkTileDirtyByTile(TileIndex tile, int bridge_level_offset, int tile_height_override);

/**
 * Mark a tile given by its index dirty for repaint.
 * @param tile The tile to mark dirty.
 * @param bridge_level_offset Height of bridge on tile to also mark dirty. (Height level relative to north corner.)
 * @ingroup dirty
 */
inline void MarkTileDirtyByTile(TileIndex tile, int bridge_level_offset = 0)
{
	MarkTileDirtyByTile(tile, bridge_level_offset, TileHeight(tile));
}

void MarkTileDirtyBetween(TileIndex tile, int z0, int z1, int reach = 0);
void MarkWorldBoxDirty(double x0, double y0, double x1, double y1, int z0, int z1, bool mover = false, bool light_only = false);

/**
 * Why places of the map are marked to be drawn again just now, for the diary of the frames (snimky.log, "oznaceno k
 * prekresleni"): the player's #374, the map standing still had a hundred and more pieces of it laid again by the card
 * every five seconds, and nothing said what marked them.
 */
enum class DirtyWhy : uint8_t {
	Other,    ///< nothing told: counted by the kind of the tile, a box as a box
	Objects,  ///< an object of a building made ready in the background
	Pictures, ///< a picture, a shape or a texture of a thing made in the background
	Animated, ///< the game's animated tiles
	Figures,  ///< a figure whose frame changed
	End,
};
struct DirtyWhyScope {
	DirtyWhy before;
	explicit DirtyWhyScope(DirtyWhy why);
	~DirtyWhyScope();
};
/**
 * The life of the land going on while it lasts (RunTileLoop(): grass, trees, houses, fields): on the turned main view far
 * out its changes are laid at most every so often, with the animations (DirtyIsAmbient() of viewport.cpp).
 */
struct DirtyAmbientScope {
	bool before;
	DirtyAmbientScope();
	~DirtyAmbientScope();
};

Point GetViewportStationMiddle(const Viewport &vp, const Station *st);

struct Station;
struct Waypoint;
struct Town;

void SetViewportCatchmentStation(const Station *st, bool sel);
void SetViewportStationRect(const Station *st, bool sel);
void SetViewportCatchmentWaypoint(const Waypoint *wp, bool sel);
void SetViewportWaypointRect(const Waypoint *wp, bool sel);
void SetViewportCatchmentTown(const Town *t, bool sel);
void MarkCatchmentTilesDirty();

extern float _title_night;
bool IsNightNow();
uint8_t NightLightLevel();
struct Vehicle;
bool VehicleLightsOn(const Vehicle *v);
bool VehicleBrakeLightsOn(const Vehicle *v);

template <class T>
void SetViewportCatchmentSpecializedStation(const T *st, bool sel);

template <>
inline void SetViewportCatchmentSpecializedStation(const Station *st, bool sel)
{
	SetViewportCatchmentStation(st, sel);
}

template <>
inline void SetViewportCatchmentSpecializedStation(const Waypoint *st, bool sel)
{
	SetViewportCatchmentWaypoint(st, sel);
}

void TurnedCardLayDirty(int left, int top, int right, int bottom);
void TurnedMovingLayerUpdate();
void TurnedCardLayMovers();

#endif /* VIEWPORT_FUNC_H */
