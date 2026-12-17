/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file spritecache.cpp Caching of sprites. */

#include "stdafx.h"
#include "spriteloader/grf.hpp"
#include "spriteloader/makeindexed.h"
#include "error_func.h"
#include "strings_func.h"
#include "zoom_func.h"
#include "settings_type.h"
#include "blitter/factory.hpp"
#include "core/math_func.hpp"
#include "core/backup_type.hpp"
#include "video/video_driver.hpp"
#include "spritecache.h"
#include "spritecache_internal.h"
#include "palette_func.h"
#include "true_colour.h"
#include "cargo_cutout.h"
#include "layer_shift.h"
#include "three_d_vehicle_object.h"
#include "three_d.h"

#include "table/sprites.h"
#include "table/palette_convert.h"

#include <array>
#include <chrono>
#include <cmath>

#include "three_d_shape.h"

#include <deque>
#include <chrono>

#include "safeguards.h"



static std::vector<SpriteCache> _spritecache;
static size_t _spritecache_bytes_used = 0;

/**
 * How much memory the sprite cache holds now, for the rig (testzoom8).
 * @return the bytes in use
 */
size_t GetSpriteCacheBytesUsed()
{
	return _spritecache_bytes_used;
}

/**
 * How much of the sprite cache the sprites made of the 3D vehicles take now (SetThreeDVehicleObjectSprite()), for the rig.
 * @param[out] count how many of them are loaded
 * @return their bytes
 */
size_t GetThreeDObjectSpriteBytes(size_t &count)
{
	size_t bytes = 0;
	count = 0;
	for (const SpriteCache &sc : _spritecache) {
		if (sc.object_sprite == 0 || sc.ptr == nullptr) continue;
		bytes += sc.length;
		count++;
	}
	return bytes;
}
static uint32_t _sprite_lru_counter;
static std::vector<std::unique_ptr<SpriteFile>> _sprite_files;

/**
 * What the full sprite memory cost since the diary last asked (TakeSpriteCacheChurn()): the sprites thrown out of it to
 * make room, and those of them loaded again -- the player, 5. 11.: "how many MB am I to set the sprite cache to? I put
 * it back to 512 MB and you say it is full"; full it always is after a while, too small only when it throws out what
 * is drawn again soon.
 */
static struct {
	uint64_t dropped = 0;       ///< sprites thrown out
	uint64_t dropped_bytes = 0; ///< their bytes
	uint64_t reloaded = 0;      ///< of the thrown out, loaded again
	double reload_ms = 0;       ///< and how long that took
	std::array<std::tuple<double, SpriteID, uint32_t>, 3> slowest{}; ///< the slowest of those reloads: ms, the sprite, its bytes
} _sprite_churn;

/**
 * The levels of a sprite read from a file as far as it is drawn (the player's test16, 14. 12.: a set with nothing finer
 * than 1x, the vagons of CZTR, doubled up to 8x at every read -- 64 times the pixels of 1x, half a megabyte a sprite --
 * while the map was looked at at 1x and 2x; the sprite memory full at 2 GB and the map standing seconds as new vagons
 * came into view). The zoom asked for by the drawing of it (GetSpriteAtZoom()), else the one the map was last drawn
 * at; the levels finer than it are made only when the set has them, or when the sprite is drawn finer, read once
 * again then. Zooming out lets nothing go.
 */
static ZoomLevel _sprite_view_zoom = ZoomLevel::Normal;
static thread_local ZoomLevel _sprite_load_zoom = ZoomLevel::End; ///< the zoom the sprite being read is for (GetSpriteAtZoom()); End: _sprite_view_zoom
static thread_local ZoomLevel _sprite_levels_wanted = ZoomLevel::Min; ///< of the sprite this thread reads (GetRawSprite()): no level finer than this needed; Min: every level as before
static thread_local ZoomLevel _sprite_levels_root = ZoomLevel::Min;   ///< and the finest it got (ResizeSprites()), for the encoder (SpriteEncodeZoomMin())

/** Since the diary last asked: the sprites read from their files for the first time, and those read again for a finer level. */
static struct {
	uint64_t first = 0;
	double first_ms = 0;
	uint64_t finer = 0;
	double finer_ms = 0;
} _sprite_reads;

/**
 * The finest level the encoder makes of the sprite this thread encodes: gui.zoom_min, or coarser when the sprite was
 * read for a coarser zoom (ResizeSprites()).
 */
ZoomLevel SpriteEncodeZoomMin()
{
	return std::max(_settings_client.gui.zoom_min, _sprite_levels_root);
}

/** For the diary of the frames: the sprites read the first time and again for a finer level (_sprite_reads), counted anew. */
std::string TakeSpriteFirstReads()
{
	const auto r = _sprite_reads;
	_sprite_reads = {};
	return fmt::format("poprve nacteno {} ({:.0f} ms), znovu pro jemnejsi zoom {} ({:.0f} ms)", r.first, r.first_ms, r.finer, r.finer_ms);
}

/**
 * The sprites of vehicles drawn from their 3D objects the main thread made since the diary last asked (GetRawSprite():
 * the object's picture at 16x into the levels and the blitter's form): how many, how long, and the longest with its
 * bytes. The player's diary of #389 had the game stand 9 to 15 s in the main window's drawing and no word of what it
 * was -- the preview beside the purchase window asking for such sprites of a big vehicle.
 */
static struct {
	uint64_t made = 0;
	double ms = 0;
	double longest_ms = 0;
	uint32_t longest_bytes = 0;
} _object_sprites_made;

/** For the diary of the frames: the sprites of 3D vehicles the main thread made (_object_sprites_made), counted anew. */
std::string TakeObjectSpritesMade()
{
	const auto m = _object_sprites_made;
	_object_sprites_made = {};
	if (m.made == 0) return "sprity 3D vozidel hlavnim vlaknem 0";
	return fmt::format("sprity 3D vozidel hlavnim vlaknem {}x {:.0f} ms (nejdel {:.0f} ms, {} kB)", m.made, m.ms, m.longest_ms, m.longest_bytes / 1024);
}

/**
 * For the diary of the frames: what the full sprite memory cost since the last time (_sprite_churn), counted anew.
 * @param[out] dropped the sprites thrown out to make room
 * @param[out] dropped_mb their megabytes
 * @param[out] reloaded those thrown out (now or before) loaded again
 * @param[out] reload_ms how long loading them again took
 */
void TakeSpriteCacheChurn(uint64_t &dropped, double &dropped_mb, uint64_t &reloaded, double &reload_ms)
{
	dropped = _sprite_churn.dropped;
	dropped_mb = _sprite_churn.dropped_bytes / (1024.0 * 1024.0);
	reloaded = _sprite_churn.reloaded;
	reload_ms = _sprite_churn.reload_ms;
	_sprite_churn = {};
}

/**
 * For the diary of the frames: the slowest sprites read again since the last time (the player's diary of 18. 11.: on
 * the map at z5 129 sprites read again in 5 s, 2.4 s of it; which ones?): the sprite, its file, its kilobytes, the ms.
 * Taken with TakeSpriteCacheChurn(), before it.
 */
std::string DescribeSlowestSpriteReloads()
{
	std::string s;
	for (const auto &[ms, id, bytes] : _sprite_churn.slowest) {
		if (ms <= 0) continue;
		const SpriteCache *sc = id < _spritecache.size() ? &_spritecache[id] : nullptr;
		const std::string_view file = sc != nullptr && sc->file != nullptr ? sc->file->GetSimplifiedFilename() : std::string_view("?");
		s += fmt::format("{}{} ({} {}, {} kB) {:.1f} ms", s.empty() ? "" : ", ", id, file, sc != nullptr ? to_underlying(sc->type) : 0, bytes / 1024, ms);
	}
	return s.empty() ? "-" : s;
}

static inline SpriteCache *GetSpriteCache(uint index)
{
	return &_spritecache[index];
}

SpriteCache *AllocateSpriteCache(uint index)
{
	if (index >= _spritecache.size()) {
		/* Add another 1024 items to the 'pool' */
		uint items = Align(index + 1, 1024);

		Debug(sprite, 4, "Increasing sprite cache to {} items ({} bytes)", items, items * sizeof(SpriteCache));

		_spritecache.resize(items);
	}

	return GetSpriteCache(index);
}

/**
 * Get the cached SpriteFile given the name of the file.
 * @param filename The name of the file at the disk.
 * @return The SpriteFile or \c null.
 */
static SpriteFile *GetCachedSpriteFileByName(const std::string &filename)
{
	for (auto &f : _sprite_files) {
		if (f->GetFilename() == filename) {
			return f.get();
		}
	}
	return nullptr;
}

/**
 * Get the list of cached SpriteFiles.
 * @return Read-only list of cache SpriteFiles.
 */
std::span<const std::unique_ptr<SpriteFile>> GetCachedSpriteFiles()
{
	return _sprite_files;
}

/**
 * Open/get the SpriteFile that is cached for use in the sprite cache.
 * @param filename      Name of the file at the disk.
 * @param subdir        The sub directory to search this file in.
 * @param palette_remap Whether a palette remap needs to be performed for this file.
 * @return The reference to the SpriteCache.
 */
SpriteFile &OpenCachedSpriteFile(const std::string &filename, Subdirectory subdir, bool palette_remap)
{
	SpriteFile *file = GetCachedSpriteFileByName(filename);
	if (file == nullptr) {
		file = _sprite_files.insert(std::end(_sprite_files), std::make_unique<SpriteFile>(filename, subdir, palette_remap))->get();
	} else {
		file->SeekToBegin();
	}
	return *file;
}

/**
 * Skip the given amount of sprite graphics data.
 * @param file The file to read from.
 * @param type the type of sprite (compressed etc)
 * @param num the amount of sprites to skip
 * @return true if the data could be correctly skipped.
 */
bool SkipSpriteData(SpriteFile &file, uint8_t type, uint16_t num)
{
	if (type & 2) {
		file.SkipBytes(num);
	} else {
		while (num > 0) {
			int8_t i = file.ReadByte();
			if (i >= 0) {
				int size = (i == 0) ? 0x80 : i;
				if (size > num) return false;
				num -= size;
				file.SkipBytes(size);
			} else {
				i = -(i >> 3);
				num -= i;
				file.ReadByte();
			}
		}
	}
	return true;
}

/* Check if the given Sprite ID exists */
bool SpriteExists(SpriteID id)
{
	if (id >= _spritecache.size()) return false;

	/* Special case for Sprite ID zero -- its position is also 0... */
	if (id == 0) return true;
	return !(GetSpriteCache(id)->file_pos == 0 && GetSpriteCache(id)->file == nullptr);
}

/**
 * Get the sprite type of a given sprite.
 * @param sprite The sprite to look at.
 * @return the type of sprite.
 */
SpriteType GetSpriteType(SpriteID sprite)
{
	if (!SpriteExists(sprite)) return SpriteType::Invalid;
	return GetSpriteCache(sprite)->type;
}

/**
 * Get the SpriteFile of a given sprite.
 * @param sprite The sprite to look at.
 * @return The SpriteFile.
 */
SpriteFile *GetOriginFile(SpriteID sprite)
{
	if (!SpriteExists(sprite)) return nullptr;
	return GetSpriteCache(sprite)->file;
}

/**
 * Get the GRF-local sprite id of a given sprite.
 * @param sprite The sprite to look at.
 * @return The GRF-local sprite id.
 */
uint32_t GetSpriteLocalID(SpriteID sprite)
{
	if (!SpriteExists(sprite)) return 0;
	return GetSpriteCache(sprite)->id;
}

/**
 * Count the sprites which originate from a specific file in a range of SpriteIDs.
 * @param filename The loaded SpriteFile.
 * @param begin First sprite in range.
 * @param end First sprite not in range.
 * @return Number of sprites.
 */
uint GetSpriteCountForFile(const std::string &filename, SpriteID begin, SpriteID end)
{
	SpriteFile *file = GetCachedSpriteFileByName(filename);
	if (file == nullptr) return 0;

	uint count = 0;
	for (SpriteID i = begin; i != end; i++) {
		if (SpriteExists(i)) {
			SpriteCache *sc = GetSpriteCache(i);
			if (sc->file == file) {
				count++;
				Debug(sprite, 4, "Sprite: {}", i);
			}
		}
	}
	return count;
}

/**
 * Get a reasonable (upper bound) estimate of the maximum
 * SpriteID used in OpenTTD; there will be no sprites with
 * a higher SpriteID, although there might be up to roughly
 * a thousand unused SpriteIDs below this number.
 * @note It's actually the number of spritecache items.
 * @return maximum SpriteID
 */
SpriteID GetMaxSpriteID()
{
	return static_cast<SpriteID>(_spritecache.size());
}

