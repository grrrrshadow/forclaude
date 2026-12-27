/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file rail_sharing_gui.cpp The window of the shared tracks: the other companies, each with a square for "may on my
 * tracks" and one for "may detach wagons at my stations", green or red, a click turns it (the player, 26. 12.: "v seznamu
 * společností daj zelenou firmam kterym povoli vjezd na svoje koleje", "jako si hrač rozhodne koho pusti na svy koleje tak
 * hned vybere jestli ta společnost muže i odpojit vagony u něj"). And whether each lets the company on its own.
 */

#include "stdafx.h"
#include "rail_sharing.h"
#include "rail_sharing_gui.h"
#include "command_func.h"
#include "company_func.h"
#include "company_gui.h"
#include "gfx_func.h"
#include "strings_func.h"
#include "window_func.h"
#include "window_gui.h"
#include "walker_inventory.h"

#include "table/strings.h"
#include "table/sprites.h"

#include "safeguards.h"

/** Widgets of the window. */
enum RailSharingWidgets : WidgetID {
	WID_RS_CAPTION, ///< Caption.
	WID_RS_LIST, ///< The companies.
};

/** The window of the shared tracks of one company. */
struct RailSharingWindow : Window {
	int line_height = 0; ///< One company's row.
	int name_width = 0; ///< Its name.
	int column_width = 0; ///< One square's column.
	Dimension icon{}; ///< The company icon.

	RailSharingWindow(WindowDesc &desc, WindowNumber window_number) : Window(desc)
	{
		this->InitNested(window_number);
		this->owner = this->window_number;
	}

	CompanyID Company() const { return this->window_number; }

