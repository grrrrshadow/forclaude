/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file three_d_objects.h Buildings as real 3D objects (glTF binary, .glb), drawn by the game itself in the turned
 * view and the cab view.
 *
 * The player (13. 10.): "the next houses will be real 3D objects, not eight renders, to save megabytes"; the
 * colleague made every temperate house of the original game so (grrrrf hra/3d/objekty/, the format in
 * hra/3d/OBJEKTY-3D.md): one .glb a building, triangles with one texture, metres, the origin at the north corner of
 * its north tile, and an index objekty.json saying which house and which of its colour variants each one is. They
 * are read from baseset/decouple/objekty/<set>/ the first time they are wanted. The view facing north keeps the
 * sprite: an object is drawn only where the view is 3D.
 *
 * Vehicles too (14. 10.), the player: "we will never render anything again"; the colleague's Sergej first
 * (hra/3d/PROSBA-VOZIDLA-3D.md): entries "druh": "vozidlo" of an index, an engine of a set as one .glb. A vehicle
 * has no sprites of its own then: the game draws its sprites from the object (three_d_vehicle_object.cpp).
 */

#ifndef THREE_D_OBJECTS_H
#define THREE_D_OBJECTS_H

#include "house_type.h"
#include "slope_type.h"
#include "industry_type.h"
#include "engine_type.h"
#include "tile_type.h"
#include "track_type.h"
#include "vehicle_type.h"
#include "zoom_type.h"
#include "sound_type.h"
#include "gfx_type.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

/** World units along x and y to a metre of the objects: a tile, 16 units, is 14.83765 m (the renders' scale). */
static constexpr double OBJECT_UNITS_PER_METRE = 16.0 / 14.83765;
/**
 * The creatures on the map -- the witches, the dragons, the ghosts, the animals and the dogs -- not in the view from the
 * eyes: three times as big as they were drawn (the player, 23. 10.: "the witches at night 3x bigger, at the other
 * angles too, and not only the witches, the dragons too, everything we enlarge when it is not the first person view").
 */
static constexpr float THREE_D_MAP_CREATURE_SCALE = 3.0f;
/** The people in the view from the eyes (the girls, Mat, the sellers): a head taller than true (the player, 23. 10.: "I want to look them in the eyes"). */
static constexpr float THREE_D_EYE_PEOPLE_SCALE = 1.15f;
/** Units of height to a metre: a height level, 8 units, is 3 m (hra/3d/OBJEKTY-3D.md). */
static constexpr double OBJECT_HEIGHT_PER_METRE = 8.0 / 3.0;
/**
 * A level of the land in the view from the eyes: 5 m, not the 3 m of the game's projection (the player, 4. 11.: "tak
 * dáme 5 m") -- its slopes so much steeper there, 19 degrees not 11; what stands on the land keeps its metres. Only
 * what is drawn from the eyes is stretched (EyeLevelZ() in viewport.cpp), the game counts as ever.
 */
static constexpr double EYE_LEVEL_STRETCH = 5.0 / 3.0;

/** The glow of a lone light of an object ("svetlo_NN", a lit window's), its radius, world units. */
static constexpr double THREE_D_GLOW_UNITS = 1.2;
float ThreeDGlowShare(const std::vector<float> &lights, size_t i);
/**
 * How far the walker of the view from the first person keeps from a wall, metres: half a body across and a little
 * (first_person_gui.cpp; ThreeDObject::Blocks() shuts a door narrower than that). It was 1.4 m, a walker three metres
 * wide: it did not get through an alley between two houses (the player, 17. 10.).
 */
static constexpr double THREE_D_WALKER_RADIUS_M = 0.4;
/** A body's half-width: the walker indoors and up on stairs, and how near a wall it can be reached from outside. */
static constexpr double THREE_D_WALKER_BODY_M = 0.2;

/**
 * A number of its own for each shape and texture made: what the graphics card keeps of it is found by it
 * (three_d_gpu.cpp) -- an address may be another thing's once the first is gone. A copy is another thing, with a number
 * of its own; a thing moved keeps its number, and the one it was moved from takes a new one.
 */
struct ThreeDUniqueId {
	uint64_t value = Next();
	ThreeDUniqueId() = default;
	ThreeDUniqueId(const ThreeDUniqueId &) : value(Next()) {}
	ThreeDUniqueId(ThreeDUniqueId &&other) noexcept : value(other.value) { other.value = Next(); }
	ThreeDUniqueId &operator=(const ThreeDUniqueId &)
	{
		this->value = Next();
		return *this;
	}
	ThreeDUniqueId &operator=(ThreeDUniqueId &&other) noexcept
	{
		this->value = other.value;
		other.value = Next();
		return *this;
	}
	static uint64_t Next();
};

/** A texture of an object at one level of detail: 32bpp pixels in the blitter's colours, 0 where it is transparent. */
struct ThreeDObjectTexture {
	int w = 0;
	int h = 0;
	std::vector<uint32_t> px;
	ThreeDUniqueId uid; ///< for the graphics card (three_d_gpu.cpp)
	mutable uint32_t used = 0; ///< a building's painted one (ThreeDObject::painted): when it was last asked for, seconds of the clock of the objects
	/**
	 * Of the finest level of a texture of few colours in cells (a palette, a mask of strips; DecodeTextureLevels()):
	 * the coarsest level whose texels drawn from are each of one cell -- a coarser one mixes the cells' colours
	 * (the colleague's Škoda 1202 and Ikarus, 8 texels to a colour: grey from afar, their paint gone; the player, #354).
	 * 255: no such texture, every level is drawn.
	 */
	uint8_t coarsest = 255;
	/**
	 * Its pixels were let go of as the card held it (TrimTextures() of three_d_objects.cpp): it is whole for the card
	 * while the card holds it (ThreeDGpuHoldsTexture()); for the processor it has nothing, and is made again.
	 */
	bool card_only = false;
	/**
	 * A picture mostly of holes (the trees of cards, their needles and leaves; DecodeTextureLevels()): a hole where a
	 * triangle draws from it is left a hole, not filled from the texel beside it as at the edges of the sprites'
	 * pictures (DrawTexturedTriangle() of viewport.cpp, the card's STANDING_BUILDING_FRAGMENT) -- the needles of a
	 * spruce's crown seen from above were one solid cone (the player, 20. 12.: "stromečky shora ze třech kuželů").
	 */
	bool holes = false;
};

/**
 * While one of these lives on a thread, the textures it asks for there are for the card alone (ThreeDVehicleObject::
 * GetTexture()): a level whose pixels were let go of as the card holds it counts as there. Nothing the processor
 * reads pixels of may be asked for under it.
 */
struct ThreeDTexturesForCard {
	ThreeDTexturesForCard();
	~ThreeDTexturesForCard();
	ThreeDTexturesForCard(const ThreeDTexturesForCard &) = delete;
	ThreeDTexturesForCard &operator=(const ThreeDTexturesForCard &) = delete;
};

/**
 * The bytes of a texture's picture as they are in its file (a PNG), one copy for every material, shape and object that
 * has the same picture (InternThreeDTextureBytes()): an add-on of the colleague's lorries is one picture of sixteen
 * million pixels for tens of materials, in every record of the package.
 */
using ThreeDTextureBytes = std::shared_ptr<const std::vector<uint8_t>>;
/**
 * A texture halved for each level of detail, made once for all that have the same picture (ThreeDTextureLevelsOf()):
 * the levels finer than any drawn are without their pixels (their sizes kept), made when one is drawn.
 */
using ThreeDTextureLevels = std::shared_ptr<const std::vector<ThreeDObjectTexture>>;
ThreeDTextureBytes InternThreeDTextureBytes(std::span<const uint8_t> bytes);
uint16_t ThreeDLightOfNormal(double nx, double ny, double nz);

/**
 * What a tree is painted for (the colleague's hra/3d/STROMY-BARVY-POUZITI-PRO-HRU.md; the player, 2. 11.: "one tree, one
 * object, but many uses"): its crown and its snow ("barvy_casti") in the colours of the use ("barvy_pouziti") -- pastel
 * in the temperate climate, deep green in the forest of an industry, as its texture is in the sub-arctic climate, white
 * on the sub-arctic snow. None: its texture as it is (the tropics, the toyland, the themed towns).
 */
enum class TreeUse : uint8_t {
	None = 0,
	Temperate, ///< "mirne": the temperate climate, the towns and about them
	Forest,    ///< "les": the forest of an industry ("pouziti_stromu": "les" of its tile)
	SubArctic, ///< "subarkticke": the sub-arctic climate off the snow
	Snow,      ///< "snih": the sub-arctic climate on the snow
	End,
};
/** How many uses a tree is painted for (TreeUse), None among them. */
static constexpr size_t TREE_USES = static_cast<size_t>(TreeUse::End);

/**
 * A part of a building painted a colour by number, each house on the map its own ("barvy", the colleague's
 * hra/3d/PROSBA-DOMY-Z-BUDOVY3D.md): the roof, the plaster, the fence.
 */
struct ThreeDObjectColourPart {
	std::string name;               ///< "cast"
	std::vector<uint8_t> mask_png;  ///< "maska": a grey PNG of the texture's layout, 255 where it is the part
	int start = 255;                ///< "zacatek": the texture's lightness the colour is at its own
	std::vector<uint32_t> palette;  ///< "paleta": the colours it may be (Colour::data), the first as it is built
	bool per_town = false;          ///< "nahoda": "mesto": one colour a town (the colour of a lamp's foot), not one a place
	bool per_company = false;       ///< "barva_firmy": the colour of the company the tile is of (palette unused: the game's colours, CompanyPaintColour())
	mutable std::vector<ThreeDObjectTexture> levels; ///< the mask, halved for each level of detail (its grey in the red)
	/** A tree's part ("barvy_casti"): the colours it may be in each use ("barvy_pouziti"), none its texture's own there; palette unused. */
	std::array<std::vector<uint32_t>, TREE_USES> use_palettes;
	/**
	 * "tapeta": the pattern of the part laid over its colour (the tiles of a roof, the bricks of a wall; the player,
	 * 14. 11.: "transparent painted roof tiles of many shapes laid on the ground we coloured", as the loads cut out of one
	 * texture, cargo_cutout.h): pictures of the set, each once for all its houses, see-through where the colour shows;
	 * the one of the colour's number. All of it the set's: which part, which pictures, how big.
	 */
	std::vector<std::shared_ptr<const std::vector<ThreeDObjectTexture>>> patterns;
	std::vector<float> pattern_m;   ///< "opakovani_m" of each: a picture covers so many metres of the surface, each way
	std::vector<uint8_t> pattern_sloped; ///< "jen_sikme" of each: laid only where the surface slopes or stands, not on a level one (a roof's tiles not on its flat terrace)
};

/** A figure standing on a building ("postavy" of a house): College Girl smoking by the parasols of the hotel's roof. */
struct ThreeDObjectFigure {
	std::string figure;   ///< "postava": a figure of the indices
	float at[3] = {};     ///< "poloha": where its feet stand, metres in the building's frame (from its north corner, z up)
	float facing = 0;     ///< "otoceni": degrees in the world, 0 along +x, 90 along +y
	float scale = 1;      ///< "meritko": its size against true metres; the building is in true metres
	float stretch = 1;    ///< its height against its width (a plant's "meritko" [x, y, z]: z / x)
	int frame = -1;       ///< a frame of its own (the spit over the forest's fire: the animal chosen), -1 by the game's tick
	float beyond = 0;     ///< an add-on's place: only its triangles all so far or farther from its foot along its own x (metres), 0 all
	float rise[2] = {};   ///< a plant on a slope (GetThreeDSlopedPlants()): metres the ground rises a metre along x and y of the frame, the plant leaning with it
	bool night = false;   ///< drawn only at night (a lighthouse's reflectors lit, ReadLighthouse())
};

/** The animals the spit (the figure "rozen") has, by its frames: the piglet, the calf, the lamb. */
static constexpr int THREE_D_GRILL_ANIMALS = 3;

/*
 * The fireplace, one for all (the player, test3: "the fireplace did not burn; make one shared fireplace, not tuned each
 * time"): the forest cabin's ("ohniste" of les_paseka_srub, by the forest, the palm plantation's hut and a walker's
 * tent alike), its fire (the torch's flame, its frames alone, "ohen_ohniste" of objekty/nase) burning by day and by
 * night, and over it the trestles of the pitch's grill without its bricks (their ends beyond so far from the middle,
 * the colleague's domy/hospoda.py gril()) and the spit in their forks as there (dum_20_stadion "akce" "rozen").
 */
static constexpr std::string_view THREE_D_FIRE_FLAMES = "ohen_ohniste";
static constexpr float THREE_D_FIRE_FLAMES_SCALE = 4.0f; ///< the torch's flame so many times its size: a fire 0.8 m high under the spit (1 m)
static constexpr std::string_view THREE_D_FIRE_TRESTLES = "kozy_grilu";
static constexpr float THREE_D_FIRE_TRESTLES_M = 0.9f;
static constexpr std::string_view THREE_D_FIRE_SPIT = "rozen";
static constexpr float THREE_D_FIRE_SPIT_UP_M = 1.01f, THREE_D_FIRE_SPIT_SCALE = 1.08f;

/** A door of a building ("dvere"): people come out of it and go in (three_d_walkers.h). */
struct ThreeDObjectDoor {
	float at[2] = {};     ///< "poloha": where it is, metres in the building's frame
	float out[2] = {};    ///< "smer": the way out of it
	float width = 1;      ///< "sirka": metres
	bool estimated = false; ///< "odhad": guessed from the geometry, the house shows no door there (E from every side)
	/** A house's door: which of its cells it leads into ("bunka": a cell's name, false none): 0 its own (house_cell),
	 * k its k-th other (ThreeDObject::other_cells), THREE_D_DOOR_NO_CELL none (the UV KSC's front doors only open). */
	uint8_t cell_slot = 0;
};
static constexpr uint8_t THREE_D_DOOR_NO_CELL = 0xFF;

/** A place on a building's flat roof ("strechy", the colleague's desert houses): a monkey sits there (three_d_animals.h). */
struct ThreeDObjectRoof {
	float at[3] = {};     ///< "poloha": metres in the building's frame, z up
	float out[2] = {};    ///< "smer": the way it looks, out to the street
};

/**
 * The shape of a building simplified for a level of detail (ThreeDObject::GetShape()), as its own: its corners
 * closer than the level's cell merged into one, the triangles left without area gone.
 */
struct ThreeDObjectShape {
	std::vector<float> pos;
	std::vector<float> uv;
	std::vector<uint16_t> light;
	std::vector<uint32_t> tri;
	std::vector<int8_t> facing;
	std::vector<uint8_t> tri_tex;    ///< as ThreeDObject's
	std::vector<uint8_t> corner_tex; ///< as ThreeDObject's
	ThreeDUniqueId uid;              ///< for the graphics card (three_d_gpu.cpp)
};

/** A shape of a building to draw: its own (level 0) or simplified (ThreeDObject::GetShape()). */
struct ThreeDObjectShapeView {
	std::span<const float> pos;
	std::span<const float> uv;
	std::span<const uint16_t> light;
	std::span<const uint32_t> tri;
	std::span<const int8_t> facing;
	std::span<const uint8_t> tri_tex;    ///< each triangle's texture (ThreeDObject::GetTextureOf()); empty all the building's own
	std::span<const uint8_t> corner_tex; ///< each corner's texture, the texture its u, v are of; empty all the building's own
	uint64_t uid = 0;                    ///< the shape's number, for the graphics card (ThreeDUniqueId); 0 none

	/** The texture of a triangle (its first index) and of a corner: 0 the building's own, n its add-on n's (ThreeDObject::GetTextureOf()). */
	uint8_t TriangleTexture(size_t t) const { return t / 3 < this->tri_tex.size() ? this->tri_tex[t / 3] : 0; }
	uint8_t CornerTexture(size_t i) const { return i < this->corner_tex.size() ? this->corner_tex[i] : 0; }
};

/** The levels of the shapes: 0 the building's own, then its corners merged in cells of 5 cm, 10 cm, ... 3.2 m. */
static constexpr int THREE_D_SHAPE_LEVELS = 8;
int ThreeDShapeLevel(double pixels_per_metre, double shift);

/** A state kept as an atomic and copied as its value (ThreeDObject::glb_state: the objects are copied as they are read). */
struct ThreeDCopyableState {
	std::atomic<uint8_t> value{0};
	ThreeDCopyableState() = default;
	ThreeDCopyableState(const ThreeDCopyableState &other) : value(other.value.load()) {}
	ThreeDCopyableState &operator=(const ThreeDCopyableState &other)
	{
		this->value.store(other.value.load());
		return *this;
	}
};

/**
 * A part of another .glb laid into a part of the forest with a clearing ("scena_navic", ReadGlbScene()): the forest
 * cabin's high seat at the edge of the palm plantation (the player, 3. 11.: "the high seat to the edge of the plantation,
 * and from it one looks out of the plantation into the distance"), one file for both.
 */
struct ThreeDSceneMore {
	std::string glb_path;           ///< its file
	std::vector<std::string> nodes; ///< its nodes laid in (with their children), each of the solid ones or the floors of a scene
	float turn = 0;                 ///< turned about z, degrees
	float at[3] = {};               ///< and then moved, metres
};