static bool ResizeSpriteIn(SpriteLoader::SpriteCollection &sprite, ZoomLevel src, ZoomLevel tgt)
{
	uint8_t scaled_1 = AdjustByZoom(1, src - tgt);
	const auto &src_sprite = sprite[src];
	auto &dest_sprite = sprite[tgt];

	/* Check for possible memory overflow. */
	if (src_sprite.width * scaled_1 > UINT16_MAX || src_sprite.height * scaled_1 > UINT16_MAX) return false;

	dest_sprite.width = src_sprite.width * scaled_1;
	dest_sprite.height = src_sprite.height * scaled_1;
	dest_sprite.x_offs = src_sprite.x_offs * scaled_1;
	dest_sprite.y_offs = src_sprite.y_offs * scaled_1;
	dest_sprite.colours = src_sprite.colours;

	dest_sprite.AllocateData(tgt, static_cast<size_t>(dest_sprite.width) * dest_sprite.height);

	SpriteLoader::CommonPixel *dst = dest_sprite.data;
	for (int y = 0; y < dest_sprite.height; y++) {
		const SpriteLoader::CommonPixel *src_ln = &src_sprite.data[y / scaled_1 * src_sprite.width];
		for (int x = 0; x < dest_sprite.width; x++) {
			*dst = src_ln[x / scaled_1];
			dst++;
		}
	}

	return true;
}

static void ResizeSpriteOut(SpriteLoader::SpriteCollection &sprite, ZoomLevel zoom)
{
	const auto &root_sprite = sprite.Root();
	const auto &src_sprite = sprite[zoom - 1];
	auto &dest_sprite = sprite[zoom];

	/* Algorithm based on 32bpp_Optimized::ResizeSprite() */
	dest_sprite.width = UnScaleByZoom(root_sprite.width, zoom);
	dest_sprite.height = UnScaleByZoom(root_sprite.height, zoom);
	dest_sprite.x_offs = UnScaleByZoom(root_sprite.x_offs, zoom);
	dest_sprite.y_offs = UnScaleByZoom(root_sprite.y_offs, zoom);
	dest_sprite.colours = root_sprite.colours;

	dest_sprite.AllocateData(zoom, static_cast<size_t>(dest_sprite.height) * dest_sprite.width);

	SpriteLoader::CommonPixel *dst = dest_sprite.data;
	const SpriteLoader::CommonPixel *src = src_sprite.data;
	[[maybe_unused]] const SpriteLoader::CommonPixel *src_end = src + src_sprite.height * src_sprite.width;

	/* The 4x level of a 32bpp sprite the set gave only at 8x, and the 8x of
	 * one it gave only at 16x: the mean of each 2x2 block, weighted by
	 * alpha, instead of one pixel of it. Picking one pixel of four (below,
	 * as the game does for every other level) makes a 3D render look blocky,
	 * and 4x and 8x are the levels the game is played at. The recolour byte
	 * comes from the most opaque pixel of the block, as it cannot be
	 * averaged. A set that has its own level is not touched: this runs only
	 * for a level the set does not have. A level the game doubled itself
	 * (16x from 8x, with 16x on) averages back to what it was doubled from. */
	if ((zoom == ZoomLevel::In4x || zoom == ZoomLevel::In8x) && root_sprite.colours.Test(SpriteComponent::RGB)) {
		for (uint y = 0; y < dest_sprite.height; y++) {
			for (uint x = 0; x < dest_sprite.width; x++) {
				uint sum_r = 0, sum_g = 0, sum_b = 0, sum_a = 0, count = 0;
				const SpriteLoader::CommonPixel *best = nullptr;
				for (uint dy = 0; dy < 2; dy++) {
					uint sy = y * 2 + dy;
					if (sy >= src_sprite.height) break;
					for (uint dx = 0; dx < 2; dx++) {
						uint sx = x * 2 + dx;
						if (sx >= src_sprite.width) break;
						const SpriteLoader::CommonPixel &p = src[sy * src_sprite.width + sx];
						sum_r += p.r * p.a;
						sum_g += p.g * p.a;
						sum_b += p.b * p.a;
						sum_a += p.a;
						count++;
						if (best == nullptr || p.a > best->a) best = &p;
					}
				}
				if (sum_a == 0) {
					*dst = SpriteLoader::CommonPixel{};
				} else {
					dst->r = static_cast<uint8_t>((sum_r + sum_a / 2) / sum_a);
					dst->g = static_cast<uint8_t>((sum_g + sum_a / 2) / sum_a);
					dst->b = static_cast<uint8_t>((sum_b + sum_a / 2) / sum_a);
					dst->a = static_cast<uint8_t>((sum_a + count / 2) / count);
					dst->m = best->m;
				}
				dst++;
			}
		}
		return;
	}

	for (uint y = 0; y < dest_sprite.height; y++) {
		const SpriteLoader::CommonPixel *src_ln = src + src_sprite.width;
		assert(src_ln <= src_end);
		for (uint x = 0; x < dest_sprite.width; x++) {
			assert(src < src_ln);
			if (src + 1 != src_ln && (src + 1)->a != 0) {
				*dst = *(src + 1);
			} else {
				*dst = *src;
			}
			dst++;
			src += 2;
		}
		src = src_ln + src_sprite.width;
	}
}

/** sRGB to linear light, for each byte (DownscaleMitchell()). */
static const std::array<float, 256> &SrgbToLinear()
{
	static const std::array<float, 256> table = [] {
		std::array<float, 256> t{};
		for (int i = 0; i < 256; i++) {
			const double c = i / 255.0;
			t[i] = static_cast<float>(c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
		}
		return t;
	}();
	return table;
}

/** Linear light back to an sRGB byte, in 4096 steps (DownscaleMitchell()). */
static const std::array<uint8_t, 4096> &LinearToSrgb()
{
	static const std::array<uint8_t, 4096> table = [] {
		std::array<uint8_t, 4096> t{};
		for (int i = 0; i < 4096; i++) {
			const double c = i / 4095.0;
			const double s = c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1 / 2.4) - 0.055;
			t[i] = static_cast<uint8_t>(std::lround(std::clamp(s, 0.0, 1.0) * 255));
		}
		return t;
	}();
	return table;
}

/**
 * Mitchell-Netravali's cubic, B = C = 1/3: hardly any light or dark fringe
 * around a hard edge, which a sprite against the transparent has everywhere.
 * @param x the distance from the centre, in target pixels
 * @return the weight
 */
static float MitchellWeight(float x)
{
	constexpr float B = 1.0f / 3, C = 1.0f / 3;
	x = std::fabs(x);
	if (x < 1) return ((12 - 9 * B - 6 * C) * x * x * x + (-18 + 12 * B + 6 * C) * x * x + (6 - 2 * B)) / 6;
	if (x < 2) return ((-B - 6 * C) * x * x * x + (6 * B + 30 * C) * x * x + (-12 * B - 48 * C) * x + (8 * B + 24 * C)) / 6;
	return 0;
}

/** What DownscaleMitchell() works in, kept from sprite to sprite: each thread's own. */
struct MitchellBuffers {
	std::vector<int> first_x, first_y;
	std::vector<float> weights_x, weights_y, pre, mid;
};
static thread_local MitchellBuffers _mitchell;

/**
 * Make a level a 32bpp sprite has not got straight from a finer one with
 * Mitchell's filter -- the 4x of a set's zin16 from the zin16 itself, not
 * from an 8x made of it first -- the player's setting (gui.sprite_mitchell)
 * on the colleague's proposal. Separable (the rows, then the columns), in
 * linear light, the colour weighted by alpha (premultiplied), so no colour
 * of a see-through pixel bleeds in and no edge lights up; what the cubic
 * overshoots is clipped. Past the sprite's edge its last pixel goes on: a
 * transparent outside, as first written, softened every edge, and the game's
 * buildings are cut into strips and a set's wagons into pieces that meet
 * edge to edge, so every joint showed as a see-through line. The mask byte
 * cannot be averaged: it is the one most of the source pixels under the
 * target pixel have, weighted by their alpha, so the edge of a paint stays
 * smooth. Size and offsets as ResizeSpriteOut() gives them; the target pixel
 * x covers the source pixels f x to f x + f - 1, as there.
 * @param sprite the sprite, as read
 * @param from the finer level, with its pixels
 * @param to the level to make
 */
static void DownscaleMitchell(SpriteLoader::SpriteCollection &sprite, ZoomLevel from, ZoomLevel to)
{
	const SpriteLoader::Sprite &src = sprite[from];
	SpriteLoader::Sprite &dst = sprite[to];
	const int shift = to_underlying(to) - to_underlying(from);
	const int f = 1 << shift;
	auto unscale = [shift, f](int v) { return (v + f - 1) >> shift; };
	dst.width = static_cast<uint16_t>(unscale(src.width));
	dst.height = static_cast<uint16_t>(unscale(src.height));
	dst.x_offs = static_cast<int16_t>(unscale(src.x_offs));
	dst.y_offs = static_cast<int16_t>(unscale(src.y_offs));
	dst.colours = src.colours;
	dst.AllocateData(to, static_cast<size_t>(dst.width) * dst.height);

	const int sw = src.width, sh = src.height, dw = dst.width, dh = dst.height;
	const int taps = 4 * f; // the cubic reaches two target pixels each way
	/* The weights of each target index along one axis: the first source
	 * index and taps weights, summing to one over the whole reach. */
	auto make_taps = [&](int n, std::vector<int> &first, std::vector<float> &weights) {
		first.resize(n);
		weights.resize(static_cast<size_t>(n) * taps);
		for (int o = 0; o < n; o++) {
			const float centre = f * o + f / 2.0f - 0.5f;
			first[o] = static_cast<int>(std::floor(centre - 2 * f)) + 1;
			float sum = 0;
			for (int k = 0; k < taps; k++) sum += weights[static_cast<size_t>(o) * taps + k] = MitchellWeight((first[o] + k - centre) / f);
			for (int k = 0; k < taps; k++) weights[static_cast<size_t>(o) * taps + k] /= sum;
		}
	};
	/* (Each thread's own, and let go of after a big sprite made off the main thread: ReleaseSpriteMakingBuffers().) */
	std::vector<int> &first_x = _mitchell.first_x, &first_y = _mitchell.first_y;
	std::vector<float> &weights_x = _mitchell.weights_x, &weights_y = _mitchell.weights_y, &pre = _mitchell.pre, &mid = _mitchell.mid;
	make_taps(dw, first_x, weights_x);
	make_taps(dh, first_y, weights_y);

	/* The source in linear light, premultiplied by alpha. */
	const std::array<float, 256> &linear = SrgbToLinear();
	pre.resize(static_cast<size_t>(sw) * sh * 4);
	for (size_t i = 0; i < static_cast<size_t>(sw) * sh; i++) {
		const SpriteLoader::CommonPixel &p = src.data[i];
		const float a = p.a / 255.0f;
		pre[i * 4 + 0] = linear[p.r] * a;
		pre[i * 4 + 1] = linear[p.g] * a;
		pre[i * 4 + 2] = linear[p.b] * a;
		pre[i * 4 + 3] = a;
	}

	/* The rows: every source row to the target width. */
	mid.assign(static_cast<size_t>(dw) * sh * 4, 0.0f);
	for (int y = 0; y < sh; y++) {
		const float *row = &pre[static_cast<size_t>(y) * sw * 4];
		float *out = &mid[static_cast<size_t>(y) * dw * 4];
		for (int x = 0; x < dw; x++) {
			const float *w = &weights_x[static_cast<size_t>(x) * taps];
			float r = 0, g = 0, b = 0, a = 0;
			for (int k = 0; k < taps; k++) {
				const float *q = &row[static_cast<size_t>(std::clamp(first_x[x] + k, 0, sw - 1)) * 4];
				r += q[0] * w[k];
				g += q[1] * w[k];
				b += q[2] * w[k];
				a += q[3] * w[k];
			}
			out[x * 4 + 0] = r;
			out[x * 4 + 1] = g;
			out[x * 4 + 2] = b;
			out[x * 4 + 3] = a;
		}
	}

	/* The columns, and back to bytes. */
	const std::array<uint8_t, 4096> &srgb = LinearToSrgb();
	std::array<std::pair<uint8_t, uint32_t>, 16 * 16> votes{};
	for (int y = 0; y < dh; y++) {
		const float *w = &weights_y[static_cast<size_t>(y) * taps];
		for (int x = 0; x < dw; x++) {
			float r = 0, g = 0, b = 0, a = 0;
			for (int k = 0; k < taps; k++) {
				const float *q = &mid[(static_cast<size_t>(std::clamp(first_y[y] + k, 0, sh - 1)) * dw + x) * 4];
				r += q[0] * w[k];
				g += q[1] * w[k];
				b += q[2] * w[k];
				a += q[3] * w[k];
			}
			SpriteLoader::CommonPixel &o = dst.data[static_cast<size_t>(y) * dw + x];
			a = std::clamp(a, 0.0f, 1.0f);
			if (a * 255 < 0.5f) {
				o = SpriteLoader::CommonPixel{};
				continue;
			}
			auto back = [&](float v) { return srgb[static_cast<int>(std::clamp(v / a, 0.0f, 1.0f) * 4095 + 0.5f)]; };
			o.r = back(r);
			o.g = back(g);
			o.b = back(b);
			o.a = static_cast<uint8_t>(a * 255 + 0.5f);
			/* The mask by vote, over the source pixels under this one: a
			 * paint's mask, or the palette colour of a 32bpp sprite made
			 * 8bpp for an 8bpp blitter (SpriteLoaderMakeIndexed). */
			o.m = 0;
			size_t n = 0;
			for (int sy = y * f; sy < std::min(sh, y * f + f); sy++) {
				for (int sx = x * f; sx < std::min(sw, x * f + f); sx++) {
					const SpriteLoader::CommonPixel &p = src.data[static_cast<size_t>(sy) * sw + sx];
					size_t i = 0;
					while (i < n && votes[i].first != p.m) i++;
					if (i == n) votes[n++] = {p.m, 0};
					votes[i].second += p.a;
				}
			}
			uint32_t best = 0;
			for (size_t i = 0; i < n; i++) {
				if (votes[i].second > best) {
					best = votes[i].second;
					o.m = votes[i].first;
				}
			}
		}
	}
}

