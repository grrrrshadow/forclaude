/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file walker_meet_gui.cpp The offer of two players' walkers that bumped into each other (the player, 27. 12.: "vyskoči
 * nabidka podat ruku, souboj, cancel nic, cancel bude i pravym myšitkem klepnuti na tu nabidku. bude se zobrazovat u
 * možnosti souboj a podat ruku co už kliknul druhy hrač to zezelena. cancel zavře okno i druhemu hrači"). Each choice
 * goes as the command WalkerMeet (CmdWalkerMeet()); the window shows the offer as the game has it.
 */

#include "stdafx.h"
#include "walker_cmd.h"
#include "window_gui.h"
#include "window_func.h"
#include "strings_func.h"
#include "command_func.h"
#include "company_base.h"
#include "settings_type.h"
#include "network/network_func.h"
#include "network/network_walkers.h"
#include "network/network.h"
#include "widgets/walker_meet_widget.h"
#include "houba_coin.h"
#include "houba_duel.h"
#include "three_d_objects.h"
#include "timer/timer.h"
#include "timer/timer_window.h"
#include "querystring_gui.h"
#include "core/string_consumer.hpp"
#include "3rdparty/fmt/format.h"

#include "houba_picture.h"
#include "zoom_func.h"
#include "table/strings.h"

#include "safeguards.h"

uint32_t FirstPersonCell();

static constexpr NWidgetPart _nested_walker_meet_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Brown),
		NWidget(WWT_CAPTION, Colours::Brown, WID_WM_CAPTION), SetStringTip(STR_WALKER_MEET_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown),
		NWidget(NWID_VERTICAL), SetPadding(WidgetDimensions::unscaled.framerect), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
			NWidget(WWT_TEXT, Colours::Invalid, WID_WM_TEXT), SetMinimalSize(300, 0), SetFill(1, 0), SetStringTip(STR_WALKER_MEET_TEXT),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize), SetPIP(0, WidgetDimensions::unscaled.hsep_normal, 0),
				NWidget(WWT_TEXTBTN, Colours::Brown, WID_WM_HANDSHAKE), SetFill(1, 0), SetStringTip(STR_WALKER_MEET_HANDSHAKE, STR_WALKER_MEET_HANDSHAKE_TOOLTIP),
				NWidget(WWT_TEXTBTN, Colours::Brown, WID_WM_DUEL), SetFill(1, 0), SetStringTip(STR_WALKER_MEET_DUEL, STR_WALKER_MEET_DUEL_TOOLTIP),
				NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_WM_GIVE), SetFill(1, 0), SetStringTip(STR_WALKER_MEET_GIVE, STR_WALKER_MEET_GIVE_TOOLTIP),
				NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_WM_CANCEL), SetFill(1, 0), SetStringTip(STR_WALKER_MEET_CANCEL, STR_WALKER_MEET_CANCEL_TOOLTIP),
			EndContainer(),
			/* The duel for the Houba coin (houba_duel.h): only when the vault takes duels. */
			NWidget(NWID_SELECTION, Colours::Invalid, WID_WM_STAKE_ROW),
				NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
					NWidget(WWT_EMPTY, Colours::Invalid, WID_WM_STAKE_BANNER), SetFill(1, 0),
					NWidget(NWID_HORIZONTAL), SetPIP(0, WidgetDimensions::unscaled.hsep_normal, 0),
						NWidget(WWT_EDITBOX, Colours::Brown, WID_WM_STAKE_SET), SetMinimalSize(90, 12), SetFill(0, 1), SetStringTip(STR_WALKER_MEET_STAKE_SET, STR_WALKER_MEET_STAKE_SET_TOOLTIP),
						NWidget(WWT_TEXTBTN, Colours::Brown, WID_WM_STAKE), SetFill(1, 0), SetStringTip(STR_WALKER_MEET_STAKE, STR_WALKER_MEET_STAKE_TOOLTIP),
					EndContainer(),
				EndContainer(),
			EndContainer(),
		EndContainer(),
	EndContainer(),
};

/** The offer of a meeting with one other player; its number is that player's client. */
struct WalkerMeetWindow : Window {
	bool gone = false; ///< the offer is over in the game: closed, nothing to tell
	QueryString stake_text; ///< HOUBA each, as written
	uint32_t theirs_shown = 0; ///< the other's stake last written into the box
	bool in_pub = false; ///< this player in a pub when the offer was last shown (there only a duel for the Houba coin)

	/** Into the pub or out of it with the offer open: the fight without a stake greyed or not. */
	const IntervalTimer<TimerWindow> pub_timer = {std::chrono::milliseconds(500), [this](auto) {
		if ((_networking && IsWalkerPubRulesCell(FirstPersonCell())) != this->in_pub) this->OnInvalidateData();
	}};

	WalkerMeetWindow(WindowDesc &desc, WindowNumber number) : Window(desc), stake_text(8)
	{
		this->querystrings[WID_WM_STAKE_SET] = &this->stake_text;
		this->stake_text.text.Assign("10");
		this->InitNested(number);
		/* Whether the vault takes duels now (GET /verze "souboje"): its answer redraws this. */
		AskHoubaCoinVersion(HoubaCoinServer());
		this->OnInvalidateData();
	}

