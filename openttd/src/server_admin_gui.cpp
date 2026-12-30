/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file server_admin_gui.cpp The window of the server's admin, for a client: buttons for what was typed into the console
 * as rcon -- save, load a save or an autosave, pause, the shared tracks, throw a player out (the player, 26. 12.: "už mě
 * umiš udělat adminem abych nemusel datlovat do konsole?", "bod 2 to bude dobry. dej admin okno tam jak je virtualni
 * realita a about ottd"). It sends rcon without a password: the server lets in a client whose key is among its
 * rcon_authorized_keys ('authorized_key add rcon client:<id>' on the server). The server's answers are shown in it.
 */

#include "stdafx.h"
#include "server_admin_gui.h"
#include "network/network.h"
#include "network/network_base.h"
#include "network/network_func.h"
#include "openttd.h"
#include "settings_type.h"
#include "walker_cmd.h"
#include "strings_func.h"
#include "textbuf_gui.h"
#include "window_func.h"
#include "window_gui.h"
#include "dropdown_func.h"
#include "gfx_func.h"
#include "console_func.h"
#include "core/string_consumer.hpp"
#include "core/geometry_func.hpp"

#include "table/strings.h"

#include <deque>

#include "safeguards.h"

/** Widgets of the window. */
enum ServerAdminWidgets : WidgetID {
	WID_SA_SAVE, ///< Save the game on the server.
	WID_SA_SAVES, ///< List the saves, to load one.
	WID_SA_AUTOSAVES, ///< List the autosaves, to load one.
	WID_SA_PAUSE, ///< Pause or go on.
	WID_SA_SHARING, ///< The shared tracks on or off.
	WID_SA_NIGHT, ///< The night of the game for all the players on or off (economy.server_night).
	WID_SA_COMBAT, ///< The players' fights: forbidden, on a challenge, any time (economy.walker_combat).
	WID_SA_CHEAT_SELF, ///< The cheat "take care of yourself" allowed or not (economy.cheat_iddqd; its code not shown).
	WID_SA_CHEAT_BOMB, ///< The cheat "bombing" allowed or not (economy.cheat_miluju_karla; its code not shown).
	WID_SA_KICK, ///< Throw a player out.
	WID_SA_LIST, ///< The saves listed, a click loads one.
	WID_SA_SCROLLBAR, ///< Its scrollbar.
	WID_SA_ANSWER, ///< The server's last answers.
};

static constexpr size_t SERVER_ADMIN_ANSWER_LINES = 4; ///< How many answers of the server are shown.

/** The window of the server's admin. */
struct ServerAdminWindow : Window {
	std::deque<std::string> answers; ///< The server's last answers, newest last.
	std::vector<std::string> saves; ///< The saves the server listed.
	bool listing = false; ///< Waiting for the server's list: its lines are saves.
	bool autosaves = false; ///< The list is of the autosaves (in their folder).
	std::string to_load; ///< The save asked whether to load.
	Scrollbar *vscroll = nullptr;
	int line_height = 0;

	ServerAdminWindow(WindowDesc &desc, WindowNumber window_number) : Window(desc)
	{
		this->CreateNestedTree();
		this->vscroll = this->GetScrollbar(WID_SA_SCROLLBAR);
		this->FinishInitNested(window_number);
		this->vscroll->SetCount(0);
	}

	/** Send one console command to the server, as rcon without a password (the key lets this client in). */
	void Send(const std::string &command)
	{
		NetworkClientSendRcon({}, command);
	}

	/** Ask the server for its saves, or its autosaves. */
	void List(bool autosave)
	{
		this->saves.clear();
		this->vscroll->SetCount(0);
		this->listing = true;
		this->autosaves = autosave;
		if (autosave) this->Send("cd autosave");
		this->Send("ls");
		if (autosave) this->Send("cd ..");
		this->SetDirty();
	}

	/** A line of the server's answer to this client's rcon. */
	void Answer(const std::string &line)
	{
		/* A line of 'ls': "3) pokus2.sav". Directories and the parent are not saves. */
		if (this->listing) {
			size_t close = line.find(") ");
			if (close != std::string::npos && close > 0 && line.size() > 4 && line.ends_with(".sav") &&
					std::all_of(line.begin(), line.begin() + close, [](char c) { return c >= '0' && c <= '9'; })) {
				/* The server's desync dumps (dmp_cmds_*.sav) are no game to go back to. */
				if (!line.substr(close + 2).starts_with("dmp_cmds_")) this->saves.push_back(line.substr(close + 2));
				this->vscroll->SetCount(this->saves.size());
				this->SetDirty();
				return;
			}
			if (line.find(") ") != std::string::npos) return; // a folder of the list
		}
		/* The server's echo of a cheat's setting names its code: not shown (the player, 28. 12.: "nesmí prozradit kod cheatu"). */
		if (line.find("cheat_") != std::string::npos) return;
		this->answers.push_back(line);
		while (this->answers.size() > SERVER_ADMIN_ANSWER_LINES) this->answers.pop_front();
		this->SetWidgetDirty(WID_SA_ANSWER);
	}

	/** The name of a setting of the fights. */
	static StringID CombatName(uint8_t combat)
	{
		return combat == WALKER_COMBAT_FORBIDDEN ? STR_CONFIG_SETTING_WALKER_COMBAT_FORBIDDEN : combat == WALKER_COMBAT_CHALLENGE ? STR_CONFIG_SETTING_WALKER_COMBAT_CHALLENGE : STR_CONFIG_SETTING_WALKER_COMBAT_ANYTIME;
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		switch (widget) {
			case WID_SA_PAUSE: return GetString(_pause_mode.Any() ? STR_SERVER_ADMIN_UNPAUSE : STR_SERVER_ADMIN_PAUSE);
			case WID_SA_SHARING: return GetString(_settings_game.economy.rail_sharing ? STR_SERVER_ADMIN_SHARING_ON : STR_SERVER_ADMIN_SHARING_OFF);
			case WID_SA_NIGHT: return GetString(_settings_game.economy.server_night ? STR_SERVER_ADMIN_NIGHT_ON : STR_SERVER_ADMIN_NIGHT_OFF);
			case WID_SA_COMBAT: return GetString(STR_SERVER_ADMIN_COMBAT, CombatName(_settings_game.economy.walker_combat));
			case WID_SA_CHEAT_SELF: return GetString(_settings_game.economy.cheat_iddqd ? STR_SERVER_ADMIN_CHEAT_SELF_ON : STR_SERVER_ADMIN_CHEAT_SELF_OFF);
			case WID_SA_CHEAT_BOMB: return GetString(_settings_game.economy.cheat_miluju_karla ? STR_SERVER_ADMIN_CHEAT_BOMB_ON : STR_SERVER_ADMIN_CHEAT_BOMB_OFF);
			default: return this->Window::GetWidgetString(widget, stringid);
		}
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, Dimension &resize) override
	{
		/* Rows and buttons tall enough for a finger on a phone. */
		this->line_height = GetCharacterHeight(FontSize::Normal) * 2;
		switch (widget) {
			case WID_SA_SAVE: case WID_SA_SAVES: case WID_SA_AUTOSAVES: case WID_SA_PAUSE: case WID_SA_SHARING: case WID_SA_NIGHT: case WID_SA_KICK: case WID_SA_COMBAT: case WID_SA_CHEAT_SELF: case WID_SA_CHEAT_BOMB: {
				Dimension d{};
				for (StringID s : {STR_SERVER_ADMIN_CHEAT_SELF_ON, STR_SERVER_ADMIN_CHEAT_SELF_OFF, STR_SERVER_ADMIN_CHEAT_BOMB_ON, STR_SERVER_ADMIN_CHEAT_BOMB_OFF}) d = maxdim(d, GetStringBoundingBox(s));
				for (uint8_t c = WALKER_COMBAT_FORBIDDEN; c <= WALKER_COMBAT_ANYTIME; c++) d = maxdim(d, GetStringBoundingBox(GetString(STR_SERVER_ADMIN_COMBAT, CombatName(c))));
				for (StringID s : {STR_SERVER_ADMIN_SAVE, STR_SERVER_ADMIN_SAVES, STR_SERVER_ADMIN_AUTOSAVES, STR_SERVER_ADMIN_PAUSE,
						STR_SERVER_ADMIN_UNPAUSE, STR_SERVER_ADMIN_SHARING_ON, STR_SERVER_ADMIN_SHARING_OFF, STR_SERVER_ADMIN_NIGHT_ON, STR_SERVER_ADMIN_NIGHT_OFF, STR_SERVER_ADMIN_KICK}) {
					d = maxdim(d, GetStringBoundingBox(s));
				}
				size.width = std::max(size.width, d.width + padding.width);
				size.height = std::max<uint>(size.height, this->line_height);
				break;
			}
			case WID_SA_LIST:
				resize.height = this->line_height;
				size.height = this->line_height * 6;
				break;
			case WID_SA_ANSWER:
				size.height = GetCharacterHeight(FontSize::Small) * SERVER_ADMIN_ANSWER_LINES + padding.height;
				break;
		}
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget == WID_SA_LIST) {
			Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
			if (this->saves.empty()) {
				DrawStringMultiLine(ir, this->listing ? STR_SERVER_ADMIN_LISTING : STR_SERVER_ADMIN_LIST_EMPTY, TextColour::Grey, AlignmentH::Centre);
				return;
			}
			int y = ir.top;
			auto [first, last] = this->vscroll->GetVisibleRangeIterators(this->saves);
			for (auto it = first; it != last; ++it) {
				DrawString(ir.left, ir.right, y + (this->line_height - GetCharacterHeight(FontSize::Normal)) / 2, GetString(STR_JUST_RAW_STRING, *it), TextColour::Black);
				y += this->line_height;
			}
		} else if (widget == WID_SA_ANSWER) {
			Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
			int y = ir.top;
			for (const std::string &line : this->answers) {
				DrawString(ir.left, ir.right, y, GetString(STR_JUST_RAW_STRING, line), TextColour::LightBlue, AlignmentH::Start, false, FontSize::Small);
				y += GetCharacterHeight(FontSize::Small);
			}
		}
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_SA_SAVE:
				ShowQueryString({}, STR_SERVER_ADMIN_SAVE_QUERY, 64, this, CS_ALPHANUMERAL, {});
				break;
			case WID_SA_SAVES: this->List(false); break;
			case WID_SA_AUTOSAVES: this->List(true); break;
			case WID_SA_PAUSE: this->Send(_pause_mode.Any() ? "unpause" : "pause"); break;
			case WID_SA_SHARING:
				this->Send(_settings_game.economy.rail_sharing ? "setting economy.rail_sharing false" : "setting economy.rail_sharing true");
				break;
			case WID_SA_NIGHT:
				this->Send(_settings_game.economy.server_night ? "setting economy.server_night false" : "setting economy.server_night true");
				break;
			case WID_SA_CHEAT_SELF:
				this->Send(_settings_game.economy.cheat_iddqd ? "setting economy.cheat_iddqd false" : "setting economy.cheat_iddqd true");
				break;
			case WID_SA_CHEAT_BOMB:
				this->Send(_settings_game.economy.cheat_miluju_karla ? "setting economy.cheat_miluju_karla false" : "setting economy.cheat_miluju_karla true");
				break;
			case WID_SA_COMBAT: {
				DropDownList list;
				for (uint8_t c = WALKER_COMBAT_FORBIDDEN; c <= WALKER_COMBAT_ANYTIME; c++) list.push_back(MakeDropDownListStringItem(CombatName(c), c));
				ShowDropDownList(this, std::move(list), _settings_game.economy.walker_combat, WID_SA_COMBAT);
				break;
			}
			case WID_SA_KICK: {
				DropDownList list;
				for (const NetworkClientInfo *ci : NetworkClientInfo::Iterate()) {
					if (ci->client_id == _network_own_client_id || ci->client_id == ClientID::Server) continue;
					list.push_back(MakeDropDownListStringItem(GetString(STR_JUST_RAW_STRING, ci->client_name), to_underlying(ci->client_id)));
				}
				if (list.empty()) {
					this->Answer(GetString(STR_SERVER_ADMIN_NOBODY));
				} else {
					ShowDropDownList(this, std::move(list), -1, WID_SA_KICK);
				}
				break;
			}
			case WID_SA_LIST: {
				auto it = this->vscroll->GetScrolledItemFromWidget(this->saves, pt.y, this, WID_SA_LIST, WidgetDimensions::scaled.framerect.top, this->line_height);
				if (it == this->saves.end()) return;
				this->to_load = *it;
				ShowQuery(GetEncodedString(STR_SERVER_ADMIN_LOAD_CAPTION), GetEncodedString(STR_SERVER_ADMIN_LOAD_QUESTION, this->to_load), this,
						[](Window *w, bool yes) {
							if (!yes) return;
							ServerAdminWindow *sa = static_cast<ServerAdminWindow *>(w);
							if (sa->autosaves) sa->Send("cd autosave");
							sa->Send("load " + sa->to_load);
							if (sa->autosaves) sa->Send("cd ..");
						});
				break;
			}
		}
	}

	void OnDropdownSelect(WidgetID widget, int index, int) override
	{
		if (widget == WID_SA_KICK) this->Send(fmt::format("kick {}", index));
		if (widget == WID_SA_COMBAT) this->Send(fmt::format("setting economy.walker_combat {}", index));
	}

	void OnQueryTextFinished(std::optional<std::string> str) override
	{
		if (!str.has_value() || str->empty()) return;
		/* One word for the console: spaces would split it. */
		std::string name = *str;
		std::replace(name.begin(), name.end(), ' ', '_');
		this->Send("save " + name);
	}

	void OnResize() override
	{
		this->vscroll->SetCapacityFromWidget(this, WID_SA_LIST, WidgetDimensions::scaled.framerect.Vertical());
	}

	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (!gui_scope) return;
		if (!_networking) {
			this->Close();
			return;
		}
		this->SetWidgetDirty(WID_SA_PAUSE);
		this->SetWidgetDirty(WID_SA_SHARING);
		this->SetWidgetDirty(WID_SA_NIGHT);
		this->SetWidgetDirty(WID_SA_COMBAT);
		this->SetWidgetDirty(WID_SA_CHEAT_SELF);
		this->SetWidgetDirty(WID_SA_CHEAT_BOMB);
	}

	void OnRealtimeTick([[maybe_unused]] uint delta_ms) override
	{
		/* The pause and the shared tracks change on the server; their buttons follow. */
		this->SetWidgetDirty(WID_SA_PAUSE);
		this->SetWidgetDirty(WID_SA_SHARING);
		this->SetWidgetDirty(WID_SA_NIGHT);
		this->SetWidgetDirty(WID_SA_COMBAT);
		this->SetWidgetDirty(WID_SA_CHEAT_SELF);
		this->SetWidgetDirty(WID_SA_CHEAT_BOMB);
	}
};