/** A building as a 3D object. */
struct ThreeDObject {
	std::string name;         ///< its name in the index
	std::string file;         ///< the .glb it came from
	/* A house's shape and texture are read the first time it is drawn (Read()), not all the houses at the start of the
	 * game (the player, 17. 10.: 170 files, 178 MB): till then pos, uv, tri, facing, light, png, the night and top
	 * are empty. */
	std::string glb_path;     ///< its .glb to read so; empty: read with the index (an industry)
	std::string snow_path;    ///< the snowy texture over it (a house above the snow line), read with it
	mutable ThreeDCopyableState glb_state; ///< 0 not read yet, 1 read, 2 cannot be read
	HouseID house = UINT16_MAX; ///< the house of the original game it is (its north tile's); UINT16_MAX for a set's house
	uint32_t grfid = 0;       ///< a house of a set (NewGRF): the set's id as the game keeps it, 0 for an original house
	uint16_t grf_house = 0;   ///< and the house's number in the set (its Action 0 id, the north tile's)
	uint8_t variants = 0x0F;  ///< the colour variants (bit per slot, TileHash2Bit()) it is
	uint8_t theme = 0;        ///< the towns it is drawn in ("tema", TownTheme): 0 every town, else only the towns of that theme
	int tiles_x = 1;          ///< its size in tiles
	int tiles_y = 1;
	std::vector<float> pos;   ///< x, y, z of each corner: world units along x and y from the north corner, units of height up
	/* Its night (the colleague's node "noc", hra/3d/PROSBA-MESTO-HLINENE.md): the lit windows and lanterns, drawn over
	 * it at night (gui.night) and not darkened, in its texture; and where a glow is ("svetlo_NN"). As pos and uv. */
	std::vector<float> night_pos;
	std::vector<float> night_uv;
	std::vector<uint32_t> night_tri;
	std::vector<uint8_t> night_tex; ///< each triangle's texture, as tri_tex (an add-on's lamp: its own, in its colour at the place); empty all its own
	std::vector<float> lights; ///< x, y, z of each light, as pos
	std::vector<float> uv;    ///< u, v of each corner in the texture, 0..1
	std::vector<uint32_t> tri; ///< three corners a triangle
	std::vector<int8_t> facing; ///< of each triangle, its outer side: 1 as its corners go round (counter-clockwise seen from outside), -1 the other way, 0 seen from both sides
	float top = 0;            ///< its height, units of height
	std::vector<uint8_t> png; ///< the texture as it is in the file, read into pixels the first time it is drawn
	mutable std::vector<ThreeDObjectTexture> levels; ///< the texture, halved for each level of detail
	std::vector<uint16_t> light; ///< the light of each corner from its normal, 256 for 1 (lit as the vehicles); empty when the file has no normals, its light in its texture
	std::vector<ThreeDObjectColourPart> colours; ///< "barvy": parts painted a colour by number
	std::vector<ThreeDObjectFigure> figures;     ///< "postavy": figures standing on it, drawn among its triangles
	std::vector<ThreeDObjectFigure> girls;       ///< "postavy_s_holkami" of an industry: drawn so too while its girls are there (HasGirls(): the statue, the school, the machine)
	std::array<std::vector<ThreeDObjectFigure>, 2> hut_girls; ///< "postavy_stoji" [0] and "postavy_sedi" [1] of the hut: drawn as HutGirlsAt() says
	std::vector<ThreeDObjectFigure> plants;      ///< "rostliny": plants standing on it ("druh": "rostlina" of the index, a figure 1 m high), drawn so too
	/* Its add-ons (hra/3d/DOPLNKY-DOMU-A-POSTAVY.md: a parasol, a bench, a bicycle, each once for all the buildings):
	 * laid into its shape when it is read (Read()), their triangles with their own textures. */
	std::vector<ThreeDObjectFigure> addon_places; ///< "doplnky": each add-on's name ("jmeno", as figure), place, turn and size
	std::vector<size_t> addon_objects; ///< the add-ons of its textures 1, 2, ... (objects of the add-ons' index, "druh": "doplnek")
	/** By its textures 1, 2, ... as addon_objects: the place of an add-on painted a colour by number ("barvy" of its record,
	 * the player, 18. 10.: "the parasols, the bicycles a colour by number") -- a texture of its own at each place, each
	 * its own colour (AddonPaintAt()); UINT16_MAX a texture shared by all its places. */
	std::vector<uint16_t> addon_places_of;
	std::vector<uint8_t> tri_tex;     ///< each triangle's texture: 0 its own, n the add-on addon_objects[n - 1]'s, past those its other materials'; empty all its own
	std::vector<uint8_t> corner_tex;  ///< each corner's texture so
	/* Its file's other materials (a scene of several: the forest's parts, the grass and the ferns beside the ground and
	 * the atlas of its stumps), each its own texture after its add-ons': texture 1 + addon_objects.size() + n is n's. */
	std::vector<ThreeDTextureBytes> material_pngs; ///< their pictures as in the file; nullptr: only the material's colour
	std::vector<uint32_t> material_flats;          ///< their colours where they have no picture
	mutable std::vector<ThreeDTextureLevels> material_levels; ///< their textures, made the first time drawn (MaterialTexture())
	bool addon = false;               ///< an add-on itself ("druh": "doplnek"): never a house of its own
	float trunk_r = 0;                ///< an add-on's "kmen_r" (a tree), metres at size 1: only its trunk stands in the way, not its crown; 0 all of it
	bool tree_uses = false;           ///< a tree among the add-ons, its parts painted by its use (ThreeDObjectColourPart::use_palettes)
	bool forest_trees = false;        ///< "pouziti_stromu": "les": the trees on it are of the forest of an industry (TreeUse::Forest)
	std::vector<uint32_t> passable_tris; ///< the triangles of its laid trees that stand in no one's way (trunk_r), first and end of each run
	std::vector<float> trunks;           ///< the trunks of its laid trees instead: x, y and radius of each, world units (Blocks())
	/* A house with an interior (the colleague's hra/3d/PROSBA-INTERIERY.md): the interior an object of its own in the
	 * house's frame, the wings of the doors objects of their own, each in its three states. */
	size_t interior = SIZE_MAX;               ///< "interier": its interior's object, SIZE_MAX none
	std::vector<std::array<size_t, 3>> door_wings; ///< the wings of its doors and windows ("dvere_NN", "okno_NN" of its file, then of its interior's): shut, open one way, the other
	std::vector<uint8_t> gate_ways;           ///< a depot's (ReadDepot()): of each of door_wings, the way its gate opens out as a vehicle passes (1, 2: door_wings' open states), 0 a door for people, always shut
	std::vector<std::array<float, 5>> walkways; ///< a ship depot's ("lavky", ReadDepot()): each its x and y from, x and y to and its height, world units from the depot's north corner, turned with it
	bool is_interior = false;                 ///< an interior: read with all its nodes, its floors ("podlaha") walked on, nothing solid but its walls
	/** A figure walking round a way in a houses' cell ("chodci": the aliens in the Mars cells). */
	struct CellWalker {
		std::string figure;                   ///< "postava": a creature of the indices (its pose "chuze"), or a figure
		std::vector<std::array<float, 2>> way; ///< "trasa": its points, metres in the cell's frame, gone round and back to the first
		float speed = 0.7f;                   ///< "rychlost", metres a second
	};
	std::vector<CellWalker> cell_walkers;     ///< a houses' cell's walkers, drawn in it from the eyes (AddCellWalkersToEye())
	/** The planets of the space cell ("planety", objekty/vesmir/): a name ("zeme", "mars"), its middle and its radius, metres in the cell's frame. */
	std::vector<std::pair<std::string, std::array<float, 4>>> planets;
	std::string cell_node;                    ///< a houses' cell, its root node alone of a file of several ("uzel": the Mars cells of one kit)
	bool pub_rules = false;                   ///< a houses' cell with the pub's rules ("pravidla_hospody": the arena, IsWalkerPubRulesCell())
	bool open_sky = false;                    ///< a cell under the sky ("nebe": the arena Standoff behind its walls), not dark about its walls
	bool depot = false;                       ///< a depot (MakeDepots()): its scene read whole and solid, without the wings of its doors (its gates open)
	std::vector<float> beam_from;             ///< a lighthouse's beams (AddThreeDLighthouseLights()): where each starts ("svitilna_NN" of its file), metres x, y, z
	std::vector<float> beam_aim;              ///< and where each aims ("paprsek_NN")
	uint32_t beam_colour = 0;                 ///< their light ("svetla" "svitilna" "barva"), Colour::data
	float beam_reach_m = 0;                   ///< how far ("dosah_m")
	float beam_angle = 0;                     ///< their cone's angle, degrees ("uhel")
	float beam_centre[2] = {};                ///< the axis they turn about ("otaceni" "stred"), metres
	int beam_spin_ticks = 0;                  ///< a lighthouse's: ticks of a turn of its reflector, its beams with it
	bool no_see_through = false;              ///< read without its see-through triangles (a material "BLEND", a lighthouse's lantern glass): the buildings are drawn opaque, the reflector in it hidden
	bool flat_floors = false;                 ///< its flat faces looking up its floors (a lighthouse's stairs, landings, gallery and roof, TakeFlatFloors()): walked on (FloorAt()), in no one's way
	int8_t scene_turns = -1;                  ///< a part of the forest with a clearing: its whole scene read, turned by so many quarter turns (ReadGlbScene())
	std::vector<ThreeDSceneMore> scene_more;  ///< and parts of other files laid into it ("scena_navic")
	/* Its materials' pictures taken from elsewhere ("textury_materialu"; the player, 3. 11.: "many models are the same
	 * with another texture", "we made many kinds of roofs on one 2D base, now the base is 3D"): one shape, dressed
	 * otherwise by each record, without a copy of its file. */
	std::vector<std::pair<std::string, std::string>> material_from; ///< the material's name; the picture's path: a PNG, or "<file>.glb#<material>" another file's material
	/* An industry: every node of its file read, not only the first (the colleague's dragon castle: "zem", "hrad",
	 * "podlaha"; the vending machine's weeds under "krovi"), but the night's, the wings of doors and these. */
	bool all_roots = false;
	std::vector<std::string> left_out;        ///< with all_roots, the nodes (and their children) read on their own: the heaps of hay ("seno"), the day's ("den")
	/* An industry with an interior (the colleague's dragon castle, its hall): itself without what lies in its
	 * interior's box, drawn near with the interior, which has the whole hall. */
	size_t outside = SIZE_MAX;                ///< that object, SIZE_MAX none
	std::string outside_of;                   ///< of that object: the interior's file whose box is left out
	/* An industry whose inside is a cell of its own (the pub's club, "bunka"; the player, 29. 12.: "hospoda bude mít
	 * dveře E vstoupit ne E otevřít, dveře se neotevřou a spawne to hráče do interieru"): the cell an object apart, an
	 * interior walked in alone, nothing of the world drawn about it. */
	size_t cell = SIZE_MAX;            ///< the cell's object, SIZE_MAX none
	std::array<float, 2> cell_door{};  ///< its door on the building ("dvere"), world units from the building's north corner
	std::array<float, 3> cell_out{};   ///< where one stands outside on leaving ("venku"): x, y world units, the way one faces, radians
	std::array<float, 3> cell_in{};    ///< where one stands in the cell on entering ("vchod"), the same in the cell's frame
	float cell_in_z = -1.0f;           ///< a house cell's: the height of the floor one comes in on, metres ("vchod"[3]); < 0: the highest within 4.4 m
	std::array<float, 2> cell_exit{};  ///< the door out in the cell ("vychod"), world units in the cell's frame
	/* The DJ's stage of a pub's club ("dj": x0, y0, x1, y1 and its floor, metres), where E switches its lights (ClubLights). */
	std::array<float, 5> cell_dj{};    ///< world units in the cell's frame, the floor units of height
	bool has_cell_dj = false;
	/* A family house's cell (the player, 30. 12.: "všechny nízké 3D domy rodinné domky, budou mít tenhle interier ... každý
	 * dům má svůj interier"): one flat for all of them ("druh" "bunka_domu"), named by the house's record ("bunka_domu");
	 * each house a cell of its own in a network game (WALKER_HOUSE_CELL), gone in at any of its doors (ThreeDObject::doors). */
	std::string house_cell;            ///< a house's: the name of its cell's record, the cell (cell, cell_in, cell_exit) set when all is read
	/** A house with more cells than one (the UV KSC, the player 1. 1. 2027: "z ní dvoje dveře kots a kanceláře"): the
	 * names of the others its doors lead into ("bunka" of a door, ThreeDObjectDoor::cell_slot 1, 2, ...), and for each
	 * an object standing for the house in it (cell, cell_in, cell_exit its; GetThreeDCellBuilding()). */
	std::vector<std::string> other_cells;
	std::vector<size_t> other_cell_objects;
	/* A cell's lights that shine on what is about them (the club's spotlights; the player, 30. 12.: "světla uděláme jako maj
	 * majáky a auta. do budoucna takhle světla nikde nedělej"): as a lighthouse's beams, from its file's empty nodes
	 * "svitilna_NN" towards "paprsek_NN" (beam_from, beam_aim), and its record ("bunka" "svetla" "svitilna": "barvy",
	 * "dosah_m", "uhel"), a colour each; drawn as the witches' torches (GetThreeDCellLights()). */
	std::vector<uint32_t> beam_colours;       ///< a cell's: the colour of each beam, Colour::data
	std::array<float, 3> cell_ball{};         ///< a cell's disco ball ("koule": x, y, z metres), its spots turning on the walls (ClubLights)
	bool has_cell_ball = false;
	std::array<float, 3> cell_stage{};        ///< a cell's comedians' stage ("podium": x, y, z metres, at a comedian's chest), lit in its club's comedian lights
	bool has_cell_stage = false;
	std::string door_node;                    ///< a door's wing: its node in the file, turned about the node's origin (the hinge)
	std::string only_root;                    ///< a GRF's object (GetThreeDGrfObject()): this root node of its file alone, turned by scene_turns quarters about the tile's middle
	int8_t door_turn = 0;                     ///< by 0, +90 or -90 degrees
	std::vector<float> floor;                 ///< an interior's floors: x, y, z of each corner of each triangle, world units (FloorAt())
	std::vector<ThreeDObjectFigure> dragon_places; ///< "mista_draku" (the dragon farm): where each of its dragons stands, its creature ("drak") as figure
	std::vector<uint8_t> dragon_places_in;     ///< and of each where: 1 in a hall ("kde": "sin"), its dragon flies in through the nearest door; 2 in a cave ("jeskyne"), it walks in; 0 out
	std::vector<size_t> hay;                  ///< "seno" "uzly" (the dragon farm): its heaps of hay, each an object of its node alone, shown as many as it has (DragonFarmHay())
	std::optional<double> FloorAt(double x, double y, double up_to) const;
	bool street = false;              ///< a street lamp (GetThreeDStreetLamp()): sorted among the vehicles by its own extent, not its tile's
	float extent[4] = {};             ///< x0, x1, y0, y1 of its corners as read, world units
	/** Night triangle t's texture (night_tex): 0 its own, n its add-on n's. */
	uint8_t NightTexture(size_t t) const { return t / 3 < this->night_tex.size() ? this->night_tex[t / 3] : 0; }
	std::vector<float> nrm;           ///< an add-on's normals, metres, to light it as it is turned at a place
	std::vector<ThreeDObjectFigure> event_figures; ///< "akce": the figures standing about it on its days (GetThreeDHouseEvent(): the new stadium's)
	std::vector<ThreeDObjectDoor> doors;         ///< "dvere": its doors
	float screen[5] = {};  ///< an interior's "platno": a cinema's screen, x of its plane (facing +x), y from, to, z from, to; metres
	bool has_screen = false;
	float stage[5] = {};   ///< an interior's "podium": x from, to, y from, to, the floor's height; metres
	bool has_stage = false;
	std::vector<ThreeDObjectRoof> roofs;         ///< "strechy": places on its roof
	std::string title_cs;     ///< "nazev": its name in the land area information, Czech ("cs") ...
	std::string title_en;     ///< ... and in any other language ("en"); empty for the house's own name
	bool has_stop = false;    ///< "stani": where a car of the game's own that drives to it stops (ThreeDVehicleObject::drive_house)
	float stop[3] = {};       ///< there, world units along x and y from the north corner, units of height up
	float stop_turn = 0;      ///< facing, degrees, 0 along +x
	mutable std::map<std::pair<int, uint32_t>, ThreeDObjectTexture> painted; ///< the texture painted, by level and paint (PaintAt())
	mutable int level_asked = INT_MAX; ///< the finest level of its texture asked for since its finer levels were last let go of (TrimThreeDHouseLevels())
	mutable bool asked_by_processor = false; ///< its texture asked for by other than the card since then (ThreeDTexturesForCard): its pixels stay
	mutable std::array<std::shared_ptr<const ThreeDObjectShape>, THREE_D_SHAPE_LEVELS> shapes; ///< its shape simplified, by level, made the first time it is asked for (GetShape())
	ThreeDUniqueId shape_uid; ///< its own shape's number, for the graphics card (ThreeDObjectShapeView::uid)
	IndustryType industry = 0xFF; ///< "prumysl" ("druh": "prumysl"): the game's own industry it is, 0xFF none or one the game has not yet
	std::string industry_name; ///< "prumysl" as the index writes it ("IT_GYMNASIUM", "lihovar")
	int8_t industry_variant = -1; ///< "varianta": the statue of stone 0 ("kamen") or bronze 1 ("bronz", the industry's random bit 0); -1 any
	std::array<int8_t, 2> variant_paint = {-1, -1}; ///< "varianty": one object for both (the colleague's socha.glb), the colour of its palette its first part takes for stone 0 and bronze 1; -1 by the place
	std::vector<std::string> shared_with; ///< "sdili": the game's industries of another kind that show it too ("IT_OIL_REFINERY": the refinery the distillery), on a square of their tiles as big as it
	std::string field_part;    ///< "dil" of a field ("druh": "pole"): "zem", "cesta", "bouda", "seno", "mari_male", "brambory_vzrostle", ...
	std::array<std::vector<ThreeDObjectFigure>, 2> work;    ///< "prace" of the soil: the girls at work on a tile of marijuana [0], of potatoes [1]
	std::array<std::vector<ThreeDObjectFigure>, 2> by_road; ///< "u_cesty" of the field road: the girls by its north-west edge [0], its south-east one [1]
	size_t texture_of = SIZE_MAX; ///< a part of the original industries placed on a tile ("dily"): the object of the part, whose texture it shares
	uint32_t paint_salt = 0; ///< such a part: mixed into its tile's hash, so each part of a tile gets its own colours of the part's (PaintAt())
	/** Its texture's texels to a unit of the world, where its texture is not one picture over its tiles (a bridge's pillar
	 * in the bricks of the retaining walls: a picture to 5 m, MasonryMesh()); 0 so: the level of detail from the eyes by it. */
	float texels_per_unit = 0;
	/** By its other materials (material_pngs): one a picture again and again by the world, its texels to a unit of the
	 * world, where the rest of it is a texture of its own (a bridge's concrete in the walls' beside its atlas,
	 * LayBridgeConcrete()); none or 0 as its own. Each its own level of detail from the eyes (EyeTextureLevel()). */
	std::vector<float> material_texels_per_unit;
	/** Its flat upright faces of concrete (a bridge's piece, ConcreteDecalFaces()): where the spalled places are laid at
	 * random as the graffiti (DrawEyeObjectDecals() of viewport.cpp), each tile its own. */
	struct DecalFace {
		float nx, ny;         ///< its normal out, horizontal, of length 1
		float lx, ly, rx, ry; ///< its left end and its right end as one looks at it from outside, world units of its frame
		float z0, z1;         ///< its foot and its top, units of height of its frame
	};
	std::vector<DecalFace> decal_faces;

	int EyeTextureLevel(uint8_t texture, int level, double pixels_per_unit) const;
	bool Read() const;
	bool TryRead() const;
	/** Whether its shape and texture are read (Read()): what is read of it may be looked at then, on any thread. */
	/** Whether it is read (Read()): one made in memory (an industry's part) is from the first; one of add-ons alone (a street
	 * lamp, the trees of a tile of the forest) when they are laid -- before, the forest's trees were never laid in. */
	bool IsRead() const { return (this->glb_path.empty() && !this->street && this->addon_places.empty()) || this->glb_state.value.load(std::memory_order_acquire) == 1; }
	const ThreeDObjectTexture *GetTexture(int level, uint32_t paint = 0, bool may_drop = true) const;
	const ThreeDObjectTexture *GetTextureOf(uint8_t texture, int level, uint32_t paint = 0) const;
	const ThreeDObjectTexture *TryGetTextureOf(uint8_t texture, int level, uint32_t paint = 0) const;
	const ThreeDObjectTexture *DrawnTexture(int level, uint32_t paint = 0) const;
	const ThreeDObjectTexture *DrawnTextureOf(uint8_t texture, int level, uint32_t paint = 0) const;
	uint32_t AddonPaintAt(TileIndex origin, uint8_t texture) const;
	TreeUse TreeUseAt(TileIndex origin) const;
	/** How many textures its triangles have: its own, its add-ons' and its other materials'. */
	size_t Textures() const { return 1 + this->addon_objects.size() + this->material_pngs.size(); }
	const ThreeDObjectTexture *MaterialTexture(size_t material, int level, bool now, bool redraw = false) const;
	ThreeDObjectShapeView GetShape(int level) const;
	ThreeDObjectShapeView DrawnShape(int level) const;
	const ThreeDObjectTexture *TryGetTexture(int level, uint32_t paint = 0) const;
	int TryTextureWidth() const;
	bool TryGetCardPaint(int level, uint32_t paint, const ThreeDObjectTexture *&plain, std::vector<struct ThreeDGpuBuildingPaint> &paints) const;
	bool CardPaints(uint32_t paint) const;
	bool DrawnCardPaint(int level, uint32_t paint, const ThreeDObjectTexture *&plain, std::vector<struct ThreeDGpuBuildingPaint> &paints) const;
	ThreeDObjectShapeView TryGetShape(int level) const;
	bool Blocks(double x, double y, double feet = 0) const;
	void Forget() const;
	ThreeDObjectTexture Painted(const ThreeDObjectTexture &plain, uint32_t paint) const;

	mutable uint32_t used = 0;              ///< when it was last drawn (ForgetUnusedThreeDObjects()), seconds of the clock of the objects

	mutable std::vector<uint8_t> footprint; ///< what of it stands as high as a body, cells of a 64th of a tile (Blocks()), made the first time
	mutable int footprint_w = 0;            ///< the cells across x, 0 not made yet
	mutable std::map<int, std::vector<uint8_t>> footprints_up; ///< up on it: what stands as high as a body over feet so many steps up, cells of a 128th of a tile (Blocks())
	uint32_t PaintAt(TileIndex origin) const;
};

