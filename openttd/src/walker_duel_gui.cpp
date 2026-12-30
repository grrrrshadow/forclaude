/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file walker_duel_gui.cpp The referee of a duel: its log written as the hits are executed, its window after (walker_duel.h). */

#include "stdafx.h"
#include "walker_duel.h"
#include "walker_cmd.h"
#include "window_gui.h"
#include "gfx_func.h"
#include "debug.h"
#include "window_func.h"
#include "strings_func.h"
#include "timer/timer_game_tick.h"
#include "network/network_func.h"
#include "network/network_walkers.h"
#include "widgets/walker_duel_widget.h"
#include "houba_duel.h"

#include "table/strings.h"

#include "safeguards.h"

static std::vector<WalkerDuelLog> _walker_duel_logs; ///< the duels going on, as this computer saw them begin
static WalkerDuelLog _walker_duel_last;              ///< the last one over this player fought

/** The name a fighter is shown by: its walker's, else its client's. */
static std::string DuelName(ClientID c)
{
	if (const PlayerWalker *w = WalkerOfClient(c); w != nullptr) return w->name;
	return NetworkWalkerName(c);
}

static uint32_t DuelSeconds(const WalkerDuelLog &log)
{
	return static_cast<uint32_t>((TimerGameTick::counter - log.start_tick) * MILLISECONDS_PER_TICK / 1000);
}

static WalkerDuelLog *FindDuelLog(ClientID x, ClientID y)
{
	for (WalkerDuelLog &l : _walker_duel_logs) {
		if ((l.a == x && l.b == y) || (l.a == y && l.b == x)) return &l;
	}
	return nullptr;
}

/** A duel begun (CmdWalkerMeet()): the referee starts its log. */
void WalkerDuelBegun(ClientID a, ClientID b)
{
	if (FindDuelLog(a, b) != nullptr) return;
	WalkerDuelLog &l = _walker_duel_logs.emplace_back();
	l.a = a;
	l.b = b;
	l.name_a = DuelName(a);
	l.name_b = DuelName(b);
	l.start_tick = TimerGameTick::counter;
}

/** A hit of a duel (CmdHitPlayer()), as it took health. */
void WalkerDuelHitLogged(ClientID by, ClientID on, WalkerItem weapon, uint damage, uint health)
{
	WalkerDuelLog *l = FindDuelLog(by, on);
	if (l == nullptr) {
		/* Joined in its middle: from now on. */
		WalkerDuelBegun(by, on);
		l = FindDuelLog(by, on);
	}
	l->hits.push_back({DuelSeconds(*l), by == l->a, weapon, static_cast<uint8_t>(std::min(damage, 255u)), static_cast<uint8_t>(std::min(health, 255u))});
}

/**
 * A duel over (fallen, CmdHitPlayer(); away or the time up, CmdEndWalkerDuel()): the referee's window to both fighters.
 * @param winner the one who won, ClientID::Invalid a draw
 * @param why how it ended
 */
void WalkerDuelOver(ClientID a, ClientID b, ClientID winner, StringID why)
{
	WalkerDuelLog *l = FindDuelLog(a, b);
	if (l == nullptr) {
		WalkerDuelBegun(a, b);
		l = FindDuelLog(a, b);
	}
	l->over = true;
	l->winner = winner == l->a ? 0 : winner == l->b ? 1 : -1;
	/* A duel for the Houba coin: the server tells the vault (houba_duel.h). */
	HoubaDuelServerOver(l->a, l->b, winner);
	l->why = why;
	l->seconds = DuelSeconds(*l);
	Debug(misc, 1, "Referee: {} vs {}, {} hits, winner {}", l->name_a, l->name_b, l->hits.size(), l->winner);
	if (OwnClientID() == l->a || OwnClientID() == l->b) {
		_walker_duel_last = *l;
		ShowWalkerDuelLogWindow(_walker_duel_last);
	}
	std::erase_if(_walker_duel_logs, [&](const WalkerDuelLog &x) { return &x == l; });
}

/** The stake of a duel for the Houba coin begun (CmdWalkerStake()), for the referee. */
void WalkerDuelStake(ClientID a, ClientID b, uint32_t stake)
{
	WalkerDuelLog *l = FindDuelLog(a, b);
	if (l != nullptr) l->stake = stake;
}

const WalkerDuelLog *LastWalkerDuelLog()
{
	return _walker_duel_last.over ? &_walker_duel_last : nullptr;
}

/** "m:ss" of seconds. */
static std::string DuelClock(uint32_t s)
{
	return fmt::format("{}:{:02}", s / 60, s % 60);
}

static constexpr NWidgetPart _nested_walker_duel_log_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Brown),
		NWidget(WWT_CAPTION, Colours::Brown, WID_WDL_CAPTION), SetStringTip(STR_WALKER_DUEL_LOG_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown, WID_WDL_RESULT), SetMinimalSize(360, 0), SetFill(1, 0), SetResize(1, 0),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Brown, WID_WDL_HITS), SetMinimalSize(360, 140), SetFill(1, 1), SetResize(1, 1), SetScrollbar(WID_WDL_SCROLLBAR),
		EndContainer(),
		NWidget(NWID_VERTICAL),
			NWidget(NWID_VSCROLLBAR, Colours::Brown, WID_WDL_SCROLLBAR),
			NWidget(WWT_RESIZEBOX, Colours::Brown),
		EndContainer(),
	EndContainer(),
};

