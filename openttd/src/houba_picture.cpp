/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file houba_picture.cpp Pictures of the Houba coin in its windows (the player, 1. 1. 2027: "peněženka , a hra kde se
 * sází, vybírá houba, , přikladam banery s posunutym textem kdyby ikonka někde překažela , ikonku, znak 🍄adresař
 * houba."): PNG files of baseset/decouple/houba/ read once, made the size they are drawn at and kept as a sprite of the
 * blitter there is (made anew for another size or blitter). A blitter of 8 bpp, or no file: nothing drawn, the window
 * as it was.
 */

#include "stdafx.h"
#include "houba_picture.h"
#include "fileio_func.h"
#include "gfx_func.h"
#include "blitter/factory.hpp"
#include "spritecache.h"
#include "spriteloader/spriteloader.hpp"
#include "zoom_func.h"
#include "window_gui.h"
#include <filesystem>
#include <fstream>
#ifdef WITH_PNG
#	include <png.h>
#endif

#include "safeguards.h"

bool EncodeThreeDObjectSpriteOffMainThread(SpriteLoader::SpriteCollection &sprite, ZoomLevels avail, SpriteEncoder *encoder, std::unique_ptr<std::byte[]> &data, size_t &size);
void DrawRawSprite(const Sprite *sprite, int x, int y);

/** A picture: its pixels as read, and the sprite of it last drawn. */
struct HoubaPictureCache {
	bool read = false;                   ///< the file tried
	int w = 0, h = 0;                    ///< its size, 0 none
	std::vector<uint8_t> rgba;           ///< its pixels, 4 bytes each
	std::unique_ptr<std::byte[]> sprite; ///< the sprite as last made, nullptr none
	int sw = 0, sh = 0;                  ///< the size it was made at
	const SpriteEncoder *encoder = nullptr; ///< and for which blitter
};

static std::array<HoubaPictureCache, to_underlying(HoubaPicture::End)> _pictures;

/** The file of a picture, in baseset/decouple/houba/. */
static const char *PictureFile(HoubaPicture p)
{
	switch (p) {
		case HoubaPicture::Banner: return "houba-banner.png";
		case HoubaPicture::BannerForIcon: return "houba-banner-ikona.png";
		default: return "houba-logo.png";
	}
}

/** The picture read (once). */
static HoubaPictureCache &Picture(HoubaPicture p)
{
	HoubaPictureCache &c = _pictures[to_underlying(p)];
	if (c.read) return c;
	c.read = true;
#ifdef WITH_PNG
	const std::string path = FioFindFullPath(Subdirectory::Baseset, std::string("decouple" PATHSEP "houba" PATHSEP) + PictureFile(p));
	if (path.empty()) return c;
	std::ifstream in(std::filesystem::path(OTTD2FS(path)), std::ios::binary);
	const std::vector<uint8_t> png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	png_image image{};
	image.version = PNG_IMAGE_VERSION;
	if (!png.empty() && png_image_begin_read_from_memory(&image, png.data(), png.size())) {
		image.format = PNG_FORMAT_RGBA;
		c.rgba.resize(PNG_IMAGE_SIZE(image));
		if (image.width <= 4096 && image.height <= 4096 && png_image_finish_read(&image, nullptr, c.rgba.data(), 0, nullptr)) {
			c.w = image.width;
			c.h = image.height;
		} else {
			png_image_free(&image);
			c.rgba.clear();
		}
	}
#endif /* WITH_PNG */
	return c;
}

/** The sprite of a picture at a size, made when it is not (the pixels under each averaged, by how opaque they are). */
static const Sprite *PictureSprite(HoubaPictureCache &c, int w, int h)
{
	SpriteEncoder *encoder = BlitterFactory::GetCurrentBlitter();
	if (c.w == 0 || w <= 0 || h <= 0 || encoder == nullptr || !encoder->Is32BppSupported()) return nullptr;
	if (c.sprite != nullptr && c.sw == w && c.sh == h && c.encoder == encoder) return reinterpret_cast<const Sprite *>(c.sprite.get());
	c.sprite.reset();
	SpriteLoader::SpriteCollection sprite;
	SpriteLoader::Sprite &s = sprite[ZoomLevel::Min];
	s.colours = SpriteComponents{SpriteComponent::RGB, SpriteComponent::Alpha};
	s.width = static_cast<uint16_t>(w);
	s.height = static_cast<uint16_t>(h);
	s.x_offs = 0;
	s.y_offs = 0;
	s.AllocateData(ZoomLevel::Min, static_cast<size_t>(w) * h);
	for (int y = 0; y < h; y++) {
		const int y0 = y * c.h / h, y1 = std::max(y0 + 1, (y + 1) * c.h / h);
		for (int x = 0; x < w; x++) {
			const int x0 = x * c.w / w, x1 = std::max(x0 + 1, (x + 1) * c.w / w);
			uint64_t sr = 0, sg = 0, sb = 0, sa = 0, n = 0;
			for (int yy = y0; yy < y1; yy++) {
				for (int xx = x0; xx < x1; xx++) {
					const uint8_t *p = &c.rgba[(static_cast<size_t>(yy) * c.w + xx) * 4];
					sr += static_cast<uint64_t>(p[0]) * p[3];
					sg += static_cast<uint64_t>(p[1]) * p[3];
					sb += static_cast<uint64_t>(p[2]) * p[3];
					sa += p[3];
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
	ZoomLevels avail;
	avail.Set(ZoomLevel::Min);
	size_t size = 0;
	if (!EncodeThreeDObjectSpriteOffMainThread(sprite, avail, encoder, c.sprite, size)) return nullptr;
	c.sw = w;
	c.sh = h;
	c.encoder = encoder;
	return reinterpret_cast<const Sprite *>(c.sprite.get());
}

/**
 * The height of a banner as wide as given (its file's proportions), 0 without the file.
 * @param width the width it is drawn at, pixels
 */
int HoubaBannerHeight(int width)
{
	const HoubaPictureCache &c = Picture(HoubaPicture::BannerForIcon);
	return c.w > 0 ? width * c.h / c.w : 0;
}

/**
 * A picture drawn as big as fits in a rectangle, in its middle.
 * @return false: not drawn (no file, a blitter of 8 bpp)
 */
bool DrawHoubaPicture(HoubaPicture picture, const Rect &r)
{
	HoubaPictureCache &c = Picture(picture);
	if (c.w == 0 || r.Width() <= 0 || r.Height() <= 0) return false;
	int w = r.Width(), h = w * c.h / c.w;
	if (h > r.Height()) {
		h = r.Height();
		w = h * c.w / c.h;
	}
	const Sprite *s = PictureSprite(c, w, h);
	if (s == nullptr) return false;
	DrawRawSprite(s, r.left + (r.Width() - w) / 2, r.top + (r.Height() - h) / 2);
	return true;
}

/**
 * The banner of the Houba coin with its logo: the banner whose text is moved right, the logo in the room on its left.
 * Without the files (or with a blitter of 8 bpp) nothing.
 */
void DrawHoubaBanner(const Rect &r)
{
	if (!DrawHoubaPicture(HoubaPicture::BannerForIcon, r)) return;
	/* The banner's empty left: about a fifth of its width, the logo two thirds of its height in it. */
	const HoubaPictureCache &c = Picture(HoubaPicture::BannerForIcon);
	int w = r.Width(), h = w * c.h / c.w;
	if (h > r.Height()) {
		h = r.Height();
		w = h * c.w / c.h;
	}
	const int left = r.left + (r.Width() - w) / 2, top = r.top + (r.Height() - h) / 2;
	const int side = h * 2 / 3, room = w * 20 / 100;
	DrawHoubaPicture(HoubaPicture::Logo, {left + (room - side) / 2, top + (h - side) / 2, left + (room - side) / 2 + side - 1, top + (h - side) / 2 + side - 1});
}