/**
 * The parts of a vehicle's object a state shows (ThreeDVehicleObject::part_names, PartsOf()): bit n the part n, part 0
 * always drawn, bit 0 the record's driver. 128 bits: the colleague's Tatra of all its bodies has 65 parts.
 */
struct ThreeDParts {
	static constexpr int COUNT = 126; ///< the parts an object may have, part 0 among them (a part at the driver's seat, PART_SEAT + n, fits a byte)
	std::array<uint64_t, 2> bits{};

	constexpr ThreeDParts() = default;
	/** The parts of the bits of the first 64 (1: part 0 alone). */
	constexpr ThreeDParts(uint64_t low) : bits{low, 0} {}
	static constexpr ThreeDParts All()
	{
		ThreeDParts p;
		p.bits = {UINT64_MAX, UINT64_MAX};
		return p;
	}
	constexpr bool Has(int n) const { return n >= 0 && n < 128 && ((this->bits[n >> 6] >> (n & 63)) & 1) != 0; }
	constexpr void Set(int n) { if (n >= 0 && n < 128) this->bits[n >> 6] |= uint64_t{1} << (n & 63); }
	constexpr void Clear(int n) { if (n >= 0 && n < 128) this->bits[n >> 6] &= ~(uint64_t{1} << (n & 63)); }
	/** Whether it has all the parts of another. */
	constexpr bool Contains(const ThreeDParts &o) const { return (this->bits[0] & o.bits[0]) == o.bits[0] && (this->bits[1] & o.bits[1]) == o.bits[1]; }
	constexpr ThreeDParts &operator|=(const ThreeDParts &o)
	{
		this->bits[0] |= o.bits[0];
		this->bits[1] |= o.bits[1];
		return *this;
	}
	constexpr ThreeDParts operator|(const ThreeDParts &o) const { ThreeDParts p = *this; return p |= o; }
	constexpr bool operator==(const ThreeDParts &) const = default;
	constexpr auto operator<=>(const ThreeDParts &) const = default;
};

/**
 * The shape of a vehicle as a 3D object, shared by its paints (the colleague's hra/3d/PROSBA-VOZIDLA-3D.md): metres in
 * the vehicle's frame -- x forward, y to its left, z up, the origin in the middle of the vehicle on the top of the
 * rail -- with the normals, so the game lights it itself.
 */
extern bool _three_d_shapes_shared; ///< equal lists of the shapes' corners held once (the rig turns it off: 'test3d sdilenetvary')

/**
 * A list of a shape's corners or triangles that equal shapes hold once (the player, 16. 11.: "the same vehicle several
 * times by its load, and one cab several times with another body"): a lorry's tractor has a record for each trailer it
 * pulls, each with a shape of the same corners -- ten of them on the player's save, 67 MB. Used as the std::vector it
 * holds; a copy shares it till one of them is written to, and Share() finds the list of the same content kept already.
 * A shape kept (KeepVehicleShape()) is only read: writing to a shared list from two threads is not guarded.
 */
template <typename T>
class ThreeDSharedList {
	/** The list, and a number no other list ever has (the card keeps its buffer by it: an address comes again). */
	struct Block : std::vector<T> {
		uint64_t id = NextId();
		using std::vector<T>::vector;
		Block(const std::vector<T> &o) : std::vector<T>(o) {}
		Block(std::vector<T> &&o) : std::vector<T>(std::move(o)) {}
	};
	static uint64_t NextId() { static std::atomic<uint64_t> next{1}; return next.fetch_add(1, std::memory_order_relaxed); }
	std::shared_ptr<Block> v;
	static const std::vector<T> &Empty() { static const std::vector<T> empty; return empty; }
	const std::vector<T> &Get() const { return this->v != nullptr ? *this->v : Empty(); }
	std::vector<T> &Own()
	{
		if (this->v == nullptr) {
			this->v = std::make_shared<Block>();
		} else if (this->v.use_count() > 1) {
			this->v = std::make_shared<Block>(static_cast<const std::vector<T> &>(*this->v));
		}
		return *this->v;
	}
public:
	using value_type = T;
	using const_iterator = typename std::vector<T>::const_iterator;
	using iterator = typename std::vector<T>::iterator;
	ThreeDSharedList() = default;
	ThreeDSharedList(const ThreeDSharedList &) = default;
	ThreeDSharedList(ThreeDSharedList &&) = default;
	ThreeDSharedList &operator=(const ThreeDSharedList &) = default;
	ThreeDSharedList &operator=(ThreeDSharedList &&) = default;
	ThreeDSharedList &operator=(const std::vector<T> &o) { this->v = std::make_shared<Block>(std::vector<T>(o)); return *this; }
	ThreeDSharedList &operator=(std::vector<T> &&o) { this->v = std::make_shared<Block>(std::move(o)); return *this; }
	ThreeDSharedList &operator=(std::initializer_list<T> o) { this->v = std::make_shared<Block>(std::vector<T>(o)); return *this; }
	operator const std::vector<T> &() const { return this->Get(); }
	const std::vector<T> &List() const { return this->Get(); }
	std::vector<T> &Written() { return this->Own(); }
	size_t size() const { return this->Get().size(); }
	size_t capacity() const { return this->Get().capacity(); }
	bool empty() const { return this->Get().empty(); }
	const T *data() const { return this->Get().data(); }
	T *data() { return this->Own().data(); }
	const T &operator[](size_t i) const { return this->Get()[i]; }
	T &operator[](size_t i) { return this->Own()[i]; }
	const T &front() const { return this->Get().front(); }
	const T &back() const { return this->Get().back(); }
	T &back() { return this->Own().back(); }
	const_iterator begin() const { return this->Get().begin(); }
	const_iterator end() const { return this->Get().end(); }
	const_iterator cbegin() const { return this->Get().begin(); }
	const_iterator cend() const { return this->Get().end(); }
	iterator begin() { return this->Own().begin(); }
	iterator end() { return this->Own().end(); }
	void push_back(const T &t) { this->Own().push_back(t); }
	template <typename... Args> T &emplace_back(Args &&...args) { return this->Own().emplace_back(std::forward<Args>(args)...); }
	template <typename... Args> auto insert(Args &&...args) { return this->Own().insert(std::forward<Args>(args)...); }
	auto insert(const_iterator at, std::initializer_list<T> l) { return this->Own().insert(at, l); }
	template <typename... Args> auto erase(Args &&...args) { return this->Own().erase(std::forward<Args>(args)...); }
	template <typename... Args> void assign(Args &&...args) { this->Own().assign(std::forward<Args>(args)...); }
	template <typename... Args> void resize(Args &&...args) { this->Own().resize(std::forward<Args>(args)...); }
	void reserve(size_t n) { this->Own().reserve(n); }
	void shrink_to_fit() { if (this->v != nullptr && this->v.use_count() == 1) this->v->shrink_to_fit(); }
	void clear() { this->v.reset(); }
	void swap(std::vector<T> &o) { this->Own().swap(o); }
	void swap(ThreeDSharedList &o) { this->v.swap(o.v); }
	/** How many shapes hold this very list. */
	size_t Holders() const { return this->v != nullptr ? static_cast<size_t>(this->v.use_count()) : 1; }
	/** What tells the list from another (the card: one buffer for those who share it), 0 empty. */
	uint64_t Identity() const { return this->v != nullptr ? this->v->id : 0; }
	/** The memory of its elements, this holder's share of it. */
	size_t Bytes() const { return this->v != nullptr ? this->v->capacity() * sizeof(T) / this->Holders() : 0; }
	/**
	 * Hold the list of the same content that another holds already, if there is one; else this one is the one the
	 * next will find. Before the shape is given to anyone else.
	 */
	void Share()
	{
		if (this->v == nullptr || this->v->empty()) return;
		static std::mutex mutex;
		static std::unordered_map<uint64_t, std::vector<std::weak_ptr<Block>>> kept;
		const std::vector<T> &mine = *this->v;
		const uint8_t *bytes = reinterpret_cast<const uint8_t *>(mine.data());
		const size_t count = mine.size() * sizeof(T);
		uint64_t h = 1469598103934665603ull ^ count;
		size_t i = 0;
		for (; i + 8 <= count; i += 8) {
			uint64_t w;
			std::memcpy(&w, bytes + i, 8);
			h = (h ^ w) * 1099511628211ull;
			h ^= h >> 29;
		}
		for (; i < count; i++) h = (h ^ bytes[i]) * 1099511628211ull;
		std::lock_guard lock(mutex);
		auto &same_hash = kept[h];
		std::erase_if(same_hash, [](const std::weak_ptr<Block> &w) { return w.expired(); });
		for (const std::weak_ptr<Block> &w : same_hash) {
			std::shared_ptr<Block> other = w.lock();
			if (other == this->v) return; // (kept already: a simpler shape with its shape's own list)
			if (other == nullptr || other->size() != mine.size() || std::memcmp(other->data(), mine.data(), count) != 0) continue;
			this->v = std::move(other);
			return;
		}
		this->v->shrink_to_fit();
		same_hash.push_back(this->v);
	}
};

struct ThreeDVehicleShape {
	ThreeDUniqueId uid;        ///< for the graphics card (three_d_gpu.cpp)
	ThreeDSharedList<float> pos;    ///< x, y, z of each corner, metres
	ThreeDSharedList<float> nrm;    ///< its normal; empty when the file has none (drawn unlit)
	ThreeDSharedList<float> uv;     ///< u, v of each corner in its texture
	ThreeDSharedList<uint32_t> tri; ///< three corners a triangle
	std::vector<uint8_t> tri_tex; ///< the texture of each triangle: 0 the body's (the one painted, "textura", and the one the paint mask is for), then the others of the file and of the wheels
	std::vector<ThreeDTextureBytes> pngs; ///< the textures, as they are in the files (nullptr: none, the material's colour)
	std::vector<uint32_t> flats; ///< for each texture, the colour where a material has no picture
	std::vector<std::string> tex_names; ///< for each texture, the name of its material
	/* The materials' own light and see-through (the colleague's hra/3d/PROSBA-NOC-ZBRANE-TRABANT-LAMPY.md: the fire
	 * Tatra's beacon, the ghost "BLEND 0.7, it shines by itself"; a material's "emissiveFactor" and "alphaMode"). */
	static constexpr uint8_t GLOW_TEXTURED = 1; ///< tex_glow's alpha: its light the texel times the colour ("emissiveTexture")
	static constexpr uint8_t GLOW_FLAT = 2;     ///< tex_glow's alpha: its light the colour alone
	std::vector<uint32_t> tex_glow;     ///< for each texture, its own light (Colour::data, the alpha GLOW_*), 0 none: added to it unshaded, and at night it is not darkened
	std::vector<uint8_t> tex_alpha;     ///< for each texture, how much of what is behind it hides (a material "BLEND", times its texels' alpha), 255 all
	/* A decal (the player, 23. 11.: "the sticker on the UAZ van's side flickers like on the UACS wagon and the Jesterka,
	 * you patch the fault, you do not mend its cause"): a material lying a few millimetres over another surface
	 * ("extras" "obtisk" of the generator, auto/auto3d.py), drawn nearer by a depth offset that grows with the distance
	 * and the slant (glPolygonOffset on the card, the same share on the processor), so it is on top at any distance. */
	std::vector<uint8_t> tex_decal;     ///< for each texture, 1 a decal; empty none
	float x0 = 0, x1 = 0, y0 = 0, y1 = 0, z0 = 0, z1 = 0; ///< its extent, metres
	float all[6] = {};          ///< the extent of all its corners, what the states show among them: x0, x1, y0, y1, z0, z1, metres; all 0 not known
	bool has_seat = false;      ///< a figure posed by its bones with a node "sedlo" (the colleague's horses): where it is in this pose
	float seat[3] = {};         ///< x, y, z, metres
	/* Its lights at night (the colleague's hra/3d/PROSBA-SVETLA-VOZIDEL-UZLY.md): the glass of the node "noc" of its
	 * file, never drawn by day, and the places "svetlo_predni_NN" and "svetlo_zadni_NN" the light shines from. */
	std::vector<float> night_pos;       ///< x, y, z of each corner of the glass, metres
	std::vector<uint32_t> night_tri;    ///< three corners a triangle
	std::vector<uint32_t> night_colour; ///< each triangle's colour, its material's (Colour::data)
	std::vector<uint8_t> night_kind;    ///< which lights a triangle is of (NightLightKind()): 0 the headlights, 1 the red lights at the back, 2 the headlights on the back end, 3 the red lights on the front end
	std::vector<float> front_lights;    ///< x, y, z of each headlight, metres
	std::vector<float> back_lights;     ///< x, y, z of each red light at the back, metres
	/* Going back first (the colleague's hra/3d/VAGONY-3D-V5-PRO-HRU.md: the unit 810, the 753, the Strela): the
	 * headlights on its back end ("svetlo_predni_vzad_NN"), the red lights on its front end ("svetlo_zadni_vpred_NN"). */
	std::vector<float> front_back_lights; ///< x, y, z of each headlight on the back end, metres
	std::vector<float> back_front_lights; ///< x, y, z of each red light on the front end, metres
	/* A witch's lights in her frame (the player, 18. 10.: "light all round the lantern, and from the hand torch a beam";
	 * the colleague's hra/3d/PROSBA-CARODEJNICE.md): the places "lucerna_NN", "svitilna_NN" and "paprsek_NN" of the
	 * frame NN, as her hand and broom have them there. */
	std::vector<float> lanterns;        ///< x, y, z of each lantern's flame, metres
	std::vector<float> torches;         ///< x, y, z of each hand torch's glass, metres
	std::vector<float> torch_aims;      ///< x, y, z of the point a metre along each one's beam, metres
	bool paint_whole = false;          ///< the body's texture (the first) painted all over in the state's colour, without a mask (a car of BeamNG)
	ThreeDTextureBytes paint_mask;     ///< the mask of the paint over the body's texture where the object has no file of it (a car of BeamNG: its painted materials' side by side), nullptr none
	/* Its parts (the colleague's hra/3d/PROSBA-V3S-3D.md): what is drawn only as the state shows it, the glass, the
	 * driver, the wheels that turn, the crew drawn bigger than they are. */
	static constexpr uint8_t PART_DRIVER = 254; ///< tri_part: the driver, not drawn from the own cab's eye
	static constexpr uint8_t PART_GLASS = 255;  ///< tri_part: the glass, drawn see-through after the rest
	std::vector<uint8_t> tri_part;      ///< each triangle's part: 0 always, n the part n of the object's states (ThreeDVehicleObject::part_names), or PART_*; empty all 0
	std::vector<int8_t> tex_addon;      ///< each texture's add-on (ThreeDVehicleObject::addons), -1 none
	ThreeDSharedList<uint8_t> corner_wheel;  ///< each corner's wheel that turns, n the wheel n - 1 of ThreeDVehicleObject::model_wheels, 0 none; empty none
	float glass_alpha = 0.15f;          ///< how much of the glass's colour a layer of it lays over
	uint32_t own_triangles = 0;         ///< the triangles of its own file, first: then those of its wheels of their own files and of its crew ...
	uint32_t addons_from = 0;           ///< ... then from this one on those of its add-ons; 0 not known (all of its own file)
	/* The parts of its add-ons (the colleague's hra/3d/PROSBA-NAKLADAKY-TATRA-3D.md, points 5, 6 and 10): the windows,
	 * the lamps and the wheels are in each part's node, shown with it -- the cab's windows and its headlights only
	 * where the cab is. */
	std::vector<uint8_t> tri_glass;     ///< each triangle: 1 of the glass of an add-on's node ("<dil>_sklo"), drawn see-through with its part (tri_part); empty none
	std::vector<int8_t> facing;         ///< each triangle's outer side, the other left out where it is drawn (FacesAway()): 1 as its corners go round, -1 the other way, 0 seen from both sides; empty all from both (a car of BeamNG has them)
	std::vector<uint8_t> night_part;    ///< each triangle of the glass of the lights: its part (0 always: the body's "noc")
	std::vector<uint8_t> front_part;    ///< each headlight: its part (0 always)
	std::vector<uint8_t> back_part;     ///< each light at the back: its part (0 always)
	/* A figure on bones as the graphics card poses it (ThreeDBonesFrame; the player, 3. 11.: "2 bones"): its shape at
	 * rest, each corner moved by up to four of its joints, as much as each weighs. */
	std::vector<uint8_t> corner_joints; ///< four a corner: its joints (ThreeDBonesFrame::joints); empty, not posed by bones
	std::vector<float> corner_weights;  ///< four a corner: how much each of them moves it
	/** How many joints at most a figure posed by the card has (ThreeDBonesFrame): its corners name them by a byte. */
	static constexpr size_t MAX_JOINTS = 256;
	/** Its corners and triangles held once with the shapes that have the same (ThreeDSharedList::Share()). */
	void ShareLists() { if (!_three_d_shapes_shared) return; this->pos.Share(); this->nrm.Share(); this->uv.Share(); this->tri.Share(); this->corner_wheel.Share(); }
	bool HasPart(uint8_t part) const { return std::ranges::find(this->tri_part, part) != this->tri_part.end(); }
	bool HasLights() const { return !this->night_tri.empty() || !this->front_lights.empty() || !this->back_lights.empty() || this->HasLightsGoingBack(); }
	/** Whether it has lights of its own for going back first (front_back_lights). */
	bool HasLightsGoingBack() const { return !this->front_back_lights.empty() || !this->back_front_lights.empty() || std::ranges::any_of(this->night_kind, [](uint8_t k) { return k >= 2; }); }
	/** Whether a triangle is of the glass: the body's ("sklo") or an add-on's node's. */
	bool IsGlass(size_t triangle) const
	{
		return (triangle < this->tri_part.size() && this->tri_part[triangle] == PART_GLASS) || (triangle < this->tri_glass.size() && this->tri_glass[triangle] != 0);
	}
	/** A triangle's outer side (facing), 0 seen from both sides. */
	int8_t Facing(size_t triangle) const { return triangle < this->facing.size() ? this->facing[triangle] : 0; }
	/**
	 * Whether a triangle is seen from behind, so not drawn: its corners on the picture going round (cross, the z of their
	 * sides' cross product there) the way its outer side does not, where mirror is -1 when what places them mirrors.
	 */
	bool FacesAway(size_t triangle, double cross, int mirror) const
	{
		const int8_t f = this->Facing(triangle);
		return f != 0 && cross * f * mirror > 0;
	}
	/** A texture's own light (tex_glow), 0 none. */
	uint32_t Glow(size_t texture) const { return texture < this->tex_glow.size() ? this->tex_glow[texture] : 0; }
	/** How much of what is behind a texture hides (tex_alpha), 255 all. */
	uint8_t Alpha(size_t texture) const { return texture < this->tex_alpha.size() ? this->tex_alpha[texture] : 255; }
	/** How much nearer a decal is drawn, metres (tex_decal; the card's DECAL_NEARER, the processor's alike). */
	static constexpr float DECAL_NEARER = 0.02f;
	/** Whether a texture is a decal (tex_decal). */
	bool Decal(size_t texture) const { return texture < this->tex_decal.size() && this->tex_decal[texture] != 0; }
	/**
	 * The texture a decal is drawn with: the first one not a decal of the same picture and colour (the generator's
	 * decal is the body's material again, auto/auto3d.py: so it is painted as the body is, texture 0 the painted one),
	 * else its own; a texture not a decal itself.
	 */
	size_t Undecal(size_t texture) const
	{
		if (!this->Decal(texture) || texture >= this->pngs.size()) return texture;
		for (size_t k = 0; k < this->pngs.size(); k++) {
			if (k != texture && !this->Decal(k) && this->pngs[k] == this->pngs[texture] && k < this->flats.size() && texture < this->flats.size() && this->flats[k] == this->flats[texture]) return k;
		}
		return texture;
	}
	/** Whether it has a decal. */
	bool HasDecals() const { return std::ranges::any_of(this->tex_decal, [](uint8_t d) { return d != 0; }); }
	/** Whether any of its textures has a light of its own. */
	bool Glows() const { return std::ranges::any_of(this->tex_glow, [](uint32_t g) { return g != 0; }); }
	/** Whether a triangle is drawn see-through after the rest: of the glass, or of a material "BLEND". */
	bool IsSeeThrough(size_t triangle) const
	{
		return this->IsGlass(triangle) || this->Alpha(triangle < this->tri_tex.size() ? this->tri_tex[triangle] : 0) < 255;
	}
	/** Whether a see-through triangle is of a material "BLEND": its texels' alpha too (SeeThroughAlpha() times it). */
	bool BlendsByTexel(size_t triangle) const { return this->Alpha(triangle < this->tri_tex.size() ? this->tri_tex[triangle] : 0) < 255; }
	/** How much of what is behind a see-through triangle hides: its material's, else the glass's. */
	float SeeThroughAlpha(size_t triangle) const
	{
		const uint8_t a = this->Alpha(triangle < this->tri_tex.size() ? this->tri_tex[triangle] : 0);
		return a < 255 ? a / 255.0f : this->glass_alpha;
	}
	/** Whether a part of the object is shown with these parts (ThreeDVehicleObject::PartsOf()): 0 always. */
	static constexpr uint8_t PART_SEAT = 128;   ///< tri_part PART_SEAT + n: of the part n, sitting at the driver's seat ("misto_ridicky"), not drawn from the own cab's eye
	/**
	 * Whether a triangle of a part is drawn where the parts are shown (ThreeDVehicleObject::PartsOf()): part 0 always,
	 * the record's driver while bit 0 is set (not where a group of the state takes the driver's seat), else its bit.
	 */
	static bool Shown(uint8_t part, const ThreeDParts &parts)
	{
		if (part == PART_DRIVER) return parts.Has(0);
		if (part >= PART_SEAT && part < PART_SEAT + ThreeDParts::COUNT) part -= PART_SEAT;
		return part == 0 || (part < ThreeDParts::COUNT && parts.Has(part));
	}
	/** Whether a triangle of a part sits at the driver's seat: not drawn from the own cab's eye. */
	static bool AtDriverSeat(uint8_t part) { return part == PART_DRIVER || (part >= PART_SEAT && part < PART_SEAT + ThreeDParts::COUNT); }