/** The referee's window: the result above, every hit below. */
struct WalkerDuelLogWindow : Window {
	WalkerDuelLog log;
	Scrollbar *vscroll = nullptr;

	WalkerDuelLogWindow(WindowDesc &desc, const WalkerDuelLog &log) : Window(desc), log(log)
	{
		this->CreateNestedTree();
		this->vscroll = this->GetScrollbar(WID_WDL_SCROLLBAR);
		this->FinishInitNested(0);
		this->vscroll->SetCount(std::max<size_t>(1, this->log.hits.size()));
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_WDL_CAPTION) return GetString(STR_WALKER_DUEL_LOG_CAPTION, this->log.name_a, this->log.name_b);
		return this->Window::GetWidgetString(widget, stringid);
	}

	/** The lines of the result: who won, how and how long; the stake. */
	std::vector<std::string> ResultLines() const
	{
		std::vector<std::string> lines;
		if (this->log.winner < 0) {
			lines.push_back(GetString(STR_WALKER_DUEL_LOG_DRAW, DuelClock(this->log.seconds)));
		} else {
			lines.push_back(GetString(STR_WALKER_DUEL_LOG_WINNER, this->log.winner == 0 ? this->log.name_a : this->log.name_b, DuelClock(this->log.seconds)));
		}
		if (this->log.why != INVALID_STRING_ID) lines.push_back(GetString(this->log.why));
		if (this->log.stake == 0) {
			lines.push_back(GetString(STR_WALKER_DUEL_LOG_NO_STAKE));
		} else {
			/* Of both stakes the winner gets 90 %, 10 % the fees (hra/3d/HOUBA-SOUBOJE-PRO-HRU.md); a draw back to both. */
			const uint64_t pot = 2ULL * this->log.stake;
			lines.push_back(this->log.winner < 0 ? GetString(STR_WALKER_DUEL_LOG_STAKE_BACK, this->log.stake) : GetString(STR_WALKER_DUEL_LOG_STAKE, this->log.stake, pot * 9 / 10));
		}
		return lines;
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, const Dimension &padding, [[maybe_unused]] Dimension &fill, Dimension &resize) override
	{
		switch (widget) {
			case WID_WDL_RESULT:
				size.height = 3 * GetCharacterHeight(FontSize::Normal) + padding.height + WidgetDimensions::scaled.framerect.Vertical();
				break;
			case WID_WDL_HITS:
				resize.height = GetCharacterHeight(FontSize::Normal);
				size.height = std::max<uint>(size.height, 8 * resize.height + padding.height);
				break;
		}
	}

	std::string HitLine(const WalkerDuelHit &h) const
	{
		const std::string &by = h.by_a ? this->log.name_a : this->log.name_b;
		const std::string &on = h.by_a ? this->log.name_b : this->log.name_a;
		const StringID weapon = h.weapon < WalkerItem::End ? GetWalkerItemSpec(h.weapon).name : STR_EMPTY;
		return GetString(STR_WALKER_DUEL_LOG_HIT, DuelClock(h.seconds), by, on, weapon, h.damage, h.health);
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		const int line = GetCharacterHeight(FontSize::Normal);
		Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		switch (widget) {
			case WID_WDL_RESULT:
				for (const std::string &s : this->ResultLines()) {
					DrawString(ir.left, ir.right, ir.top, s, TextColour::Black);
					ir.top += line;
				}
				break;
			case WID_WDL_HITS: {
				if (this->log.hits.empty()) {
					DrawString(ir.left, ir.right, ir.top, STR_WALKER_DUEL_LOG_NO_HITS, TextColour::Black);
					break;
				}
				auto [first, last] = this->vscroll->GetVisibleRangeIterators(this->log.hits);
				for (auto it = first; it != last; ++it) {
					DrawString(ir.left, ir.right, ir.top, this->HitLine(*it), it->by_a ? TextColour::Black : TextColour::DarkBlue);
					ir.top += line;
				}
				break;
			}
		}
	}

	void OnResize() override
	{
		this->vscroll->SetCapacityFromWidget(this, WID_WDL_HITS);
	}
};

static WindowDesc _walker_duel_log_desc(
	WindowPosition::Center, "walker_duel_log", 400, 260,
	WindowClass::WalkerDuelLog, WindowClass::None,
	{},
	_nested_walker_duel_log_widgets
);

/** The referee's window of a duel over (WalkerDuelOver()); one at a time, the newer instead of the older. */
void ShowWalkerDuelLogWindow(const WalkerDuelLog &log)
{
	CloseWindowById(WindowClass::WalkerDuelLog, 0);
	new WalkerDuelLogWindow(_walker_duel_log_desc, log);
}

/** The rig: the referee's window as it shows now, line by line ("" none open). */
std::string RigWalkerDuelLog()
{
	const WalkerDuelLogWindow *w = static_cast<const WalkerDuelLogWindow *>(FindWindowById(WindowClass::WalkerDuelLog, 0));
	if (w == nullptr) return "";
	std::string out;
	for (const std::string &s : w->ResultLines()) out += s + "\n";
	for (const WalkerDuelHit &h : w->log.hits) out += w->HitLine(h) + "\n";
	return out;
}