	/** HOUBA each as written in the box, 0 none (not a number, 0, over the vault's most). */
	uint32_t WrittenStake() const
	{
		uint32_t max = 0;
		if (!HoubaDuelStakesOffered(max)) return 0;
		const auto n = ParseInteger<uint64_t>(this->stake_text.text.GetText(), 10, true);
		if (!n.has_value() || *n == 0 || *n > max) return 0;
		return static_cast<uint32_t>(*n);
	}

	ClientID Other() const { return static_cast<ClientID>(this->window_number); }

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_WM_CAPTION) return GetString(STR_WALKER_MEET_CAPTION, NetworkWalkerName(this->Other()));
		if (widget == WID_WM_STAKE) {
			const WalkerMeeting *m = FindWalkerMeeting(OwnClientID(), this->Other(), false);
			if (m != nullptr) {
				const bool a = OwnClientID() == m->a;
				const uint8_t theirs = a ? m->choice_b : m->choice_a;
				if (theirs == WALKER_MEET_DUEL_STAKE) return GetString(STR_WALKER_MEET_STAKE_THEIRS, a ? m->stake_b : m->stake_a);
			}
			/* What the winner gets of the written stake, by the vault's fee now (a duel keeps the fee it began with). */
			uint32_t max = 0;
			uint16_t fee = UINT16_MAX;
			const uint32_t n = this->WrittenStake();
			if (n != 0 && HoubaDuelStakesOffered(max, &fee) && fee != UINT16_MAX) return GetString(STR_WALKER_MEET_STAKE_WIN, HoubaDuelWin(n, fee), HoubaDuelFeeText(fee));
			return GetString(STR_WALKER_MEET_STAKE);
		}
		return this->Window::GetWidgetString(widget, stringid);
	}

	/** Tell the game this player's choice. */
	void Choose(WalkerMeetChoice choice, uint32_t stake = 0)
	{
		Command<Commands::WalkerMeet>::Post(STR_ERROR_WALKER_MEET_CANT, static_cast<uint32_t>(to_underlying(this->Other())), static_cast<uint8_t>(choice), stake);
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget != WID_WM_STAKE_BANNER) return;
		/* The banner of the Houba coin over the stake, of its height by its proportions (none without its file). */
		size.width = std::max<uint>(size.width, ScaleGUITrad(300));
		size.height = HoubaBannerHeight(size.width);
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget == WID_WM_STAKE_BANNER) DrawHoubaPicture(HoubaPicture::Banner, r);
	}

	void OnEditboxChanged(WidgetID widget) override
	{
		if (widget == WID_WM_STAKE_SET) this->SetWidgetDisabledState(WID_WM_STAKE, this->WrittenStake() == 0), this->SetWidgetDirty(WID_WM_STAKE);
	}

	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (!gui_scope) return;
		const ClientID me = OwnClientID(), them = this->Other();
		const WalkerMeeting *m = FindWalkerMeeting(me, them, false);
		if (m == nullptr) {
			/* Done or cancelled, by either. */
			this->gone = true;
			this->Close();
			return;
		}
		const uint8_t mine = me == m->a ? m->choice_a : m->choice_b;
		const uint8_t theirs = me == m->a ? m->choice_b : m->choice_a;
		/* Ours pressed in, theirs written green. */
		this->SetWidgetLoweredState(WID_WM_HANDSHAKE, mine == WALKER_MEET_HANDSHAKE);
		this->SetWidgetLoweredState(WID_WM_DUEL, mine == WALKER_MEET_DUEL);
		this->GetWidget<NWidgetCore>(WID_WM_HANDSHAKE)->SetString(theirs == WALKER_MEET_HANDSHAKE ? STR_WALKER_MEET_HANDSHAKE_THEIRS : STR_WALKER_MEET_HANDSHAKE);
		this->GetWidget<NWidgetCore>(WID_WM_DUEL)->SetString(theirs == WALKER_MEET_DUEL ? STR_WALKER_MEET_DUEL_THEIRS : STR_WALKER_MEET_DUEL);
		/* What cannot be: the tracks shared off, one company; fights not on a challenge. */
		const PlayerWalker *a = WalkerOfClient(me), *b = WalkerOfClient(them);
		this->SetWidgetDisabledState(WID_WM_HANDSHAKE, !_settings_game.economy.rail_sharing || a == nullptr || b == nullptr || a->company == b->company);
		/* (Greyed only where the server forbids fights: the default "any time" greyed it too, the player, 28. 12.:
		 * "souboj je zatmavený, v okně admina nejde povolit".) */
		/* In the pub (and its ring) a duel only for the Houba coin (the player, 31. 12.: "v chraněnych oblastich synchronizace
		 * hospoda a budoucí ring budou souboje pouze o houby"); one begun outside may still be brought in. */
		const bool forbidden = _settings_game.economy.walker_combat == WALKER_COMBAT_FORBIDDEN;
		this->in_pub = _networking && IsWalkerPubRulesCell(FirstPersonCell());
		this->SetWidgetDisabledState(WID_WM_DUEL, forbidden || this->in_pub);
		this->GetWidget<NWidgetCore>(WID_WM_DUEL)->SetToolTip(forbidden ? STR_WALKER_MEET_DUEL_FORBIDDEN_TOOLTIP : this->in_pub ? STR_WALKER_MEET_DUEL_PUB_TOOLTIP : STR_WALKER_MEET_DUEL_TOOLTIP);
		/* The duel for the Houba coin: shown only in a network game the vault takes duels in; the other's stake written
		 * into the box once it chose (the same, it is agreed; another one, not). */
		uint32_t max = 0;
		const bool stakes = _networking && HoubaDuelStakesOffered(max) && _settings_game.economy.walker_combat != WALKER_COMBAT_FORBIDDEN;
		NWidgetStacked *row = this->GetWidget<NWidgetStacked>(WID_WM_STAKE_ROW);
		const int plane = stakes ? 0 : SZSP_NONE;
		if (row->shown_plane != plane) {
			row->SetDisplayedPlane(plane);
			this->ReInit();
		}
		const uint32_t their_stake = me == m->a ? m->stake_b : m->stake_a;
		if (theirs == WALKER_MEET_DUEL_STAKE && their_stake != this->theirs_shown) {
			this->theirs_shown = their_stake;
			this->stake_text.text.Assign(fmt::format("{}", their_stake));
			this->SetWidgetDirty(WID_WM_STAKE_SET);
		}
		this->SetWidgetLoweredState(WID_WM_STAKE, mine == WALKER_MEET_DUEL_STAKE);
		this->SetWidgetDisabledState(WID_WM_STAKE, this->WrittenStake() == 0);
		this->SetDirty();
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_WM_HANDSHAKE: if (!this->IsWidgetDisabled(widget)) this->Choose(WALKER_MEET_HANDSHAKE); break;
			case WID_WM_DUEL: if (!this->IsWidgetDisabled(widget)) this->Choose(WALKER_MEET_DUEL); break;
			case WID_WM_STAKE: if (!this->IsWidgetDisabled(widget)) this->Choose(WALKER_MEET_DUEL_STAKE, this->WrittenStake()); break;
			case WID_WM_GIVE: this->Choose(WALKER_MEET_GIVE); break;
			case WID_WM_CANCEL: this->Choose(WALKER_MEET_CANCEL); break;
		}
	}

	/** The right click anywhere on the offer: nothing (the player: "cancel bude i pravym myšitkem"). */
	bool OnRightClick([[maybe_unused]] Point pt, [[maybe_unused]] WidgetID widget) override
	{
		this->Choose(WALKER_MEET_CANCEL);
		return true;
	}

	void Close([[maybe_unused]] int data = 0) override
	{
		/* Closed by its box: nothing, for the other too. */
		if (!this->gone) this->Choose(WALKER_MEET_CANCEL);
		this->Window::Close();
	}
};