static bool PadSingleSprite(SpriteLoader::Sprite *sprite, ZoomLevel zoom, uint pad_left, uint pad_top, uint pad_right, uint pad_bottom)
{
	uint width  = sprite->width + pad_left + pad_right;
	uint height = sprite->height + pad_top + pad_bottom;

	if (width > UINT16_MAX || height > UINT16_MAX) return false;

	/* Copy source data and reallocate sprite memory. */
	size_t sprite_size = static_cast<size_t>(sprite->width) * sprite->height;
	std::vector<SpriteLoader::CommonPixel> src_data(sprite->data, sprite->data + sprite_size);
	sprite->AllocateData(zoom, static_cast<size_t>(width) * height);

	/* Copy with padding to destination. */
	SpriteLoader::CommonPixel *src = src_data.data();
	SpriteLoader::CommonPixel *data = sprite->data;
	for (uint y = 0; y < height; y++) {
		if (y < pad_top || pad_bottom + y >= height) {
			/* Top/bottom padding. */
			std::fill_n(data, width, SpriteLoader::CommonPixel{});
			data += width;
		} else {
			if (pad_left > 0) {
				/* Pad left. */
				std::fill_n(data, pad_left, SpriteLoader::CommonPixel{});
				data += pad_left;
			}

			/* Copy pixels. */
			std::copy_n(src, sprite->width, data);
			src += sprite->width;
			data += sprite->width;

			if (pad_right > 0) {
				/* Pad right. */
				std::fill_n(data, pad_right, SpriteLoader::CommonPixel{});
				data += pad_right;
			}
		}
	}

	/* Update sprite size. */
	sprite->width   = width;
	sprite->height  = height;
	sprite->x_offs -= pad_left;
	sprite->y_offs -= pad_top;

	return true;
}

static bool PadSprites(SpriteLoader::SpriteCollection &sprite, ZoomLevels sprite_avail, SpriteEncoder *encoder)
{
	/* Get minimum top left corner coordinates. */
	int min_xoffs = INT32_MAX;
	int min_yoffs = INT32_MAX;
	for (ZoomLevel zoom : sprite_avail) {
		min_xoffs = std::min(min_xoffs, ScaleByZoom(sprite[zoom].x_offs, zoom));
		min_yoffs = std::min(min_yoffs, ScaleByZoom(sprite[zoom].y_offs, zoom));
	}

	/* Get maximum dimensions taking necessary padding at the top left into account. */
	int max_width  = INT32_MIN;
	int max_height = INT32_MIN;
	for (ZoomLevel zoom : sprite_avail) {
		max_width  = std::max(max_width, ScaleByZoom(sprite[zoom].width + sprite[zoom].x_offs - UnScaleByZoom(min_xoffs, zoom), zoom));
		max_height = std::max(max_height, ScaleByZoom(sprite[zoom].height + sprite[zoom].y_offs - UnScaleByZoom(min_yoffs, zoom), zoom));
	}

	/* Align height and width if required to match the needs of the sprite encoder. */
	uint align = encoder->GetSpriteAlignment();
	if (align != 0) {
		max_width  = Align(max_width,  align);
		max_height = Align(max_height, align);
	}

	/* Pad sprites where needed. */
	for (ZoomLevel zoom : sprite_avail) {
		auto &cur_sprite = sprite[zoom];
		/* Scaling the sprite dimensions in the blitter is done with rounding up,
		 * so a negative padding here is not an error. */
		int pad_left = std::max(0, cur_sprite.x_offs - UnScaleByZoom(min_xoffs, zoom));
		int pad_top = std::max(0, cur_sprite.y_offs - UnScaleByZoom(min_yoffs, zoom));
		int pad_right = std::max(0, UnScaleByZoom(max_width, zoom) - cur_sprite.width - pad_left);
		int pad_bottom = std::max(0, UnScaleByZoom(max_height, zoom) - cur_sprite.height - pad_top);

		if (pad_left > 0 || pad_right > 0 || pad_top > 0 || pad_bottom > 0) {
			if (!PadSingleSprite(&cur_sprite, zoom, pad_left, pad_top, pad_right, pad_bottom)) return false;
		}
	}

	return true;
}

static bool ResizeSprites(SpriteLoader::SpriteCollection &sprite, ZoomLevels sprite_avail, SpriteEncoder *encoder)
{
	/* The most zoomed-in level with pixels. It is ZoomLevel::Min (16x) only
	 * when 16x is switched on or the blitter keeps nothing but that level;
	 * otherwise the pixel chain starts at 8x, and 16x gets its size alone,
	 * since the encoders read the root for its size and the levels from
	 * gui.zoom_min on for their pixels. The 16x pixels of every sprite,
	 * made and thrown away at each load, would cost four times the 8x
	 * ones in time and memory for a level that is off. */
	ZoomLevel root = ZoomLevel::Min;
	if (_settings_client.gui.zoom_min > ZoomLevel::Min && !encoder->NeedsRootPixels()) root = ZoomLevel::In8x;

	/* Create a fully zoomed image if it does not exist */
	ZoomLevel first_avail = ZoomLevel::End;
	for (ZoomLevel zoom = ZoomLevel::Min; zoom <= ZoomLevel::Max; ++zoom) {
		if (!sprite_avail.Test(zoom)) continue;
		first_avail = zoom;
		break;
	}
	if (first_avail == ZoomLevel::End) return false;
	/* A set without the finer levels (first_avail coarser than the root): doubled up only as far as the zoom the
	 * sprite is read for (_sprite_levels_wanted, GetSpriteAtZoom()), not to the root. A set that has them keeps them. */
	_sprite_levels_root = ZoomLevel::Min;
	if (_sprite_levels_wanted != ZoomLevel::Min && first_avail > root && !encoder->NeedsRootPixels() && _settings_client.gui.zoom_max > _settings_client.gui.zoom_min) {
		const ZoomLevel coarser = std::max(root, std::min({_sprite_levels_wanted, first_avail, _settings_client.gui.zoom_max}));
		if (coarser > root) {
			root = coarser;
			_sprite_levels_root = root;
		}
	}
	/* Mitchell (the player's setting, gui.sprite_mitchell): the 8x and the
	 * 4x a set with true colours has not got, each made straight from its
	 * finest level -- the 4x of a zin16 from the zin16 itself. */
	const bool mitchell = _settings_client.gui.sprite_mitchell && sprite[first_avail].colours.Test(SpriteComponent::RGB);
	if (first_avail > root) {
		if (!ResizeSpriteIn(sprite, first_avail, root)) return false;
		sprite_avail.Set(root);
	} else if (first_avail < root && !sprite_avail.Test(root)) {
		/* The set has 16x (zoom code 7) and no 8x, and 16x is off: the 8x
		 * is made from the 16x here, with Mitchell or the mean of each 2x2
		 * block, as every coarser level is made below. The 16x pixels are
		 * not kept. */
		if (mitchell) {
			DownscaleMitchell(sprite, first_avail, root);
		} else {
			ResizeSpriteOut(sprite, root);
		}
		sprite_avail.Set(root);
	}

	/* Pad sprites to make sizes match. */
	if (!PadSprites(sprite, sprite_avail, encoder)) return false;

	/* With Mitchell, the 8x and the 4x below the root, from the finest level
	 * while its pixels are still here: after the padding, so they come out
	 * the size the levels made below would, and no sprite grows by the
	 * rounding of a level padded with the rest. */
	if (mitchell) {
		for (ZoomLevel zoom : {ZoomLevel::In8x, ZoomLevel::In4x}) {
			if (zoom <= first_avail || sprite_avail.Test(zoom)) continue;
			DownscaleMitchell(sprite, first_avail, zoom);
			sprite_avail.Set(zoom);
		}
	}

	if (root != ZoomLevel::Min) {
		/* The size of the 16x level, for the sprite's header and the checks
		 * below; its pixels are not made. */
		const auto &root_sprite = sprite[root];
		auto &top = sprite[ZoomLevel::Min];
		uint8_t scale = AdjustByZoom(1, root - ZoomLevel::Min);
		if (root_sprite.width * scale > UINT16_MAX || root_sprite.height * scale > UINT16_MAX) return false;
		top.width = root_sprite.width * scale;
		top.height = root_sprite.height * scale;
		top.x_offs = root_sprite.x_offs * scale;
		top.y_offs = root_sprite.y_offs * scale;
		top.colours = root_sprite.colours;
		top.data = nullptr;
	}

	/* Create other missing zoom levels, each from the one before it: from
	 * the second level down, whatever the most zoomed-in one is called. */
	for (ZoomLevel zoom : EnumRange(root + 1, ZoomLevel::End)) {
		if (sprite_avail.Test(zoom)) {
			/* Check that size and offsets match the fully zoomed image. */
			[[maybe_unused]] const auto &root_sprite = sprite[ZoomLevel::Min];
			[[maybe_unused]] const auto &dest_sprite = sprite[zoom];
			assert(dest_sprite.width == UnScaleByZoom(root_sprite.width, zoom));
			assert(dest_sprite.height == UnScaleByZoom(root_sprite.height, zoom));
			assert(dest_sprite.x_offs == UnScaleByZoom(root_sprite.x_offs, zoom));
			assert(dest_sprite.y_offs == UnScaleByZoom(root_sprite.y_offs, zoom));
		} else {
			/* Zoom level is not available, or unusable, so create it */
			ResizeSpriteOut(sprite, zoom);
		}
	}

	/* Replace sprites with higher resolution than the desired maximum source resolution with scaled up sprites, if not already done. */
	if (first_avail < _settings_client.gui.sprite_zoom_min) {
		for (ZoomLevel zoom = std::min(ZoomLevel::Normal, _settings_client.gui.sprite_zoom_min); zoom > root; --zoom) {
			ResizeSpriteIn(sprite, zoom, zoom - 1);
		}
	}

	return  true;
}

/**
 * Load a recolour sprite into memory.
 * @param file GRF we're reading from.
 * @param file_pos Position within file.
 * @param num Size of the sprite in the GRF.
 * @param allocator Sprite allocator to use.
 * @return Sprite data.
 */
static void *ReadRecolourSprite(SpriteFile &file, size_t file_pos, uint num, SpriteAllocator &allocator)
{
	/* "Normal" recolour sprites are ALWAYS 257 bytes. Then there is a small
	 * number of recolour sprites that are 17 bytes that only exist in DOS
	 * GRFs which are the same as 257 byte recolour sprites, but with the last
	 * 240 bytes zeroed.  */
	static const uint RECOLOUR_SPRITE_SIZE = 257;
	uint8_t *dest = allocator.Allocate<uint8_t>(std::max(RECOLOUR_SPRITE_SIZE, num));

	file.SeekTo(file_pos, SEEK_SET);
	if (file.NeedsPaletteRemap()) {
		uint8_t *dest_tmp = new uint8_t[std::max(RECOLOUR_SPRITE_SIZE, num)];

		/* Only a few recolour sprites are less than 257 bytes */
		if (num < RECOLOUR_SPRITE_SIZE) std::fill_n(dest_tmp, RECOLOUR_SPRITE_SIZE, 0);
		file.ReadBlock(dest_tmp, num);

		/* The data of index 0 is never used; "literal 00" according to the (New)GRF specs. */
		for (uint i = 1; i < RECOLOUR_SPRITE_SIZE; i++) {
			dest[i] = _palmap_w2d[dest_tmp[_palmap_d2w[i - 1] + 1]];
		}
		delete[] dest_tmp;
	} else {
		file.ReadBlock(dest, num);
	}

	return dest;
}

/**
 * Paint a vehicle's picture in the colours of its set (SetTrueColourSprite()):
 * every pixel whose mask index is one of a detail's, in the detail's colour,
 * as light or dark as the grey picture is there (ShadeTrueColour()). The
 * pixel is then its colour and no longer a mask index, so no blitter and no
 * company colour changes it again.
 * @param sprite the picture, as read
 * @param avail the zoom levels read
 * @param colours the colours
 * @param rgb whether the picture was read in 32bpp, its pixels lit by their red, green and blue (TrueColourLightness())
 * @param indexed whether the picture stays 8 bits: the pixel is then the nearest colour of the palette
 * @return how many pixels were painted, over all zoom levels
 */
static uint PaintTrueColours(SpriteLoader::SpriteCollection &sprite, ZoomLevels avail, const TrueColourSet &colours, bool rgb, bool indexed)
{
	uint painted = 0;
	for (ZoomLevel zoom : avail) {
		SpriteLoader::Sprite &s = sprite[zoom];
		if (s.data == nullptr) continue;
		SpriteLoader::CommonPixel *end = s.data + static_cast<size_t>(s.width) * s.height;
		for (SpriteLoader::CommonPixel *p = s.data; p != end; ++p) {
			if (p->m == 0) continue;
			for (const TrueColourRange &range : colours) {
				if (p->m < range.first || p->m >= range.first + TRUE_COLOUR_RANGE_SIZE) continue;
				if (range.hue && !rgb) break; // a palette picture has no hues of its own to turn
				const Colour c = range.hue ? ShiftTrueColourHue(range, Colour(p->r, p->g, p->b)) : ShadeTrueColour(range, TrueColourLightness(range, p->m, p->r, p->g, p->b, rgb));
				if (indexed) {
					p->m = GetNearestColourIndex(c.r, c.g, c.b);
				} else {
					p->r = c.r;
					p->g = c.g;
					p->b = c.b;
					p->m = 0;
				}
				painted++;
				break;
			}
		}
	}
	return painted;
}

