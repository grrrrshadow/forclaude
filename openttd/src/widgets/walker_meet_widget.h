/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file walker_meet_widget.h Types related to the offer of two walkers that met. */

#ifndef WIDGETS_WALKER_MEET_WIDGET_H
#define WIDGETS_WALKER_MEET_WIDGET_H

/** Widgets of the #WalkerMeetWindow class. */
enum WalkerMeetWidgets : WidgetID {
	WID_WM_CAPTION,   ///< Caption of the window: the other player.
	WID_WM_TEXT,      ///< What it is, and the right click.
	WID_WM_HANDSHAKE, ///< Shake hands.
	WID_WM_DUEL,      ///< Fight.
	WID_WM_GIVE,      ///< Give things: both inventories open.
	WID_WM_CANCEL,    ///< Nothing.
	WID_WM_STAKE_BANNER, ///< The banner of the Houba coin over the stake (houba_picture.h).
	WID_WM_STAKE_ROW, ///< The duel for the Houba coin: shown only when the vault takes duels (NWID_SELECTION).
	WID_WM_STAKE_SET, ///< How many HOUBA each (an edit box).
	WID_WM_STAKE,     ///< Fight for so many HOUBA.
};

#endif /* WIDGETS_WALKER_MEET_WIDGET_H */
