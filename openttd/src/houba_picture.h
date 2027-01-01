/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file houba_picture.h Pictures of the Houba coin in its windows: the banners and the logo (houba_picture.cpp). */

#ifndef HOUBA_PICTURE_H
#define HOUBA_PICTURE_H

#include "core/geometry_type.hpp"

/** The pictures, files of baseset/decouple/houba/. */
enum class HoubaPicture : uint8_t {
	Banner,        ///< the banner, its text on the left (houba-banner.png)
	BannerForIcon, ///< the banner with its text moved right, room for the logo on its left (houba-banner-ikona.png)
	Logo,          ///< the round logo (houba-logo.png)
	End,
};

int HoubaBannerHeight(int width);
bool DrawHoubaPicture(HoubaPicture picture, const Rect &r);
void DrawHoubaBanner(const Rect &r);

#endif /* HOUBA_PICTURE_H */
