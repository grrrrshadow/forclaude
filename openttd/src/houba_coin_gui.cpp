/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file houba_coin_gui.cpp The window of the Houba coin: what the coin is, and the QR code of the drawing waiting to
 * be collected (houba_coin.h). The player, 22. 12.: its text begins "meme coin, absolutely for nothing, a souvenir
 * of the game: the mushroom", in Czech, English and German at least; and a right click anywhere on it closes it.
 */

#include "stdafx.h"
#include "houba_coin.h"
#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "window_gui.h"
#include "window_func.h"
#include "gfx_func.h"
#include "zoom_func.h"
#include "strings_func.h"
#include "textbuf_gui.h"
#include "palette_func.h"
#include "timer/timer.h"
#include "timer/timer_window.h"
#include "houba_wallet.h"
#include "houba_wallet_gui.h"
#include "widgets/houba_coin_widget.h"
#include "houba_picture.h"
#include "table/strings.h"

#include "safeguards.h"

static constexpr NWidgetPart _nested_houba_coin_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Brown, WID_HC_CLOSEBOX),
		NWidget(WWT_CAPTION, Colours::Brown, WID_HC_CAPTION), SetStringTip(STR_HOUBA_COIN_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown),
		NWidget(WWT_EMPTY, Colours::Invalid, WID_HC_BANNER), SetFill(1, 0),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown, WID_HC_PANEL), SetFill(1, 1), EndContainer(),
	NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
		NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HC_RECEIVED), SetStringTip(STR_HOUBA_COIN_DRAW, STR_HOUBA_COIN_DRAW_TOOLTIP), SetFill(1, 0),
		NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HC_WALLET), SetStringTip(STR_HOUBA_COIN_WALLET, STR_HOUBA_COIN_WALLET_TOOLTIP), SetFill(1, 0),
		NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HC_CLOSE), SetStringTip(STR_HOUBA_COIN_CLOSE, STR_HOUBA_COIN_CLOSE_TOOLTIP), SetFill(1, 0),
	EndContainer(),
};

/** The window of the Houba coin; there is one, number 0. */
struct HoubaCoinWindow : Window {
	std::string id;               ///< the drawing shown, empty none
	uint32_t mushrooms = 0;       ///< and how many mushrooms it is for
	std::vector<bool> modules;    ///< its QR code, row by row
	int size = 0;                 ///< its modules along a side, without the quiet zone
	bool paid = false;            ///< the server said the drawing shown was paid out: "Credited" instead of the code
	int shown_size = 0;           ///< the size of the last code shown, kept for "Credited", so the window keeps its size

	HoubaCoinWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->Refresh();
		this->InitNested(number);
		/* Before the code is shown, the server is asked once whether it pays this version out (step 4). */
		AskHoubaCoinVersion(HoubaCoinServer());
		this->AskStatus();
	}

	/** Whether the code is shown: a drawing waiting, nothing paid, the server not against this version. */
	bool ShowsCode() const
	{
		if (this->id.empty() || this->paid) return false;
		const HoubaCoinVersion v = HoubaCoinVersionAnswer();
		return v == HoubaCoinVersion::Pays || v == HoubaCoinVersion::Unknown;
	}

	/** Ask the server whether the drawing shown is paid out. */
	void AskStatus()
	{
		if (this->ShowsCode()) AskHoubaCoinStatus(HoubaCoinServer(), this->id);
	}

	/** Every 5 s while the window is open (step 4). */
	const IntervalTimer<TimerWindow> status_interval = {std::chrono::seconds(5), [this](auto) {
		this->AskStatus();
	}};

	/** The drawing waiting of the local company, and its code. */
	void Refresh()
	{
		const Company *c = Company::GetIfValid(_local_company);
		const std::string server = HoubaCoinServer();
		this->id = c != nullptr && !server.empty() ? c->houba_coin_vyber_id : std::string();
		/* Paid out and collected: the mushrooms it was for stay shown with "Credited". */
		if (!(this->paid && this->id.empty())) this->mushrooms = c != nullptr ? c->houba_coin_vyber_n : 0;
		this->modules.clear();
		this->size = 0;
		if (!this->id.empty() && !HoubaCoinQR(HoubaCoinLink(server, this->id, this->mushrooms), this->modules, this->size)) this->id.clear();
		if (this->size != 0) this->shown_size = this->size;
	}

	/** A module's side, pixels: 4 at least, more with a bigger interface. */
	static int ModulePixels()
	{
		return std::max(4, ScaleGUITrad(4));
	}

	/** The box where the code was (the player, 30. 12.: "scanování odpadlo"): what the drawing does, a few lines. */
	int CodePixels() const
	{
		return 5 * GetCharacterHeight(FontSize::Normal);
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget == WID_HC_BANNER) {
			/* The banner as wide as the text under it, of its height by its proportions (none without its file). */
			size.width = std::max<uint>(size.width, std::max(this->CodePixels(), ScaleGUITrad(320)) + WidgetDimensions::scaled.framerect.Horizontal());
			size.height = HoubaBannerHeight(size.width);
			return;
		}
		if (widget != WID_HC_PANEL) return;
		const int width = std::max(this->CodePixels(), ScaleGUITrad(320));
		int height = GetStringHeight(STR_HOUBA_COIN_DESCRIPTION, width) + WidgetDimensions::scaled.vsep_wide;
		height += this->CodePixels() + WidgetDimensions::scaled.vsep_wide;
		height += 2 * GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_normal;
		height += GetStringHeight(STR_HOUBA_COIN_SCAN, width);
		height += WidgetDimensions::scaled.vsep_wide + GetStringHeight(STR_HOUBA_COIN_DISCLAIMER, width);
		size.width = std::max<uint>(size.width, width + WidgetDimensions::scaled.framerect.Horizontal());
		size.height = std::max<uint>(size.height, height + WidgetDimensions::scaled.framerect.Vertical());
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget == WID_HC_BANNER) {
			DrawHoubaPicture(HoubaPicture::Banner, r);
			return;
		}
		if (widget != WID_HC_PANEL) return;
		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		int y = DrawStringMultiLine(ir.left, ir.right, ir.top, INT32_MAX, STR_HOUBA_COIN_DESCRIPTION, TextColour::Yellow, AlignmentH::Centre);
		y += WidgetDimensions::scaled.vsep_wide;

		/* In place of the code: what the drawing does, sent into the wallet of the game. */
		const int side = this->CodePixels();
		const HoubaCoinVersion version = HoubaCoinVersionAnswer();
		const Rect box{ir.left, y, ir.right, y + side - 1};
		const std::string job = this->id.empty() ? std::string() : HoubaWalletJobText(WalletJobKind::Claim, this->id);
		if (this->paid) {
			DrawStringMultiLine(box, STR_HOUBA_COIN_PAID, TextColour::Green, {AlignmentH::Centre, AlignmentV::Middle});
		} else if (this->id.empty()) {
			DrawStringMultiLine(box, HoubaCoinServer().empty() ? STR_HOUBA_COIN_OFF : STR_HOUBA_COIN_NOTHING_WAITING, TextColour::White, {AlignmentH::Centre, AlignmentV::Middle});
		} else if (version == HoubaCoinVersion::Asking) {
			DrawStringMultiLine(box, STR_HOUBA_COIN_ASKING, TextColour::White, {AlignmentH::Centre, AlignmentV::Middle});
		} else if (version == HoubaCoinVersion::TooOld) {
			DrawStringMultiLine(box, STR_HOUBA_COIN_TOO_OLD, TextColour::Orange, {AlignmentH::Centre, AlignmentV::Middle});
		} else if (version == HoubaCoinVersion::Stopped) {
			DrawStringMultiLine(box, STR_HOUBA_COIN_STOPPED, TextColour::Orange, {AlignmentH::Centre, AlignmentV::Middle});
		} else if (!job.empty()) {
			DrawStringMultiLine(box, job, TextColour::White, {AlignmentH::Centre, AlignmentV::Middle});
		} else if (!HoubaWallet::Exists()) {
			DrawStringMultiLine(box, STR_HOUBA_JOB_NO_WALLET, TextColour::Orange, {AlignmentH::Centre, AlignmentV::Middle});
		}
		y += side + WidgetDimensions::scaled.vsep_wide;

		DrawString(ir.left, ir.right, y, GetString(STR_HOUBA_COIN_MUSHROOMS, this->mushrooms), TextColour::White, AlignmentH::Centre);
		y += GetCharacterHeight(FontSize::Normal);
		/* What the server last said of the drawing: a network error changes nothing, only says so here. */
		StringID state = STR_NULL;
		if (this->ShowsCode() && HoubaCoinStatusAnswer(this->id) == HoubaCoinStatus::Error) state = STR_HOUBA_COIN_STATE_NO_ANSWER;
		if (state != STR_NULL) DrawString(ir.left, ir.right, y, state, TextColour::Grey, AlignmentH::Centre);
		y += GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_normal;
		y = DrawStringMultiLine(ir.left, ir.right, y, INT32_MAX, STR_HOUBA_COIN_SCAN, TextColour::Silver, AlignmentH::Centre);
		/* The small print (the player, 30. 12.: "drobným písmem ... zřeknutí odpovědnosti"): the small font cannot be read
		 * on a phone, so the normal one, darker, under a gap. */
		DrawStringMultiLine(ir.left, ir.right, y + WidgetDimensions::scaled.vsep_wide, INT32_MAX, STR_HOUBA_COIN_DISCLAIMER, TextColour::Black, AlignmentH::Centre);
	}

	void OnPaint() override
	{
		this->SetWidgetDisabledState(WID_HC_RECEIVED, !this->ShowsCode() || HoubaWalletBusy());
		this->DrawWidgets();
	}

	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (!gui_scope) return;
		/* An answer of the server (data 1): paid out, the drawing is collected by itself, "Credited" stays shown. */
		if (!this->id.empty() && !this->paid && HoubaCoinStatusAnswer(this->id) == HoubaCoinStatus::Paid) {
			this->paid = true;
			Command<Commands::HoubaCoinDone>::Post(STR_ERROR_CAN_T_DRAW_HOUBA_COIN, this->id);
		}
		const std::string shown = this->id;
		const int pixels = this->CodePixels();
		this->Refresh();
		/* A new drawing begun with the window open: no "Credited" of the old one on it. */
		if (!this->id.empty() && this->id != shown) this->paid = false;
		/* The version answered and the code shown: the status asked at once, not 5 s later. */
		if (data == 1 && HoubaCoinStatusAnswer(this->id) == HoubaCoinStatus::None) this->AskStatus();
		/* A code of another size (a longer address of the server): the window made to fit it. */
		if (this->CodePixels() != pixels) {
			this->ReInit();
			return;
		}
		this->SetDirty();
	}

	/** The player said the coin arrived: the drawing is let go. */
	static void ReceivedCallback(Window *w, bool confirmed)
	{
		if (!confirmed) return;
		HoubaCoinWindow *hw = static_cast<HoubaCoinWindow *>(w);
		if (hw->id.empty()) return;
		Command<Commands::HoubaCoinDone>::Post(STR_ERROR_CAN_T_DRAW_HOUBA_COIN, hw->id);
		hw->Close();
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_HC_RECEIVED:
				/* Into the wallet of the game, no QR code: its server pays, the window sees it paid by GET /status. */
				if (!this->ShowsCode()) break;
				if (!HoubaWallet::Exists()) {
					ShowHoubaWalletWindow();
					break;
				}
				HoubaWalletStartClaim(this->id, this->mushrooms);
				this->SetDirty();
				break;
			case WID_HC_WALLET:
				ShowHoubaWalletWindow();
				break;
			case WID_HC_CLOSE:
				this->Close();
				break;
		}
	}

	/** A right click anywhere on the window closes it (the player, 22. 12.), whatever the setting of right clicks says. */
	bool OnRightClick([[maybe_unused]] Point pt, [[maybe_unused]] WidgetID widget) override
	{
		this->Close();
		return true;
	}
};

static WindowDesc _houba_coin_desc(
	WindowPosition::Center, "houba_coin", 0, 0,
	WindowClass::HoubaCoin, WindowClass::None,
	{},
	_nested_houba_coin_widgets
);

/** Open the window of the Houba coin, or bring it to the front. */
void ShowHoubaCoinWindow()
{
	AllocateWindowDescFront<HoubaCoinWindow>(_houba_coin_desc, 0);
}