static constexpr std::initializer_list<NWidgetPart> _nested_server_admin_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey), SetStringTip(STR_SERVER_ADMIN_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey),
		NWidget(NWID_VERTICAL), SetPadding(WidgetDimensions::unscaled.sparse), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize), SetPIP(0, WidgetDimensions::unscaled.hsep_normal, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SA_SAVE), SetStringTip(STR_SERVER_ADMIN_SAVE, STR_SERVER_ADMIN_SAVE_TOOLTIP), SetFill(1, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SA_SAVES), SetStringTip(STR_SERVER_ADMIN_SAVES, STR_SERVER_ADMIN_SAVES_TOOLTIP), SetFill(1, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SA_AUTOSAVES), SetStringTip(STR_SERVER_ADMIN_AUTOSAVES, STR_SERVER_ADMIN_SAVES_TOOLTIP), SetFill(1, 0),
			EndContainer(),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize), SetPIP(0, WidgetDimensions::unscaled.hsep_normal, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SA_PAUSE), SetToolTip(STR_SERVER_ADMIN_PAUSE_TOOLTIP), SetFill(1, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SA_SHARING), SetToolTip(STR_SERVER_ADMIN_SHARING_TOOLTIP), SetFill(1, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SA_NIGHT), SetToolTip(STR_SERVER_ADMIN_NIGHT_TOOLTIP), SetFill(1, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SA_KICK), SetStringTip(STR_SERVER_ADMIN_KICK, STR_SERVER_ADMIN_KICK_TOOLTIP), SetFill(1, 0),
			EndContainer(),
			NWidget(WWT_DROPDOWN, Colours::Grey, WID_SA_COMBAT), SetToolTip(STR_SERVER_ADMIN_COMBAT_TOOLTIP), SetFill(1, 0),
			/* The cheats apart (the player, 28. 12.: "cheaty musí být zvlášť a nesmí prozradit kod cheatu"). */
			NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_SERVER_ADMIN_CHEATS), SetFill(1, 0),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize), SetPIP(0, WidgetDimensions::unscaled.hsep_normal, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_SA_CHEAT_SELF), SetToolTip(STR_SERVER_ADMIN_CHEAT_TOOLTIP), SetFill(1, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_SA_CHEAT_BOMB), SetToolTip(STR_SERVER_ADMIN_CHEAT_TOOLTIP), SetFill(1, 0),
			EndContainer(),
			NWidget(NWID_HORIZONTAL),
				NWidget(WWT_INSET, Colours::Grey, WID_SA_LIST), SetFill(1, 1), SetResize(1, 1), SetScrollbar(WID_SA_SCROLLBAR), SetToolTip(STR_SERVER_ADMIN_LIST_TOOLTIP),
				EndContainer(),
				NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_SA_SCROLLBAR),
			EndContainer(),
			NWidget(WWT_INSET, Colours::Grey, WID_SA_ANSWER), SetFill(1, 0), SetResize(1, 0),
			EndContainer(),
		EndContainer(),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_SPACER), SetFill(1, 0), SetResize(1, 0),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