/** A sprite as loaded, copied out of the loader's shared buffers. */
struct LoadedSpriteCopy {
	uint16_t width = 0;
	uint16_t height = 0;
	int16_t x_offs = 0;
	int16_t y_offs = 0;
	std::vector<SpriteLoader::CommonPixel> data;
};

/**
 * Read the empty vehicle of a green-load sprite (SetGreenLoadSprite()) and
 * copy it out, zoom level by zoom level: the loader reads into buffers shared
 * by every sprite, which the loaded vehicle read next would write over.
 * @param sc the empty vehicle's sprite
 * @param sprite_type the type of the sprites
 * @param encoder the encoder, for whether 32bpp sprites are wanted
 * @param colours the colours the loaded vehicle is painted in, if any
 * @param want_32bpp read the 32bpp picture whatever the encoder draws: a
 *                   texture is cut in 32bpp before the picture is made 8bpp
 * @return the copies, empty where the zoom level is not there
 */
static SpriteCollMap<LoadedSpriteCopy> ReadGreenLoadEmpty(const SpriteCache *sc, SpriteType sprite_type, SpriteEncoder *encoder, const TrueColourSet *colours = nullptr, bool want_32bpp = false)
{
	SpriteCollMap<LoadedSpriteCopy> copies;
	SpriteLoader::SpriteCollection empty;
	ZoomLevels avail;
	ZoomLevels avail_8bpp;
	ZoomLevels avail_32bpp;
	SpriteLoaderGrf loader(sc->file->GetContainerVersion());
	if (want_32bpp || encoder->Is32BppSupported()) avail = loader.LoadSprite(empty, *sc->file, sc->file_pos, sprite_type, true, sc->control_flags, avail_8bpp, avail_32bpp);
	const bool rgb = avail.Any();
	if (avail.None()) avail = loader.LoadSprite(empty, *sc->file, sc->file_pos, sprite_type, false, sc->control_flags, avail_8bpp, avail_32bpp);
	/* In the same colours as the loaded vehicle, or every painted pixel would differ and be load. */
	if (colours != nullptr) PaintTrueColours(empty, avail, *colours, rgb, !encoder->Is32BppSupported());
	for (ZoomLevel zoom : avail) {
		const SpriteLoader::Sprite &s = empty[zoom];
		LoadedSpriteCopy &copy = copies[zoom];
		copy.width = s.width;
		copy.height = s.height;
		copy.x_offs = s.x_offs;
		copy.y_offs = s.y_offs;
		copy.data.assign(s.data, s.data + static_cast<size_t>(s.width) * s.height);
	}
	return copies;
}

/**
 * Cut a load out of a texture (SetCutoutSprite()): every pixel of the stencil
 * takes the texture's colour at its place, moved by the start the set gave
 * and round again at the texture's edges, times the stencil's own colour as
 * a shading; its alpha is the stencil's times the texture's, its mask index
 * stays the stencil's, for the colours. The start is in pixels of the normal
 * zoom and scaled to each level; a level the texture has not got is left as
 * the stencil is.
 * @param sprite the stencil, as read
 * @param avail the zoom levels read
 * @param texture the texture, copied out level by level (ReadGreenLoadEmpty())
 * @param x where in the texture the cut starts, in pixels of the normal zoom
 * @param y and down
 * @return how many pixels were cut, over all zoom levels
 */
static uint CutOutTexture(SpriteLoader::SpriteCollection &sprite, ZoomLevels avail, const SpriteCollMap<LoadedSpriteCopy> &texture, int x, int y)
{
	uint cut = 0;
	for (ZoomLevel zoom : avail) {
		const LoadedSpriteCopy &t = texture[zoom];
		if (t.data.empty() || t.width == 0 || t.height == 0) continue;
		SpriteLoader::Sprite &s = sprite[zoom];
		if (s.data == nullptr) continue;
		const int scale = zoom <= ZoomLevel::Normal ? 1 << (to_underlying(ZoomLevel::Normal) - to_underlying(zoom)) : 1;
		const int sx = x * scale, sy = y * scale;
		for (int py = 0; py < s.height; py++) {
			const int ty = ((py + sy) % t.height + t.height) % t.height;
			for (int px = 0; px < s.width; px++) {
				SpriteLoader::CommonPixel &p = s.data[static_cast<size_t>(py) * s.width + px];
				if (p.a == 0) continue;
				const int tx = ((px + sx) % t.width + t.width) % t.width;
				const SpriteLoader::CommonPixel &q = t.data[static_cast<size_t>(ty) * t.width + tx];
				p.r = static_cast<uint8_t>(q.r * p.r / 255);
				p.g = static_cast<uint8_t>(q.g * p.g / 255);
				p.b = static_cast<uint8_t>(q.b * p.b / 255);
				p.a = static_cast<uint8_t>(p.a * q.a / 255);
				cut++;
			}
		}
	}
	return cut;
}

/**
 * A shift given in sixteenths of a pixel of the normal zoom, in the pixels of
 * a zoom level: sixteen times as many at 16x, one sixteenth at the normal
 * zoom, rounded to the nearest.
 * @param shift the shift, in sixteenths of a normal pixel
 * @param zoom the level
 * @return the shift in that level's pixels
 */
static int ScaledShift(int shift, ZoomLevel zoom)
{
	const int up = zoom <= ZoomLevel::Normal ? 1 << (to_underlying(ZoomLevel::Normal) - to_underlying(zoom)) : 1;
	const int down = 16 * (zoom > ZoomLevel::Normal ? 1 << (to_underlying(zoom) - to_underlying(ZoomLevel::Normal)) : 1);
	const int n = shift * up;
	return (n + (n >= 0 ? down / 2 : -(down / 2))) / down;
}

/**
 * Move a picture its set moved (SetShiftedSprite()): the offsets of every
 * zoom level read, by the shift in that level's pixels (ScaledShift()); the
 * levels the game makes from these take theirs from them.
 * @param sprite the picture, as read
 * @param avail the zoom levels read
 * @param dx how far to the right, in sixteenths of a pixel of the normal zoom
 * @param dy and down
 */
static void ShiftSpriteOffsets(SpriteLoader::SpriteCollection &sprite, ZoomLevels avail, int dx, int dy)
{
	for (ZoomLevel zoom : avail) {
		SpriteLoader::Sprite &s = sprite[zoom];
		if (s.data == nullptr) continue;
		s.x_offs = static_cast<int16_t>(s.x_offs + ScaledShift(dx, zoom));
		s.y_offs = static_cast<int16_t>(s.y_offs + ScaledShift(dy, zoom));
	}
}

/**
 * Draw the load of a loaded vehicle green (SetGreenLoadSprite()): every pixel
 * of the loaded picture that the empty one does not have the same.
 * @param sprite the loaded vehicle, as read
 * @param avail the zoom levels read
 * @param empty the empty vehicle (ReadGreenLoadEmpty())
 * @return how many pixels were drawn green, over all zoom levels
 */
static uint DrawLoadGreen(SpriteLoader::SpriteCollection &sprite, ZoomLevels avail, const SpriteCollMap<LoadedSpriteCopy> &empty, bool whole = false)
{
	uint drawn = 0;
	/* The leaf greens of the palette, dark to light. */
	static constexpr uint8_t GREENS[] = {0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0xCF, 0xD0};
	auto green_for = [](uint lightness) {
		/* A step lighter than the load was: coal is nearly black, leaves are not. */
		return GREENS[std::min<uint>(std::size(GREENS) - 1, 2 + lightness * 6 / 256)];
	};

	for (ZoomLevel zoom : avail) {
		const LoadedSpriteCopy &e = empty[zoom];
		if (e.data.empty() && !whole) continue;
		SpriteLoader::Sprite &f = sprite[zoom];
		for (int y = 0; y < f.height; y++) {
			for (int x = 0; x < f.width; x++) {
				SpriteLoader::CommonPixel &p = f.data[static_cast<size_t>(y) * f.width + x];
				if (p.a == 0 && p.m == 0) continue;
				int ex = x + f.x_offs - e.x_offs;
				int ey = y + f.y_offs - e.y_offs;
				if (!whole && ex >= 0 && ey >= 0 && ex < e.width && ey < e.height) {
					const SpriteLoader::CommonPixel &q = e.data[static_cast<size_t>(ey) * e.width + ex];
					if (q.m == p.m && q.r == p.r && q.g == p.g && q.b == p.b && q.a == p.a) continue;
				}
				const Colour c = p.m != 0 ? _cur_palette.palette[p.m] : Colour(p.r, p.g, p.b);
				uint8_t green = green_for((c.r * 3 + c.g * 6 + c.b) / 10);
				if (p.m != 0) p.m = green;
				if (p.a != 0) {
					const Colour g = _cur_palette.palette[green];
					p.r = g.r;
					p.g = g.g;
					p.b = g.b;
				}
				drawn++;
			}
		}
	}
	return drawn;
}

/**
 * Read a sprite from disk.
 * @param sc          Location of sprite.
 * @param id          Sprite number.
 * @param sprite_type Type of sprite.
 * @param allocator   Allocator function to use.
 * @param encoder     Sprite encoder to use.
 * @return Read sprite data.
 */
/**
 * Read a sprite's levels from its file as the game draws them, before they are
 * resized and encoded: the 32bpp levels when the encoder takes them, else the
 * 8bpp ones (or the 32bpp made 8bpp); the texture cut out, the colours of its
 * set painted on, the green load drawn and the set's shift applied. ReadSprite()
 * resizes and encodes what this reads; the 3D likeness of a vehicle reads a
 * sprite this way too (ReadRawSprite()), so it is coloured as the map draws it.
 * @param sc the sprite's cache entry
 * @param sprite_type the type of the sprite
 * @param encoder the encoder the levels are for (the blitter)
 * @param[out] sprite the levels
 * @param[out] read_32bpp whether the levels are 32bpp
 * @return the levels read, none when the sprite cannot be read
 */
static ZoomLevels LoadSpriteAsDrawn(const SpriteCache *sc, SpriteType sprite_type, SpriteEncoder *encoder, SpriteLoader::SpriteCollection &sprite, bool &read_32bpp)
{
	SpriteFile &file = *sc->file;
	size_t file_pos = sc->file_pos;

	/* A vehicle in the colours of its set (SetTrueColourSprite()). */
	const TrueColourSet *colours = sc->true_colours != 0 ? &GetTrueColourSet(sc->true_colours) : nullptr;

	/* A load cut out of a texture reads the texture first, since the loader's
	 * buffers are shared (SetCutoutSprite()). */
	SpriteCollMap<LoadedSpriteCopy> cutout_texture;
	if (sc->cutout_texture != 0) cutout_texture = ReadGreenLoadEmpty(GetSpriteCache(sc->cutout_texture), sprite_type, encoder, nullptr, true);

	/* A loaded vehicle with its load drawn green reads its empty self first,
	 * since the loader's buffers are shared (SetGreenLoadSprite()). */
	SpriteCollMap<LoadedSpriteCopy> green_load_empty;
	bool green_whole = sc->green_load_empty == GREEN_LOAD_WHOLE;
	if (sc->green_load_empty != 0 && !green_whole) green_load_empty = ReadGreenLoadEmpty(GetSpriteCache(sc->green_load_empty), sprite_type, encoder, colours);

	ZoomLevels sprite_avail;
	ZoomLevels avail_8bpp;
	ZoomLevels avail_32bpp;
	bool painted = false;

	SpriteLoaderGrf sprite_loader(file.GetContainerVersion());
	if (sprite_type != SpriteType::MapGen && encoder->Is32BppSupported()) {
		/* Try for 32bpp sprites first. */
		sprite_avail = sprite_loader.LoadSprite(sprite, file, file_pos, sprite_type, true, sc->control_flags, avail_8bpp, avail_32bpp);
	}
	read_32bpp = sprite_avail.Any();
	if (sprite_avail.None()) {
		sprite_avail = sprite_loader.LoadSprite(sprite, file, file_pos, sprite_type, false, sc->control_flags, avail_8bpp, avail_32bpp);
		if (sprite_type == SpriteType::Normal && avail_32bpp.Any() && !encoder->Is32BppSupported() && sprite_avail.None()) {
			if (colours != nullptr || sc->cutout_texture != 0) {
				/* Cut and painted in 32bpp, from the grey's lightness, and
				 * only then made 8bpp: the palette's nearest to each pixel. */
				sprite_avail = sprite_loader.LoadSprite(sprite, file, file_pos, sprite_type, true, sc->control_flags, avail_8bpp, avail_32bpp);
				if (sc->cutout_texture != 0) CutOutTexture(sprite, sprite_avail, cutout_texture, sc->cutout_x, sc->cutout_y);
				if (colours != nullptr) PaintTrueColours(sprite, sprite_avail, *colours, true, false);
				for (ZoomLevel zoom : sprite_avail) Convert32bppTo8bpp(sprite[zoom]);
				painted = true;
			} else {
				/* No 8bpp available, try converting from 32bpp. */
				SpriteLoaderMakeIndexed make_indexed(sprite_loader);
				sprite_avail = make_indexed.LoadSprite(sprite, file, file_pos, sprite_type, true, sc->control_flags, sprite_avail, avail_32bpp);
			}
		}
	}

	if (sprite_avail.None() || sprite_type == SpriteType::MapGen) return sprite_avail;

	/* The texture cut out first, the colours over it, the green load over
	 * them: a load layer is green whole, and the empty vehicle it is told
	 * from is painted alike. */
	if (sc->cutout_texture != 0 && read_32bpp) CutOutTexture(sprite, sprite_avail, cutout_texture, sc->cutout_x, sc->cutout_y);
	if (colours != nullptr && !painted) PaintTrueColours(sprite, sprite_avail, *colours, read_32bpp, !encoder->Is32BppSupported());
	if (sc->green_load_empty != 0) DrawLoadGreen(sprite, sprite_avail, green_load_empty, green_whole);
	/* Moved by its set (SetShiftedSprite()): the levels made below follow. */
	if (sc->shift_x != 0 || sc->shift_y != 0) ShiftSpriteOffsets(sprite, sprite_avail, sc->shift_x, sc->shift_y);
	return sprite_avail;
}

