/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file houba_coin_widget.h Types related to the window of the Houba coin (houba_coin.h). */

#ifndef WIDGETS_HOUBA_COIN_WIDGET_H
#define WIDGETS_HOUBA_COIN_WIDGET_H

/** Widgets of the #HoubaCoinWindow class. */
enum HoubaCoinWidgets : WidgetID {
	WID_HC_CLOSEBOX, ///< Its close box: a right click on it closes the window as anywhere on it.
	WID_HC_CAPTION,  ///< Caption of the window.
	WID_HC_BANNER,   ///< The banner of the Houba coin (houba_picture.h).
	WID_HC_PANEL,    ///< The description of the coin, the QR code and what to do with it.
	WID_HC_RECEIVED, ///< "Draw into the wallet": the drawing sent into the wallet of the game.
	WID_HC_WALLET,   ///< "Wallet": the wallet of the game opened.
	WID_HC_CLOSE,    ///< "Close": the drawing keeps waiting.
};

#endif /* WIDGETS_HOUBA_COIN_WIDGET_H */