	/**
	 * Drawn as it is from any distance, no simpler shape of it made ("bez_zjednoduseni" of its record): a lattice of
	 * thin bars -- the simplifier leaves out what is smaller than a cell, and of the power line's pylon far off only
	 * its insulators and its feet were left (the player's 14. 11.: "the pylons lack their bottoms").
	 */
	bool keep_whole = false;
	/** How many simpler shapes of it there may be (Simpler()): of cells of 1, 2, 4, ... 64 cm (a plant's from 2 cm). */
	static constexpr int SIMPLER_LEVELS = 7;
	/** The cell of the first of them, metres. */
	static constexpr double SIMPLER_CELL_M = 0.01;
	/**
	 * A simpler shape is kept by itself only when it has no more than this many percent of the triangles of the nearest
	 * finer one kept (or of the whole); else that one is drawn in its place. Three quarters before: a Tatra of 312
	 * thousand triangles kept its level of 1 cm with 217 thousand beside the whole -- the simpler shapes of the
	 * vehicles as much memory as the whole ones, 266 MB of 542 on the player's save with its lorries out (test 11,
	 * build #370: the vehicles' shapes 1.6 GB from the eyes, "LOW_MEMORY").
	 */
	static constexpr size_t SIMPLER_WORTH_PERCENT = 55;
	/**
	 * A simpler shape that uses at least one in so many of the shape's corners keeps the shape's own lists of them
	 * (ThreeDSharedList), only its triangles its own: the simplifier leaves corners out, it makes none, and the levels
	 * were each a copy of what they kept -- 92 MB beside the shapes' 134 on the player's save. One that uses fewer has
	 * its corners by themselves, as before: what is drawn by the processor goes through all the corners of a shape.
	 */
	static constexpr size_t SIMPLER_SHARES_FROM = 4;
	/** A shape of fewer triangles than this is drawn as it is (Simpler()): a simpler one saves little -- unless it is a plant, drawn by the hundred. */
	static constexpr size_t SIMPLER_FEWEST = 512;
	const ThreeDVehicleShape *Simpler(double cell_m, bool plant = false) const;
	const ThreeDVehicleShape *TrySimpler(double cell_m, bool plant = false) const;
	size_t Bytes() const;
	size_t SimplerBytes(int &count) const;
	int JoinSimpler() const;
private:
	/** Its simpler shapes, made the first time each is asked for; a copy of the shape has none of its own yet. */
	struct SimplerShapes {
		mutable std::array<std::shared_ptr<const ThreeDVehicleShape>, SIMPLER_LEVELS> shapes;
		SimplerShapes() = default;
		SimplerShapes(const SimplerShapes &) {}
		SimplerShapes &operator=(const SimplerShapes &)
		{
			this->shapes = {};
			return *this;
		}
	};
	SimplerShapes simpler;
};

/**
 * A frame of a figure on bones as the graphics card draws it (ThreeDVehicleObject::TryGetBones(); the player, 3. 11.:
 * "2 bones"): its shape at rest, one for all its frames, and the matrices of its joints in the frame's pose, by which
 * the card moves each corner -- not a shape of each frame posed by the processor, kept in memory and put on the card
 * frame by frame. Of the frame posed, what is asked of its shape: its extent and its seat.
 */
struct ThreeDBonesFrame {
	std::shared_ptr<const ThreeDVehicleShape> rest; ///< the shape at rest (ThreeDVehicleShape::corner_joints)
	std::vector<float> joints; ///< each joint's matrix, its three rows of four: from the shape at rest to the pose, metres in the figure's frame
	ThreeDVehicleShape posed;  ///< the frame posed as the processor would have it, without its corners: its extent (x0 ... z1, all) and its seat
};

std::shared_ptr<const ThreeDVehicleShape> ThreeDPoseOnProcessor(const ThreeDVehicleShape &rest, const ThreeDBonesFrame &bones);

/** The paint of a vehicle object ("lak"): which pixels of the body's texture are paint, how they fade with age, a colour by number. */
struct ThreeDVehiclePaint {
	std::string mask_file;      ///< "maska": a grey PNG of the body's texture's layout, 255 where it is paint
	bool fades = false;         ///< "cil" given: the paint fades to it with age
	uint32_t target = 0;        ///< "cil": the colour it fades to (Colour::data)
	bool coloured = false;      ///< "barva" given: the paint is that colour, at the lightness of the texture
	uint32_t colour = 0;        ///< "barva" (Colour::data)
	int start = 0;              ///< "zacatek": the texture's lightness the colour is at its own (0: the brightest of the mask)
};

/** How many pieces of rust an object may have ("rez" "kusy"): the pieces 1 to 63, a pixel of another never rusts. */
static constexpr int THREE_D_RUST_PIECES = 64;
/** How many orders of its pieces of rust an object's vehicles rust in (ThreeDVehicleState::rust_variant): each vehicle one by its number and year. */
static constexpr uint32_t THREE_D_RUST_VARIANTS = 64;

/**
 * The rust of a vehicle object ("rez", the colleague's hra/3d/PROSBA-VOZIDLA-3D.md): a second grey mask of the body's
 * texture's layout, its pixels rusting to a colour with age, over the faded paint. Or its pieces (the colleague's rust
 * of 15. 10.; the player, 9. 11.: "make the chance"): a mask of the pieces each pixel is of, a mask of how much later
 * within its piece a pixel starts, each piece's span of moments; every vehicle draws the moments of its pieces (its
 * variant, ThreeDVehicleState::rust_variant), so each rusts in its own order.
 */
struct ThreeDVehicleRust {
	std::string mask_file;      ///< "maska"
	uint32_t target = 0;        ///< "cil": the rust's colour (Colour::data)
	bool gradual = false;       ///< "postupne": a pixel's value is the moment it starts rusting (1 at once, 255 at the end of "let", 0 never), else how much it rusts
	float ramp = 0.25f;         ///< "postupne": "nabeh", the share of "let" a pixel takes from bare to all rust
	std::string pieces_file;    ///< "kusy": a grey mask of the body's layout, each pixel the number of its piece (0 never rusts)
	std::string delay_file;     ///< "zpozdeni": how much later within its piece a pixel starts, 0-255 for 0 to delay_share
	float delay_share = 0.35f;  ///< "zpozdeni_podil"
	std::vector<std::pair<float, float>> spans; ///< "seznam": by a piece's number its "od" and "do", the shares of the rust's time its moment is drawn between; empty none

	/** Whether it rusts at all. */
	bool Any() const { return !this->mask_file.empty() || !this->pieces_file.empty(); }
	/** Whether it rusts in pieces, each vehicle in its own order. */
	bool Pieces() const { return !this->pieces_file.empty(); }
	void Moments(uint32_t variant, std::array<float, THREE_D_RUST_PIECES> &moments) const;
};

/**
 * The size a set's vehicle objects are drawn at as a parameter of the set ("velikost", grrrrf PROSBA-VOZIDLA-3D.md):
 * a value of the parameter, the scale it makes. Without it the game's setting decides.
 */
struct ThreeDVehicleSize {
	int param = -1;             ///< "parametr": the set's parameter; -1 for none
	std::vector<std::pair<uint32_t, float>> values; ///< "hodnoty": a value of the parameter and the scale it draws at

	/** The scale a value of the parameter makes, if it names one. */
	std::optional<float> ScaleOf(uint32_t value) const
	{
		for (const auto &[v, scale] : this->values) {
			if (v == value) return scale;
		}
		return std::nullopt;
	}
};

/**
 * Where a vehicle's body carries the pieces of the shared loads ("loze", the colleague's
 * hra/3d/TATRY-138-NAKLADY-PRO-HRU.md): metres in the vehicle's frame, as its state shows the body.
 */
struct ThreeDLoadBed {
	float floor = 0;            ///< "dno": the height of its floor
	float x[2] = {};            ///< "x": from its back to its front, inside its sides
	float y[2] = {};            ///< "y": from side to side
	float sides = 0;            ///< "bocnice": how high its solid sides are over the floor, 0 a platform
	float top = 0;              ///< "max_vyska": no piece higher; 0 as many layers as the piece has
	float scale = 1;            ///< "meritko": the pieces on it that many times their size (the half-sized airship's cows and girls)
	/** Whether a state gives one. */
	bool Given() const { return this->x[1] > this->x[0] && this->y[1] > this->y[0]; }
};

/**
 * One piece of the shared loads a state puts on its own place ("naklad" with "misto", the colleague's
 * hra/3d/VAGONY-3D-V8-PRO-HRU.md): a container on the front or the back place of a flat wagon, whatever is loaded.
 */
struct ThreeDPlacedLoad {
	std::string piece;          ///< "kus": the piece (ThreeDLoadPiece)
	uint32_t colour = 0;        ///< "barva": its colour (Colour::data) instead of its cargo's in its table, 0 that
	float at[2] = {};           ///< "misto": the middle of its bottom, metres in the vehicle's frame, on the floor of the bed
};

/**
 * A board laid on a vehicle's face as it wears (a graffiti, a piece of rust): its figure, a board as glTF has it --
 * from its origin at its left foot along +x, up +y, its face to +z (objekty/nase/grafiti.py, rez_kusy.py) -- where its
 * origin lies in the vehicle's frame, turned about z and sized, as a piece of a load (ThreeDLoadPlace).
 */
struct ThreeDWearBoard {
	const struct ThreeDVehicleObject *fig = nullptr;
	float at[3] = {};
	float turn = 0;   ///< degrees: 0 its face to -y, 180 to +y, 90 to +x
	float scale = 1.0f;
};

/**
 * A state of a vehicle object chosen by its GRF ("stavy", grrrrf hra/3d/ROZHRANI-GRF-STAVY.md): the GRF picks a set of
 * its sprites for the vehicle by its own rules (random bits, age, breakdown, load …) and a set whose first sprite is
 * numbered within [first, last] in the GRF draws the object so. The game decides nothing of it by itself (the player,
 * 15. 10.: "the colour, the lid and the beacon the GRF must do; when it does not, nothing, it does not fade").
 */
struct ThreeDVehicleState {
	uint32_t first = 0;         ///< "sprity": the first ...
	uint32_t last = 0;          ///< ... and the last sprite number in the GRF; last < first: no sprite picks it, a set of a vehicle standing (StateNamed())
	uint32_t colour = 0;        ///< "barva": the paint's colour (Colour::data), over its mask; 0 the texture's own
	uint32_t second_colour = 0; ///< a tree's second part's colour (its snow), over ThreeDVehicleObject::second_paint's mask; 0 the texture's own
	float fade = 0;             ///< "lak": how far the paint has faded to its target, 0 to 1
	float rust = 0;             ///< "rez": how far it has rusted, 0 to 1
	ThreeDParts parts;          ///< the parts it shows ("doplnky" its nodes, "posadka" a group of the crew): bit n the part n (ThreeDVehicleObject::part_names)
	std::vector<uint32_t> addon_colours; ///< "barvy_doplnku": each add-on's colour (Colour::data), 0 its texture's own
	/* A state of layers (the colleague's hra/3d/PROSBA-SPECIAL-3D.md): the GRF picks a set for each layer of its
	 * sprites, as for its pictures, and the states of the layers make one (ThreeDVehicleObject::ComposeState()). */
	int layer = 0;              ///< "vrstva": the layer of the GRF's sprites it is of
	int8_t piece = -1;          ///< "clanek": the piece whose sets it is of, 0 the first ("hlava"), 1 the anchor ("stred"), 2 the last ("zad"); -1 any
	float turn = 0;             ///< "otoceni": the whole object turned so many degrees about z at its origin (a cart pushed: the cart pulled turned round)
	uint8_t given = 0;          ///< the keys it gives (GIVEN_*): those of a later layer replace an earlier one's
	std::vector<int16_t> addon_parts; ///< "doplnky": the part of each add-on it shows (its node), -1 where it names none of the add-on
	int crew_part = -1;         ///< "posadka": the part of the group of the crew it shows, -1 none named
	int crew_more_part = -1;    ///< "posadka" with "posadka_pridat": the part of a group of the crew shown beside that of the layers under it, -1 none
	uint32_t open_doors = 0;    ///< "dvere_otevrene": bit n the wing ThreeDVehicleObject::doors[n] open, the others shut
	std::string set_name;       ///< "sada": the GRF's set it is drawn for, by its name ("nastavba hasici"): a vehicle standing as a building's event (StateNamed())
	bool loaded = false;        ///< carrying its load: of its add-ons' nodes "<dil>_plny" drawn, not "<dil>_prazdny" (LoadedStateOf(): a semi-trailer's lifted axle down)
	bool empty = false;         ///< standing empty: none of its crew drawn, the record's nor its groups' (EmptyStateOf(): the fire Tatra on the pitch)
	/* The pieces of the shared loads it carries (the colleague's hra/3d/TATRY-138-NAKLADY-PRO-HRU.md): the GRF's set
	 * names the piece, the game stacks it on the bed of the body, as many as are loaded, coloured by the cargo. */
	std::string load_piece;     ///< "naklad" "kus": the piece (ThreeDLoadPiece), empty none
	uint32_t load_colour = 0;   ///< "naklad" "barva": the pieces' colour (Colour::data) instead of their cargo's in their table, 0 that
	ThreeDLoadBed bed;          ///< "loze": the bed of the body it shows
	std::vector<ThreeDPlacedLoad> placed_loads; ///< "naklad" with "misto": one piece each on its place; of the layers made one, each layer's
	uint8_t load_count = 0;     ///< of the layers made one (ComposeState()): how many pieces lie on the bed
	uint32_t load_label = 0;    ///< and the label of their cargo (their colour)
	/**
	 * The colours of the vehicle's set, detail by detail (true_colour.h, callback 1C1: the configurator, the colour by
	 * the load, by chance, faded with age), its masks of details ("maska_podrobnosti") painted in them; 0 none. Not of
	 * the index: the game puts the vehicle's own into the state it draws (ThreeDVehicleObject::ComposeState()).
	 */
	uint16_t true_colours = 0;
	/**
	 * Its wear as old as the vehicle is (the player, 7. 11.: "graffiti and rust"; ThreeDVehicleObject::WornStateOf()):
	 * its variant, the vehicle's own of THREE_D_WEAR_VARIANTS (bits 0-7), how many of its places of graffiti are
	 * sprayed (bits 8-15) and how far it has rusted in pieces (bits 16-23, to THREE_D_WEAR_RUST_LEVELS); 0 new. Not of
	 * the index: the game puts the vehicle's own into the state it draws, its boards laid as the pieces of a load are
	 * (GetThreeDLoadPieces()).
	 */
	uint32_t wear = 0;
	std::vector<ThreeDWearBoard> wear_boards; ///< and the boards of it, where they lie (ThreeDWear::Boards())
	/** The order its pieces of rust rust in (ThreeDVehicleRust::Pieces()): 1 + the vehicle's variant, 0 none. Not of the index: the game puts the vehicle's own into the state it draws (ThreeDVehicleObject::RustStateOf()). */
	uint8_t rust_variant = 0;
	static constexpr uint8_t GIVEN_COLOUR = 1, GIVEN_FADE = 2, GIVEN_RUST = 4, GIVEN_TURN = 8;
};

/** How many ways an object's vehicles wear (ThreeDVehicleState::wear): each vehicle one of them by its number, so the wagons of a train differ. */
static constexpr uint32_t THREE_D_WEAR_VARIANTS = 16;
/** How far an old vehicle rusts in pieces: a level at 8 years, another every 2 years, all at 20 (the plan of 7. 11.). */
static constexpr uint32_t THREE_D_WEAR_RUST_LEVELS = 7;

/** A place of graffiti on a vehicle's side ("grafiti" of its record, the colleague's hra/3d/GRAFITI-VAGONY-PRO-HRU.md): an empty node of its file at the place's middle on the side's face. */
struct ThreeDGraffitiPlace {
	std::string node; ///< "uzel": "grafiti_NN"
	float w = 1.0f;   ///< "sirka_m": along the vehicle, metres
	float h = 1.0f;   ///< "vyska_m"
};

/**
 * Where a vehicle object wears (ThreeDVehicleObject::Wear()), found once from its shape: its places of graffiti read
 * from its file, and the places on the flat upright faces of its sides and ends a piece of rust fits on -- not its
 * roof, its glass, its lights, its wheels, the parts its states show nor the places of graffiti.
 */
struct ThreeDWear {
	/** A flat place: its middle on the face, the face's normal out (horizontal), how big a square fits there. */
	struct Spot {
		float at[3];
		float nx, ny;
		float w, h; ///< a place of graffiti: its size; a place for rust: the side of the square that fits
		float flat = 0; ///< a place of graffiti: how much of it lies on a flat face of the side within 3 cm of it, 0 to 1 (the rig: 'test3d opotrebeni popis')
	};
	std::vector<Spot> graffiti; ///< by the places of its record, those found in its file
	std::vector<Spot> rust;     ///< in the order they were found (biggest first), apart from each other
	uint32_t rust_full = 0;     ///< how many pieces of rust it has at the last level
	void Boards(uint32_t wear, std::vector<ThreeDWearBoard> &out) const;
};

/** A figure riding in a vehicle object ("posadka"): a figure of an index ("druh": "postava"), where its feet stand, turned. */
struct ThreeDVehicleCrew {
	std::string figure;         ///< "postava": the figure's name
	float at[3] = {};           ///< "poloha": where its feet stand, metres in the vehicle's frame
	float turn = 0;             ///< "otoceni": degrees about z, 0 facing forward as the vehicle
	float scale = 1.0f;         ///< "meritko": its size against its true one (the girls on a lorry's back twice, as at a stop)
	bool driver_seat = false;   ///< "misto_ridicky": of a group, sitting at the driver's seat -- the record's driver not drawn where its state shows it
	bool on_seat = false;       ///< "uzel": "sedlo" in place of "poloha": sitting where the body's seat is in its pose (a rider on a horse of the Special)
};