static void *ReadSprite(const SpriteCache *sc, SpriteID id, SpriteType sprite_type, SpriteAllocator &allocator, SpriteEncoder *encoder)
{
	/* Use current blitter if no other sprite encoder is given. */
	if (encoder == nullptr) encoder = BlitterFactory::GetCurrentBlitter();

	assert(sprite_type != SpriteType::Recolour);
	assert(IsMapgenSpriteID(id) == (sprite_type == SpriteType::MapGen));
	assert(sc->type == sprite_type);

	Debug(sprite, 9, "Load sprite {}", id);

	SpriteLoader::SpriteCollection sprite;
	bool read_32bpp = false;
	ZoomLevels sprite_avail;
	if (sc->object_sprite != 0) {
		/* A vehicle drawn from its 3D object: made now, at 16x (three_d_vehicle_object.cpp). */
		sprite_avail = MakeThreeDVehicleObjectSprite(sc->object_sprite, sprite);
		read_32bpp = true;
		if (!encoder->Is32BppSupported()) {
			for (ZoomLevel zoom : sprite_avail) Convert32bppTo8bpp(sprite[zoom]);
		}
	} else {
		sprite_avail = LoadSpriteAsDrawn(sc, sprite_type, encoder, sprite, read_32bpp);
	}

	if (sprite_avail.None()) {
		if (sprite_type == SpriteType::MapGen) return nullptr;
		if (id == SPR_IMG_QUERY) UserError("Okay... something went horribly wrong. I couldn't load the fallback sprite. What should I do?");
		return (void*)GetRawSprite(SPR_IMG_QUERY, SpriteType::Normal, &allocator, encoder);
	}

	if (sprite_type == SpriteType::MapGen) {
		/* Ugly hack to work around the problem that the old landscape
		 *  generator assumes that those sprites are stored uncompressed in
		 *  the memory, and they are only read directly by the code, never
		 *  send to the blitter. So do not send it to the blitter (which will
		 *  result in a data array in the format the blitter likes most), but
		 *  extract the data directly and store that as sprite.
		 * Ugly: yes. Other solution: no. Blame the original author or
		 *  something ;) The image should really have been a data-stream
		 *  (so type = 0xFF basically). */
		const auto &root_sprite = sprite.Root();
		uint num = root_sprite.width * root_sprite.height;

		Sprite *s = allocator.Allocate<Sprite>(sizeof(*s) + num);
		s->width = root_sprite.width;
		s->height = root_sprite.height;
		s->x_offs = root_sprite.x_offs;
		s->y_offs = root_sprite.y_offs;

		SpriteLoader::CommonPixel *src = root_sprite.data;
		uint8_t *dest = reinterpret_cast<uint8_t *>(s->data);
		while (num-- > 0) {
			*dest++ = src->m;
			src++;
		}

		return s;
	}

	if (!ResizeSprites(sprite, sprite_avail, encoder)) {
		if (id == SPR_IMG_QUERY) UserError("Okay... something went horribly wrong. I couldn't resize the fallback sprite. What should I do?");
		return (void*)GetRawSprite(SPR_IMG_QUERY, SpriteType::Normal, &allocator, encoder);
	}

	if (sprite_type == SpriteType::Font && _font_zoom != ZoomLevel::Min) {
		/* Make ZoomLevel::Min the desired font zoom level. */
		sprite[ZoomLevel::Min] = sprite[_font_zoom];
	}

	return encoder->Encode(sprite_type, sprite, allocator);
}

/**
 * Let go of what this thread made sprites in (SpriteLoader::Sprite::AllocateData(), DownscaleMitchell()): hundreds of
 * megabytes after a big one -- a picture of 20 million pixels has its pixels at every level, and as floats twice for
 * the filter -- held till the game ends otherwise (Android killed the player's game at 3.2 GB).
 */
static void ReleaseSpriteMakingBuffers()
{
	SpriteLoader::Sprite::ReleaseBuffers();
	_mitchell = {};
}

/**
 * Make the sprite of a vehicle drawn from its 3D object ready for the sprite cache, off the main thread (the thread
 * of the pictures, ThreeDVehicleObjectSpriteStandIn()): its coarser levels (ResizeSprites()) and the blitter's form of
 * them (SpriteEncoder::Encode()) -- what ReadSprite() does on the main thread when a sprite is first drawn. For the
 * object's picture at 16x that was 33 ns a pixel on the rig (the levels with Mitchell's filter most of it), a score
 * of times that on the player's phone: seconds of the game standing for a big vehicle in a depot's window or a list
 * (TEMATA 444). The main thread only takes what was made (TakeThreeDVehicleObjectSpriteEncoded()).
 * @param sprite its pixels at the level made (FillObjectSprite())
 * @param avail that level
 * @param encoder the blitter it is for
 * @param[out] data,size the sprite as the cache keeps it
 * @return false: not made here -- a blitter of 8 bpp (its palette is the main thread's), or it cannot be resized;
 *         the main thread makes it as before
 */
bool EncodeThreeDObjectSpriteOffMainThread(SpriteLoader::SpriteCollection &sprite, ZoomLevels avail, SpriteEncoder *encoder, std::unique_ptr<std::byte[]> &data, size_t &size)
{
	bool made = false;
	if (encoder != nullptr && encoder->Is32BppSupported() && ResizeSprites(sprite, avail, encoder)) {
		UniquePtrSpriteAllocator allocator;
		encoder->Encode(SpriteType::Normal, sprite, allocator);
		data = std::move(allocator.data);
		size = allocator.size;
		made = data != nullptr;
	}
	ReleaseSpriteMakingBuffers();
	return made;
}

/**
 * Rig probe (testzoom8 sprite): the levels a sprite has in its file and what
 * the game makes of them -- the levels read, and for 16x, 8x and 4x the size
 * and the middle pixel as the loader hands them to the encoder. It tells the
 * 16x level of a set (zoom code 7, LoadSpriteV2()) from a doubled 8x one, and
 * the 8x the game makes from a 16x alone from a doubled 4x. The sprite is
 * read again from its file, as GetRawSprite() reads it; the cache is not
 * touched.
 * @param sprite the sprite
 * @return the description, one line
 */
std::string DescribeSpriteLevels(SpriteID sprite)
{
	if (sprite >= _spritecache.size()) return "neni";
	const SpriteCache *sc = GetSpriteCache(sprite);
	if (sc->file == nullptr || sc->type != SpriteType::Normal) return "neni obrazek";

	SpriteEncoder *encoder = BlitterFactory::GetCurrentBlitter();
	SpriteLoader::SpriteCollection coll;
	ZoomLevels avail;
	ZoomLevels avail_8bpp;
	ZoomLevels avail_32bpp;
	SpriteLoaderGrf loader(sc->file->GetContainerVersion());
	if (encoder->Is32BppSupported()) avail = loader.LoadSprite(coll, *sc->file, sc->file_pos, SpriteType::Normal, true, sc->control_flags, avail_8bpp, avail_32bpp);
	if (avail.None()) {
		avail = loader.LoadSprite(coll, *sc->file, sc->file_pos, SpriteType::Normal, false, sc->control_flags, avail_8bpp, avail_32bpp);
		if (avail.None() && avail_32bpp.Any() && !encoder->Is32BppSupported()) {
			SpriteLoaderMakeIndexed make_indexed(loader);
			avail = make_indexed.LoadSprite(coll, *sc->file, sc->file_pos, SpriteType::Normal, true, sc->control_flags, avail, avail_32bpp);
		}
	}

	auto levels = [](ZoomLevels set) {
		std::string s;
		for (ZoomLevel zoom : set) s += fmt::format("{}{}", s.empty() ? "" : ",", to_underlying(zoom));
		return s.empty() ? std::string("-") : s;
	};
	std::string out = fmt::format("z {} v souboru 32bpp {} 8bpp {} nacteno {}", sc->file->GetSimplifiedFilename(), levels(avail_32bpp), levels(avail_8bpp), levels(avail));
	if (avail.None() || !ResizeSprites(coll, avail, encoder)) return out + " nejde";
	for (ZoomLevel zoom = ZoomLevel::Min; zoom <= ZoomLevel::In4x; ++zoom) {
		const SpriteLoader::Sprite &s = coll[zoom];
		out += fmt::format(" {}:{}x{}", to_underlying(zoom), s.width, s.height);
		if (s.data == nullptr) {
			out += " bez pixelu";
		} else {
			const SpriteLoader::CommonPixel &p = s.data[static_cast<size_t>(s.height / 2) * s.width + s.width / 2];
			out += fmt::format(" stred {},{},{},{} m{}", p.r, p.g, p.b, p.a, p.m);
		}
	}
	return out;
}

/**
 * Rig probe (testzoom8 filtr): the 8x and the 4x the game makes of a 32bpp
 * sprite, read in 32bpp whatever the blitter (the rig's draws in 8bpp, where
 * no filter is used), with the filter the setting chooses: the size, the
 * middle pixel and the pixel at the left edge of the middle row.
 * @param sprite the sprite
 * @return the description, one line
 */
std::string DescribeSpriteFilter(SpriteID sprite)
{
	if (sprite >= _spritecache.size()) return "neni";
	const SpriteCache *sc = GetSpriteCache(sprite);
	if (sc->file == nullptr || sc->type != SpriteType::Normal) return "neni obrazek";
	SpriteLoader::SpriteCollection coll;
	ZoomLevels avail_8bpp;
	ZoomLevels avail_32bpp;
	SpriteLoaderGrf loader(sc->file->GetContainerVersion());
	ZoomLevels avail = loader.LoadSprite(coll, *sc->file, sc->file_pos, SpriteType::Normal, true, sc->control_flags, avail_8bpp, avail_32bpp);
	if (avail.None()) return "bez 32bpp";
	std::string out = fmt::format("{} z {}", _settings_client.gui.sprite_mitchell ? "mitchell" : "krabice", sc->file->GetSimplifiedFilename());
	if (!ResizeSprites(coll, avail, BlitterFactory::GetCurrentBlitter())) return out + " nejde";
	for (ZoomLevel zoom : {ZoomLevel::In8x, ZoomLevel::In4x}) {
		const SpriteLoader::Sprite &s = coll[zoom];
		if (s.data == nullptr) {
			out += fmt::format(" {}:bez pixelu", to_underlying(zoom));
			continue;
		}
		const SpriteLoader::CommonPixel &m = s.data[static_cast<size_t>(s.height / 2) * s.width + s.width / 2];
		const SpriteLoader::CommonPixel &e = s.data[static_cast<size_t>(s.height / 2) * s.width];
		out += fmt::format(" {}:{}x{} stred {},{},{},{} okraj {},{},{},{}", to_underlying(zoom), s.width, s.height, m.r, m.g, m.b, m.a, e.r, e.g, e.b, e.a);
	}
	return out;
}

struct GrfSpriteOffset {
	size_t file_pos = 0;
	SpriteCacheCtrlFlags control_flags{};
};

/** Map from sprite numbers to position in the GRF file. */
static std::map<uint32_t, GrfSpriteOffset> _grf_sprite_offsets;

/**
 * Get the file offset for a specific sprite in the sprite section of a GRF.
 * @param id ID of the sprite to look up.
 * @return Position of the sprite in the sprite section or SIZE_MAX if no such sprite is present.
 */
size_t GetGRFSpriteOffset(uint32_t id)
{
	return _grf_sprite_offsets.find(id) != _grf_sprite_offsets.end() ? _grf_sprite_offsets[id].file_pos : SIZE_MAX;
}

/**
 * Parse the sprite section of GRFs.
 * @param file The file to read the sprite offsets for.
 */
