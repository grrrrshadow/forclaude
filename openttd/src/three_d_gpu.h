/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file three_d_gpu.h The 3D objects drawn on the graphics card: the pictures of the vehicles, figures and effects
 * (RasterObject() of three_d_vehicle_object.cpp), with the same camera, light and paint, drawn by the card instead of
 * triangle by triangle on the processor, and read back as the same pictures (the player, 18. 10.: "why do we draw with
 * the processor and not normally with the graphics"; "let us start by moving all the work with 3D objects to the GPU").
 *
 * The card is driven from a thread of its own, with an OpenGL context of its own (EGL under Linux, a hidden window's
 * WGL under Windows), apart from the video driver's: whatever thread wants a picture hands it over and waits. What it
 * needs of an object -- its corners, its triangles by texture, its textures -- is put on the card once and kept by the
 * thing's number (ThreeDUniqueId). Where there is no card to be had, or a picture it cannot hold, the processor draws as
 * before.
 */

#ifndef THREE_D_GPU_H
#define THREE_D_GPU_H

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

struct ThreeDVehicleShape;
struct ThreeDBonesFrame;
struct ThreeDObjectTexture;
struct ThreeDDetailMask;
struct ThreeDParts;

/** A 4x4 matrix, rows first: a point (x, y, z, 1) of a shape to the picture's (x, y pixels, z depth, 1). */
using ThreeDGpuMatrix = std::array<float, 16>;

/**
 * The triangles of a shape drawn, of the parts shown (ThreeDGpuTrianglesOf()): what the card draws a texture at a
 * time, in the order the processor draws them (the first of two at the same depth stays). Made once for a shape and
 * its parts, on whichever thread asks.
 */
struct ThreeDGpuTriangles {
	uint64_t uid = 0;                ///< its own number, for the card
	std::vector<uint32_t> indices;   ///< the corners of the triangles, the opaque first, then the glass
	struct Run {
		uint32_t first = 0;          ///< the first index
		uint32_t count = 0;          ///< and how many
		uint32_t texture = 0;        ///< the texture of these triangles (its index)
		int8_t facing = 0;           ///< a building's: the side seen, 1 where the corners go round clockwise on the picture, -1 the other, 0 both
		bool decal = false;          ///< drawn nearer (ThreeDVehicleShape::tex_decal), its texture the one it is drawn with (Undecal())
	};
	std::vector<Run> opaque;         ///< the triangles drawn through the depth
	std::vector<Run> glass;          ///< the vehicle's glass, drawn see-through after all else
	std::vector<bool> used;          ///< by texture index, whether any triangle drawn has it
};

std::shared_ptr<const ThreeDGpuTriangles> ThreeDGpuTrianglesOf(const ThreeDVehicleShape &shape, const ThreeDParts &parts, bool vehicle, size_t textures, bool without_driver_seat = false);

/**
 * How the card paints a texture's texels as it draws them -- as RasterObject() paints them on the processor, each step
 * only where it has what it needs: the details in the vehicle's colours of its set (a detail's mask index, and the
 * colours of its indices: detail_colours), the body's paint coloured and faded, an add-on's colour, an effect's tint,
 * the rust. Colours 0-255. The masks are a level of detail as the texture, their grey in the red; the textures drawn
 * as they are when nothing paints them.
 */
struct ThreeDGpuPaint {
	const ThreeDDetailMask *detail = nullptr;      ///< the mask index of each texel, nullptr: no details painted
	/** By mask index (the rows) the detail's colour at each lightness (the columns), its alpha 255; a detail turned
	 * (ShiftTrueColourHue()) alpha 128 and in its first texel its turn + 128, its saturation and value; else alpha 0. */
	const ThreeDObjectTexture *detail_colours = nullptr;
	bool body = false;                                    ///< the body's paint: where paint_mask is grey, or all of it
	const ThreeDObjectTexture *paint_mask = nullptr;
	bool coloured = false;                                ///< the paint's colour at the texture's lightness (start)
	std::array<float, 3> colour{}, target{};              ///< the paint's colour; what it fades to
	float start = 255, fade = 0;
	const ThreeDObjectTexture *addon_mask = nullptr;      ///< an add-on's colour where it is grey, nullptr none
	std::array<float, 3> addon_colour{};
	float addon_start = 255;
	bool tinted = false;                                  ///< multiplied by tint (an effect's colour)
	std::array<float, 3> tint{};
	const ThreeDObjectTexture *rust_mask = nullptr;       ///< the rust where it is grey, nullptr none
	std::array<float, 3> rust_colour{};
	float rust_time = 0, rust_ramp = 1;
	bool rust_gradual = false;                            ///< the grey is when it starts (else how much)
	const struct ThreeDVehicleRust *rust_pieces = nullptr; ///< the rust of pieces (the mask's red a piece, its green the delay), nullptr none
	uint8_t rust_variant = 0;                             ///< and the order its pieces rust in (ThreeDVehicleState::rust_variant)

	/** Whether it paints anything. */
	bool Any() const { return this->detail != nullptr || this->body || this->addon_mask != nullptr || this->tinted || this->rust_mask != nullptr; }
};

/** A shape drawn into a picture on the card. */
struct ThreeDGpuMesh {
	const ThreeDVehicleShape *shape = nullptr;
	std::shared_ptr<const ThreeDGpuTriangles> triangles;
	ThreeDGpuMatrix matrix{};           ///< its corners to the picture
	std::array<float, 3> light{};       ///< n . light is the light's angle at a corner of normal n (0.55 + 0.45 max(0, n . light))
	bool lit = false;                   ///< lit by its normals; else as its texture is
	std::vector<const ThreeDObjectTexture *> textures; ///< by texture index, as they are; nullptr: those triangles not drawn
	std::vector<ThreeDGpuPaint> paints; ///< by texture index, how it is painted as drawn; empty or shorter: as it is
	/** The view from the eyes' (THREE_D_GPU_EYE_WHEELS at most): each turning wheel's corners moved so in the shape's own
	 * frame (ThreeDVehicleShape::corner_wheel n: wheels[n - 1]); empty, they stand. */
	std::vector<ThreeDGpuMatrix> wheels;
	/** A figure on bones posed by the card (ThreeDGpuPosesBones()): its frame's joints, the shape its shape at rest
	 * (ThreeDVehicleShape::corner_joints); nullptr, the shape as it is. */
	std::shared_ptr<const ThreeDBonesFrame> bones;
	uint32_t glow_all = 0;              ///< its own light over all its materials, as ThreeDVehicleShape::Glow() gives a material's (a thing of the sea at night); 0 each its own
	std::string_view name;              ///< what it is (its object's name): the diary names what the card draws most (ThreeDGpuTimes())
	/** The own light of its triangles of a texture. */
	uint32_t Glow(size_t texture) const;
};
static constexpr size_t THREE_D_GPU_EYE_WHEELS = 32;

/** A triangle of the glass of a light on at night, placed on the picture already: drawn in its colour, marked lit. */
struct ThreeDGpuNightTriangle {
	float x[3], y[3], depth[3];
	uint32_t colour;                    ///< Colour::data
};

/** A picture to draw on the card, and what comes of it. */
struct ThreeDGpuPicture {
	int width = 0, height = 0;          ///< pixels
	float depth_near = 0, depth_far = 1; ///< the depths of all drawn lie between these
	float glass_alpha = 0.15f;          ///< how much of the glass's colour a layer of it lays over what is behind
	std::vector<ThreeDGpuMesh> meshes;  ///< the vehicle first, then its crew; the glass of all after all else
	std::vector<ThreeDGpuNightTriangle> night;
	std::vector<uint32_t> pixels;       ///< what comes: the colours (Colour::data), their alpha multiplied in, top row first
	std::vector<uint8_t> lit;           ///< and whether a pixel is lit (not 0): the glass of a light on, a material's own light; empty when not read_lit
	bool read_lit = false;              ///< whether the lit pixels are read back: at night, or with a material's own light
	bool drawn = false;                 ///< what came: whether the card drew it (ThreeDGpuRender()); not, the processor draws it
};

/**
 * A building's triangles drawn by the card among what stands on the turned view (ThreeDGpuStanding), as DrawObjectInto()
 * of viewport.cpp draws them (the player, 18. 10.: the houses on the card): each pixel its texture's texel -- a hole
 * filled from the nearest within three texels, as the processor fills it --, shaded by the light of the corners about
 * it; the side facing away left out; the nearer kept.
 */
/**
 * A part of a building's first texture the card paints as it draws it (the player, 14. 11.: "why does the card not keep
 * one pattern and colour it?"): where the mask has the part, the texture's colour turned to the part's as bright as the
 * texel is of `start`, and the part's pattern laid over it by the building's own surface -- level across, up its slope,
 * a picture every pattern_m metres --, as ThreeDObject::Painted() of three_d_objects.cpp paints a copy of the texture.
 * The texture, the masks and the patterns are on the card once for every building and paint.
 */
struct ThreeDGpuBuildingPaint {
	const ThreeDObjectTexture *mask = nullptr;    ///< the part where its red is, as much
	std::array<float, 3> colour{};                ///< its colour, 0 .. 255
	float start = 255.0f;                         ///< a texel this bright is the colour as it is
	const ThreeDObjectTexture *pattern = nullptr; ///< its pattern's finest picture, nullptr none
	float pattern_m = 0;                          ///< metres a picture of the pattern
	bool only_sloped = false;                     ///< the pattern not on a level surface
};

/** A building's parts painted by the card at most (ThreeDGpuBuildingPaint): more, the processor paints its texture. */
static constexpr size_t THREE_D_GPU_BUILDING_PAINTS = 4;

struct ThreeDGpuBuilding {
	uint64_t uid = 0;                     ///< its shape's number (ThreeDObjectShapeView::uid)
	std::span<const float> pos;           ///< its corners, world units from its north corner
	std::span<const float> uv;            ///< their u, v
	std::span<const uint16_t> light;      ///< their light, 256 as it is; empty: all 256
	std::span<const uint32_t> tri;
	std::span<const int8_t> facing;       ///< each triangle's side facing out (1 its corners' order, -1 the other, 0 both); empty: both
	std::span<const uint8_t> tri_tex;     ///< each triangle's texture; empty: all the first
	/* Its lit glass of the night, kept on the card with its shape (the turned map, ThreeDGpuStandingBuilding::night_held):
	 * corners as pos, their u, v, three corners a triangle, each triangle's texture (empty: all the first). */
	std::span<const float> night_pos;
	std::span<const float> night_uv;
	std::span<const uint32_t> night_tri;
	std::span<const uint8_t> night_tex;
	std::vector<const ThreeDObjectTexture *> textures;
	std::vector<ThreeDGpuBuildingPaint> paints; ///< its first texture painted by the card (the view from the eyes); empty: as it is
	std::array<float, 3> to_metres{1.0f, 1.0f, 1.0f}; ///< its corners' units to metres along x, y and up (the patterns' size)
	bool cull = true;                     ///< the sides facing away left out (the rig: test3d zadni 0 draws them)
};

/**
 * A texture of the ground of the turned map on the card (ThreeDGpuGround): the kept picture of the ground facing north
 * (TurnedGround of viewport.cpp), or the picture of a tile with a foundation. The card keeps it by its key; the kept
 * picture of the ground sends only its rects drawn again since it was last laid by the card.
 */
struct ThreeDGpuGroundTexture {
	uint64_t key = 0;                 ///< the same key, the same texture on the card
	uint64_t generation = 0;          ///< another generation: its pixels sent whole, unless the card has the one before
	uint64_t from_generation = 0;     ///< a generation the card may have: moved to from_x, from_y of this one, then the rects sent
	int from_x = 0, from_y = 0;
	int width = 0, height = 0;
	const uint32_t *pixels = nullptr; ///< Colour::data, top row first, width a row
	bool atlas = false;               ///< a small one, kept among others in one texture on the card (a tile's)
	bool smooth_roads = false;        ///< its roads' surface as the game draws it (THREE_D_GPU_ROAD_SURFACE): smoothed by the card where sent (DrawEyeRoad() of viewport.cpp)
	std::vector<std::array<int, 4>> changed; ///< x, y, w, h drawn again since the card last had it (or since from_generation)
};

/** A triangle of the ground: its corners where they land in the block and where they are in their texture, both in pixels. */
struct ThreeDGpuGroundTriangle {
	float x[3], y[3], u[3], v[3];
	uint32_t texture; ///< in ThreeDGpuGround::textures
};

/**
 * The ground of a block of the turned map laid by the card (GPU point 3; DrawTexturedTriangle() of viewport.cpp): the
 * triangles in their order, each over those before, every pixel at its middle the texel under it -- one its texture has
 * nothing for (0) takes the nearest drawn within three --, read back into the block's pixels.
 */
struct ThreeDGpuGround {
	int width = 0, height = 0;   ///< the block, pixels
	uint32_t clear = 0;          ///< what the block holds where no ground is
	std::vector<ThreeDGpuGroundTexture> textures;
	std::vector<ThreeDGpuGroundTriangle> triangles;
	uint32_t *out = nullptr;     ///< the block's pixels, top row first, read back into
	int out_pitch = 0;           ///< pixels a row of them
	/* Or laid into the picture of the view's ground on the card (ThreeDGpuViewGround()), not read back: shown straight
	 * from the card under the screen, the processor leaving a hole for it (the player, 26. 10.: "the card to compose the
	 * turned map"). */
	bool into_view = false;
	int view_x = 0, view_y = 0;  ///< where the block is in it, pixels from its top left
	int view_w = 0, view_h = 0;  ///< its size: the view's (made anew, all black, when another)
	int move_x = 0, move_y = 0;  ///< before the block is laid, what it holds moved by so many pixels (the view moved); a block of no size only moves it
	int view = 0;                ///< whose pictures of the view (THREE_D_GPU_VIEWS): 0 the turned main view's, 1 on the small views'
	/** Into the view's picture only these parts of the block, x, y, w, h pixels of it, apart from each other: each
	 * cleared and laid, the rest of the block as it was (what changed on the view, TurnedCardLayChanged() of
	 * viewport.cpp, as ThreeDGpuStanding::parts); empty all of the block. */
	std::vector<std::array<int, 4>> parts;
	/**
	 * Texels a pixel of the sprites is at the zoom (4 at 4x in, 1 at the usual zoom and out): a texel the texture has
	 * nothing for takes the nearest drawn within three of those, not of texels (GROUND_FRAGMENT).
	 */
	int fill_step = 1;
	/** The view's pictures let go of instead (the small view closed, ThreeDGpuForgetView()), and its kept ground's
	 * texture by this key (ThreeDGpuGroundTexture::key), 0 none. */
	bool forget = false;
	uint64_t forget_key = 0;
};

/**
 * The views whose pictures the card shows straight from it: the turned main view (0) and so many small views less one
 * (ThreeDGpuGround::view). Once 8: the player's log of 5. 11., buying in a depot with twenty vehicles' windows open, had
 * the seven on the card and the other thirteen drawn the old way by the processor at every change in them ("karta
 * plna"), 2 to 10 frames a second on the phone. A vehicle's window's pictures are a few hundred kilobytes.
 */
static constexpr int THREE_D_GPU_VIEWS = 32;

/**
 * A building of the view from the eyes on the card (ThreeDGpuEyePicture): its triangles as the processor draws them for
 * the view (the houses' job of the eye's frame, viewport.cpp) -- each pixel its texture's texel, none where the texel is
 * 0 or off the texture, shaded by its triangle's light (its corners' mean), the side facing away left out.
 */
struct ThreeDGpuEyeBuilding {
	ThreeDGpuBuilding building;
	ThreeDGpuMatrix matrix{}; ///< its corners (world units from its north corner) to the card's clip space: w how far ahead
};

/**
 * The objects of the view from the eyes drawn on the card at once (the player, 20. 10.: "from the eyes it is to be
 * drawn by the GPU, all the objects by the GPU"), the nearer kept; what comes is their pixels and how near each is,
 * laid into the eye's picture where they are nearer than what is there.
 */
struct ThreeDGpuEyePicture {
	int width = 0, height = 0;     ///< pixels
	float near_plane = 1;          ///< the nearest drawn, world units ahead (not "near": a macro of windows.h)
	std::vector<ThreeDGpuEyeBuilding> buildings;
	std::vector<ThreeDGpuMesh> meshes; ///< the figures by their triangles (CabDrawFigureModel() of viewport.cpp), each matrix to the card's clip space; their glass after all else
	float glass_alpha = 0.15f;     ///< how much of the glass's colour a layer of it lays over what is behind
	bool read_glow = false;        ///< at night: what has a light of its own read back too (glow)
	std::vector<uint32_t> pixels;  ///< what comes: the colours (Colour::data), top row first; alpha below 255 see-through, its colour multiplied in
	std::vector<float> depth;      ///< and 1 / how far ahead each is, as the eye's depth has it; 0 where nothing
	/** With read_glow, a material with a light of its own by that light alone (drawn again over the dark, as
	 * glow_after_night of viewport.cpp), its alpha the glass's; 0 elsewhere. */
	std::vector<uint32_t> glow;
};

/** A texture the triangles of the eye's frame draw from (ThreeDGpuEyeFrame): its texels as they are (Colour::data), 0 none. */
struct ThreeDGpuEyeTexture {
	const uint32_t *px = nullptr;
	int w = 0, h = 0;
	uint64_t uid = 0; ///< kept on the card by this number for the frames to come; 0: this frame's alone
	const ThreeDGpuGroundTexture *ground = nullptr; ///< or the kept ground of the view from the eyes: the card keeps its own, sent what was drawn into it since
};

/** A corner of a triangle of the eye's frame, placed on the picture already (CabVertex of viewport.cpp), with how its triangle is drawn (CabRasterRows()). */
struct ThreeDGpuEyeCorner {
	float sx, sy; ///< on the picture, pixels, y down
	float iw;     ///< 1 / how far ahead
	float u, v;   ///< the texel of its texture there
	float light;  ///< its light, 256 as it is (ShadedPixel())
	float alpha;  ///< 256 whole, below see-through
	float how;    ///< THREE_D_GPU_EYE_FILL, THREE_D_GPU_EYE_REPEAT, THREE_D_GPU_EYE_CORNER_LIGHT
};
static constexpr int THREE_D_GPU_EYE_FILL = 1;         ///< a hole of its texture filled from the nearest texel within three (CAB_FILL_HOLES)
static constexpr int THREE_D_GPU_EYE_REPEAT = 2;       ///< its texture repeated beyond its edges (CAB_REPEAT)
static constexpr int THREE_D_GPU_EYE_CORNER_LIGHT = 4; ///< the light of each corner, straight across the picture between them (a thing in the hand)
static constexpr int THREE_D_GPU_EYE_TEXEL_ALPHA = 8;  ///< see-through times its texel's alpha (a material "BLEND", CAB_TEXEL_ALPHA)
static constexpr int THREE_D_GPU_EYE_ROAD = 16;        ///< the ground: its texels of a road (THREE_D_GPU_ROAD_SURFACE, THREE_D_GPU_ROAD_MARK) between their four, the marks' edges sharp (CAB_ROAD)
static constexpr int THREE_D_GPU_EYE_GRASS = 32;       ///< the ground: its texels of our grass (THREE_D_GPU_GRASS) coloured from our grass's picture at the world point the pixel shows (CAB_GRASS)
/** A texel of the ground of the view from the eyes on a road (DrawEyeRoad() of viewport.cpp), by its alpha: its surface smoothed, a white mark. */
static constexpr uint8_t THREE_D_GPU_ROAD_SURFACE = 253;
static constexpr uint8_t THREE_D_GPU_ROAD_MARK = 254;
/** A texel of the ground of the view from the eyes, its alpha: water smoothed as a road's surface, among its own alone (DrawEyeWater() of viewport.cpp). */
static constexpr uint8_t THREE_D_GPU_WATER_SURFACE = 251;
/** A texel of the ground of the view from the eyes of our grass (DrawOurGrass() of viewport.cpp), by its alpha: no colour, its
 * red which tint of ThreeDGpuEyeFrame::grass_tint, its green its light in 128ths (the game's grass on that slope). */
static constexpr uint8_t THREE_D_GPU_GRASS = 252;
/**
 * A texel of the ground of the view from the eyes on the edge of a river's bank (DrawEyeWater() of viewport.cpp; the player,
 * test3: "round off the big pixels, the edge between the grass and the water is in squares"), its alpha this and the
 * tile's sides of the land (1 north-east, 2 south-east, 4 south-west, 8 north-west): its colour the water's; our grass
 * where the point the pixel shows is within the bank's wavy edge (EyeRiverBankInside()), else the water.
 */
static constexpr uint8_t THREE_D_GPU_BANK_EDGE = 234;
/** The bank's edge: so far in from the side of the land, world units, less a wave along it (EyeRiverBankInside(), the card's alike). */
static constexpr float THREE_D_GPU_BANK_REACH = 1.75f;

/** Triangles of the eye's frame of one texture, in the order they are drawn: corners first to first + count. */
struct ThreeDGpuEyeRun {
	uint32_t texture = 0; ///< ThreeDGpuEyeFrame::textures
	uint32_t first = 0, count = 0;
	bool glass = false;   ///< see-through: laid over what is behind by its alpha, its depth not kept
};

/** A light of the night lighting what is about it on the eye's frame: a lamp's (DrawEyeLampLight()) or a witch's (DrawEyeWitchLight()). */
struct ThreeDGpuEyeLight {
	enum Kind : int { LAMP, LANTERN, TORCH };
	int kind = LAMP;           ///< a house's lamp shines down only; a lantern all round; a torch along its beam
	float x, y, zu;            ///< where, world units from the eye, its height as x and y (CAB_Z_SCALE)
	float reach;               ///< how far it lights, world units
	float r, g, b;             ///< its colour, 0-255
	float dx = 0, dy = 0, dz = 0; ///< a torch's beam's direction, a unit long (dz in metres as dx and dy)
	float cos_edge = 0;        ///< and the cosine of its half angle
	int x0 = 0, y0 = 0, x1 = -1, y1 = -1; ///< the pixels it may reach
};

/** A soft spot of light added to the eye's frame (AddNightLight() of viewport.cpp), hidden behind what is nearer than its middle. */
struct ThreeDGpuEyeGlow {
	float sx, sy, rx, ry;  ///< its middle and half sizes, pixels
	float r, g, b;         ///< its colour, 0-255
	float strength;
	float iw;              ///< its middle's 1 / how far ahead: hidden where the picture is nearer there by more than hidden_by; 0 never hidden
	float hidden_by = 1.05f;
	float lamp = 0;        ///< 1: a lamp's (a car's light, a window): none of it over what is drawn nearer than the lamp; 0: a pool of light, all of it
};

/** A ball of smoke or a blast laid over the eye's frame (DrawEyeBlasts()), hidden by the pixel behind what is nearer than its middle. */
struct ThreeDGpuEyeBlast {
	float sx, sy, radius, iw;
	float r, g, b, alpha;
};

/** A star of the night sky of the eye's frame (DrawEyeSky()): a pixel, and a little cross for a bright one. */
struct ThreeDGpuEyeStar {
	int x, y;
	float r, g, b; ///< 0-255
	int a;         ///< how much of its colour is added, 255ths
	bool cross;
};

/**
 * A step of the eye's frame drawn on the card (ThreeDGpuEyeFrame), as a pass or a job of the processor's frame
 * (EyeFrame of viewport.cpp) draws it: what is drawn in its order, and the jobs over the whole picture as the
 * processor computes them, pixel by pixel.
 */
struct ThreeDGpuEyeStep {
	enum class Kind : uint8_t {
		Background,     ///< the sky down to the horizon (horizon), the ground under it
		Triangles,      ///< runs first_run to first_run + runs
		Objects,        ///< the buildings and the figures by their triangles (objects); their glass after the triangles that follow
		Lay,            ///< a picture of its own laid in where it is and nearer (a tunnel seen through its portal): lay_px, lay_z over lay_rect
		Haze,           ///< the far fading into colour from from on, over depth (the haze job of CollectEyeFrame())
		FarHaze,        ///< the haze far off: from from to to, the ground under the horizon all of it
		Shadows,        ///< the sun's shadows of the buildings (DrawEyeShadows()): shadow_map
		Night,          ///< the picture darkened by colour 256ths, then the glows
		Glows,          ///< glows added
		GlowAfterNight, ///< the figures' own light again over the dark, where they are still what is seen
		Lamps,          ///< lights lighting what is about them (lights), each pixel's own colour out of the dark by colour (the night's 256ths)
		Sky,            ///< the stars and the moon where nothing is drawn above the horizon
		Blasts,         ///< blasts laid over
	};
	Kind kind = Kind::Triangles;
	size_t first_run = 0, runs = 0;
	std::shared_ptr<ThreeDGpuEyePicture> objects;
	std::vector<uint32_t> lay_px;
	std::vector<float> lay_z;
	std::array<int, 4> lay_rect{}; ///< Lay: where on the picture lay_px and lay_z are, x, y (rows from the top), width, height
	std::array<float, 3> colour{};
	std::array<float, 3> absorb{}; ///< FarHaze under the water: how much of red, green and blue the water takes a world unit past from, 0 the haze from from to to
	bool hull = false;             ///< FarHaze under the water, the eye in a boat's hull (EyeHull of viewport.cpp): the way through the hull is no water
	std::array<std::array<float, 3>, 8> hull_sides{}; ///< its sides from the eye, a side's nx, ny, c: within it where nx * x + ny * y <= c
	std::array<float, 2> hull_z{}; ///< its keel and its top from the eye, the height as x and y
	float from = 0, to = 0, depth = 0, horizon = 0;
	std::vector<ThreeDGpuEyeGlow> glows;
	std::vector<ThreeDGpuEyeLight> lights;
	std::vector<ThreeDGpuEyeBlast> blasts;
	std::vector<ThreeDGpuEyeStar> stars;
	std::array<float, 3> moon{};     ///< the moon on the sky: x, y, radius, pixels; radius 0 not seen
	/** Lamps in a tunnel (EyeTube of viewport.cpp): its tube from the eye along it (its portals' planes), its middle across and half its width; axis -1 none, 0 x, 1 y; by day no light out of it. */
	std::array<float, 4> tube{};
	int tube_axis = -1;
	bool tube_day = false;
	/** The map of the shadows (CabShadowMap of viewport.cpp): kept on the card by key. */
	struct ShadowMap {
		uint64_t key = 0;
		int nu = 0, nv = 0;
		const float *nearest = nullptr;
		float u0 = 0, v0 = 0, texel = 1, bias = 0; ///< u0, v0 from the eye
		float sun0 = 0;                            ///< how near to the sun the eye is (the map's nearest from it)
		std::array<float, 3> sun{}, a{}, b{};
	} shadow_map;
};

/** The kinds of our grass (viewport.cpp OurGrassGround): the grass's 5 and the 8 stages of a farm's field it is tinted to. */
static constexpr int THREE_D_GPU_GRASS_KINDS = 14;

/**
 * The whole view from the eyes drawn on the card (the player, 20. 10.: "draw as it is to be drawn, so that it does not
 * jerk"): its steps in their order, the triangles' corners and textures they point to, and what comes of it.
 */
/**
 * An eye the view from the eyes is drawn for (ThreeDGpuEyeFrame::views): where it is from the eye the frame was
 * collected for -- x, y world units, up as the eye's frame has it (CAB_Z_SCALE) -- and how it looks, as CabEye of
 * viewport.cpp. The card projects what was collected anew for it (VR: the other eye, the head turned since).
 */
struct ThreeDGpuEyeView {
	std::array<float, 3> move{};
	float fx = 1, fy = 0, rx = 0, ry = 1;
	float focal = 1, cx = 0, cy = 0;
	float sp = 0, cp = 1;
};

struct ThreeDGpuEyeFrame {
	int width = 0, height = 0;
	float near_plane = 1;            ///< the nearest drawn, world units ahead
	std::array<float, 12> eye{};     ///< x, y, z, fx, fy, rx, ry, focal, cx, cy, sp, cp (CabEye of viewport.cpp)
	std::vector<ThreeDGpuEyeTexture> textures;
	std::vector<ThreeDGpuEyeCorner> corners;
	std::vector<ThreeDGpuEyeRun> runs;
	std::vector<ThreeDGpuEyeStep> steps;
	/** Our grass of the ground's texels of it (THREE_D_GPU_EYE_GRASS): its picture (one of textures, -1 none), over how many
	 * world units it runs each way, the eye's x and y within such a run, each kind's tint (red, green, blue of each). */
	int grass_texture = -1;
	float grass_units = 0;
	std::array<float, 2> grass_eye{};
	std::array<float, 3 * THREE_D_GPU_GRASS_KINDS> grass_tint{};
	bool show = false;               ///< to be shown straight from the card (ThreeDGpuShows()): no pixels read back
	uintptr_t show_client = 0;       ///< whose window shows it (the window's camera): its own pictures to be shown from, not another window's
	/** The eyes it is drawn for side by side, each into a picture width wide, the first on the left (VR, TEMATA 503:
	 * two eyes from one collecting); none: the eye it was collected for alone. */
	std::vector<ThreeDGpuEyeView> views;
	std::vector<uint32_t> pixels;    ///< what comes: the colours (Colour::data), top row first; or
	uint32_t shown = 0;              ///< the texture of the video driver's OpenGL it is in, top row first (shown)
};

/**
 * A picture of a thing standing on the turned map as the card lays it (ThreeDGpuStanding): its colours with their alpha
 * multiplied in (Colour::data, what it gives over black), top row first; a pixel lit at night (a window, a lamp's
 * glass: the night does not darken it) whole, of alpha THREE_D_GPU_LIT_ALPHA; one lit and see-through (a lighthouse's
 * beam, the colleague's material "paprsek" of alpha 0.16: the night darkens what is behind it, not it) of an odd
 * alpha below it, one not lit of an even one (ThreeDGpuStandingAlpha()).
 */
struct ThreeDGpuStandingPicture {
	int width = 0, height = 0;
	std::vector<uint32_t> pixels;
};
static constexpr uint8_t THREE_D_GPU_LIT_ALPHA = 254;

/**
 * The alpha a pixel of a picture for the card has (ThreeDGpuStandingPicture): 255 whole; THREE_D_GPU_LIT_ALPHA whole and
 * lit (its colour then without its alpha in it); below, see-through -- odd lit, even not. Nearly whole as whole.
 * @param a how much of what is behind it hides, 0-255
 * @param lit whether the night leaves it lit
 */
inline uint8_t ThreeDGpuStandingAlpha(int a, bool lit)
{
	if (lit) return a >= 252 ? THREE_D_GPU_LIT_ALPHA : static_cast<uint8_t>(std::max(0, a) | 1);
	return a >= 253 ? 255 : static_cast<uint8_t>(std::max(0, a & ~1));
}

/**
 * A building of the turned map drawn by the card among what stands on a block (ThreeDGpuStandingItem::building), as
 * DrawObjectInto() of viewport.cpp draws it: its triangles through the depth of all laid on the block
 * (ThreeDGpuStanding::depth), each pixel where it is nearer than what is there, the figures on it after them, at night
 * its lit glass over them.
 */
struct ThreeDGpuStandingBuilding {
	ThreeDGpuBuilding building;
	ThreeDGpuMatrix matrix{};             ///< a corner (world units from its north corner) to the block: x, y pixels, z how near, 0-1 (ThreeDGpuStanding::depth)
	bool clear = true;                    ///< the first of the parts drawn in one (not the farm's hay, the doors)
	int clear_x = 0, clear_y = 0, clear_w = 0, clear_h = 0; ///< the rectangle it and its figures cover, pixels of the block
	/** At night its lit glass: each triangle's corners on the block already -- x, y pixels, z how near (0-1, as the
	 * matrix's), u, v of its texture (0-1), 256 --, drawn as they are where they are nearer, marked lit. */
	std::vector<float> night;
	std::vector<uint8_t> night_texture;   ///< each such triangle's texture (ThreeDGpuBuilding::textures)
	/** At night its lit glass as the card holds it with its shape (ThreeDGpuBuilding::night_pos), laid through the
	 * matrix as its walls, nearer by night_nearer of the depth 0-1: no corner of it placed by the processor -- by night
	 * that was half of what a building cost the main thread each time it was laid (the rig, the player's save). */
	bool night_held = false;
	float night_nearer = 0;
	/** Given without waiting (ThreeDGpuStanding::held_only): the numbers of its textures (0 none) and of its paints'
	 * masks and patterns as the card holds them, taken when it was given -- the pointers of the building not read on
	 * the card's thread then, what they point to may go meanwhile. */
	std::vector<uint64_t> texture_uids;
	std::vector<std::array<uint64_t, 2>> paint_uids;
};

/** The most a vehicle (or a figure) drawn by the card among what stands is across or high, subpixels (ThreeDGpuStandingVehicle). */
static constexpr int THREE_D_GPU_VEHICLE_FRAME = 2048;

/**
 * A vehicle of the turned map drawn by the card among what stands on a block, with no picture of it made (the player,
 * 25. 10.: "finish the move to the GPU"): its shapes as its picture would have them (PrepareGpuObject() of
 * three_d_vehicle_object.cpp), drawn at supersample times its size into a picture of the card's own, shrunk from it
 * there as the processor shrinks the picture into the pictures kept on the card, and laid from them as a picture is;
 * nothing read back. Looking the same in another block or frame (key), it is laid from them again, not drawn.
 */
struct ThreeDGpuStandingVehicle {
	ThreeDGpuPicture pic;      ///< its shapes, at supersample times the block's pixels (its size whole multiples of it)
	uint64_t key = 0;          ///< what it looks like (the object, its angles, its state): shrunk once, kept on the card by it among the pictures
	int supersample = 1;
	int left = 0, top = 0;     ///< its top left from the world point it hangs from, pixels of the block
	int width = 0, height = 0; ///< pixels of the block
	std::vector<std::shared_ptr<const ThreeDObjectTexture>> held; ///< what its paints need, kept till it is drawn
	/** Given without its shapes, the card keeping its picture by its key (ThreeDGpuStandingKeeps()); let go of since: not
	 * laid, counted in ThreeDGpuStanding::missing. */
	bool kept_only = false;
	/**
	 * How near each of its pixels is, from its own depth (the player's test6: the gates and the iron of a depot drawn
	 * over the engine, its nearness of its box only): a subpixel of its picture at row osy (subpixels down from the world
	 * point it hangs from) and depth od of its picture (ThreeDGpuPicture::depth_near, depth_far) as near_osy * osy +
	 * near_od * od nearer than that point -- xr + yr + 2 z of the turned world, as the buildings' (ThreeDGpuStanding::depth).
	 * Shrunk, the nearest of each pixel's subpixels kept by the card between near_min and near_min + near_span; span 0:
	 * none, laid by its box (ThreeDGpuStandingItem::box).
	 */
	float near_osy = 0, near_od = 0;
	float near_top = 0;        ///< osy of its picture's first row
	float near_min = 0, near_span = 0;
};

/**
 * The faces of a box of the turned map -- a house of the original game, an industry's building, a slab of a station, a
 * bridge, a depot -- laid by the card among what stands on a block as DrawTexturedTriangle() of viewport.cpp lays them:
 * each pixel the texel under it of the thing's sprites drawn north-up, whole -- one they have nothing for (0) the
 * nearest drawn within three, when fill --, each triangle over those before.
 */
struct ThreeDGpuStandingFaces {
	std::shared_ptr<const ThreeDGpuStandingPicture> texture; ///< its sprites drawn north-up as they are (Colour::data, 0 nothing)
	uint64_t key = 0;           ///< kept on the card by it among the pictures; 0 this block's alone
	std::vector<float> corners; ///< x, y on the block, u, v in the texture, pixels, how near in the world (xr + yr + 2 z, ThreeDGpuStanding::depth); three a triangle
	static constexpr size_t FLOATS = 5; ///< of a corner
	bool fill = true;
};

/** A thing standing on a block of the turned map: its picture laid at its place, or a building, a vehicle or a box drawn there. */
struct ThreeDGpuStandingItem {
	int x = 0, y = 0; ///< its top left in the block, pixels
	uint64_t key = 0; ///< kept on the card by this (a sprite's picture); 0 this block's alone
	std::shared_ptr<const ThreeDGpuStandingPicture> picture;
	/** A picture among the triangles of the building before it (a figure on it): how near it is, as that building's
	 * depth (0-1); laid where it is nearer, its depth kept. Below 0: laid over all. */
	float depth = -1;
	int building = -1; ///< not a picture: the building of ThreeDGpuStanding::buildings drawn here
	std::shared_ptr<const ThreeDGpuStandingVehicle> vehicle = nullptr; ///< not a picture: this vehicle (or figure) drawn here, laid as a picture is (depth)
	int up = 0;       ///< the vehicle laid so many times doubled (a big figure drawn at a coarser zoom)
	int faces = -1;   ///< not a picture: the box of ThreeDGpuStanding::faces drawn here
	/** Its place in the order what stands is laid in, far first (THREE_D_GPU_ORDER_BITS; 0 none): kept on the card in
	 * a picture of its own by each pixel it covers, the moving things laid over it each frame only where they come
	 * later (ThreeDGpuStanding::moving). */
	uint32_t order = 0;
	/**
	 * Its box in the world (xmin, ymin, zmin, xmax, ymax, zmax, world units) when boxed: how near each pixel of it is,
	 * where the view's ray through the pixel meets the box nearest -- or, past the box, on the upright plane through its
	 * middle (mid, xr + yr of the turned world there) --, not one number for all of it (the player, test3: "what is
	 * behind is drawn on top, the gates, the ship through the lock's concrete": a ship two tiles long between the walls,
	 * its middle further than the wall by its stern). Laid by that, and the order kept by each pixel with it.
	 */
	std::array<float, 6> box{};
	float mid = 0;
	bool boxed = false;
	/** Among the moving things (ThreeDGpuStanding::moving) under every one of them, whichever is laid first: a shadow.
	 * Against what stands by its box as any; among the moving things the furthest. */
	bool under_movers = false;
	/** A vehicle laid by its own depth (ThreeDGpuStandingVehicle::near_span): how near the world point it hangs from is. */
	float hang_near = 0;
	bool own_near = false;
};
/** The bits of ThreeDGpuStandingItem::order: kept in three channels of 8 bits on the card. */
static constexpr int THREE_D_GPU_ORDER_BITS = 24;

/**
 * What stands on a block of the turned map, laid by the card into the picture of the view's standing things, far
 * first, each over those before; shown straight from the card over the view's ground (ThreeDGpuViewGround()) and under
 * the screen (the player, 26. 10.: "the card to compose the turned map", step 2). The block cleared first.
 */
struct ThreeDGpuStanding {
	int view_x = 0, view_y = 0;  ///< where the block is in the picture of the view, pixels from its top left
	int width = 0, height = 0;   ///< the block
	int view_w = 0, view_h = 0;  ///< the view's (as its ground's)
	int view = 0;                ///< whose pictures of the view (ThreeDGpuGround::view)
	/** The parts of the block laid, x, y, w, h pixels of it, apart from each other: each cleared, what reaches into it
	 * laid there cut to it, the rest of the block as it was (what changed on the view, TurnedCardLayChanged() of
	 * viewport.cpp); empty all of the block. */
	std::vector<std::array<int, 4>> parts;
	std::vector<ThreeDGpuStandingItem> items;
	mutable uint32_t missing = 0; ///< what comes: the vehicles given as kept only (ThreeDGpuStandingVehicle::kept_only) the card kept no more
	mutable std::vector<uint64_t> missing_keys; ///< and which (ThreeDGpuStandingVehicle::key): given with their shapes the next time
	mutable uint32_t missing_inside = 0; ///< of them those wholly within the block: not one coming over its edge
	std::vector<ThreeDGpuStandingBuilding> buildings;
	std::vector<ThreeDGpuStandingFaces> faces;
	/** The view's turn (TurnWorldPoint() of three_d.h): its cosine and sine, the world point it turns about. */
	std::array<float, 4> turn{1, 0, 0, 0};
	/** A pixel of the view's picture to the view's virtual place: (pixel + place[0], pixel + place[1]) * place[2]; ZOOM_BASE in place[3]. */
	std::array<float, 4> place{0, 0, 1, 1};
	/** The map's tilt (GetViewTilt() of three_d.h): the ground along the screen's height and the heights against the game's 30 degrees. */
	std::array<float, 2> tilt{1, 1};
	/**
	 * How near is laid as depth (0-1): near minus depth[0], over depth[1] -- one for all laid on the block, the things'
	 * boxes and the buildings' triangles alike, so that each pixel of each is laid where it is nearer than what is there
	 * (ThreeDGpuStandingItem::box). How near: xr + yr + 2 z of the turned world (TurnedSprite::near of viewport.cpp).
	 */
	std::array<float, 2> depth{0, 1};
	/** At night: which pixels of the block are lit once all is laid (the glows of the lights only where they are
	 * seen, DrawNight() of viewport.cpp), read back into lit, a byte a pixel, top row first. */
	bool read_lit = false;
	std::vector<uint8_t> lit;
	/**
	 * The things that move -- the vehicles, the walkers, the creatures -- laid over all of the view at once, each frame,
	 * apart from what stands still (the player, 5. 11.: a Tatra driving through a town laid the town's houses again
	 * wherever it went, 2.6 million triangles in 5 s, the map 3 to 5 frames a second): into a picture of their own of
	 * the view, what stands on it copied there first where they were the frame before and where they are now (and where
	 * what stands changed since), each of them laid only where it comes later in the order than what stands there
	 * (ThreeDGpuStandingItem::order). Shown instead of what stands from then on (ThreeDGpuMovingLayer()).
	 */
	bool moving = false;
	/**
	 * Given without waiting (ThreeDGpuDrawStandingAsync()): all it needs the card held when it was given -- the
	 * buildings' shapes and textures by their numbers (ThreeDGpuStandingBuilding::texture_uids), the vehicles' pictures
	 * by their keys --, and it lays only from that, nothing of the game's memory read on the card's thread. What it no
	 * longer finds there it does not lay: the asker learns it at ThreeDGpuStandingSettle().
	 */
	bool held_only = false;
};

/** Why what stands on a block was not given to the card without waiting (ThreeDGpuDrawStandingAsync()), for the diary. */
enum class ThreeDGpuStandingWait : uint8_t {
	Given,     ///< given without waiting
	Building,  ///< a building's shape the card does not hold yet (put there by the job, from the game's memory)
	Texture,   ///< a texture, a mask or a pattern of a building it does not hold yet
	Vehicle,   ///< a vehicle or a figure whose picture it does not keep
	Picture,   ///< a picture bigger than its atlas, or the atlas not made yet
	Other,     ///< no card, its programs, the moving layer, the lit pixels read back
	End,
};

bool ThreeDGpuAvailable(bool wait = false);
void ThreeDGpuWatchFrame();
std::unique_lock<std::mutex> ThreeDGpuTexturesLock();
bool ThreeDGpuHoldsTextureLocked(uint64_t uid);
bool ThreeDGpuHoldsTexture(uint64_t uid);
bool ThreeDGpuPosesBones();
/** Whether the card smooths the roads of the ground of the view from the eyes (ThreeDGpuGroundTexture::smooth_roads): not when found it cannot. */
bool ThreeDGpuSmoothsRoads();
bool ThreeDGpuReady();
void ThreeDGpuCheckLastRun();
bool ThreeDGpuRender(std::span<ThreeDGpuPicture *const> pics);
bool ThreeDGpuDrawGround(ThreeDGpuGround &ground);
bool ThreeDGpuMoveViewGround(const ThreeDGpuGround &move);
bool ThreeDGpuTakeViewMoveFailed();
uint32_t ThreeDGpuViewGround(int view, uint64_t *made = nullptr);
bool ThreeDGpuDrawGroundStart(ThreeDGpuGround &ground);
bool ThreeDGpuDrawGroundTake();
bool ThreeDGpuDrawStanding(ThreeDGpuStanding &standing);
ThreeDGpuStandingWait ThreeDGpuDrawStandingAsync(ThreeDGpuStanding &standing);
/** A block given without waiting the card did not lay (ThreeDGpuStandingSettle()): whose pictures of the view, and where in them. */
struct ThreeDGpuStandingRefused {
	int view = 0;
	int x = 0, y = 0, w = 0, h = 0;
};
size_t ThreeDGpuStandingSettle(std::vector<ThreeDGpuStandingRefused> &refused);
/** Whether the card keeps the picture of a vehicle of the turned map by its key (ThreeDGpuStandingVehicle::key) now; any thread. */
bool ThreeDGpuStandingKeeps(uint64_t key);
uint32_t ThreeDGpuViewStanding(int view, uint32_t *lit = nullptr, uint32_t *order = nullptr);
void ThreeDGpuMovingLayer(int view, bool on);
std::string ThreeDGpuMovingTimes();
std::string ThreeDGpuMainWaits();
void ThreeDGpuForgetView(int view, uint64_t ground_key);
void ThreeDGpuViewPicturesWait(void (*wait)(void *fence));
bool ThreeDGpuRenderEye(ThreeDGpuEyePicture &pic);
bool ThreeDGpuRenderEyeFrame(ThreeDGpuEyeFrame &frame);
void ThreeDGpuVideoContext(void *display, void *context, bool shared_with_card = false);
void ThreeDGpuVideoContextGone();
void *ThreeDGpuOwnContext();
bool ThreeDGpuShows();
bool ThreeDGpuReadShown(uint32_t texture, int width, int height, std::vector<uint32_t> &pixels);
void ThreeDGpuStop();
std::string ThreeDGpuDescribe();
std::string ThreeDGpuTimes();
size_t ThreeDGpuHeldMB();

extern std::atomic<bool> _three_d_gpu_show; ///< the view from the eyes shown straight from the card where it can (ThreeDGpuShows()); the rig's test3d gpu ukaz 0: read back
extern std::atomic<bool> _three_d_gpu_off; ///< the pictures drawn by the processor, as before: the setting gui.three_d_gpu off (by default), or the rig's test3d gpu 0
extern std::atomic<bool> _three_d_gpu_driver_waits;
extern std::atomic<bool> _gpu_standing_lean;
extern bool _standing_vehicles_first; ///< the vehicles not kept drawn before the view's picture is begun (ThreeDGpuDrawStanding())
extern std::atomic<bool> _gpu_fence_last_only;
extern std::atomic<bool> _gpu_building_cells_on; ///< the video driver's context waits on the card for the view's pictures (ThreeDGpuViewPicturesWait()): the card fences them, not glFinish()

#endif /* THREE_D_GPU_H */
