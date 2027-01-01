/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file houba_wallet_widget.h Types related to the windows of the wallet of the Houba coin (houba_wallet.h). */

#ifndef WIDGETS_HOUBA_WALLET_WIDGET_H
#define WIDGETS_HOUBA_WALLET_WIDGET_H

/** Widgets of the wallet's main window. */
enum HoubaWalletWidgets : WidgetID {
	WID_HW_BANNER,    ///< The banner of the Houba coin with its logo (houba_picture.h).
	WID_HW_PANEL,     ///< Its text: what it is, or what is in it.
	WID_HW_SELECT,    ///< The buttons of a first opening, or of a wallet.
	WID_HW_CREATE,    ///< "Make a new one".
	WID_HW_IMPORT,    ///< "Type a seed in".
	WID_HW_TOP_UP,    ///< "Top up SOL".
	WID_HW_SEED,      ///< "Seed": the words shown.
	WID_HW_COPY_SEED, ///< "Write the seed down", till it is.
};

/** Widgets of the window of the words. */
enum HoubaSeedWidgets : WidgetID {
	WID_HS_PANEL,  ///< The words.
	WID_HS_SELECT, ///< The buttons of new words, or of words shown again.
	WID_HS_COPIED, ///< "Written down".
	WID_HS_SKIP,   ///< "Skip".
	WID_HS_CLOSE,  ///< "Close".
};

/** Widgets of the window to type a seed in. */
enum HoubaSeedEntryWidgets : WidgetID {
	WID_HE_HINT,    ///< How to type it.
	WID_HE_EDIT,    ///< The words typed.
	WID_HE_WORDS,   ///< Words of the list beginning as the last one typed, to click.
	WID_HE_PROBLEM, ///< What is wrong with it.
	WID_HE_PASTE,   ///< "Paste".
	WID_HE_USE,     ///< "Use".
};

/** Widgets of the window to top up SOL. */
enum HoubaTopUpWidgets : WidgetID {
	WID_HT_PANEL, ///< The QR code of the address, the address and what to do.
	WID_HT_COPY,  ///< "Copy".
};

/** Widgets of the window to give coins. */
enum HoubaGiftWidgets : WidgetID {
	WID_HG_CAPTION, ///< Its caption: the company.
	WID_HG_LIST,    ///< The players of the company, a click on one with a wallet gives.
	WID_HG_STATE,   ///< How the gift goes.
};

#endif /* WIDGETS_HOUBA_WALLET_WIDGET_H */
