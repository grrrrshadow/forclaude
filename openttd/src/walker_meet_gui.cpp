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
#include "widgets/walker_meet_widget.h"

#include "table/strings.h"

#include "safeguards.h"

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
		EndContainer(),
	EndContainer(),
};

/** The offer of a meeting with one other player; its number is that player's client. */
struct WalkerMeetWindow : Window {
	bool gone = false; ///< the offer is over in the game: closed, nothing to tell

	WalkerMeetWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->InitNested(number);
		this->OnInvalidateData();
	}

	ClientID Other() const { return static_cast<ClientID>(this->window_number); }

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_WM_CAPTION) return GetString(STR_WALKER_MEET_CAPTION, NetworkWalkerName(this->Other()));
		return this->Window::GetWidgetString(widget, stringid);
	}

	/** Tell the game this player's choice. */
	void Choose(WalkerMeetChoice choice)
	{
		Command<Commands::WalkerMeet>::Post(STR_ERROR_WALKER_MEET_CANT, static_cast<uint32_t>(to_underlying(this->Other())), static_cast<uint8_t>(choice));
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
		this->SetWidgetDisabledState(WID_WM_DUEL, _settings_game.economy.walker_combat == WALKER_COMBAT_FORBIDDEN);
		this->GetWidget<NWidgetCore>(WID_WM_DUEL)->SetToolTip(_settings_game.economy.walker_combat == WALKER_COMBAT_FORBIDDEN ? STR_WALKER_MEET_DUEL_FORBIDDEN_TOOLTIP : STR_WALKER_MEET_DUEL_TOOLTIP);
		this->SetDirty();
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_WM_HANDSHAKE: if (!this->IsWidgetDisabled(widget)) this->Choose(WALKER_MEET_HANDSHAKE); break;
			case WID_WM_DUEL: if (!this->IsWidgetDisabled(widget)) this->Choose(WALKER_MEET_DUEL); break;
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
		const WidgetID id = what == "ruka" ? WID_WM_HANDSHAKE : what == "souboj" ? WID_WM_DUEL : WID_WM_CANCEL;
		if (w->IsWidgetDisabled(id)) return "nejde";
		w->OnClick({}, id, 1);
	}
	return "klik";
}