void ReadGRFSpriteOffsets(SpriteFile &file)
{
	_grf_sprite_offsets.clear();

	if (file.GetContainerVersion() >= 2) {
		/* Seek to sprite section of the GRF. */
		size_t data_offset = file.ReadDword();
		size_t old_pos = file.GetPos();
		file.SeekTo(data_offset, SEEK_CUR);

		GrfSpriteOffset offset{};

		/* Loop over all sprite section entries and store the file
		 * offset for each newly encountered ID. */
		SpriteID id, prev_id = 0;
		while ((id = file.ReadDword()) != 0) {
			if (id != prev_id) {
				_grf_sprite_offsets[prev_id] = offset;
				offset.file_pos = file.GetPos() - 4;
				offset.control_flags.Reset();
			}
			prev_id = id;
			uint length = file.ReadDword();
			if (length > 0) {
				SpriteComponents colour{file.ReadByte()};
				length--;
				if (length > 0) {
					uint8_t zoom = file.ReadByte();
					length--;
					if (colour.Any() && zoom == 0) { // ZoomLevel::Normal (normal zoom)
						offset.control_flags.Set((colour != SpriteComponent::Palette) ? SpriteCacheCtrlFlag::AllowZoomMin1x32bpp : SpriteCacheCtrlFlag::AllowZoomMin1xPal);
						offset.control_flags.Set((colour != SpriteComponent::Palette) ? SpriteCacheCtrlFlag::AllowZoomMin2x32bpp : SpriteCacheCtrlFlag::AllowZoomMin2xPal);
					}
					if (colour.Any() && zoom == 2) { // ZoomLevel::In2x (2x zoomed in)
						offset.control_flags.Set((colour != SpriteComponent::Palette) ? SpriteCacheCtrlFlag::AllowZoomMin2x32bpp : SpriteCacheCtrlFlag::AllowZoomMin2xPal);
					}
					if (colour.Any() && (zoom == 0 || zoom == 1 || zoom == 2)) { // a level of 4x (ZoomLevel::In4x) or coarser: 8x can be left out
						offset.control_flags.Set((colour != SpriteComponent::Palette) ? SpriteCacheCtrlFlag::AllowZoomMin4x32bpp : SpriteCacheCtrlFlag::AllowZoomMin4xPal);
					}
				}
			}
			file.SkipBytes(length);
		}
		if (prev_id != 0) _grf_sprite_offsets[prev_id] = offset;

		/* Continue processing the data section. */
		file.SeekTo(old_pos, SEEK_SET);
	}
}


/**
 * Load a real or recolour sprite.
 * @param load_index Global sprite index.
 * @param file GRF to load from.
 * @param file_sprite_id Sprite number in the GRF.
 * @return True if a valid sprite was loaded, false on any error.
 */
bool LoadNextSprite(SpriteID load_index, SpriteFile &file, uint file_sprite_id)
{
	size_t file_pos = file.GetPos();

	/* Read sprite header. */
	uint32_t num = file.GetContainerVersion() >= 2 ? file.ReadDword() : file.ReadWord();
	if (num == 0) return false;
	uint8_t grf_type = file.ReadByte();

	SpriteType type;
	SpriteCacheCtrlFlags control_flags;
	if (grf_type == 0xFF) {
		/* Some NewGRF files have "empty" pseudo-sprites which are 1
		 * byte long. Catch these so the sprites won't be displayed. */
		if (num == 1) {
			file.ReadByte();
			return false;
		}
		file_pos = file.GetPos();
		type = SpriteType::Recolour;
		file.SkipBytes(num);
	} else if (file.GetContainerVersion() >= 2 && grf_type == 0xFD) {
		if (num != 4) {
			/* Invalid sprite section include, ignore. */
			file.SkipBytes(num);
			return false;
		}
		/* It is not an error if no sprite with the provided ID is found in the sprite section. */
		auto iter = _grf_sprite_offsets.find(file.ReadDword());
		if (iter != _grf_sprite_offsets.end()) {
			file_pos = iter->second.file_pos;
			control_flags = iter->second.control_flags;
		} else {
			file_pos = SIZE_MAX;
		}
		type = SpriteType::Normal;
	} else {
		file.SkipBytes(7);
		type = SkipSpriteData(file, grf_type, num - 8) ? SpriteType::Normal : SpriteType::Invalid;
		/* Inline sprites are not supported for container version >= 2. */
		if (file.GetContainerVersion() >= 2) return false;
	}

	if (type == SpriteType::Invalid) return false;

	if (load_index >= MAX_SPRITES) {
		UserError("Tried to load too many sprites (#{}; max {})", load_index, MAX_SPRITES);
	}

	bool is_mapgen = IsMapgenSpriteID(load_index);

	if (is_mapgen) {
		if (type != SpriteType::Normal) UserError("Uhm, would you be so kind not to load a NewGRF that changes the type of the map generator sprites?");
		type = SpriteType::MapGen;
	}

	SpriteCache *sc = AllocateSpriteCache(load_index);
	sc->file = &file;
	sc->file_pos = file_pos;
	sc->length = num;
	sc->lru = 0;
	sc->id = file_sprite_id;
	sc->type = type;
	sc->warned = false;
	sc->control_flags = control_flags;
	sc->green_load_empty = 0;
	sc->true_colours = 0;
	sc->cutout_texture = 0;
	sc->shift_x = 0;
	sc->shift_y = 0;
	sc->object_sprite = 0;

	return true;
}


void DupSprite(SpriteID old_spr, SpriteID new_spr)
{
	SpriteCache *scnew = AllocateSpriteCache(new_spr); // may reallocate: so put it first
	SpriteCache *scold = GetSpriteCache(old_spr);

	scnew->file = scold->file;
	scnew->file_pos = scold->file_pos;
	scnew->ClearSpriteData();
	scnew->id = scold->id;
	scnew->type = scold->type;
	scnew->warned = false;
	scnew->control_flags = scold->control_flags;
	scnew->green_load_empty = 0;
	scnew->true_colours = scold->true_colours;
	scnew->cutout_texture = scold->cutout_texture;
	scnew->cutout_x = scold->cutout_x;
	scnew->cutout_y = scold->cutout_y;
	scnew->shift_x = scold->shift_x;
	scnew->shift_y = scold->shift_y;
	scnew->object_sprite = scold->object_sprite;
}

/**
 * Where a sprite of a vehicle drawn from its 3D object (SetThreeDVehicleObjectSprite()) lies, without making it when it
 * is not made yet (ThreeDVehicleObjectSpriteBounds()): the game asks for the bounds of every vehicle as it moves.
 * @param[out] bounds as VehicleSpriteSeq::GetBounds() takes them from a sprite
 * @return false: not such a sprite, or it is made (its own bounds then)
 */
bool GetThreeDObjectSpriteBounds(SpriteID sprite, Rect &bounds)
{
	if (sprite >= _spritecache.size()) return false;
	const SpriteCache *sc = GetSpriteCache(sprite);
	if (sc->object_sprite == 0 || sc->ptr != nullptr) return false;
	return ThreeDVehicleObjectSpriteBounds(sc->object_sprite, bounds);
}

/** Whether a sprite of a vehicle drawn from its 3D object is made (in the cache): one that may stand in for another (ThreeDVehicleObjectSpriteStandIn()). */
bool ThreeDObjectSpriteMade(SpriteID sprite)
{
	if (sprite >= _spritecache.size()) return false;
	const SpriteCache *sc = GetSpriteCache(sprite);
	return sc->object_sprite != 0 && sc->ptr != nullptr;
}

/**
 * Have a sprite of a vehicle drawn from its 3D object made in the background before it is drawn
 * (ThreeDVehicleObjectSpriteStandIn()); nothing for the other sprites, or one made already.
 */
void PrepareThreeDObjectSprite(SpriteID sprite)
{
	if (sprite >= _spritecache.size()) return;
	const SpriteCache *sc = GetSpriteCache(sprite);
	if (sc->object_sprite == 0 || sc->ptr != nullptr) return;
	ThreeDVehicleObjectSpriteStandIn(sc->object_sprite);
}

/**
 * Make a sprite the picture of a vehicle drawn from its 3D object (three_d_vehicle_object.h): no file, made when
 * it is read (MakeThreeDVehicleObjectSprite()), and made again when the cache has let it go.
 * @param sprite the sprite to make (AllocateDerivedSpriteID())
 * @param request what to draw, counted from 1
 * @return whether it was made
 */
bool SetThreeDVehicleObjectSprite(SpriteID sprite, uint32_t request)
{
	if (sprite == 0 || request == 0) return false;
	SpriteCache *sc = AllocateSpriteCache(sprite);
	sc->file = nullptr;
	sc->file_pos = 1; // SpriteExists()
	sc->ClearSpriteData();
	sc->length = 0;
	sc->lru = 0;
	sc->id = 0;
	sc->type = SpriteType::Normal;
	sc->warned = false;
	sc->control_flags = {};
	sc->green_load_empty = 0;
	sc->true_colours = 0;
	sc->cutout_texture = 0;
	sc->shift_x = 0;
	sc->shift_y = 0;
	sc->object_sprite = request;
	return true;
}

/**
 * Make a sprite a load cut out of a texture: the picture 'stencil' over again
 * with every pixel of it taken from 'texture' -- its alpha the stencil's
 * times the texture's, its colour the texture's times the stencil's as a
 * shading (white as it is, darker shaded), its mask index the stencil's --
 * the texture taken from x, y on and round again at its edges, so one
 * texture serves every heap of a cargo and no two heaps need look alike
 * (CutOutTexture(), the colleague's point 10). Made when the sprite is read.
 * @param sprite the sprite to make
 * @param stencil the picture of the load's shape and shading
 * @param texture the picture of the cargo, any size
 * @param x where in the texture the cut starts, in pixels of the normal zoom
 * @param y and down
 * @return whether it was made: both must be pictures read from a file
 */
bool SetCutoutSprite(SpriteID sprite, SpriteID stencil, SpriteID texture, int16_t x, int16_t y)
{
	if (stencil >= _spritecache.size() || texture >= _spritecache.size()) return false;
	const SpriteCache *scs = GetSpriteCache(stencil);
	const SpriteCache *sct = GetSpriteCache(texture);
	if (scs->file == nullptr || scs->type != SpriteType::Normal || sct->file == nullptr || sct->type != SpriteType::Normal) return false;

	DupSprite(stencil, sprite);
	SpriteCache *sc = GetSpriteCache(sprite);
	sc->cutout_texture = texture;
	sc->cutout_x = x;
	sc->cutout_y = y;
	return true;
}

/**
 * Make a sprite a picture moved by its set: 'original' over again with its
 * offsets moved by dx and dy (ShiftSpriteOffsets(), the colleague's word: the
 * same pixels with another alignment, as a cart pushed is the cart pulled
 * from the direction four on). Made when the sprite is read; a picture
 * already cut out or moved keeps that and is moved further.
 * @param sprite the sprite to make
 * @param original the picture
 * @param dx how far to the right, in sixteenths of a pixel of the normal zoom
 * @param dy and down
 * @return whether it was made: the original must be a picture read from a file
 */
bool SetShiftedSprite(SpriteID sprite, SpriteID original, int16_t dx, int16_t dy)
{
	if (original >= _spritecache.size()) return false;
	const SpriteCache *sco = GetSpriteCache(original);
	if (sco->file == nullptr || sco->type != SpriteType::Normal) return false;

	DupSprite(original, sprite);
	SpriteCache *sc = GetSpriteCache(sprite);
	sc->green_load_empty = sco->green_load_empty;
	sc->shift_x = static_cast<int16_t>(sc->shift_x + dx);
	sc->shift_y = static_cast<int16_t>(sc->shift_y + dy);
	return true;
}

/** Where the next sprite made from others goes (AllocateDerivedSpriteID()); 0 until the first. */
static SpriteID _derived_next = 0;

/**
 * A sprite number for a picture made from others -- a vehicle in colours,
 * a load cut out of a texture -- after the last sprite the game and its sets
 * have read. One counter for all of them, so none takes another's.
 * @return the number, or 0 when there is no room
 */
SpriteID AllocateDerivedSpriteID()
{
	if (_derived_next == 0) _derived_next = GetMaxSpriteID();
	if (_derived_next >= MAX_SPRITES) return 0;
	return _derived_next++;
}

/**
 * Make a sprite a vehicle's picture in the colours of its set: the picture
 * 'original' over again, with the pixels of each detail the colours paint in
 * its colour (PaintTrueColours()), made when the sprite is read
 * (ReadSprite()). A loaded vehicle with its load drawn green stays one.
 * @param sprite the sprite to make
 * @param original the picture as the set draws it
 * @param colours the colours (InternTrueColourSet())
 * @return whether it was made: only a picture read from a file can be
 */
bool SetTrueColourSprite(SpriteID sprite, SpriteID original, uint16_t colours)
{
	if (original >= _spritecache.size()) return false;
	const SpriteCache *sco = GetSpriteCache(original);
	if (sco->file == nullptr || sco->type != SpriteType::Normal) return false;
	const SpriteID green_load_empty = sco->green_load_empty;

	DupSprite(original, sprite);
	SpriteCache *sc = GetSpriteCache(sprite);
	sc->green_load_empty = green_load_empty;
	sc->true_colours = colours;
	return true;
}

/**
 * Make a sprite the picture of a loaded vehicle with its load drawn green: the
 * picture 'full' over again, where every pixel that differs from 'empty' --
 * the same vehicle empty -- is drawn in the leaf greens of the palette, the
 * light parts light and the dark dark. The coal of a coal truck so becomes
 * marijuana, in any base set, while its black tyres, which the empty truck
 * has too, stay black. Made when the sprite is read (ReadSprite()).
 * @param sprite the sprite to make
 * @param full the loaded vehicle
 * @param empty the same vehicle empty
 */