static WindowDesc _walker_meet_desc(
	WindowPosition::Center, "walker_meet", 0, 0,
	WindowClass::WalkerMeet, WindowClass::None,
	{},
	_nested_walker_meet_widgets
);

/** The offer of a meeting with another player opened (CmdWalkerMeet()). */
void ShowWalkerMeetWindow(ClientID other)
{
	AllocateWindowDescFront<WalkerMeetWindow>(_walker_meet_desc, static_cast<WindowNumber>(to_underlying(other)));
}

/** The rig: this player's offer with another clicked as the player would ("ruka", "souboj", "nic", "prave": the right click); what it did. */
std::string RigWalkerMeetClick(ClientID other, std::string_view what)
{
	WalkerMeetWindow *w = static_cast<WalkerMeetWindow *>(FindWindowById(WindowClass::WalkerMeet, static_cast<WindowNumber>(to_underlying(other))));
	if (w == nullptr) return "zadne okno";
	if (what == "prave") {
		w->OnRightClick({}, WID_WM_TEXT);
	} else {
		if (what.starts_with("sazka")) {
			/* 'sazka<n>': so many HOUBA written into the box, then its button. */
			if (what.size() > 5) {
				w->stake_text.text.Assign(what.substr(5));
				w->OnEditboxChanged(WID_WM_STAKE_SET);
			}
			if (w->GetWidget<NWidgetStacked>(WID_WM_STAKE_ROW)->shown_plane != 0) return "sazka neni";
			if (w->IsWidgetDisabled(WID_WM_STAKE)) return "sazka nejde";
			w->OnClick({}, WID_WM_STAKE, 1);
			return "klik";
		}
		const WidgetID id = what == "ruka" ? WID_WM_HANDSHAKE : what == "souboj" ? WID_WM_DUEL : WID_WM_CANCEL;
		if (w->IsWidgetDisabled(id)) return "nejde";
		w->OnClick({}, id, 1);
	}
	return "klik";
}