/**
 * A figure on a boat or in its rooms (the colleague's sailing yacht, hra/3d/LODE-3D-PRO-HRU.md: "postavy" on its deck
 * and "interier" "postavy" and "doplnky" in its saloon): drawn by itself where the boat lies (ThreeDBoatFigures()).
 */
struct ThreeDBoatFigure {
	/** When it is there ("kdy"): always, while the boat stands loading ("dvere_otevrene"), while it sails ("dvere_zavrene"). */
	enum class When : uint8_t { Always, Loading, Sailing };
	std::string figure;   ///< the figure of the indices, a girl's with her pose
	float at[3] = {};     ///< "poloha": metres in the boat's frame
	float facing = 0;     ///< "otoceni": degrees against the boat's bow, 90 its +x to +y
	float scale = 1.0f;   ///< "meritko"
	When when = When::Always;
	bool girl = false;    ///< one of "postavy": there only while the boat carries studentky (the player, 7. 11.: "the yacht only when it carries studentky")
	bool inside = false;  ///< in its rooms ("interier"): drawn only with them, while the walker is aboard
};

/** The gaits of a vehicle that is an animal (ThreeDVehicleObject::body), slowest first: standing, then each faster. */
inline constexpr std::array<std::string_view, 4> BODY_GAITS = {"stoji", "chuze", "klus", "cval"};

/**
 * A figure of the crew that walks as the vehicle goes (its figure's "animace" with "chuze", the colleague's
 * hra/3d/PROSBA-SPECIAL-3D.md: the girls pulling and pushing the cart): not in the vehicle's shape, drawn with it on
 * its own, its frame by the way gone (ThreeDVehicleObject::WalkingCrew()).
 */
struct ThreeDWalkingCrew {
	const struct ThreeDVehicleObject *figure = nullptr; ///< the figure, its frames the steps of a round of "krok_m"
	float at[3] = {};           ///< "poloha": where its feet stand, metres in the vehicle's frame
	float turn = 0;             ///< "otoceni": degrees about z
	float scale = 1.0f;         ///< "meritko"
	uint8_t part = 0;           ///< the part that shows it: 0 always ("posadka"), else its group of the crew ("posadky")
	bool on_seat = false;       ///< sitting on the body's seat (ThreeDVehicleCrew::on_seat): there in each pose, not at "poloha"; it does not walk
	/* An animal running behind the vehicle (ThreeDVehicleCompanion, a state's "doprovod"): its figure in each gait, its
	 * frame code the gait times BODY_GAIT_FRAMES and the frame (FigureAt()), its place from the body's rear (At()). */
	std::array<const struct ThreeDVehicleObject *, BODY_GAITS.size()> gaits{}; ///< a companion's figure in each gait (BODY_GAITS)
	bool behind = false;        ///< a companion: "poloha" x from the rear of the vehicle's body, not from its origin

	const struct ThreeDVehicleObject *FigureAt(int &frame) const;
	/**
	 * Where its feet stand in the vehicle's frame: on the seat of the body's pose, behind the vehicle's rear, or at its place.
	 * @param body the vehicle's shape in this pose
	 * @param standing its shape standing (its rear not moving with the legs of a galloping horse), nullptr the pose's
	 */
	void At(const ThreeDVehicleShape &body, const ThreeDVehicleShape *standing, float out[3]) const
	{
		const float *from = this->on_seat && body.has_seat ? body.seat : this->at;
		for (int k = 0; k < 3; k++) out[k] = from[k];
		if (this->behind) out[0] += (standing != nullptr ? standing : &body)->x0;
	}
};

/**
 * An animal running behind a vehicle in a state of it ("doprovod", the colleague's hra/3d/PROSBA-KUN-DOBYTEK.md: the
 * horse carrying livestock, a sheep, a pig or a cow running behind it): a figure of the sets ("objekt") in its gaits,
 * "za_m" metres behind the rear of the vehicle's body, "bok_m" aside (to the left), "meritko" times the vehicle's
 * size; a part the state shows, drawn as its crew that walks (ThreeDVehicleObject::WalkingCrew()).
 */
struct ThreeDVehicleCompanion {
	std::string key;            ///< its part's name ("doprovod/<objekt>/<za_m>/<bok_m>/<meritko>")
	std::string animal;         ///< "objekt"
	float behind = 1.0f;        ///< "za_m"
	float aside = 0.0f;         ///< "bok_m"
	float scale = 1.0f;         ///< "meritko"
	uint8_t part = 0;           ///< the part of the states that shows it
};

/**
 * Things laid on a vehicle object from a file of their own ("doplnky", the colleague's hra/3d/ROZHRANI-GRF-STAVY.md):
 * of its nodes only the one the state its GRF picks names, with its children; without a state none.
 */
struct ThreeDVehicleAddon {
	std::string key;            ///< "soubor" as the states name it
	std::string file;           ///< its path
	float at[3] = {};           ///< "poloha": shifted so in the vehicle's frame, metres
	std::vector<std::string> nodes; ///< "uzly": the nodes the states pick from
	std::string mask_file;      ///< "barva" "maska": where it takes the state's colour ("barvy_doplnku"), its path; empty nowhere
	int start = 0;              ///< "barva" "zacatek": the texture's lightness where the colour is its own
	std::string detail_file;    ///< "maska_podrobnosti": its mask of details (ThreeDDetailMask), its path; empty none
	bool whole = false;         ///< its colour over all of its texture, no mask (the tarp of a flatbed of BeamNG: its own material, BeamngMesh::tarp_material)
};

/**
 * A mask of details of a texture ("maska_podrobnosti", the colleague's hra/3d/PROSBA-NAKLADAKY-TATRA-3D.md, point 2):
 * a grey PNG of the texture's layout whose value is the mask index of the vehicle's 2D pictures there -- the cab 0xC6,
 * the body 0x60, the load 0xB0, 0 none --, painted as a 32bpp sprite's mask is (true_colour.h): the colour of the
 * detail its set gives by callback 1C1, at the texture's lightness. Read whole, never halved: a mask index is not a
 * colour, a mean of two is neither.
 */
struct ThreeDDetailMask {
	int w = 0;
	int h = 0;
	std::vector<uint8_t> index; ///< each pixel's mask index
	ThreeDUniqueId uid; ///< for the graphics card (three_d_gpu.cpp)

	/** The mask index at u, v of the texture, the nearest pixel's. */
	uint8_t At(float u, float v) const
	{
		if (this->w <= 0 || this->h <= 0) return 0;
		const int x = std::clamp(static_cast<int>(u * this->w), 0, this->w - 1), y = std::clamp(static_cast<int>(v * this->h), 0, this->h - 1);
		return this->index[static_cast<size_t>(y) * this->w + x];
	}
};

/** A wheel of the vehicle's own model that turns as it goes ("kola_v_modelu"), the front ones steering. */
struct ThreeDModelWheel {
	std::string node;           ///< "uzel": the wheel's node
	std::string addon;          ///< "soubor": the add-on the node is in (the colleague's Tatras: the front wheels in the cab, the back ones in the chassis of the body); empty the vehicle's own file
	float centre[3] = {};       ///< "stred": its middle, metres in the vehicle's frame
	float radius = 0.5f;        ///< "polomer_m"
	bool steers = false;        ///< "rizeni"
	float max_angle = 35;       ///< "max_uhel": how far it steers at most, degrees
	/* A part that turns by itself as time goes, not as the vehicle goes ("toceni" "zdroj": "cas"; grrrrf TEMATA 513: the
	 * airship's spit with its piglet and its sails, "toči se rychle jako rožeň"), about its own axis through "stred",
	 * whatever gui.three_d_wheels says (as the pub's spit, TEMATA 49). */
	int ticks_per_turn = 0;     ///< "toceni" "tiku_na_otacku": game ticks a turn; 0 it rolls as the vehicle goes
	float axis[3] = {0, 1, 0};  ///< "toceni" "osa": the axis it turns about by itself, in the vehicle's frame
};

/**
 * A wing of a door of a vehicle of its own model that opens out ("dvere" of the record, "druh": "vyklopne"; from grrrrf
 * hra/3d/TATRA-OSOBNI-V18-PRO-HRU.md, point 3, and V20: the Karosa C734's front door): its node moved by "posun" when
 * a state of its GRF names it open ("dvere_otevrene"). The shape has the wing twice, shut where the model has it and
 * open where it is moved to, each a part of its own (ThreeDVehicleObject::part_names), and a state shows one of them
 * (PartsOf()).
 */
struct ThreeDVehicleDoor {
	std::string node;           ///< "uzel": the wing's node of the vehicle's own file
	float shift[2] = {};        ///< "posun": how far the open wing lies from the shut one, x and y, metres in the vehicle's frame
	uint8_t shut_part = 0;      ///< its part shut ("dvere/<uzel>")
	uint8_t open_part = 0;      ///< and open ("dvere/<uzel>/otevrene")
};

/** Wheels of a vehicle object from a file of their own ("kola"): one wheel, at every place it is. */
struct ThreeDVehicleWheels {
	std::string file;           ///< "soubor": the wheel, its centre at the origin, its axle along y, its outer face to +y (the left)
	std::string node;           ///< "uzel": only this node of the file (and its children) is the wheel; empty the whole file (grrrrf TEMATA 526: the KAMAZes on the semi-trailers' wheel file)
	std::vector<std::array<float, 3>> at; ///< "polohy": the centres, metres in the vehicle's frame
	bool both_sides = true;     ///< "oba_boky": each also mirrored to the other side
	float scale = 1.0f;         ///< "meritko": the wheel this much bigger than its file (its radius too)
	/* Each copy also a wheel of the model that turns (ThreeDVehicleObject::model_wheels): rolls as the vehicle goes, the
	 * steering ones steer (grrrrf TEMATA 514/516: the Skoda 105 on the shared wheel steered no more). The copies in
	 * order, each place and then its mirror; their wheels from this one on. */
	size_t first_model_wheel = SIZE_MAX;
};

/**
 * A vehicle as a 3D object: one engine of a set (NewGRF) by the set's id and the engine's number in it, drawn by the
 * game from the object instead of the set's sprites -- as sprites of the eight directions it makes itself, and at
 * any angle in the turned view. One rigid object over the pieces it names, drawn by its anchor piece about the middle
 * of the chain; the other pieces draw nothing.
 */
struct ThreeDVehicleObject {
	std::string name;               ///< its name in the index
	std::string package;            ///< the folder of the sets it was read from: the game's own, or a GRF's package
	std::string file;               ///< the .glb, its path
	std::string paint_file;         ///< a texture over the same layout instead of the file's ("textura"), its path; empty for the file's
	VehicleType type = VehicleType::Invalid;
	uint32_t grfid = 0;             ///< the set's id as the game keeps it
	std::vector<uint16_t> pieces;   ///< the engines (their numbers in the set, Action 0) of the pieces it covers, front first
	int anchor = 0;                 ///< the piece it is drawn by: the middle one ("kotva": "stred")
	bool states_of_anchor = false;  ///< its states name their piece ("clanek"): only the anchor's sets pick them (the colleague's wagons), else every piece's (StateStep())
	bool has_cab = false;           ///< "kabina": where the eye of the cab view is
	bool lights_off = false;        ///< "svetla" "vychozi": "off": it has no lights, never lit (a horse, a barrow), VehicleLightsOn()
	bool cleans_track = false;      ///< "cisti_koleje": a draisine that clears the tracks it goes on of their grass and weeds (the MUV 69, ThreeDTrainCleansTrack())
	float cab[3] = {};              ///< x, y, z, metres
	bool has_helm = false;          ///< "ridic" "poloha": where its helmsman stands or sits (the colleague's boats): the walker stands there when he lets go of the wheel
	float helm[3] = {};             ///< x, y, z, metres
	float draught_m = 0;            ///< "ponor_m": how deep its hull goes under its waterline (its origin), metres
	float height_m = 0;             ///< "rozmer_m" z: how high it is from its keel to its top (a boat's mast), metres; 0 not said
	bool starts_vertically = false; ///< "start": "kolmo": an aircraft a rocket carries up from a pad, landing on a runway as a plane (the Buran on the Energia; aircraft_modular.cpp)
	std::string raid_addon;         ///< "zbrane": the add-on (its file, the first of its nodes) shown in every state only while the raid is asked for in the console ('miluju karla', #_show_industry_health): the Mi-24's rocket pods
	uint32_t raid_variant = UINT32_MAX; ///< the object as it is with that add-on shown, an index of the objects read; none UINT32_MAX (ThreeDRaidVariant())
	bool raid_only = false;
	float map_scale = 1.0f;         ///< "meritko_mapy": on the map (its sprites and its picture on the card) so many times bigger than through the eyes         ///< that object itself: of no piece in the lookup, reached only through the one it is of
	float dive_m = 0;               ///< "ponoreni_m": a submarine's, how deep its waterline may go under the surface (ShipDiveM()), metres; 0 it does not dive
	float floors_over = NAN;        ///< a boat's rooms (ReadBoatRooms()): their floors under its waterline lifted to so many metres over it, NAN as they are
	std::string interior_figure;    ///< a boat with rooms ("interier", the colleague's sailing yacht): the figure of its whole hull with its cabins, walked on and drawn while the walker is aboard; empty none
	std::vector<ThreeDBoatFigure> boat_figures; ///< and the figures on its deck and in its rooms
	std::string cab_interior_figure; ///< "kabina_interier": the figure drawn round the eye from its cab instead of itself (the Buran's cockpit), empty none
	std::string msts_cab;           ///< an engine of MSTS: its cab's .cvf (SimtrainsCab), empty none
	ThreeDVehiclePaint paint;       ///< "lak"; a tree's: its first part painted by its use (its crown, "barvy_casti"), the colour its state's
	ThreeDVehiclePaint second_paint; ///< a tree's second part painted by its use (its snow over the crown): its mask and "zacatek", the colour its state's (second_colour)
	/** A tree's states by its use (TreeUse): the step of the first and how many, one for each colour of its palettes there (TreeState()). */
	std::array<std::pair<uint16_t, uint16_t>, TREE_USES> tree_states{};
	/** An add-on's states for the colours of its palette ("barvy" of its record, an ivy's leaves): the step of the first and how many (PaletteState()). */
	std::pair<uint16_t, uint16_t> palette_states{};
	ThreeDVehicleRust rust;         ///< "rez"
	ThreeDVehicleSize size;         ///< "velikost"
	std::vector<ThreeDVehicleState> states; ///< "stavy": what the sets its GRF picks mean; none, the object as it is
	/** What picks a state of "stavy", as small as it can be (StateRanges()): gone through for every vehicle in sight each frame. */
	struct StateRange {
		uint32_t first;  ///< ThreeDVehicleState::first
		uint32_t last;   ///< ThreeDVehicleState::last
		int32_t layer;   ///< ThreeDVehicleState::layer
		int8_t piece;    ///< ThreeDVehicleState::piece
		bool load_piece; ///< whether it names a piece of a load (ThreeDVehicleState::load_piece)
	};
	mutable std::vector<StateRange> state_ranges;     ///< of each of states, in their order; made the first time asked for (StateRanges())
	mutable ThreeDCopyableState state_ranges_made;    ///< whether they were (not 0)
	const std::vector<StateRange> &StateRanges() const;
	bool paint_random = false;      ///< a car of a mod of BeamNG (beamng.h): its states the paints of the mod, one of them each car by its random bits
	uint8_t paint_years = 1;        ///< and of each paint so many states, one a year of its age, the paint fading (BEAMNG_FADE_YEARS + 1)
	std::vector<std::string> paint_names; ///< a car of BeamNG whose paint the player chooses in the configurator (BeamngVehicle::body_paints): their names, detail 0; empty by chance
	std::vector<std::string> tarp_names;  ///< and its tarp's (BeamngVehicle::tarp_paints), detail 1, its add-on 0; its states body by tarp by year
	bool loads_by_cargo = false;    ///< the piece of the shared loads on the bed of its states is its cargo's (GetThreeDLoadPieceOfCargo()), no GRF picking it: a flatbed of BeamNG
	uint8_t cover_part = 0;         ///< and the part over a load of a cargo of no piece, shown when it is loaded (the flatbed's tarp, BeamngMesh::PART_TARP); 0 none
	HouseID drive_house = UINT16_MAX; ///< a car of the game's own ("auto" with "jizda"): drives between the houses of this original house, from stop ("stani") to stop
	float drive_kmh = 60;           ///< "rychlost_kmh"
	int drive_stand = 400;          ///< "stoji_tiku": ticks it stands at a stop
	std::vector<ThreeDVehicleWheels> wheels; ///< "kola"
	std::vector<ThreeDVehicleCrew> crew;     ///< "posadka": never fading, lit as the vehicle
	std::vector<std::pair<std::string, std::vector<ThreeDVehicleCrew>>> crew_groups; ///< "posadky": named groups of the crew, each shown by the states naming it ("posadka")
	std::vector<ThreeDVehicleCompanion> companions; ///< the animals running behind it in its states ("doprovod")
	ThreeDParts seat_groups;  ///< by part, the groups of the crew one of which sits at the driver's seat ("misto_ridicky"): the record's driver not drawn where they are shown
	int crew_record_part = 0; ///< the part of the record's own crew ("posadka" of the record), shown but where the state stands empty; 0 none (always drawn)
	/**
	 * The details of the configurator the record itself offers ("konfigurator"; the player, 16. 11.: "put the horn in
	 * the configurator, none by default, then the colours silver, white, black, red, and the colour adds the horn"):
	 * each with its options, an option showing nodes of the add-ons ("doplnky") beside what the state shows. Kept on
	 * the vehicle with the set's own details, from the last of the sixteen down (ConfigSlot()).
	 */
	struct ConfigDetail {
		struct Option {
			std::string name;  ///< "jmeno"
			ThreeDParts parts; ///< "doplnky": the parts it shows
		};
		std::string name;            ///< "jmeno"
		std::vector<Option> options; ///< "volby", the first the one a new vehicle has
	};
	std::vector<ConfigDetail> config_details;
	/** Which of the vehicle's sixteen choices (Vehicle::config_options) the record's detail k is. */
	static constexpr size_t ConfigSlot(size_t k) { return 15 - k; }
	mutable std::map<std::array<int, 3>, int> config_steps; ///< the step of a state with an option of a detail chosen (ConfiguredStateOf()): by the state, the detail, the option
	mutable std::map<std::array<int, 3>, int> painted_steps; ///< the step of a state painted and rusted so (PaintedStateOf()): by the state, the colour, the rust in thousandths
	mutable std::map<int, int> loaded_steps; ///< the step of each state carrying its load (LoadedStateOf()), made the first time
	/**
	 * Its add-ons' nodes drawn by its load (the player, 16. 11.: "the trailer has its wheels lifted as if empty, put them
	 * down when it is loaded"): beside a node "<dil>" the nodes "<dil>_prazdny", drawn with it while the vehicle
	 * carries nothing, and "<dil>_plny", while it is loaded. Each: the part of <dil>, of the one, of the other (0 none).
	 */
	std::vector<std::array<uint8_t, 3>> load_parts;
	mutable std::map<int, int> empty_steps; ///< the step of each state standing empty (EmptyStateOf()), made the first time
	mutable std::map<std::pair<int, uint32_t>, int> worn_steps; ///< the step of each state worn (WornStateOf()), by the state and its wear
	mutable std::map<std::pair<int, uint32_t>, int> rust_steps; ///< the step of each state rusting in a vehicle's order of its pieces (RustStateOf()), by the state and the variant
	mutable std::map<std::pair<uint64_t, uint64_t>, std::shared_ptr<const ThreeDWear>> wear_spots; ///< where it wears (Wear()), by the parts its state shows, found the first time it is drawn worn so
	std::vector<ThreeDVehicleAddon> addons;  ///< "doplnky"
	std::vector<std::string> part_names;     ///< the parts the states show: each add-on's nodes ("<soubor>/<uzel>"), then the crew's groups ("posadky/<jmeno>"); part n is bit n of a state's parts
	std::vector<ThreeDVehicleDoor> doors;       ///< "dvere": the wings of its doors that open out (ThreeDVehicleDoor)
	std::vector<ThreeDModelWheel> model_wheels; ///< "kola_v_modelu"
	std::string glass_node;         ///< "sklo" "uzel": the windows, drawn see-through over what is behind them
	float glass_alpha = 0.15f;      ///< "sklo" "alfa": how much of the glass's colour a layer of it lays over
	std::string frame_prefix;       ///< a figure that moves ("animace"): its frames are the nodes whose names start so ("uzly"), followed by their number; empty for none
	int frames = 0;                 ///< "snimku": how many frames
	int frame_ticks = 1;            ///< "tiku": game ticks a frame is held
	float walk_step = 0;            ///< "chuze": "krok_m", metres a round of its frames walks; 0 when it does not walk
	bool Walks() const { return this->walk_step > 0 && this->frames > 1 && !this->frame_prefix.empty(); }
	bool loop = true;               ///< "smycka": the frames go round; false, they run once and stay on the last (a creature's attack, its death)
	bool thing = false;             ///< a thing among the figures ("druh": "predmet", the spit): as big as the building it is on, also in the view from the eyes
	bool frame_lights = false;      ///< a witch's ("druh": "carodejnice"): the glass of her lights under "noc_NN" and their places read from each frame (ThreeDVehicleShape::lanterns)
	int spin_ticks = 0;             ///< a thing that turns ("predmet" with "otaceni", the spit of the pub): game ticks a turn ("tiku_na_otacku"), 0 for none
	float spin_axis[3] = {1, 0, 0}; ///< "osa": the axis it turns about, in its frame
	float spin_centre[3] = {};      ///< "stred": a point of the axis, metres
	std::string skeleton_file;      ///< a creature's "kostra": its mesh with bones and animations; its frames are posed from them, a frame a tick
	std::string skeleton_anim;      ///< the animation of it this figure is
	std::string motion_file;        ///< a humanoid's motion (hra/3d/KOSTRA-POSTAV-PRO-HRU.md): the file its animation is of, put on the bones of skeleton_file by their names; empty, skeleton_file's own
	float motion_scale = 1.0f;      ///< and how far the hips move: its hips' height over the motions' ("vyska_kycli")
	std::string bone_kind;          ///< the kind of its bones ("kostra" a name, the four-legged "ctyrnozec"): a motion its own file lacks is the kind's (MakePosedShape())
	float hips = 1.0f;              ///< its hips' height ("vyska_kycli"), for the motions of its kind
	std::string held_file;          ///< a thing held by a bone in the motion ("predmet": the joint in the hand of one smoking), empty none
	std::string held_bone;          ///< the bone holding it ("kost")
	float held_at[3] = {};          ///< where, metres in the bone's frame, glTF's axes ("poloha")
	float held_turn[4] = {0, 0, 0, 1}; ///< turned so there, a quaternion x, y, z, w ("rotace")
	float held_scale = 1.0f;        ///< so many times its file's size ("meritko"; the player, 31. 12.: "zvětši toho džonta")
	const ThreeDVehicleObject *blend_from = nullptr; ///< a passage from another animation of the creature (GetThreeDFigure("<jmeno>/<a>@<snimek>><b>")): the figure it comes from ...
	const ThreeDVehicleObject *blend_to = nullptr;   ///< ... and the one it goes to
	int blend_from_frame = 0;       ///< the frame of the one it comes from
	int blend_ticks = 0;            ///< the passage's ticks: a frame of a passage is the frame of the one it goes to times them, plus its tick
	std::string tint_material;      ///< an effect's "barvy": the material the game colours ("material")
	std::vector<uint32_t> tint_palette; ///< and the colours it may be ("paleta", Colour::data)
	std::string only_node;          ///< a figure of one node of a file of several ("uzel", the colleague's girls of the lorries: a pose a node, the textures once): only that node of it is drawn
	std::vector<std::string> skip_nodes; ///< nodes of it left out (the rocket launcher shot, "<jmeno>/prazdny": its "raketa_v_hlavni"; a saucer's frames: its beam and its sheep)
	bool to_ground = false;         ///< "na_zem": its shape stands on its lowest corner (the jumping fox without the snow of her model, "bez_uzlu")
	bool to_middle = false;         ///< "na_stred": its shape's middle (along x and y) at its origin (a node of a scene where it lies: the forest's fireplace by a tent)
	bool one_sided = false;         ///< "jednostranne": its triangles seen only from their outer side, as glTF has them (a material not "doubleSided"), the side facing away left out where it is drawn (the concrete of a ship tunnel's mouth, whose back is under the hill)
	bool keep_whole = false;        ///< "bez_zjednoduseni": its shape as it is from any distance (ThreeDVehicleShape::keep_whole)
	bool frames_only = false;       ///< "jen_snimky": of its file only its frames' nodes, not the rest drawn in each (the torch's flame without its stick: the fireplaces' fire)
	std::vector<std::string> skip_materials; ///< "bez_materialu": the triangles of its file's materials so named left out (the short rod's own float and line)
	/**
	 * "prohnuti": a thing along its z (a fishing rod from its butt) laid along another line (the player, test3: "two rods,
	 * each straight and bent, so that the hand does not hold another rod when a fish bites"): its line as its file has it
	 * ("z", points x, z in metres; none: straight along z) and the line it is laid along ("do"; none: straight as long);
	 * each corner kept as far from it, aside and across, as it was from its own (BendThreeDThingPoint()).
	 */
	std::vector<std::array<float, 2>> bend_from, bend_to;
	float ends_beyond = 0;          ///< "jen_konce_m": only its triangles all so far or farther from its origin along its own x, metres; 0 all (the grill's trestles without its bricks, as ThreeDObjectFigure::beyond)
	float keep_above = NAN;         ///< only its triangles all so high over its origin or higher, metres (a water lily's leaves, "<jmeno>/hladina"); NAN all
	uint8_t half = 0;               ///< a plant's half of its square cut along a diagonal through its middle (THREE_D_PLANT_HALF, "<jmeno>#pul<n>"): 1 x + y below, 2 above, 3 x - y below, 4 above; 0 all
	bool night_glass = false;       ///< a light's thing ("kategorie": "svetlo", the lantern): its glass ("noc") part of it, lit by its own light
	uint32_t light_colour = 0;      ///< a light's thing: "svetlo" "barva", 0xRRGGBB; 0 the game's own for it
	float light_reach_m = 0;        ///< and "dosah_m", how far it lights; 0 the game's own
	bool light_flickers = false;    ///< and "blika": its light flickers with its flame (the torch's fire)
	/* An articulated vehicle of several objects, one an article (the colleague's hra/3d/PROSBA-NAKLADAKY-TATRA-3D.md,
	 * point 3): where an article is coupled to the one before it and the one after, the next one drawn with its front
	 * coupling on the back one of the one before, turned as its own article. */
	bool has_couple_front = false;  ///< "spojeni" "vpredu": the kingpin of a semi-trailer, the eye of a trailer's drawbar
	float couple_front[3] = {};     ///< there, metres in its frame
	bool has_couple_back = false;   ///< "spojeni" "vzadu": the fifth wheel of a tractor, the hook of a lorry
	float couple_back[3] = {};      ///< there, metres in its frame
	std::vector<int> grf_lengths;   ///< "delky_clanku_grf": its pieces' lengths in its set the object's length is for, eighths of a tile; empty: as the set says now
	float length_m = 0;             ///< "rozmer_m" "delka": its length, metres; 0 from its shape (Length())
	std::string detail_file;        ///< "maska_podrobnosti": the mask of details of its body's texture (ThreeDDetailMask), its path; empty none
	std::string body;               ///< a vehicle that is an animal of a set ("sada_objektu", "objekt": the colleague's horses of the Special): its figure, drawn in a gait ("<body>/stoji", "chuze", "klus", "cval") at its frame (ShapeFrame())
	bool body_on_bones = false;     ///< the figures of all its gaits (body) are on bones: the card poses it as them (OnBones(), GetBones())
	std::vector<ThreeDGraffitiPlace> graffiti_places; ///< "grafiti": the places of graffiti on its sides
	uint8_t graffiti_from = 3;      ///< "grafiti_od_let": the first sprayed at so many years of age ...
	uint8_t graffiti_every = 3;     ///< "grafiti_po_letech": ... and another every so many years, till all its places are