void SetGreenLoadSprite(SpriteID sprite, SpriteID full, SpriteID empty)
{
	DupSprite(full, sprite);
	GetSpriteCache(sprite)->green_load_empty = empty;
}

/**
 * Make a sprite a set's load drawn on its own green: the picture 'layer' over
 * again with every pixel of it in the leaf greens, the light parts light and
 * the dark dark -- the rule of SetGreenLoadSprite() with nothing to leave out,
 * since a load layer is load and nothing else (GreenLayerSprite()).
 * @param sprite the sprite to make
 * @param layer the load layer
 */
void SetGreenLayerSprite(SpriteID sprite, SpriteID layer)
{
	DupSprite(layer, sprite);
	GetSpriteCache(sprite)->green_load_empty = GREEN_LOAD_WHOLE;
}

/**
 * For the rig: read a green-load sprite (SetGreenLoadSprite()) the way the
 * game does and count what it draws green, and what it draws at all.
 * @param sprite the sprite
 * @return pixels drawn green and pixels drawn, over all zoom levels read; nought for any other sprite
 */
std::pair<uint, uint> GreenLoadPixels(SpriteID sprite)
{
	const SpriteCache *sc = GetSpriteCache(sprite);
	if (sc->green_load_empty == 0 || sc->file == nullptr) return {0, 0};
	SpriteEncoder *encoder = BlitterFactory::GetCurrentBlitter();
	bool whole = sc->green_load_empty == GREEN_LOAD_WHOLE;
	SpriteCollMap<LoadedSpriteCopy> empty;
	if (!whole) empty = ReadGreenLoadEmpty(GetSpriteCache(sc->green_load_empty), SpriteType::Normal, encoder);

	SpriteLoader::SpriteCollection full;
	ZoomLevels avail;
	ZoomLevels avail_8bpp;
	ZoomLevels avail_32bpp;
	SpriteLoaderGrf loader(sc->file->GetContainerVersion());
	/* A set's load layer may be drawn in 32bpp only, and the rig runs with no
	 * blitter that takes it: asked for whatever the file has, 32bpp first. */
	if (encoder->Is32BppSupported() || whole) avail = loader.LoadSprite(full, *sc->file, sc->file_pos, SpriteType::Normal, true, sc->control_flags, avail_8bpp, avail_32bpp);
	if (avail.None()) avail = loader.LoadSprite(full, *sc->file, sc->file_pos, SpriteType::Normal, false, sc->control_flags, avail_8bpp, avail_32bpp);

	uint drawn = 0;
	for (ZoomLevel zoom : avail) {
		const SpriteLoader::Sprite &f = full[zoom];
		for (size_t i = 0; i < static_cast<size_t>(f.width) * f.height; i++) {
			if (f.data[i].a != 0 || f.data[i].m != 0) drawn++;
		}
	}
	return {DrawLoadGreen(full, avail, empty, whole), drawn};
}

/**
 * For the rig: read a vehicle's picture in colours (SetTrueColourSprite())
 * the way the game does, in 32bpp whatever the blitter, and tell what it
 * paints: the picture it is made from, the pixels painted at the largest zoom
 * level, and the colours they come out in, the commonest first.
 * @param sprite the sprite
 * @return the description, one line
 */
std::string DescribeTrueColourSprite(SpriteID sprite)
{
	if (sprite >= _spritecache.size()) return "neni";
	const SpriteCache *sc = GetSpriteCache(sprite);
	if ((sc->true_colours == 0 && sc->cutout_texture == 0 && sc->shift_x == 0 && sc->shift_y == 0) || sc->file == nullptr) return "bez barev";
	SpriteCollMap<LoadedSpriteCopy> cutout_texture;
	if (sc->cutout_texture != 0) cutout_texture = ReadGreenLoadEmpty(GetSpriteCache(sc->cutout_texture), SpriteType::Normal, BlitterFactory::GetCurrentBlitter(), nullptr, true);

	SpriteLoader::SpriteCollection coll;
	ZoomLevels avail;
	ZoomLevels avail_8bpp;
	ZoomLevels avail_32bpp;
	SpriteLoaderGrf loader(sc->file->GetContainerVersion());
	avail = loader.LoadSprite(coll, *sc->file, sc->file_pos, SpriteType::Normal, true, sc->control_flags, avail_8bpp, avail_32bpp);
	bool bpp32 = avail.Any();
	if (!bpp32) avail = loader.LoadSprite(coll, *sc->file, sc->file_pos, SpriteType::Normal, false, sc->control_flags, avail_8bpp, avail_32bpp);
	if (avail.None()) return "nejde precist";

	ZoomLevel top = ZoomLevel::Min;
	while (!avail.Test(top)) ++top;
	ZoomLevels one{top};
	const SpriteLoader::Sprite &s = coll[top];
	const size_t n = static_cast<size_t>(s.width) * s.height;
	uint cut = sc->cutout_texture != 0 && bpp32 ? CutOutTexture(coll, one, cutout_texture, sc->cutout_x, sc->cutout_y) : 0;
	/* A painted pixel is its colour and no longer a mask index; a cut one
	 * counts as painted too, since it has a colour of its own now. */
	std::vector<uint8_t> masked(n);
	for (size_t i = 0; i < n; i++) masked[i] = sc->cutout_texture != 0 ? (s.data[i].a != 0 ? 1 : 0) : s.data[i].m;
	uint painted = sc->true_colours != 0 ? PaintTrueColours(coll, one, GetTrueColourSet(sc->true_colours), bpp32, false) : 0;
	if (sc->true_colours == 0) painted = cut;
	if (sc->shift_x != 0 || sc->shift_y != 0) ShiftSpriteOffsets(coll, one, sc->shift_x, sc->shift_y);

	std::map<uint32_t, uint> counts;
	for (size_t i = 0; i < n; i++) {
		const SpriteLoader::CommonPixel &p = s.data[i];
		if (masked[i] != 0 && (p.m == 0 || sc->cutout_texture != 0) && p.a != 0) counts[p.r << 16 | p.g << 8 | p.b]++;
	}
	std::vector<std::pair<uint, uint32_t>> order;
	for (const auto &[rgb, n] : counts) order.emplace_back(n, rgb);
	std::ranges::sort(order, std::greater{});

	std::string out = fmt::format("z {} zoom {} {}{}{} sada {} natreno {} px", sc->id, to_underlying(top), bpp32 ? "32bpp" : "8bpp",
			sc->cutout_texture != 0 ? fmt::format(" vystrizeno z {} od {},{} {} px", GetSpriteCache(sc->cutout_texture)->id, sc->cutout_x, sc->cutout_y, cut) : "",
			sc->shift_x != 0 || sc->shift_y != 0 ? fmt::format(" posun {},{} ofs {},{}", sc->shift_x, sc->shift_y, s.x_offs, s.y_offs) : "", sc->true_colours, painted);
	for (size_t i = 0; i < std::min<size_t>(3, order.size()); i++) out += fmt::format(" #{:06X}:{}", order[i].second, order[i].first);
	return out;
}

/**
 * Delete entries from the sprite cache to remove the requested number of bytes.
 * Sprite data is removed in order of LRU values.
 * The total number of bytes removed may be larger than the number requested.
 * @param to_remove Requested number of bytes to remove.
 */
static void DeleteEntriesFromSpriteCache(size_t to_remove)
{
	const size_t initial_in_use = _spritecache_bytes_used;

	struct SpriteInfo {
		uint32_t lru;
		SpriteID id;
		size_t size;

		bool operator<(const SpriteInfo &other) const
		{
			return this->lru < other.lru;
		}
	};

	std::vector<SpriteInfo> candidates; // max heap, ordered by LRU
	size_t candidate_bytes = 0;         // total bytes that would be released when clearing all sprites in candidates

	auto push = [&](SpriteInfo info) {
		candidates.push_back(info);
		std::push_heap(candidates.begin(), candidates.end());
		candidate_bytes += info.size;
	};

	auto pop = [&]() {
		candidate_bytes -= candidates.front().size;
		std::pop_heap(candidates.begin(), candidates.end());
		candidates.pop_back();
	};

	SpriteID i = 0;
	for (; i != static_cast<SpriteID>(_spritecache.size()) && candidate_bytes < to_remove; i++) {
		const SpriteCache *sc = GetSpriteCache(i);
		if (sc->ptr != nullptr) {
			push({ sc->lru, i, sc->length });
			if (candidate_bytes >= to_remove) break;
		}
	}
	/* candidates now contains enough bytes to meet to_remove.
	 * only sprites with LRU values <= the maximum (i.e. the top of the heap) need to be considered */
	for (; i != static_cast<SpriteID>(_spritecache.size()); i++) {
		const SpriteCache *sc = GetSpriteCache(i);
		if (sc->ptr != nullptr && sc->lru <= candidates.front().lru) {
			push({ sc->lru, i, sc->length });
			while (!candidates.empty() && candidate_bytes - candidates.front().size >= to_remove) {
				pop();
			}
		}
	}

	for (const auto &it : candidates) {
		SpriteCache *sc = GetSpriteCache(it.id);
		sc->ClearSpriteData();
		sc->dropped = true;
		_sprite_churn.dropped++;
		_sprite_churn.dropped_bytes += it.size;
	}

	Debug(sprite, 3, "DeleteEntriesFromSpriteCache, deleted: {}, freed: {}, in use: {} --> {}, requested: {}",
			candidates.size(), candidate_bytes, initial_in_use, _spritecache_bytes_used, to_remove);
}

/** A sprite whose reading took this long, tenths of a millisecond, is not let go of for its age while there is room (IncreaseSpriteLRU()). */
static constexpr uint16_t SPRITE_DEAR_TENTHS = 40;

/** After how many half minutes a sprite not drawn is let go of (IncreaseSpriteLRU()): four minutes; 0 never. The rig: 'test3d sprityvek <n>'. */
size_t _sprite_age_marks = 8;

void IncreaseSpriteLRU()
{
	/* The player's sprite memory (gui.sprite_cache_size_mb) is given for a
	 * 32bpp blitter; an 8bpp one keeps a byte per pixel, a quarter. */
	int bpp = BlitterFactory::GetCurrentBlitter()->GetScreenDepth();
	size_t target_size = (bpp > 0 ? static_cast<size_t>(_settings_client.gui.sprite_cache_size_mb) * bpp / 32 : 1) * 1024 * 1024;
	if (_spritecache_bytes_used > target_size) {
		DeleteEntriesFromSpriteCache(_spritecache_bytes_used - target_size + 512 * 1024);
	}

	/* The sprites not drawn for a few minutes let go of, under the limit too: the cache only grew as the player went
	 * about the map -- 1861 MB of its 2048 after two hours, the biggest thing the game held when the phone ended it
	 * for its memory (the player's logs of 15. 11., build #369: the process 5.3 GB, "LOW_MEMORY"). One wanted again
	 * is read again (GetRawSprite()). The counter of uses as it stood every half a minute tells which were not used
	 * since. */
	extern size_t _sprite_age_marks;
	const size_t MARKS = _sprite_age_marks;
	static std::deque<uint32_t> marks;
	static auto last_mark = std::chrono::steady_clock::now();
	if (const auto now = std::chrono::steady_clock::now(); now - last_mark >= std::chrono::seconds(30)) {
		last_mark = now;
		marks.push_back(_sprite_lru_counter);
		if (MARKS > 0 && marks.size() > MARKS) {
			while (marks.size() > MARKS + 1) marks.pop_front();
			const uint32_t before = marks.front();
			marks.pop_front();
			size_t count = 0, bytes = 0, kept_dear = 0;
			/* One dear to read again (SPRITE_DEAR_TENTHS) kept while the memory is under three quarters of the player's
			 * size: the player's diary of 18. 11., back at z5 after some minutes elsewhere, 21.7 s of 45 minutes reading
			 * again what was let go of, up to 2.4 s in 5 s (14 ms a sprite on the phone). Over it they go too. */
			const bool room = _spritecache_bytes_used < target_size / 4 * 3;
			for (SpriteCache &sc : _spritecache) {
				if (sc.ptr == nullptr || sc.lru >= before || sc.type != SpriteType::Normal) continue;
				if (room && sc.load_tenths >= SPRITE_DEAR_TENTHS) {
					kept_dear++;
					continue;
				}
				bytes += sc.length;
				count++;
				sc.ClearSpriteData();
				sc.dropped = true;
				_sprite_churn.dropped++;
				_sprite_churn.dropped_bytes += sc.length;
			}
			if (count > 0 || kept_dear > 0) Debug(sprite, 1, "Sprites not drawn for four minutes let go of: {}, {:.1f} MB; kept as dear to read again {}; held {:.1f} MB", count, bytes / (1024.0 * 1024.0), kept_dear, _spritecache_bytes_used / (1024.0 * 1024.0));
		}
	}

	if (_sprite_lru_counter >= 0xC0000000) {
		Debug(sprite, 3, "Fixing lru {}, inuse={}", _sprite_lru_counter, _spritecache_bytes_used);

		for (SpriteCache &sc : _spritecache) {
			if (sc.ptr != nullptr) {
				if (sc.lru > 0x80000000) {
					sc.lru -= 0x80000000;
				} else {
					sc.lru = 0;
				}
			}
		}
		_sprite_lru_counter -= 0x80000000;
		marks.clear(); // the counter stepped back: the marks of before tell nothing
	}
}