	/** The other companies, in the order of their numbers. */
	std::vector<CompanyID> Others() const
	{
		std::vector<CompanyID> others;
		for (const ::Company *c : ::Company::Iterate()) {
			if (c->index != this->Company()) others.push_back(c->index);
		}
		return others;
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_RS_CAPTION) return GetString(STR_RAIL_SHARING_CAPTION, this->Company());
		return this->Window::GetWidgetString(widget, stringid);
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget != WID_RS_LIST) return;
		this->icon = GetSpriteSize(SPR_COMPANY_ICON);
		/* Rows tall enough for a finger on a phone. */
		this->line_height = std::max<int>(this->icon.height, GetCharacterHeight(FontSize::Normal)) * 2;
		this->name_width = GetStringBoundingBox(STR_RAIL_SHARING_COMPANY).width;
		for (const ::Company *c : ::Company::Iterate()) {
			this->name_width = std::max<int>(this->name_width, GetStringBoundingBox(GetString(STR_COMPANY_NAME, c->index)).width);
		}
		this->column_width = 0;
		for (StringID s : {STR_RAIL_SHARING_TRACKS, STR_RAIL_SHARING_DETACH, STR_RAIL_SHARING_LETS_ME}) {
			this->column_width = std::max<int>(this->column_width, GetStringBoundingBox(s).width);
		}
		this->column_width = std::max<int>(this->column_width, GetStringBoundingBox(GetString(STR_RAIL_SHARING_KOTS_VALUE, 9999, 9999)).width);
		this->column_width += WidgetDimensions::scaled.hsep_wide * 2;
		size.width = WidgetDimensions::scaled.framerect.Horizontal() + this->icon.width + WidgetDimensions::scaled.hsep_wide +
				this->name_width + WidgetDimensions::scaled.hsep_wide + this->column_width * 4;
		/* A header and the other companies there are (the window is built again when one comes or goes). */
		/* Another company's window: one row more, saying only its owner sets it (the player, 26. 12.: clicked in it and
		 * nothing changed -- he was looking at the other company's window). */
		const int note = (this->Company() != _local_company || !_settings_game.economy.rail_sharing) ? 1 : 0;
		size.height = WidgetDimensions::scaled.framerect.Vertical() + this->line_height * (1 + note + std::max<int>(1, static_cast<int>(this->Others().size())));
	}

	/** The rectangle of the square of the row and column. */
	Rect Square(const Rect &ir, int row, int column) const
	{
		const bool rtl = _current_text_dir == TD_RTL;
		const int x = this->icon.width + WidgetDimensions::scaled.hsep_wide + this->name_width + WidgetDimensions::scaled.hsep_wide + column * this->column_width;
		const int side = this->line_height * 2 / 3;
		Rect cell = ir.Indent(x, rtl).WithWidth(this->column_width, rtl);
		const int top = ir.top + this->line_height * (row + 1) + (this->line_height - side) / 2;
		const int width = std::min<int>(side * 2, cell.Width() - WidgetDimensions::scaled.hsep_wide * 2);
		const int left = cell.left + (cell.Width() - width) / 2;
		return Rect{left, top, left + width - 1, top + side - 1};
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_RS_LIST) return;
		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		const bool rtl = _current_text_dir == TD_RTL;
		const int text_dy = (this->line_height - GetCharacterHeight(FontSize::Normal)) / 2;
		const ::Company *me = ::Company::GetIfValid(this->Company());
		if (me == nullptr) return;

		/* Sharing off: the table all the same, every square red, and the KOTS (the player, 27. 12.: "zobrazuj sdileni
		 * pořad i když je vypnute, budou čtverečky červene"). */
		const bool on = _settings_game.economy.rail_sharing;

		/* The header. */
		const int name_x = this->icon.width + WidgetDimensions::scaled.hsep_wide;
		DrawString(ir.Indent(name_x, rtl).WithWidth(this->name_width, rtl).left, ir.Indent(name_x, rtl).WithWidth(this->name_width, rtl).right, ir.top + text_dy, STR_RAIL_SHARING_COMPANY);
		int column = 0;
		for (StringID s : {STR_RAIL_SHARING_TRACKS, STR_RAIL_SHARING_DETACH, STR_RAIL_SHARING_LETS_ME, STR_RAIL_SHARING_KOTS}) {
			const int x = name_x + this->name_width + WidgetDimensions::scaled.hsep_wide + column * this->column_width;
			Rect cell = ir.Indent(x, rtl).WithWidth(this->column_width, rtl);
			DrawString(cell.left, cell.right, ir.top + text_dy, s, TextColour::Black, AlignmentH::Centre);
			column++;
		}

		const std::vector<CompanyID> others = this->Others();
		if (!on || this->Company() != _local_company) {
			const int rows = std::max<int>(1, static_cast<int>(others.size()));
			DrawString(ir.left, ir.right, ir.top + this->line_height * (1 + rows) + text_dy, on ? STR_RAIL_SHARING_NOT_YOURS : STR_RAIL_SHARING_OFF, TextColour::Black, AlignmentH::Centre);
		}
		if (others.empty()) {
			DrawString(ir.left, ir.right, ir.top + this->line_height + text_dy, STR_RAIL_SHARING_NOBODY);
			return;
		}
		int row = 0;
		for (CompanyID other : others) {
			const int y = ir.top + this->line_height * (row + 1);
			DrawCompanyIcon(other, rtl ? ir.right - this->icon.width : ir.left, y + (this->line_height - this->icon.height) / 2);
			DrawString(ir.Indent(name_x, rtl).WithWidth(this->name_width, rtl).left, ir.Indent(name_x, rtl).WithWidth(this->name_width, rtl).right, y + text_dy,
					GetString(STR_COMPANY_NAME, other));

			const bool tracks = on && me->rail_sharing_allowed.Test(other);
			const bool detach = on && me->rail_sharing_detach.Test(other);
			const ::Company *oc = ::Company::GetIfValid(other);
			const bool lets_me = on && oc != nullptr && oc->rail_sharing_allowed.Test(me->index);
			const bool values[3] = {tracks, detach, lets_me};
			for (int col = 0; col < 3; col++) {
				Rect sq = this->Square(ir, row, col);
				/* The detach square greyed while the tracks are red: it says nothing then. */
				const bool dim = col == 1 && !tracks;
				GfxFillRect(sq, PC_BLACK);
				GfxFillRect(sq.Shrink(WidgetDimensions::scaled.bevel), dim ? PC_GREY : (values[col] ? PC_GREEN : PC_RED));
			}
			/* KOTS after the squares: how many of the other's players this company's killed, and the other of its. */
			{
				const int x = name_x + this->name_width + WidgetDimensions::scaled.hsep_wide + 3 * this->column_width;
				const Rect cell = ir.Indent(x, rtl).WithWidth(this->column_width, rtl);
				const uint mine = _walker_kots[me->index.base()].killed[other.base()], theirs = _walker_kots[other.base()].killed[me->index.base()];
				DrawString(cell.left, cell.right, y + text_dy, GetString(STR_RAIL_SHARING_KOTS_VALUE, mine, theirs), TextColour::Black, AlignmentH::Centre);
			}
			row++;
		}
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget != WID_RS_LIST || !_settings_game.economy.rail_sharing) return;
		/* Only the company's own player sets its leave. */
		if (this->Company() != _local_company) return;
		const ::Company *me = ::Company::GetIfValid(this->Company());
		if (me == nullptr) return;
		const Rect ir = this->GetWidget<NWidgetBase>(WID_RS_LIST)->GetCurrentRect().Shrink(WidgetDimensions::scaled.framerect);
		const int row = (pt.y - ir.top) / this->line_height - 1;
		const std::vector<CompanyID> others = this->Others();
		if (row < 0 || row >= static_cast<int>(others.size())) return;
		const CompanyID other = others[row];
		for (int col = 0; col < 2; col++) {
			/* The whole column of the row counts, not only the square: a finger on a phone. */
			const bool rtl = _current_text_dir == TD_RTL;
			const int x = this->icon.width + WidgetDimensions::scaled.hsep_wide + this->name_width + WidgetDimensions::scaled.hsep_wide + col * this->column_width;
			const Rect cell = ir.Indent(x, rtl).WithWidth(this->column_width, rtl);
			if (pt.x < cell.left || pt.x > cell.right) continue;
			const bool tracks = me->rail_sharing_allowed.Test(other);
			const bool detach = me->rail_sharing_detach.Test(other);
			if (col == 0) {
				Command<Commands::SetRailSharing>::Post(STR_ERROR_RAIL_SHARING_CANT, other, !tracks, false);
			} else if (tracks) {
				Command<Commands::SetRailSharing>::Post(STR_ERROR_RAIL_SHARING_CANT, other, true, !detach);
			}
			return;
		}
	}

	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (!gui_scope) return;
		if (!::Company::IsValidID(this->Company())) {
			this->Close();
			return;
		}
		this->ReInit();
	}
};

static constexpr std::initializer_list<NWidgetPart> _nested_rail_sharing_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_RS_CAPTION), SetToolTip(STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey, WID_RS_LIST), SetToolTip(STR_RAIL_SHARING_TOOLTIP),
	EndContainer(),
};

static WindowDesc _rail_sharing_desc(
	WindowPosition::Automatic, "rail_sharing", 0, 0,
	WindowClass::RailSharing, WindowClass::None,
	{},
	_nested_rail_sharing_widgets
);

/** Open the window of the shared tracks of the company. */
void ShowRailSharingWindow(CompanyID company)
{
	if (!Company::IsValidID(company)) return;
	AllocateWindowDescFront<RailSharingWindow>(_rail_sharing_desc, company);
}