	const ThreeDVehicleObject *BodyAt(int &frame) const;
	void ForHeldTextures(const std::function<void(const ThreeDTextureLevels &, const char *)> &fn) const;

	const ThreeDVehicleShape *GetShape() const;
	const ThreeDVehicleShape *GetShape(int frame) const;
	const ThreeDVehicleShape *GetShape(int frame, const ThreeDParts &parts) const;
	const ThreeDVehicleShape *TryGetShape(int frame = 0) const;
	bool ShapeTried() const;
	const ThreeDVehicleShape *TryGetShape(int frame, const ThreeDParts &parts) const;
	int NearestReadFrame(int frame) const;
	bool OnBones() const;
	std::shared_ptr<const ThreeDBonesFrame> GetBones(int frame) const;
	std::shared_ptr<const ThreeDBonesFrame> TryGetBones(int frame) const;
	bool ShapeKnown() const;
	bool KnownExtent(float extent[6], uint32_t *version = nullptr) const;
	int FrameAt(uint64_t tick, uint32_t phase) const;
	const ThreeDObjectTexture *GetTexture(int level, int index = 0) const;
	const ThreeDObjectTexture *TryGetTexture(int level, int index = 0) const;
	const ThreeDVehicleShape *TextureShape(bool wait) const;
	bool TextureSize(int index, int &w, int &h) const;
	int CellsKeptLevel(int index, std::span<const float> points) const;
	const ThreeDObjectTexture *GetPaintMask(int level) const;
	const ThreeDObjectTexture *GetRustMask(int level) const;
	const ThreeDObjectTexture *GetSecondMask(int level) const;
	const ThreeDObjectTexture *GetAddonMask(size_t addon, int level) const;
	const ThreeDDetailMask *GetDetailMask(int addon) const;
	bool HasDetails() const;
	float Length() const;
	ThreeDParts PartsOf(int state) const;
	/** The frame its shape is drawn at: a body's (body) of the frames of its crew that walks (WalkCode()), else the frame given. */
	int ShapeFrame(int frame, uint64_t walk) const { return this->body.empty() ? frame : static_cast<int>(walk & BODY_FRAME_MASK); }
	/** The frame of the k-th of its crew that walks shown (WalkCode()): eight bits each, after a body's. */
	int CrewFrame(uint64_t walk, size_t k) const
	{
		const size_t bit = (this->body.empty() ? 0 : BODY_FRAME_BITS) + 8 * k;
		return bit + 8 <= 64 ? static_cast<int>((walk >> bit) & 0xFF) : 0;
	}
	static constexpr int BODY_FRAME_BITS = 8;      ///< a body's gait and frame in the frames of the crew (WalkCode()): its gait times BODY_GAIT_FRAMES and its frame
	static constexpr uint64_t BODY_FRAME_MASK = 0xFF;
	static constexpr int BODY_GAIT_FRAMES = 64;    ///< the frames of a gait at most (a pose's "snimku")
	const ThreeDVehicleState *State(int step) const;
	int TreeState(TreeUse use, uint32_t n) const;
	int PaletteState(uint32_t n) const;
	int ComposeState(const std::vector<int> &layers, uint16_t true_colours = 0, uint64_t load = 0) const;
	int StateNamed(std::string_view set) const;
	int EmptyStateOf(int step) const;
	int LoadedStateOf(int step) const;
	int ConfiguredStateOf(int step, const std::array<uint8_t, 16> &chosen) const;
	int PaintedStateOf(int step, uint32_t colour, float rust) const;
	int WornStateOf(int step, uint32_t wear) const;
	int RustStateOf(int step, uint32_t variant) const;
	const ThreeDWear *Wear(const ThreeDParts &parts) const;
	const std::vector<ThreeDWalkingCrew> &WalkingCrew() const;
	void AddCrewFigure(ThreeDVehicleShape &made, const ThreeDVehicleCrew &c, uint8_t part) const;
	void Forget() const;
	bool HoldsMade() const;
	void MarkDrawn() const;
	size_t TrimTextures(std::set<const void *> &seen) const;

	mutable uint32_t used = 0;      ///< when it was last drawn (ForgetUnusedThreeDObjects()), seconds of the clock of the objects

	mutable std::shared_ptr<const ThreeDVehicleShape> shape; ///< read the first time it is drawn
	mutable bool shape_tried = false;
	mutable ThreeDParts shape_parts; ///< the parts of its states the shape has (PartsOf()): only those of the states drawn, the others added as they are drawn
	mutable float extent[6] = {};   ///< its shape's extent of all its corners (ThreeDVehicleShape::all), kept when the shape is forgotten
	mutable bool extent_known = false;
	mutable uint32_t extent_version = 0; ///< each time the extent grew (a part added to the shape)
	mutable std::vector<std::shared_ptr<const ThreeDVehicleShape>> frame_shapes; ///< the frames of a figure that moves, read as drawn
	mutable std::vector<std::shared_ptr<const ThreeDBonesFrame>> frame_bones;   ///< the frames of a figure on bones as the card poses them, made as drawn (GetBones())
	mutable std::deque<ThreeDVehicleState> composed; ///< the states made of the states of layers (ComposeState()), steps after those of "stavy"
	mutable std::map<std::tuple<std::vector<int>, uint16_t, uint64_t>, int, std::less<>> composed_steps; ///< the step each was made for, by the steps of its layers, the vehicle's colours and its load (ThreeDLoadCode())
	mutable std::vector<ThreeDWalkingCrew> walking; ///< its crew that walks (WalkingCrew()), found the first time asked for
	mutable ThreeDCopyableState walking_found; ///< whether it was (not 0): set once it is there, read without the lock (WalkingCrew())

private:
	std::shared_ptr<const ThreeDVehicleShape> MakeShape(int frame, const ThreeDParts &parts = ThreeDParts::All()) const;
	std::shared_ptr<const ThreeDVehicleShape> MakePosedShape(int frame) const;
	std::shared_ptr<const ThreeDBonesFrame> MakeBones(int frame) const;
	mutable std::vector<ThreeDTextureLevels> levels; ///< the textures, each halved for each level of detail
	mutable ThreeDTextureLevels mask_levels;         ///< the paint mask likewise (its grey in the red)
	mutable bool mask_tried = false;
	mutable ThreeDTextureLevels rust_levels;         ///< the rust mask likewise
	mutable bool rust_tried = false;
	mutable ThreeDTextureLevels second_levels;       ///< a tree's second part's mask likewise (second_paint)
	mutable bool second_tried = false;
	mutable std::vector<ThreeDTextureLevels> addon_mask_levels; ///< each add-on's colour mask likewise
	mutable std::vector<bool> addon_mask_tried;
	mutable std::vector<std::shared_ptr<const ThreeDDetailMask>> detail_masks; ///< the masks of details: [0] the body's, [1 + n] the add-on n's (GetDetailMask())
	mutable std::vector<bool> detail_tried;
};

/**
 * A part of a vehicle's likeness made from its eight sprites as a solid for the view from the eyes (three_d_vehicle.cpp,
 * GetThreeDEyeLikeness()): the faces of the hull's voxels, those side by side in one plane joined into rectangles, each
 * coloured by the sprites that see it most squarely -- drawn by its triangles as a vehicle's object is.
 */
struct ThreeDLikenessSolid {
	ThreeDVehicleShape shape;     ///< metres about the piece it hangs from (x forward, y to its left, z up); no normals: the colours are lit as the sprites are
	ThreeDObjectTexture texture;  ///< the faces' colours, a texel to a face of a voxel, a texel's border round each rectangle
	ThreeDVehicleObject object;   ///< stands in for a vehicle's object where the eye draws one: no wheels, no states, no crew
};

const ThreeDVehicleObject *GetThreeDVehicleObject(EngineID engine, int *piece = nullptr);
bool ThreeDEngineStartsVertically(EngineID engine);
std::vector<struct VehicleConfigAspect> GetThreeDOwnConfigAspects(EngineID engine);
std::vector<struct VehicleConfigAspect> GetThreeDRecordConfigAspects(EngineID engine);
const ThreeDVehicleObject *ThreeDVehicleObjectOf(const Vehicle *v, int *piece = nullptr);
bool ThreeDTrainCleansTrack(const Vehicle *front);
const ThreeDVehicleObject *GetThreeDFigure(std::string_view name, std::string_view package = {});

/**
 * An ivy among the add-ons of the buildings (the colleague's hra/3d/VYPLNE-ZDI-POPINAVKY-PRO-HRU.md, "popinavka" of its
 * record): a figure painted a colour of its palette (ThreeDVehicleObject::PaletteState()), its foot in the plane of
 * the wall, its leaves towards +x, along the wall y.
 */
struct ThreeDIvy {
	std::string name;               ///< the figure (GetThreeDFigure())
	bool hangs = false;             ///< its top at the wall's top edge ("visi_od_hrany"); else anywhere on it, its foot down ("kdekoli")
	bool on_retaining_walls = false; ///< on the faces of the retaining walls ("zed_lic")
	bool on_houses = false;         ///< on the walls of the houses ("zed_domu")
};
std::span<const ThreeDIvy> GetThreeDIvies();
/** The graffiti of the walls ("druh": "zed_grafiti", our objekty/nase/grafiti.py): the names of their figures, boards with their pictures. */
std::span<const std::string> GetThreeDGraffiti();
/** The places where the concrete has spalled off ("druh": "zed_odprysk", our objekty/nase/beton_5m.py): boards laid on the concrete at random. */
std::span<const std::string> GetThreeDConcreteSpalls();
/** The pieces of rust of old vehicles ("druh": "vuz_rez", our objekty/nase/rez_kusy.py): boards laid on their sides and ends as they age. */
std::span<const std::string> GetThreeDRustPieces();
std::pair<float, float> GetThreeDBoardSize(std::string_view name);

/**
 * A piece of the shared loads (the colleague's objekty/naklady, hra/3d/NAKLADY-OHRADA-ZETOR-PRO-HRU.md): a pallet of
 * bricks, logs, a cow; stacked whole on a vehicle's bed, as many as it carries, coloured by the cargo.
 */
struct ThreeDLoadPiece {
	std::string name;                ///< "jmeno"
	std::string figure;              ///< the figure it is drawn as (GetThreeDFigure()): its own file, or an animal's pose
	int frame = 0;                   ///< that figure's frame (an animal standing, "uzel" "pase_00")
	std::string animal;              ///< "objekt" of "zvirata": its size is the animal's
	float size[3] = {};              ///< "rozmer_m": along, across, up, metres; an animal's with room about it
	int layers = 1;                  ///< "skladani" "max_vrstev"
	bool quarter_turn = false;       ///< "otaceni" with 90: it may lie across the bed
	std::vector<uint32_t> cargoes;   ///< the labels of its table ("naklady"), with a colour or without
	std::vector<std::pair<uint32_t, int>> colours; ///< the labels of its table ("naklady") with a colour, each with the state of its figure in that colour
	std::vector<std::pair<uint32_t, int>> own_colours; ///< the colours the vehicles' states give it ("naklad" "barva", Colour::data) and the yards of the industries ("barva_casti"), each with the state of its figure in that colour
	std::string paint_part;          ///< "barvy" "cast": the part its colours paint (the drums of a pallet, "barely")
	std::vector<ThreeDVehicleCrew> seats; ///< "posadka": the figures sitting on it (a bench of the girls), in its frame, filled in their order as the load is
	std::string package;             ///< the package it is of: its seats' figures are looked for there first, then in the game's (GetThreeDFigure())
};