void SpriteCache::ClearSpriteData()
{
	_spritecache_bytes_used -= this->length;
	this->ptr.reset();
}

void *UniquePtrSpriteAllocator::AllocatePtr(size_t size)
{
	this->data = std::make_unique<std::byte[]>(size);
	this->size = size;
	return this->data.get();
}

/**
 * Handles the case when a sprite of different type is requested than is present in the SpriteCache.
 * For SpriteType::Font sprites, it is normal. In other cases, default sprite is loaded instead.
 * @param sprite ID of loaded sprite
 * @param requested requested sprite type
 * @param sc the currently known sprite cache for the requested sprite
 * @param allocator Callback that provides the memory when loading sprites.
 * @param encoder Sprite encoder to use. Set to nullptr to use the currently active blitter.
 * @return fallback sprite
 * @note this function will do UserError() in the case the fallback sprite isn't available
 */
static void *HandleInvalidSpriteRequest(SpriteID sprite, SpriteType requested, SpriteCache *sc, SpriteAllocator *allocator, SpriteEncoder *encoder)
{
	static const std::string_view sprite_types[] = {
		"normal",        // SpriteType::Normal
		"map generator", // SpriteType::MapGen
		"character",     // SpriteType::Font
		"recolour",      // SpriteType::Recolour
	};

	SpriteType available = sc->type;
	if (requested == SpriteType::Font && available == SpriteType::Normal) {
		if (sc->ptr == nullptr) sc->type = SpriteType::Font;
		return GetRawSprite(sprite, sc->type, allocator, encoder);
	}

	uint8_t warning_level = sc->warned ? 6 : 0;
	sc->warned = true;
	Debug(sprite, warning_level, "Tried to load {} sprite #{} as a {} sprite. Probable cause: NewGRF interference", sprite_types[static_cast<uint8_t>(available)], sprite, sprite_types[static_cast<uint8_t>(requested)]);

	switch (requested) {
		case SpriteType::Normal:
			if (sprite == SPR_IMG_QUERY) UserError("Uhm, would you be so kind not to load a NewGRF that makes the 'query' sprite a non-normal sprite?");
			[[fallthrough]];
		case SpriteType::Font:
			return GetRawSprite(SPR_IMG_QUERY, SpriteType::Normal, allocator, encoder);
		case SpriteType::Recolour:
			if (sprite == PALETTE_TO_DARK_BLUE) UserError("Uhm, would you be so kind not to load a NewGRF that makes the 'PALETTE_TO_DARK_BLUE' sprite a non-remap sprite?");
			return GetRawSprite(PALETTE_TO_DARK_BLUE, SpriteType::Recolour, allocator, encoder);
		case SpriteType::MapGen:
			/* this shouldn't happen, overriding of SpriteType::MapGen sprites is checked in LoadNextSprite()
			 * (the only case the check fails is when these sprites weren't even loaded...) */
		default:
			NOT_REACHED();
	}
}

/**
 * Reads a sprite (from disk or sprite cache).
 * If the sprite is not available or of wrong type, a fallback sprite is returned.
 * @param sprite Sprite to read.
 * @param type Expected sprite type.
 * @param allocator Allocator function to use. Set to nullptr to use the usual sprite cache.
 * @param encoder Sprite encoder to use. Set to nullptr to use the currently active blitter.
 * @return Sprite raw data
 */
void *GetRawSprite(SpriteID sprite, SpriteType type, SpriteAllocator *allocator, SpriteEncoder *encoder)
{
	assert(type != SpriteType::MapGen || IsMapgenSpriteID(sprite));
	assert(type < SpriteType::Invalid);

	if (!SpriteExists(sprite)) {
		Debug(sprite, 1, "Tried to load non-existing sprite #{}. Probable cause: Wrong/missing NewGRFs", sprite);

		/* SPR_IMG_QUERY is a BIG FAT RED ? */
		sprite = SPR_IMG_QUERY;
	}

	SpriteCache *sc = GetSpriteCache(sprite);

	if (sc->type != type) return HandleInvalidSpriteRequest(sprite, type, sc, allocator, encoder);

	if (allocator == nullptr && encoder == nullptr) {
		/* Load sprite into/from spritecache */

		/* Update LRU */
		sc->lru = ++_sprite_lru_counter;

		/* Held made for a coarser zoom than it is drawn at (GetSpriteAtZoom()): read again with the finer levels. Here
		 * and not by the caller, so a sprite drawn in another's place (a 3D vehicle's stand-in, the query sprite) is
		 * read so too. */
		bool finer = false;
		if (sc->ptr != nullptr && _sprite_load_zoom < sc->levels_from) {
			sc->ClearSpriteData();
			finer = true;
		}

		/* Load the sprite, if it is not loaded, yet */
		if (sc->ptr == nullptr) {
			/* A vehicle's 3D object not made yet: made in the background, another drawn till then and not kept so
			 * (three_d_vehicle_object.cpp). */
			if (sc->object_sprite != 0) {
				const SpriteID stand_in = ThreeDVehicleObjectSpriteStandIn(sc->object_sprite);
				if (stand_in != 0) return GetRawSprite(stand_in, type, allocator, encoder);
			}
			UniquePtrSpriteAllocator cache_allocator;
			const auto started = std::chrono::steady_clock::now();
			bool made_off_main = false;
			bool read_from_file = false;
			sc->levels_from = ZoomLevel::Min;
			if (sc->type == SpriteType::Recolour) {
				ReadRecolourSprite(*sc->file, sc->file_pos, sc->length, cache_allocator);
			} else if (sc->object_sprite != 0 && TakeThreeDVehicleObjectSpriteEncoded(sc->object_sprite, BlitterFactory::GetCurrentBlitter(), cache_allocator.data, cache_allocator.size)) {
				/* A vehicle's 3D object made ready by the thread of the pictures (EncodeThreeDObjectSpriteOffMainThread()). */
				made_off_main = true;
			} else {
				/* Read from its file: its levels as far as the zoom it is read for (ResizeSprites()). */
				const bool levelled = type == SpriteType::Normal && sc->object_sprite == 0;
				_sprite_levels_wanted = levelled ? (_sprite_load_zoom != ZoomLevel::End ? _sprite_load_zoom : _sprite_view_zoom) : ZoomLevel::Min;
				ReadSprite(sc, sprite, type, cache_allocator, nullptr);
				sc->levels_from = _sprite_levels_root != ZoomLevel::Min ? _sprite_levels_root : ZoomLevel::Min;
				_sprite_levels_wanted = _sprite_levels_root = ZoomLevel::Min;
				read_from_file = true;
			}
			sc->ptr = std::move(cache_allocator.data);
			sc->length = static_cast<uint32_t>(cache_allocator.size);
			_spritecache_bytes_used += sc->length;
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
			sc->load_tenths = static_cast<uint16_t>(std::clamp(ms * 10.0, 0.0, 65535.0));
			if (sc->object_sprite != 0 && !made_off_main) {
				_object_sprites_made.made++;
				_object_sprites_made.ms += ms;
				if (ms > _object_sprites_made.longest_ms) {
					_object_sprites_made.longest_ms = ms;
					_object_sprites_made.longest_bytes = sc->length;
				}
			}
			if (finer) {
				_sprite_reads.finer++;
				_sprite_reads.finer_ms += ms;
			} else if (read_from_file && !sc->dropped) {
				_sprite_reads.first++;
				_sprite_reads.first_ms += ms;
			}
			if (sc->dropped) {
				sc->dropped = false;
				_sprite_churn.reloaded++;
				_sprite_churn.reload_ms += ms;
				auto &slow = _sprite_churn.slowest;
				auto least = std::ranges::min_element(slow, {}, [](const auto &e) { return std::get<0>(e); });
				if (ms > std::get<0>(*least)) *least = {ms, sprite, sc->length};
			}
		}

		return static_cast<void *>(sc->ptr.get());
	} else {
		/* Do not use the spritecache, but a different allocator. */
		return ReadSprite(sc, sprite, type, *allocator, encoder);
	}
}

/**
 * A sprite to be drawn at a zoom (DrawSprite(), DrawSpriteViewport()): read with its levels as far as that zoom when it
 * is not held (ResizeSprites()), and read again when it is held made for a coarser zoom only. The map's zoom is kept
 * for the sprites read without a zoom (the sizes of what is drawn, GetSprite()).
 * @param sprite the sprite
 * @param zoom the zoom it is drawn at
 * @return the sprite
 */
const Sprite *GetSpriteAtZoom(SpriteID sprite, ZoomLevel zoom)
{
	AutoRestoreBackup load_zoom(_sprite_load_zoom, zoom);
	return GetSprite(sprite, SpriteType::Normal);
}

/**
 * The zoom the map was last drawn at, for the sprites read without a zoom (GetSpriteAtZoom()).
 * @param zoom the zoom of a view of the map being drawn
 */
void NoteSpriteViewZoom(ZoomLevel zoom)
{
	_sprite_view_zoom = zoom;
}

void GfxInitSpriteMem()
{
	/* Reset the spritecache 'pool' */
	_spritecache.clear();
	_spritecache.shrink_to_fit();

	_sprite_files.clear();
	_spritecache_bytes_used = 0;

	/* The pictures made in colours and the loads cut out of textures were
	 * made from sprites now gone. */
	_derived_next = 0;
	ResetTrueColourSprites();
	ResetCutoutSprites();
	ResetShiftedSprites();
	ResetThreeDVehicleObjectSprites();
	ForgetTurnedSpritePictures();
	ForgetThreeDSpriteShapes();
}

/**
 * Remove all encoded sprites from the sprite cache without
 * discarding sprite location information.
 */
void GfxClearSpriteCache()
{
	/* Clear sprite ptr for all cached items */
	for (SpriteCache &sc : _spritecache) {
		if (sc.ptr != nullptr) sc.ClearSpriteData();
	}

	VideoDriver::GetInstance()->ClearSystemSprites();
	/* The turned view's picture of the ground was drawn from them. */
	ResetTurnedGround();
}

/**
 * The 16x level of a sprite as its file has it, not through the blitter: for
 * the 3D's buildings (three_d.h), whose depth and normals are sprites too.
 * @param sprite the sprite
 * @param[out] pixels its pixels, Colour::data, row by row
 * @param[out] width,height its size
 * @param[out] x_offs,y_offs its offsets
 * @return whether the sprite has a 32bpp level of 16x
 */
/**
 * Read a sprite's pixels from its file as the game draws them, every zoom level
 * it has (LoadSpriteAsDrawn(): the colours of its set painted on, its load, its
 * shift): the 32bpp ones when it has them, else the 8bpp ones with the palette
 * index in m (the 3D likeness of a vehicle, three_d_vehicle.cpp). The data of
 * the collection lives until the next sprite is read this way.
 * @param sprite the sprite
 * @param[out] collection its levels
 * @param[out] is_32bpp whether the levels are 32bpp
 * @return the levels read, none when the sprite cannot be read
 */
ZoomLevels ReadRawSprite(SpriteID sprite, SpriteLoader::SpriteCollection &collection, bool &is_32bpp)
{
	is_32bpp = false;
	if (!SpriteExists(sprite)) return {};
	const SpriteCache *sc = GetSpriteCache(sprite);
	if (sc->object_sprite != 0) {
		is_32bpp = true;
		return MakeThreeDVehicleObjectSprite(sc->object_sprite, collection);
	}
	if (sc->file == nullptr || sc->type != SpriteType::Normal || sc->file_pos == SIZE_MAX) return {};

	return LoadSpriteAsDrawn(sc, SpriteType::Normal, BlitterFactory::GetCurrentBlitter(), collection, is_32bpp);
}

bool ReadRawSprite16x(SpriteID sprite, std::vector<uint32_t> &pixels, int &width, int &height, int &x_offs, int &y_offs)
{
	if (!SpriteExists(sprite)) return false;
	const SpriteCache *sc = GetSpriteCache(sprite);
	if (sc->file == nullptr || sc->type != SpriteType::Normal || sc->file_pos == SIZE_MAX) return false;

	SpriteLoaderGrf loader(sc->file->GetContainerVersion());
	SpriteLoader::SpriteCollection collection;
	ZoomLevels avail_8bpp, avail_32bpp;
	ZoomLevels loaded = loader.LoadSprite(collection, *sc->file, sc->file_pos, SpriteType::Normal, true, sc->control_flags, avail_8bpp, avail_32bpp);
	if (!loaded.Test(ZoomLevel::In16x)) return false;

	const SpriteLoader::Sprite &s = collection[ZoomLevel::In16x];
	width = s.width;
	height = s.height;
	x_offs = s.x_offs;
	y_offs = s.y_offs;
	pixels.resize(static_cast<size_t>(width) * height);
	for (size_t i = 0; i < pixels.size(); i++) {
		pixels[i] = Colour(s.data[i].r, s.data[i].g, s.data[i].b, s.data[i].a).data;
	}
	return true;
}

/**
 * Remove all encoded font sprites from the sprite cache without
 * discarding sprite location information.
 */
void GfxClearFontSpriteCache()
{
	/* Clear sprite ptr for all cached font items */
	for (SpriteCache &sc : _spritecache) {
		if (sc.type == SpriteType::Font && sc.ptr != nullptr) sc.ClearSpriteData();
	}
}

/* static */ thread_local SpriteCollMap<ReusableBuffer<SpriteLoader::CommonPixel>> SpriteLoader::Sprite::buffer;