static WindowDesc _server_admin_desc(
	WindowPosition::Automatic, "server_admin", 0, 0,
	WindowClass::ServerAdmin, WindowClass::None,
	{},
	_nested_server_admin_widgets
);

/** Open the window of the server's admin; only for a client of a network game. */
void ShowServerAdminWindow()
{
	if (!_networking || _network_server) return;
	AllocateWindowDescFront<ServerAdminWindow>(_server_admin_desc, 0);
}

/**
 * A line of the server's answer to this client's rcon, for the admin window if it is open.
 * @param line The line.
 */
void ServerAdminRconAnswer(const std::string &line)
{
	ServerAdminWindow *w = dynamic_cast<ServerAdminWindow *>(FindWindowById(WindowClass::ServerAdmin, 0));
	if (w != nullptr) w->Answer(line);
}

/**
 * For the rig: the admin window driven from the console of a client, as the player's clicks would.
 * 'testadmin okno', 'testadmin klik <ulozit|savy|autosavy|pauza|sdileni>', 'testadmin ulozit <jmeno>', 'testadmin nahrat <n>',
 * 'testadmin vypis'.
 * @param argv The words.
 */
void ServerAdminTest(std::span<std::string_view> argv)
{
	if (argv.size() >= 2 && argv[1] == "okno") {
		ShowServerAdminWindow();
		IConsolePrint(CC_DEFAULT, "testadmin: okno {}", FindWindowById(WindowClass::ServerAdmin, 0) != nullptr ? "otevreno" : "neotevreno (jen klient sitove hry)");
		return;
	}
	ServerAdminWindow *w = dynamic_cast<ServerAdminWindow *>(FindWindowById(WindowClass::ServerAdmin, 0));
	if (w == nullptr) {
		IConsolePrint(CC_ERROR, "testadmin: okno neni otevrene");
		return;
	}
	if (argv.size() == 3 && argv[1] == "klik") {
		static const std::pair<std::string_view, WidgetID> names[] = {{"ulozit", WID_SA_SAVE}, {"savy", WID_SA_SAVES}, {"autosavy", WID_SA_AUTOSAVES}, {"pauza", WID_SA_PAUSE}, {"sdileni", WID_SA_SHARING}, {"noc", WID_SA_NIGHT}, {"vyhodit", WID_SA_KICK}, {"souboje", WID_SA_COMBAT}, {"cheat1", WID_SA_CHEAT_SELF}, {"cheat2", WID_SA_CHEAT_BOMB}};
		for (const auto &[name, widget] : names) {
			if (argv[2] == name) {
				w->OnClick({}, widget, 1);
				IConsolePrint(CC_DEFAULT, "testadmin: klik {}", name);
				return;
			}
		}
	} else if (argv.size() >= 3 && argv[1] == "ulozit") {
		std::string name;
		for (size_t i = 2; i < argv.size(); i++) name += (i > 2 ? " " : "") + std::string(argv[i]);
		w->OnQueryTextFinished(name);
		return;
	} else if (argv.size() == 3 && argv[1] == "nahrat") {
		auto n = ParseInteger(argv[2]);
		if (!n.has_value() || *n >= w->saves.size()) {
			IConsolePrint(CC_ERROR, "testadmin: save {} neni v seznamu", argv[2]);
			return;
		}
		if (w->autosaves) w->Send("cd autosave");
		w->Send("load " + w->saves[*n]);
		if (w->autosaves) w->Send("cd ..");
		return;
	} else if (argv.size() == 3 && argv[1] == "souboje") {
		/* 'testadmin souboje <0|1|2>': as the player's choice in its list. */
		auto n = ParseInteger(argv[2]);
		if (n.has_value() && *n <= WALKER_COMBAT_ANYTIME) w->OnDropdownSelect(WID_SA_COMBAT, static_cast<int>(*n), 0);
		IConsolePrint(CC_DEFAULT, "testadmin: souboje {}", argv[2]);
		return;
	} else if (argv.size() == 2 && argv[1] == "vypis") {
		IConsolePrint(CC_DEFAULT, "testadmin: {} savu{}, pauza {}, sdileni {}, souboje {}, cheat1 {}, cheat2 {}", w->saves.size(), w->autosaves ? " (autosavy)" : "", _pause_mode.Any() ? "ano" : "ne", _settings_game.economy.rail_sharing ? "ano" : "ne", _settings_game.economy.walker_combat, _settings_game.economy.cheat_iddqd ? "ano" : "ne", _settings_game.economy.cheat_miluju_karla ? "ano" : "ne");
		for (size_t i = 0; i < w->saves.size(); i++) IConsolePrint(CC_DEFAULT, "testadmin:  save {}: {}", i, w->saves[i]);
		for (const std::string &a : w->answers) IConsolePrint(CC_DEFAULT, "testadmin:  odpoved: {}", a);
		return;
	}
	IConsolePrint(CC_HELP, "testadmin okno | klik <ulozit|savy|autosavy|pauza|sdileni|vyhodit> | souboje <0|1|2> | ulozit <jmeno> | nahrat <n> | vypis");
}