/** Where a piece of a load lies on the bed: its foot, metres in the vehicle's frame, how it is turned, degrees, and its size. */
struct ThreeDLoadPlace {
	float at[3];
	float turn;
	float scale = 1.0f; ///< a figure on a seat of a piece: its "meritko"
};

const ThreeDLoadPiece *GetThreeDLoadPiece(std::string_view name);
std::optional<uint32_t> ParseIndexColour(std::string_view text);
const ThreeDLoadPiece *GetThreeDLoadPieceOfCargo(uint32_t label, const ThreeDLoadBed &bed);
int ThreeDLoadCapacity(const ThreeDLoadPiece &piece, const ThreeDLoadBed &bed);
void ThreeDLoadPlaces(const ThreeDLoadPiece &piece, const ThreeDLoadBed &bed, int count, std::vector<ThreeDLoadPlace> &out);
int ThreeDLoadColourState(const ThreeDLoadPiece &piece, uint32_t label, uint32_t colour = 0);
const ThreeDVehicleObject *GetThreeDVehicleObjectNamed(std::string_view name);
const std::vector<ThreeDVehicleObject> &GetThreeDVehicleObjects();
std::optional<std::array<float, 3>> GetThreeDThingPlace(std::string_view thing, std::string_view node);
std::optional<SoundID> GetThreeDThingSound(std::string_view thing, std::string_view sound);

/**
 * A creature of the indices ("druh": "tvor", the colleague's dragons, hra/3d/PROSBA-DRACI.md): its animations, each
 * read as a figure of its own named "<jmeno>/<animace>" (frames as nodes, "uzly", "snimku", "tiku", "smycka", "krok_m").
 */
struct ThreeDCreature {
	std::string name;                    ///< "jmeno"
	std::vector<std::string> animations; ///< the names of its animations ("klid", "chuze", "utok", "smrt", "let")
	float size[3] = {};                  ///< "rozmer_m": length, width and height, metres

	bool Has(std::string_view animation) const { return std::ranges::find(this->animations, animation) != this->animations.end(); }
	std::string Figure(std::string_view animation) const { return this->name + "/" + std::string(animation); }
};
const std::vector<ThreeDCreature> &GetThreeDCreatures();

/**
 * A witch of the indices ("druh": "carodejnice", the player, 18. 10.: "witches flying at night, as big as the girls at
 * a stop"; the colleague's hra/3d/PROSBA-CARODEJNICE.md): her animations as a creature's, "<jmeno>/<animace>" (she
 * flies "let"), how big she is drawn, and the light of her lantern and of her hand torch ("svetla"), what they are like
 * the index's: none where it gives none.
 */
struct ThreeDWitch {
	std::string name;                    ///< "jmeno"
	std::vector<std::string> animations; ///< the names of her animations ("let")
	float size[3] = {};                  ///< "rozmer_m": length, width and height, metres
	float scale = 2.0f;                  ///< "meritko": so many times her true size on the map (2 as the girls at a stop)
	uint32_t lantern_colour = 0;         ///< "svetla" "lucerna" "barva" (Colour::data); 0 no light of a lantern
	float lantern_reach_m = 0;           ///< its "dosah_m", true metres
	uint32_t torch_colour = 0;           ///< "svetla" "svitilna" "barva"; 0 no beam of a torch
	float torch_reach_m = 0;             ///< its "dosah_m", true metres
	float torch_angle = 0;               ///< its "uhel": the cone's whole angle, degrees

	bool Has(std::string_view animation) const { return std::ranges::find(this->animations, animation) != this->animations.end(); }
	std::string Figure(std::string_view animation) const { return this->name + "/" + std::string(animation); }
};
const std::vector<ThreeDWitch> &GetThreeDWitches();

/**
 * A flying saucer of the indices ("druh": "ufo", the colleague's hra/3d/PROSBA-UFO.md): the small and the big UFO of
 * the disasters, and flying over the towns at night, breaking nothing. Its figures: "<jmeno>/let" (its frames, without
 * its beam and its sheep), "<jmeno>/paprsek" (the beam alone, from the hole in its bottom down) and "<jmeno>/ovce".
 */
struct ThreeDUfo {
	std::string name;           ///< "jmeno"
	float size[3] = {};         ///< "rozmer_m": length, width and height, metres
	float small_scale = 1.0f;   ///< "katastrofa" "male_ufo" "meritko": the small UFO, so many times its true size
	float big_scale = 2.0f;     ///< "katastrofa" "velke_ufo" "meritko"
	bool disaster = false;      ///< "kdy" has "katastrofa": drawn for the disasters' UFOs
	bool night = false;         ///< "kdy" has "noc": flies over the towns at night
	float night_scale = 1.0f;   ///< "meritko": its size flying at night
	float night_lift_m = 13.0f; ///< "noc" "vyska_m": its middle over the ground at night, true metres
	float beam_len_m = 12.0f;   ///< "paprsek" "delka_m": the beam's length in the model
	float beam_from_z = -1.0f;  ///< "paprsek" "od_z": where the beam starts under its middle, metres
	bool has_beam = false;      ///< it has "paprsek"
	bool has_sheep = false;     ///< it has "ovce"
	uint32_t beam_colour = 0;   ///< "svetla" "paprsek" "barva" (Colour::data); 0 no light of it at night
	float beam_reach_m = 0;     ///< its "dosah_m"
	float beam_angle = 14.0f;   ///< its "uhel", degrees
	uint32_t rim_colour = 0;    ///< "svetla" "lem" "barva": the light all round it at night
	float rim_reach_m = 0;      ///< its "dosah_m"
	std::string crew;           ///< "posadka" "postava": who gets out where it lands at night

	std::string Figure(std::string_view part) const { return this->name + "/" + std::string(part); }
};
const std::vector<ThreeDUfo> &GetThreeDUfos();

/**
 * A dog, an animal, a ghost or a seller of dogs of the indices (the colleague's hra/3d/PSI-ZVIRATA-HOUBY-PRO-HRU.md;
 * "druh" "pes", "zvire", "strasidlo", or "postava" with "prodavac"): its poses figures of their own,
 * "<jmeno>/<poza>" ("pozy" with bones, or "animace" of frames), the figure "<jmeno>" as it stands; where it is found,
 * how it takes the walker, what it costs. What it does is the index's (the player: "the index decides, not the game").
 */
struct ThreeDAnimal {
	enum class Kind : uint8_t {
		Dog,    ///< "pes": a dog, a cat, a fox, a wolf
		Animal, ///< "zvire": about the towns, in the desert towns' streets and on their roofs
		Ghost,  ///< "strasidlo": out at night
		Seller, ///< a seller of dogs ("prodavac": "psi")
		Nurse,  ///< a nurse ("postava" with "role" "sestricka", the colleague's hra/3d/SESTRICKY-STRASIDLA-SAMANKA-PRO-HRU.md): those standing sell the walker's health insurance before a church, the one on the bones walks with the walker insured and heals it
	};
	enum class Temper : uint8_t {
		Peaceful, ///< "mirumilovne": never fights, runs from a blow
		Provoked, ///< "vyprovokovat": peaceful till struck, then fights
		Attacks,  ///< "utoci": goes for the walker
	};
	/* Where it is found ("kde"), bits. */
	static constexpr uint8_t STREET = 1; ///< "ulice": in the streets of the towns
	static constexpr uint8_t DOOR = 2;   ///< "dvere": before the doors of the houses
	static constexpr uint8_t ROUND = 4;  ///< "okoli": in the land about the towns
	static constexpr uint8_t ROOF = 8;   ///< "strecha": on the flat roofs ("strechy")
	static constexpr uint8_t RAIL = 16;  ///< "koleje": along the railway lines (where the game puts any ghost too)
	static constexpr uint8_t FOREST = 32; ///< "les": at the places of the forests with a clearing, with the kinds they name
	static constexpr uint8_t CHURCH = 64; ///< "kostel": before the doors of the churches (the nurses)
	/* The towns it is found at ("klima", one or a list): bits, 0 any. */
	static constexpr uint8_t TEMPERATE = 1; ///< "mirne"
	static constexpr uint8_t DESERT = 2;    ///< "poust": the desert towns
	static constexpr uint8_t ARCTIC = 4;    ///< "subarkticke"

	std::string name;            ///< "jmeno"
	std::string title_cs, title_en; ///< "nazev"
	Kind kind = Kind::Dog;
	Temper temper = Temper::Peaceful; ///< "povaha"
	uint8_t places = 0;          ///< "kde", bits
	uint8_t climate = 0;         ///< "klima", bits
	uint8_t theme = 0;           ///< "tema": only about the towns of the theme (TownTheme), 0 any
	bool night = false;          ///< "kdy": "noc": out only at night
	bool day = false;            ///< "kdy": "den": out only by day (the colleague's gnome, PAR14-PRO-HRU.md)
	float hover_m = 0;           ///< "vznaseni_m" (or "vyska_m"): its origin floats so high over the ground, true metres (the ghosts of the forest)

	/** Whether it is out at this time of day ("kdy"; none: always). */
	bool OutNow(bool is_night) const { return is_night ? !this->day : !this->night; }
	bool sold = false;           ///< "prodej": a seller sells it, it walks with the walker
	bool flies = false;          ///< "leta": flies beside the walker
	int price = 0;               ///< "cena", pounds
	float size[3] = {};          ///< "rozmer_m": length, width and height, metres
	float load_size[3] = {};     ///< "rozmer_nakladu": the room it takes standing on a lorry's bed with the gap about it, metres; 0 none
	float scale = 2.0f;          ///< "meritko": so many times its true size on the map (2 as the girls)
	std::vector<std::string> poses; ///< its poses ("klid", "chuze", "beh", "utok", "smrt", "lezi"...)

	bool Has(std::string_view pose) const { return std::ranges::find(this->poses, pose) != this->poses.end(); }
	/** Whether it is one of the people (a seller of dogs, a nurse): a head taller in the view from the eyes as the girls, not bigger on the map as the creatures. */
	bool People() const { return this->kind == Kind::Seller || this->kind == Kind::Nurse; }
	std::string Figure(std::string_view pose) const { return pose.empty() || !this->Has(pose) ? this->name : this->name + "/" + std::string(pose); }
	const std::string &Title() const;
};
const std::vector<ThreeDAnimal> &GetThreeDAnimals();
const ThreeDAnimal *GetThreeDAnimal(std::string_view name);

/** A mushroom to pick of the indices ("predmet" of "kategorie" "houba"): where, and its glowing one for the night ("kdy": "noc"). */
struct ThreeDMushroom {
	std::string name;            ///< "jmeno", a figure
	std::string night;           ///< the one glowing at night, "<jmeno>_svitici"; empty none
	std::string title_cs, title_en; ///< "nazev"
	uint8_t theme = 0;           ///< "tema": about the towns of the theme
	float height_m = 0.1f;       ///< "vyska_m"
};
const std::vector<ThreeDMushroom> &GetThreeDMushrooms();

/**
 * An animal of the water of the indices ("druh": "vodni_zvire", the colleague's objekty/voda; the player, 7. 11.: "only
 * those three on the rod, the big green one in a river, the other two in the sea"): a figure of its name, true metres,
 * facing +x, its origin in the middle of its body (one that swims), else under it on the bed. Its poses ("pozy": the
 * octopus's "stoji", the fish's "plave", the orca's "klid" and "vyskok") figures of their own, "<jmeno>/<poza>".
 */
struct ThreeDWaterAnimal {
	std::string name;     ///< "jmeno", a figure
	bool sea = false;     ///< "voda": "more" in the sea, else ("reka") in a river, a canal, a lake
	bool on_rod = false;  ///< "na_prut": caught on the rod
	bool glows = false;   ///< "v_noci_sviti": it glows at night
	float scale = 1.0f;   ///< "meritko": so many times its true size, in the water and on the hook
	float size[3] = {};   ///< "rozmer_m": length, width, height, metres
	std::vector<std::string> poses; ///< "pozy", their names
	bool swims = false;   ///< it swims: a pose "plave", or no poses and an origin in its middle (the shark, the fish on the rod)
	bool Has(std::string_view pose) const { return std::ranges::find(this->poses, pose) != this->poses.end(); }
};
const ThreeDWaterAnimal *GetThreeDWaterAnimal(std::string_view name);
const std::vector<ThreeDWaterAnimal> &GetThreeDWaterAnimals();

/**
 * A plant of the water of the indices ("druh": "vodni_rostlina", the colleague's objekty/voda): a figure of its name, its
 * foot at its origin on the bed, up +z. A water lily's leaves at the surface (leaf_m), on the map only they
 * ("<jmeno>/hladina"); a cattail ("u_brehu") in the water by the bank, its leaves over the surface.
 */
struct ThreeDWaterPlant {
	std::string name;       ///< "jmeno", a figure
	bool sea = false;       ///< "voda": "more" on the sea's bed, else on a river's or a lake's
	bool glows = false;     ///< "v_noci_sviti"
	bool by_bank = false;   ///< "u_brehu": in the water by the bank
	float leaf_m = 0;       ///< "vyska_listu_m": its highest leaf so high over its foot, at the surface; 0 all of it under the water
	float scale = 1.0f;     ///< "meritko"
	float size[3] = {};     ///< "rozmer_m": length, width, height, metres
};
const std::vector<ThreeDWaterPlant> &GetThreeDWaterPlants();
const ThreeDVehicleObject *GetThreeDEffect(std::string_view name);
const std::vector<ThreeDVehicleObject> &GetThreeDDrivingCars();
void ResetThreeDVehicleObjects();
const ThreeDVehicleSize *GetThreeDVehicleSize(uint32_t grfid);
bool ThreeDObjectsOriginalSize();
std::string DescribeThreeDVehicleObjects();

/**
 * The groups of the 3D, each shown in 3D or as the game's from above and from the eyes apart (the player, 8. 11.:
 * "groups, houses, bridges, rails, catenary, and each of them off from above and off from the first person view").
 */
enum class ThreeDGroup : uint8_t {
	Houses,   ///< the houses of the towns as 3D objects (gui.three_d_houses_map, _eye)
	Bridges,  ///< the bridges and aqueducts of 3D pieces (gui.three_d_bridges_map, _eye)
	Rails,    ///< the rails of 3D sleepers, rails and ballast (gui.three_d_rails_map, _eye)
	Catenary, ///< the catenary of 3D masts and wires (gui.three_d_catenary_map, _eye)
};
bool ThreeDGroupShown(ThreeDGroup group);
/** What is asked for while one stands is for the view from the eyes (the walker's own steps there, not drawing): ThreeDGroupShown() by its settings. */
class ThreeDEyeScope {
public:
	ThreeDEyeScope();
	~ThreeDEyeScope();
	ThreeDEyeScope(const ThreeDEyeScope &) = delete;
	ThreeDEyeScope &operator=(const ThreeDEyeScope &) = delete;
};

const ThreeDObject *GetThreeDHouseObject(HouseID north_house, uint colour_slot, uint8_t theme = 0);
std::span<const ThreeDObjectFigure> GetThreeDHouseEvent(const ThreeDObject *obj, TileIndex origin);
extern bool _three_d_event_forced;
const ThreeDObject *GetThreeDIndustryObject(IndustryType type, bool variant);
std::string ThreeDPackagePlaces();
struct Industry;
const ThreeDObject *GetThreeDIndustryObjectOf(const Industry *ind);
TileIndex GetThreeDIndustryObjectOrigin(const Industry *ind);
std::span<const ThreeDObjectFigure> GetThreeDIndustryGirls(const Industry *ind, const ThreeDObject *obj);
const ThreeDObject *GetThreeDFieldPart(std::string_view part);
ThreeDTextureLevels GetThreeDSurface(std::string_view surface, int &tiles);
const ThreeDObject *GetThreeDStreetLamp(TileIndex tile, int dx, int dy);
const ThreeDObject *GetThreeDEdgeLamp(TileIndex tile, int &dx, int &dy);
const ThreeDObject *GetThreeDBusStop(TileIndex tile, SpriteID image);
const ThreeDObject *GetThreeDObjectByName(std::string_view name);
const ThreeDObject *GetThreeDSpaceCell();
const ThreeDObject *GetThreeDObjectNumbered(size_t index);
size_t GetThreeDObjectCount();
const ThreeDObject *GetThreeDInterior(const ThreeDObject *house);
const ThreeDObject *GetThreeDCell(const ThreeDObject *building);
const ThreeDObject *GetThreeDIndustryCell(uint32_t cell);
const ThreeDObject *GetThreeDIndustryTileDoors(TileIndex tile);
/** A walker's cell (NetworkWalkerState::cell) of a family house (ThreeDObject::house_cell): this bit and the house's north tile; without it an industry's. */
static constexpr uint32_t WALKER_HOUSE_CELL = 0x80000000;
/** Of a house's walker's cell: its north tile (a map of 4096 x 4096 at most: 24 bits), and above it which of the house's
 * cells (ThreeDObjectDoor::cell_slot, 0 its own). */
static constexpr uint32_t WALKER_HOUSE_CELL_TILE = 0x00FFFFFF;
static constexpr uint32_t WALKER_HOUSE_CELL_SLOT_SHIFT = 24;
static constexpr uint32_t WALKER_HOUSE_CELL_SLOT_MASK = 0x7F;
/** Whether a walker's cell is an industry's (the pub's: its ring, the duels' rules there), not a house's nor the world. */
/** The walker in space (planets.h): an astronaut out of the Buran, in the cell of space (GetThreeDSpaceCell()), no industry's. */
static constexpr uint32_t WALKER_SPACE_CELL = 0x7FFFFFF0;
inline bool IsWalkerIndustryCell(uint32_t cell) { return cell != UINT32_MAX && cell != WALKER_SPACE_CELL && (cell & WALKER_HOUSE_CELL) == 0; }
bool IsWalkerPubRulesCell(uint32_t cell);
const ThreeDObject *GetThreeDCellBuilding(uint32_t cell, TileIndex &origin);
const ThreeDObject *GetThreeDObjectToStandOnAt(TileIndex tile, TileIndex &origin);
const ThreeDObject *GetThreeDObjectWithRoomsAt(TileIndex tile, TileIndex &origin);
const ThreeDObject *GetThreeDOutsideOfInterior(const ThreeDObject *obj);
bool ThreeDInsideInterior(const ThreeDObject *house, double x, double y);
const ThreeDObject *GetThreeDDoorWing(const ThreeDObject *house, TileIndex origin, size_t door);
std::optional<size_t> ThreeDDoorNear(const ThreeDObject *house, TileIndex origin, double x, double y, double reach);
void ToggleThreeDDoor(const ThreeDObject *house, TileIndex origin, size_t door, double x, double y);
bool ThreeDDoorOpen(TileIndex origin, size_t door);
bool ThreeDDoorIsWindow(const ThreeDObject *house, size_t door);
/**
 * The pasture of the farms (the colleague's pv_pole_pastvina, hra/3d/PASTVINY-OKNA-ROZHLEDNA-PRO-HRU.md; the game's
 * pastures, IsPasture()): what stands on a tile of it, each an object placed in the tile's frame from its north corner.
 */
struct ThreeDPasture {
	const ThreeDObject *ground = nullptr;              ///< "podklad": the grass grazed
	std::array<const ThreeDObject *, 4> fence{};       ///< "plot" "hrana": the fence along a side of the tile, by DiagDirection
	std::array<const ThreeDObject *, 4> gate{};        ///< "plot" "otvor": so, with the gap of the way in
	std::vector<const ThreeDObject *> extras;          ///< "doplnky_pole": the shelter, the trough; each on a tile of its own
	std::vector<ThreeDObjectFigure> places;            ///< "zvirata": where the animals of a tile stand (the figure the caller's)
	std::array<std::string, 3> kinds;                  ///< "druhy_zvirat": the animals by PastureKind (cows, sheep, pigs)
	std::array<int, 3> count{};                        ///< "zvirat_na_policko": so many of each on a tile
	std::array<float, 3> kind_scale{1.0f, 1.0f, 1.0f}; ///< "meritko_druhu": each kind's size over "meritko_zvirat" (the cows as tall as the people, 28. 12.)
};
const ThreeDPasture *GetThreeDPasture();
/**
 * A plant's half (ThreeDVehicleObject::half): "<jmeno>#pul<n>", made with each plant as it is read. A field on a folded
 * slope lays its squares on the fold so, each half on its own plane of the ground (GetThreeDSlopedPlants()).
 */
static constexpr std::string_view THREE_D_PLANT_HALF = "#pul";
const ThreeDObject *GetThreeDSlopedPlants(const ThreeDObject *plants, Slope slope);

/** The bales on a farm's field after the harvest (GetThreeDFieldBales()): the colleague's shared pieces of the loads, in the straw's colour. */
static constexpr std::string_view FIELD_BALE_ROUND = "balik";
static constexpr std::string_view FIELD_BALE_SQUARE = "balik_hranaty";
static constexpr std::string_view FIELD_BALE_STRAW = "E2C46A";
std::span<const ThreeDObjectFigure> GetThreeDFieldBales(TileIndex tile, Slope slope);

/**
 * The stones of a tile of the rocky land (the colleague's objekty/kameni, hra/3d/KAMENI-PRO-HRU.md): one of the layouts
 * of "skalnata_zem" by the tile, its slope's object of them alone (each stone in addon_places, its height in metres over
 * the tile's lowest corner). The 3D views draw the land under them without the rocks painted in (DrawTile_Clear()).
 * @return nullptr: not rocky land, or the sets have not the stones (the sprite with them painted in stays)
 */
const ThreeDObject *GetThreeDRocks(TileIndex tile);
/**
 * The object of a station's tile of the game's own look (the colleague's objekty/stanice): a railway station's
 * platforms, a waypoint, a lorries' stop or bay, turned the way the tile is; its origin the tile's north corner, on the
 * top of its foundation. The 3D views draw it instead of the tile's buildings (ThreeDStationStandsOn()).
 * @return nullptr: another tile, one of a set (NewGRF), or the sets have not the piece
 */
const ThreeDObject *GetThreeDStation(TileIndex tile);
/**
 * The object of a depot of the game's own look (the colleague's objekty/depa): a railway's depot (the engine shed), a
 * road's (the garage), a ship's over its two tiles, turned the way it opens; its gates open. The 3D views draw it
 * instead of the depot's sprites (ThreeDDepotStandsOn()).
 * @param[out] origin its north tile (a ship depot's north part)
 * @return nullptr: another tile, one of a set's look (a rail or road type's own depot), or the sets have not the depot
 */
const ThreeDObject *GetThreeDDepot(TileIndex tile, TileIndex &origin);
/**
 * The object of a lighthouse of the game's own (the colleague's objekty/majaky, ReadLighthouse()) on a tile: one of
 * them by the tile, its reflector a figure that turns.
 * @return nullptr: another tile, or the sets have no lighthouse
 */
const ThreeDObject *GetThreeDLighthouse(TileIndex tile);
/** The transmitter of the original game on a tile ("druh": "vysilac"), nullptr on any other tile or without one. */
const ThreeDObject *GetThreeDTransmitter(TileIndex tile);
const ThreeDObject *GetThreeDCompanyHQ(TileIndex tile);
const ThreeDObject *GetThreeDGrfObject(TileIndex tile);
bool ThreeDGrfObjectTurns(TileIndex tile);
struct ObjectSpec;
bool ThreeDGrfObjectSpecTurns(const ObjectSpec *spec);
int ObjectGuiViews(const ObjectSpec *spec);
bool ThreeDTrackWide();
double ThreeDTrackWidth();
struct ThreeDWitchLight;
void AddThreeDLighthouseLights(bool eye, std::vector<ThreeDWitchLight> &out);
void GetThreeDCellLights(const ThreeDObject &cell, std::vector<ThreeDWitchLight> &out, int mode = -1);
/**
 * The wing of a door of a depot as it stands now (GetThreeDDepot()): a gate open out while a vehicle is on the depot's
 * tile and not hidden in it (coming in, going out), else shut; a door for people always shut (the player, 10. 11.:
 * it only marks the way in).
 */
const ThreeDObject *GetThreeDDepotDoorWing(const ThreeDObject *depot, TileIndex origin, size_t door);
/** A door people walk in and out of at a depot or a lighthouse (ThreeDPeopleDoorsAt()): where it is and the way out of it, world units. */
struct ThreeDPeopleDoor {
	double x, y;         ///< the middle of its opening
	double out_x, out_y; ///< the way out of it, a unit long
};
std::vector<ThreeDPeopleDoor> ThreeDPeopleDoorsAt(TileIndex tile);
/** Each tick: the depots whose gates have opened or shut since they were drawn (GetThreeDDepotDoorWing()) drawn again. */
void ThreeDDepotGatesTick();
/**
 * The cargo waiting at a station shown on a loading bay of its (GetThreeDStation(), the colleague's
 * "cekajici_naklad"): the shared pieces of the loads by their tables, a heap in the cargo's colour of a bulk cargo
 * without one; a piece for each STATION_CARGO_PIECE_UNITS units, the station's cargo shared by its bays. Each a figure
 * "naklad:<piece>|#<label>" (GetThreeDStandingVehicle()) in the bay's frame, turned as it stands.
 */
std::vector<ThreeDObjectFigure> GetThreeDStationCargo(TileIndex tile);
/**
 * The top of what stands on a tile's land at a point, world units from its north corner: the stones of the rocky land
 * (GetThreeDRocks()), a station's platforms, its waypoint's signal box, its lorries' bays (GetThreeDStation()).
 * @return units of height; none there, or not read yet
 */
std::optional<double> ThreeDLandThingTopAt(TileIndex tile, double x, double y);

/**
 * A tile of an industry of the original game drawn from the parts the industries share (the colleague's
 * hra/3d/PROSBA-PRUMYSL-VANILLA-3D.md, set prumysl_vanilla): the ground of the tile, the parts standing on it (of the
 * whole building when the tile is the anchor of a block of tiles), and the plants (the forest, the plantations).
 */
struct ThreeDIndustryTileParts {
	const ThreeDObject *ground = nullptr;          ///< "podklad": the yard, the soil
	std::vector<const ThreeDObject *> parts;       ///< "dily", each placed where it stands
	const ThreeDObject *plants = nullptr;          ///< "rostliny": an object of the plants alone
	bool member = false;                           ///< a tile of a block its anchor draws ("soucast_bloku"): its ground only
	int anchor_dx = 0, anchor_dy = 0;              ///< "posun": this tile's place from the anchor's, tiles
	bool at_once = false;                          ///< trees and plants alone, no building: they stand from the first, the industry being built or not (the forest)
	std::vector<ThreeDObjectFigure> vehicles;      ///< "vozidla": vehicles of the sets standing on it, as figures "vozidlo:..." (GetThreeDStandingVehicle()), none without their package; and the pieces of the shared loads of its "dily" ("naklad:...")
	std::vector<ThreeDObjectFigure> vehicles_again; ///< the same but those shown once an industry ("jednou_na_prumysl"), for its other tiles of the gfx (GetThreeDIndustryTileVehicles())
};
std::span<const ThreeDObjectFigure> GetThreeDIndustryTileVehicles(const ThreeDIndustryTileParts &parts, TileIndex anchor);

/**
 * Havel walking about a brewery (the player, 29. 12.: "he worked in the brewery with his hands and drove there in the
 * Mercedes; so he will walk about the brewery, disappear in the doors and now and then go to the car, stand at the
 * passenger's door half a minute smoking, and then go back to work"), the record "havel" of the brewery's north tile
 * (grrrrf prumysl/pivovar.py): his ways, metres from the north corner of the brewery, each from a door (where he goes
 * in) out to the lane that joins them, the car's from his place by it.
 */
struct ThreeDBreweryWalker {
	using Way = std::vector<std::array<float, 2>>;
	std::string figure;               ///< "postava": his figure of the humanoids, "<figure>/chuze" walking, "<figure>/kouri" smoking
	std::vector<Way> doors;           ///< "cesty" of the doors
	std::vector<Way> spots;           ///< "mista": the places of the yard he walks by (from each to the lane), the doors' fronts too
	size_t yard_spots = 0;            ///< of spots the first so many the yard's own ("mista"), out in the open: he smokes there, not at a door
	int spot_smoke_min_s = 0, spot_smoke_max_s = 0; ///< "mista_kouri_s": after the car he smokes at a place of the yard so long, 0 not
	int inside_min_s = 6;             ///< "uvnitr_s": in a building at the end of a round at least so long (and the rest of the round)
	Way car;                          ///< "cesty" "auto": from his place by the car
	std::string car_record;           ///< "auto" "zaznam": the car standing there (none without its package: no smoking there)
	float car_facing = 0;             ///< "auto" "otoceni": how he stands there, degrees
	float speed = 1.3f;               ///< "rychlost_m_s"
	float to_car = 0.25f;             ///< "k_autu": of his rounds those to the car
	int smoke_min_s = 25, smoke_max_s = 35; ///< "auto" "doba_s"
};
const ThreeDBreweryWalker *GetThreeDBreweryWalker();

/** A piece of a 3D bridge (the colleague's set "mosty", hra/3d/MOSTY-3D-PRO-HRU.md): a named node of its model. */
enum class ThreeDBridgePiece : uint8_t {
	Middle,     ///< "stred": a tile of the bridge
	MiddleA,    ///< "stred_a": an inner tile, in turn with MiddleB (the suspension bridge's pylon)
	MiddleB,    ///< "stred_b": the other inner tile (its cables)
	End,        ///< "konec": the first tile past a head
	Head,       ///< "hlava": the ramp of a head on the level, 5 m up along the tile
	Pillar,     ///< "pilir": 5 m of a pillar, a level of the land
	PillarFoot, ///< "pilir_pata": the lowest piece of a pillar, on the ground
	HeadSlope,  ///< "hlava_svah": an aqueduct's head on its slope, at the bridge's height, its abutment down the slope
	Count,
};
/** The "type" of the aqueducts' 3D pieces (a record with "akvadukt": true; the colleague's hra/3d/PROSBA-AKVADUKTY.md): past the game's bridge types. */
static constexpr uint THREE_D_AQUEDUCT = 13; // MAX_BRIDGES of bridge.h (a static_assert in three_d_objects.cpp)
const ThreeDObject *GetThreeDBridgePiece(uint type, ThreeDBridgePiece piece, int quarter_turns, bool map = false, int wall = -1);
const ThreeDObject *GetThreeDTrackArc(TileIndex tile, Track track, bool concrete, uint overgrown = 0);
/** A wire of our catenary (GetThreeDWires()): its ends, world units from its tile's north corner and units of height over the height the wires stand at. */
struct ThreeDWire {
	float x0, y0, z0, x1, y1, z1;
	uint8_t kind; ///< 0 the contact wire, 1 the carrier wire, 2 a cable of the power line
};
const ThreeDObject *GetThreeDWires(TileIndex tile, std::span<const ThreeDWire> wires, double thick);
const ThreeDIndustryTileParts *GetThreeDOriginalIndustryTile(IndustryGfx gfx);
bool ThreeDOriginalIndustryTileStands(TileIndex tile, const ThreeDIndustryTileParts &parts);
const ThreeDIndustryTileParts *GetThreeDOriginalIndustryTileAt(TileIndex tile);
TileIndex GetThreeDOriginalIndustryAnchor(TileIndex tile, const ThreeDIndustryTileParts *&parts);
struct Vehicle;
bool ThreeDIndustrySmokeAt(const Vehicle *v, int &x, int &y, int &z);
bool ThreeDForestTile(TileIndex tile);

/** A place of the forest with a clearing where the game or the ghosts come ("zvirata", "noc_postavy"), with their kinds. */
struct ThreeDForestPlace {
	ThreeDObjectFigure at;           ///< where (figure empty), facing
	std::vector<std::string> kinds;  ///< "druhy" / "postavy": of the animals and ghosts of the indices, by name
};

/**
 * A part of the forest with a clearing (the colleague's "druh": "les", hra/3d/LES-PRO-HRU.md) as it lies on a tile,
 * turned by so many quarter turns about the tile's middle: its ground (the forest floor, the ferns, the path, the
 * forester's log cabin), its trees and bushes, and where its girls, mushrooms, game and ghosts are -- metres from the
 * north corner of the tile.
 */
struct ThreeDForestPart {
	const ThreeDObject *ground = nullptr;     ///< the part's model with its trees and bushes ("doplnky") laid in; its night the cabin's windows, lantern, embers
	bool whole_ground = false;                ///< its model is the tile's ground (the palm plantation's soil, path, clearing): the game's ground laid lower under it
	std::vector<ThreeDObjectFigure> girls;    ///< "holky": after a delivery of studentky
	std::vector<ThreeDObjectFigure> mushrooms; ///< "houby": where they grow, all the time (the kind drawn by the place)
	std::vector<ThreeDForestPlace> animals;   ///< "zvirata"
	std::vector<ThreeDForestPlace> ghosts;    ///< "noc_postavy", at night
	std::vector<ThreeDObjectFigure> vehicles; ///< "vozidla": vehicles of the sets standing on it, as figures "vozidlo:..." (GetThreeDStandingVehicle(): the horse by the cabin); none without their package
	std::vector<ThreeDObjectFigure> fire_flames; ///< its fire burning (THREE_D_FIRE_FLAMES), none without a fire
	std::vector<ThreeDObjectFigure> standing; ///< its vehicles and its fire, the figures drawn always
	std::vector<ThreeDObjectFigure> with_girls; ///< its girls, its vehicles and its fire, the figures drawn after a delivery of studentky
	/* The spit over its fire (the forester's cabin's fireplace, where its embers glow, "svetlo_00" of its night). */
	const ThreeDObject *grill = nullptr;      ///< the trestles of the pitch's grill (an add-on, without its bricks) over the fire; nullptr no fire
	std::array<ThreeDObjectFigure, THREE_D_GRILL_ANIMALS> spit; ///< the spit on it, each with an animal of its own (ThreeDObjectFigure::frame)
	float fire[2] = {};                       ///< where the fire is, metres
};
const ThreeDForestPart *ThreeDGameForestPartAt(TileIndex tile);
int ThreeDForestGrill(TileIndex tile);
void SetThreeDForestGrill(TileIndex tile, int animal);
TileIndex ThreeDForestFireNear(double x, double y, double reach);
const ThreeDIndustryTileParts *GetThreeDIndustryYard(const Industry *ind, TileIndex tile);
std::optional<bool> ThreeDOriginalIndustryBlocks(TileIndex tile, double x, double y);

struct ThreeDPlantationTile;
/**
 * A tile of a field laid from the parts of the fields (GetThreeDFieldPart(), the colleague's
 * hra/3d/PROSBA-PRUMYSL-3D.md): the soil with the plants of the stage on it and the girl at work, and from the tile
 * before the field road the road tile behind it with the road, the shed and the haystack and the girls by its edges.
 */
struct ThreeDFieldTile {
	const ThreeDObject *soil = nullptr;     ///< the soil ("zem")
	const ThreeDObject *plants = nullptr;   ///< the plants of the stage, nullptr bare
	std::span<const ThreeDObjectFigure> worker; ///< the girl at work on it, of the soil's "prace"
	const ThreeDObject *road = nullptr;     ///< on the road tile behind: the field road ("cesta"), nullptr no road tile behind
	const ThreeDObject *shed = nullptr;     ///< the shed ("bouda")
	const ThreeDObject *hay = nullptr;      ///< the haystack ("seno")
	std::span<const ThreeDObjectFigure> girls[2]; ///< the girls by the road's north-west edge and its south-east one
};
bool GetThreeDFieldTile(const ThreeDPlantationTile &tile, ThreeDFieldTile &out);

/** A 3D object laid in a picture (RenderThreeDObjectsPicture()): where, world units from the picture's origin, and what stands on it besides. */
struct ThreeDObjectPlacement {
	const ThreeDObject *obj = nullptr;      ///< nullptr: only the figures
	const ThreeDObject *ground = nullptr;   ///< drawn first under it, whole
	std::span<const ThreeDObjectFigure> more; ///< figures besides its own
	double x = 0, y = 0, z = 0;             ///< its north corner
	uint32_t paint = 0;                     ///< its colours by number (ThreeDObject::PaintAt())
};
struct ThreeDModelPicture;
bool RenderThreeDObjectsPicture(std::span<const ThreeDObjectPlacement> parts, float yaw, ZoomLevel zoom, ThreeDModelPicture &out);
const ThreeDObject *GetThreeDHouseObjectAny(HouseID north_house, uint colour_slot, uint8_t theme = 0);
const ThreeDObject *GetThreeDHouseObjectAt(HouseID north_house, TileIndex origin);
void NoteThreeDHouseBoxed(HouseID house);
/** A texture of an object wanted for drawing: the object, the level of detail and the paint (PrepareThreeDObjectTextures()). */
struct ThreeDTextureWanted {
	const ThreeDObject *obj;
	int level;
	uint32_t paint;
};
void PrepareThreeDObjectTextures(std::span<const ThreeDTextureWanted> wanted);
void StartReadingThreeDObjects();
void WaitForReadingThreeDObjects();
bool ThreeDObjectsIndexRead();
bool ThreeDObjectReadOrAsked(const ThreeDObject *o);
bool ThreeDObjectsOweQuiet();
bool ThreeDObjectReadyToDraw(const ThreeDObject *o, int level, uint32_t paint, bool *exact = nullptr, bool card_paint = false);
uint64_t ThreeDObjectsReadied();
uint64_t ThreeDTexturesStoodIn();
void PrepareThreeDObjectShapes(std::span<const std::pair<const ThreeDObject *, int>> wanted);

/*
 * Loading in the background (the player, 17. 10., 4): what the view from the eyes has not got yet -- a shape, a
 * texture, a simpler shape, a painted texture -- it asks for (the Try... getters above: nullptr, or what stands in
 * meanwhile) and draws without it this frame; the thread making the pictures of the vehicles
 * (three_d_vehicle_object.cpp) makes it, and the next frame has it.
 */
void ThreeDLoadInBackground(std::function<void()> job);
extern bool _three_d_load_at_once; ///< the rig: a job is run the moment it is asked for, so a picture is of the moment
uint64_t ThreeDLazyMadeCount(); ///< bumped whenever a thing asked of the thread in the background is made (CardVehicle())

/**
 * While one stands, the getters of the vehicle objects on this thread make nothing that is not made yet (a shape read,
 * a texture or a mask decoded, a simpler shape): they ask the thread in the background for it, give what there is
 * (nothing, or a shape without the parts asked for), and it is noted (Missed()) -- a vehicle of the map is drawn by
 * the card only from what is made, not waited for on the main thread (ThreeDGpuStandingVehicle).
 */
class ThreeDLazyNoWait {
public:
	ThreeDLazyNoWait();
	~ThreeDLazyNoWait();
	bool Missed() const;
};
std::string ThreeDLazyMissedWhat();
std::span<const std::string> GetThreeDThemeTrees(uint8_t theme, bool night = false);
std::span<const std::string> GetThreeDThemeGuestTrees(uint8_t theme, bool plants);
std::span<const std::string> GetThreeDThemeUndergrowth(uint8_t theme);
/** A tree drawn for a kind of tree of the map ("stromy_mapy"): its figure, and how many times bigger than it is ("meritko"). */
struct ThreeDMapTree {
	std::string name;
	float scale = 1.0f;
};
std::span<const ThreeDMapTree> GetThreeDMapTrees(uint8_t kind, bool undergrowth = false);
std::span<const ThreeDMapTree> GetThreeDHousePlants(bool desert = false);
std::optional<std::string> GetThreeDHouseTitle(TileIndex tile);
std::string DescribeThreeDObjects();

/** The fingerprint of the 3D data the game reads now, the same on computers that read it alike (three_d_objects.cpp). */
std::string ThreeDDataFingerprint();

#endif /* THREE_D_OBJECTS_H */
