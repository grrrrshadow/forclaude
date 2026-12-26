/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file vehicle_gui.cpp The base GUI for all vehicles. */

#include "stdafx.h"
#include "vehicle_config.h"
#include "debug.h"
#include "company_func.h"
#include "gui.h"
#include "textbuf_gui.h"
#include "command_func.h"
#include "vehicle_gui_base.h"
#include "viewport_func.h"
#include "newgrf_text.h"
#include "newgrf_debug.h"
#include "roadveh.h"
#include "train.h"
#include "aircraft.h"
#include "ship.h"
#include "airport.h"
#include "industry.h"
#include "industry_cmd.h"
#include "depot_map.h"
#include "group_gui.h"
#include "strings_func.h"
#include "vehicle_func.h"
#include "autoreplace_gui.h"
#include "string_func.h"
#include "dropdown_type.h"
#include "dropdown_func.h"
#include "timetable.h"
#include "articulated_vehicles.h"
#include "core/geometry_func.hpp"
#include "core/container_func.hpp"
#include "company_base.h"
#include "engine_func.h"
#include "station_base.h"
#include "tilehighlight_func.h"
#include "zoom_func.h"
#include "depot_cmd.h"
#include "vehicle_cmd.h"
#include "order_cmd.h"
#include "roadveh_cmd.h"
#include "train_cmd.h"
#include "hotkeys.h"
#include "group_cmd.h"
#include "three_d_vehicle_object.h"

#include "table/strings.h"

#include "road_on_rail.h"

#include "rail_sharing.h"

#include "safeguards.h"


static EnumIndexArray<VehicleTypeIndexArray<BaseVehicleListWindow::GroupBy>, VehicleListType, VehicleListType::End> _grouping{};
static std::array<Sorting, BaseVehicleListWindow::GB_END> _sorting{};

static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleNumberSorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleNameSorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleAgeSorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleProfitThisYearSorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleProfitLastYearSorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleCargoSorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleReliabilitySorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleMaxSpeedSorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleModelSorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleValueSorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleLengthSorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleTimeToLiveSorter;
static BaseVehicleListWindow::VehicleIndividualSortFunction VehicleTimetableDelaySorter;
static BaseVehicleListWindow::VehicleGroupSortFunction VehicleGroupLengthSorter;
static BaseVehicleListWindow::VehicleGroupSortFunction VehicleGroupTotalProfitThisYearSorter;
static BaseVehicleListWindow::VehicleGroupSortFunction VehicleGroupTotalProfitLastYearSorter;
static BaseVehicleListWindow::VehicleGroupSortFunction VehicleGroupAverageProfitThisYearSorter;
static BaseVehicleListWindow::VehicleGroupSortFunction VehicleGroupAverageProfitLastYearSorter;

/** Wrapper to convert a VehicleIndividualSortFunction to a VehicleGroupSortFunction. @copydoc GUIList::Sorter */
template <BaseVehicleListWindow::VehicleIndividualSortFunction func>
static bool VehicleIndividualToGroupSorterWrapper(GUIVehicleGroup const &a, GUIVehicleGroup const &b)
{
	return func(*(a.vehicles_begin), *(b.vehicles_begin));
}

const std::initializer_list<BaseVehicleListWindow::VehicleGroupSortFunction * const> BaseVehicleListWindow::vehicle_group_none_sorter_funcs = {
	&VehicleIndividualToGroupSorterWrapper<VehicleNumberSorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleNameSorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleAgeSorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleProfitThisYearSorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleProfitLastYearSorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleCargoSorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleReliabilitySorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleMaxSpeedSorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleModelSorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleValueSorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleLengthSorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleTimeToLiveSorter>,
	&VehicleIndividualToGroupSorterWrapper<VehicleTimetableDelaySorter>,
};

const std::initializer_list<const StringID> BaseVehicleListWindow::vehicle_group_none_sorter_names_calendar = {
	STR_SORT_BY_NUMBER,
	STR_SORT_BY_NAME,
	STR_SORT_BY_AGE,
	STR_SORT_BY_PROFIT_THIS_YEAR,
	STR_SORT_BY_PROFIT_LAST_YEAR,
	STR_SORT_BY_TOTAL_CAPACITY_PER_CARGOTYPE,
	STR_SORT_BY_RELIABILITY,
	STR_SORT_BY_MAX_SPEED,
	STR_SORT_BY_MODEL,
	STR_SORT_BY_VALUE,
	STR_SORT_BY_LENGTH,
	STR_SORT_BY_LIFE_TIME,
	STR_SORT_BY_TIMETABLE_DELAY,
};

const std::initializer_list<const StringID> BaseVehicleListWindow::vehicle_group_none_sorter_names_wallclock = {
	STR_SORT_BY_NUMBER,
	STR_SORT_BY_NAME,
	STR_SORT_BY_AGE,
	STR_SORT_BY_PROFIT_THIS_PERIOD,
	STR_SORT_BY_PROFIT_LAST_PERIOD,
	STR_SORT_BY_TOTAL_CAPACITY_PER_CARGOTYPE,
	STR_SORT_BY_RELIABILITY,
	STR_SORT_BY_MAX_SPEED,
	STR_SORT_BY_MODEL,
	STR_SORT_BY_VALUE,
	STR_SORT_BY_LENGTH,
	STR_SORT_BY_LIFE_TIME,
	STR_SORT_BY_TIMETABLE_DELAY,
};

const std::initializer_list<BaseVehicleListWindow::VehicleGroupSortFunction * const> BaseVehicleListWindow::vehicle_group_shared_orders_sorter_funcs = {
	&VehicleGroupLengthSorter,
	&VehicleGroupTotalProfitThisYearSorter,
	&VehicleGroupTotalProfitLastYearSorter,
	&VehicleGroupAverageProfitThisYearSorter,
	&VehicleGroupAverageProfitLastYearSorter,
};

const std::initializer_list<const StringID> BaseVehicleListWindow::vehicle_group_shared_orders_sorter_names_calendar = {
	STR_SORT_BY_NUM_VEHICLES,
	STR_SORT_BY_TOTAL_PROFIT_THIS_YEAR,
	STR_SORT_BY_TOTAL_PROFIT_LAST_YEAR,
	STR_SORT_BY_AVERAGE_PROFIT_THIS_YEAR,
	STR_SORT_BY_AVERAGE_PROFIT_LAST_YEAR,
};

const std::initializer_list<const StringID> BaseVehicleListWindow::vehicle_group_shared_orders_sorter_names_wallclock = {
	STR_SORT_BY_NUM_VEHICLES,
	STR_SORT_BY_TOTAL_PROFIT_THIS_PERIOD,
	STR_SORT_BY_TOTAL_PROFIT_LAST_PERIOD,
	STR_SORT_BY_AVERAGE_PROFIT_THIS_PERIOD,
	STR_SORT_BY_AVERAGE_PROFIT_LAST_PERIOD,
};

const std::initializer_list<const StringID> BaseVehicleListWindow::vehicle_group_by_names = {
	STR_GROUP_BY_NONE,
	STR_GROUP_BY_SHARED_ORDERS,
};

/** List of depot name strings for each \c VehicleType. */
const VehicleTypeIndexArray<const StringID> BaseVehicleListWindow::vehicle_depot_name = {
	STR_VEHICLE_LIST_SEND_TRAIN_TO_DEPOT,
	STR_VEHICLE_LIST_SEND_ROAD_VEHICLE_TO_DEPOT,
	STR_VEHICLE_LIST_SEND_SHIP_TO_DEPOT,
	STR_VEHICLE_LIST_SEND_AIRCRAFT_TO_HANGAR
};

BaseVehicleListWindow::BaseVehicleListWindow(WindowDesc &desc, const VehicleListIdentifier &vli) : Window(desc), vli(vli)
{
	this->vehicle_sel = VehicleID::Invalid();
	this->grouping = _grouping[vli.type][vli.vtype];
	this->UpdateSortingFromGrouping();
}

std::span<const StringID> BaseVehicleListWindow::GetVehicleSorterNames() const
{
	switch (this->grouping) {
		case GB_NONE:
			return TimerGameEconomy::UsingWallclockUnits() ? vehicle_group_none_sorter_names_wallclock : vehicle_group_none_sorter_names_calendar;
		case GB_SHARED_ORDERS:
			return TimerGameEconomy::UsingWallclockUnits() ? vehicle_group_shared_orders_sorter_names_wallclock : vehicle_group_shared_orders_sorter_names_calendar;
		default:
			NOT_REACHED();
	}
}

/**
 * Get the number of digits of space required for the given number.
 * @param number The number.
 * @return The number of digits to allocate space for.
 */
uint CountDigitsForAllocatingSpace(uint number)
{
	if (number >= 10000) return 5;
	if (number >= 1000) return 4;
	if (number >= 100) return 3;

	/*
	 * When the smallest unit number is less than 10, it is
	 * quite likely that it will expand to become more than
	 * 10 quite soon.
	 */
	return 2;
}

/**
 * Get the number of digits the biggest unit number of a set of vehicles has.
 * @param vehicles The list of vehicles.
 * @return The number of digits to allocate space for.
 */
uint GetUnitNumberDigits(VehicleList &vehicles)
{
	uint unitnumber = 0;
	for (const Vehicle *v : vehicles) {
		unitnumber = std::max<uint>(unitnumber, v->unitnumber);
	}

	return CountDigitsForAllocatingSpace(unitnumber);
}

void BaseVehicleListWindow::BuildVehicleList()
{
	if (!this->vehgroups.NeedRebuild()) return;

	Debug(misc, 3, "Building vehicle list type {} for company {} given index {}", this->vli.type, this->vli.company, this->vli.index);

	this->vehgroups.clear();

	GenerateVehicleSortList(&this->vehicles, this->vli);

	CargoTypes used{};
	for (const Vehicle *v : this->vehicles) {
		for (const Vehicle *u = v; u != nullptr; u = u->Next()) {
			if (u->cargo_cap > 0) used.Set(u->cargo_type);
		}
	}
	this->used_cargoes = used;

	if (this->grouping == GB_NONE) {
		uint max_unitnumber = 0;
		for (auto it = this->vehicles.begin(); it != this->vehicles.end(); ++it) {
			this->vehgroups.emplace_back(it, it + 1);

			max_unitnumber = std::max<uint>(max_unitnumber, (*it)->unitnumber);
		}
		this->unitnumber_digits = CountDigitsForAllocatingSpace(max_unitnumber);
	} else {
		/* Sort by the primary vehicle; we just want all vehicles that share the same orders to form a contiguous range. */
		std::stable_sort(this->vehicles.begin(), this->vehicles.end(), [](const Vehicle * const &u, const Vehicle * const &v) {
			return u->FirstShared() < v->FirstShared();
		});

		uint max_num_vehicles = 0;

		VehicleList::const_iterator begin = this->vehicles.begin();
		while (begin != this->vehicles.end()) {
			VehicleList::const_iterator end = std::find_if_not(begin, this->vehicles.cend(), [first_shared = (*begin)->FirstShared()](const Vehicle * const &v) {
				return v->FirstShared() == first_shared;
			});

			this->vehgroups.emplace_back(begin, end);

			max_num_vehicles = std::max<uint>(max_num_vehicles, static_cast<uint>(end - begin));

			begin = end;
		}

		this->unitnumber_digits = CountDigitsForAllocatingSpace(max_num_vehicles);
	}
	this->FilterVehicleList();

	this->vehgroups.RebuildDone();
	this->vscroll->SetCount(this->vehgroups.size());
}

/**
 * Check whether a single vehicle should pass the filter.
 *
 * @param v The vehicle to check.
 * @param cargo_type The cargo to filter for.
 * @return true iff the vehicle carries the cargo.
 */
static bool CargoFilterSingle(const Vehicle *v, const CargoType cargo_type)
{
	if (cargo_type == CargoFilterCriteria::CF_ANY) {
		return true;
	} else if (cargo_type == CargoFilterCriteria::CF_NONE) {
		for (const Vehicle *w = v; w != nullptr; w = w->Next()) {
			if (w->cargo_cap > 0) {
				return false;
			}
		}
		return true;
	} else if (cargo_type == CargoFilterCriteria::CF_FREIGHT) {
		bool have_capacity = false;
		for (const Vehicle *w = v; w != nullptr; w = w->Next()) {
			if (w->cargo_cap > 0) {
				if (IsCargoInClass(w->cargo_type, CargoClass::Passengers)) {
					return false;
				} else {
					have_capacity = true;
				}
			}
		}
		return have_capacity;
	} else {
		for (const Vehicle *w = v; w != nullptr; w = w->Next()) {
			if (w->cargo_cap > 0 && w->cargo_type == cargo_type) {
				return true;
			}
		}
		return false;
	}
}

/**
 * Check whether a vehicle can carry a specific cargo.
 *
 * @param vehgroup The vehicle group which contains the vehicle to be checked
 * @param cargo_type The cargo what we are looking for
 * @return Whether the vehicle can carry the specified cargo or not
 */
static bool CargoFilter(const GUIVehicleGroup *vehgroup, const CargoType cargo_type)
{
	auto it = vehgroup->vehicles_begin;

	/* Check if any vehicle in the group matches; if so, the whole group does. */
	for (; it != vehgroup->vehicles_end; it++) {
		if (CargoFilterSingle(*it, cargo_type)) return true;
	}

	return false;
}

/**
 * Test if cargo icon overlays should be drawn.
 * @returns true iff cargo icon overlays should be drawn.
 */
bool ShowCargoIconOverlay()
{
	return _shift_pressed && _ctrl_pressed;
}

/**
 * Add a cargo icon to the list of overlays.
 * @param overlays List of overlays.
 * @param x Horizontal position.
 * @param width Width available.
 * @param v Vehicle to add.
 */
void AddCargoIconOverlay(std::vector<CargoIconOverlay> &overlays, int x, int width, const Vehicle *v)
{
	bool rtl = _current_text_dir == TD_RTL;
	if (!v->IsArticulatedPart() || v->cargo_type != v->Previous()->cargo_type) {
		/* Add new overlay slot. */
		overlays.emplace_back(rtl ? x - width : x, rtl ? x : x + width, v->cargo_type, v->cargo_cap);
	} else {
		/* This is an articulated part with the same cargo type, adjust left or right of last overlay slot. */
		if (rtl) {
			overlays.back().left -= width;
		} else {
			overlays.back().right += width;
		}
		overlays.back().cargo_cap += v->cargo_cap;
	}
}

/**
 * Draw a cargo icon overlaying an existing sprite, with a black contrast outline.
 * @param x Horizontal position from left.
 * @param y Vertical position from top.
 * @param cargo_type Cargo type to draw icon for.
 */
void DrawCargoIconOverlay(int x, int y, CargoType cargo_type)
{
	if (!ShowCargoIconOverlay()) return;
	if (!IsValidCargoType(cargo_type)) return;

	const CargoSpec *cs = CargoSpec::Get(cargo_type);

	SpriteID spr = cs->GetCargoIcon();
	if (spr == 0) return;

	Dimension d = GetSpriteSize(spr);
	d.width /= 2;
	d.height /= 2;
	int one = ScaleGUITrad(1);

	/* Draw the cargo icon in black shifted 4 times to create the outline. */
	DrawSprite(spr, PALETTE_ALL_BLACK, x - d.width - one, y - d.height);
	DrawSprite(spr, PALETTE_ALL_BLACK, x - d.width + one, y - d.height);
	DrawSprite(spr, PALETTE_ALL_BLACK, x - d.width, y - d.height - one);
	DrawSprite(spr, PALETTE_ALL_BLACK, x - d.width, y - d.height + one);
	/* Draw the cargo icon normally. */
	DrawSprite(spr, PAL_NONE, x - d.width, y - d.height);
}

/**
 * Draw a list of cargo icon overlays.
 * @param overlays List of overlays.
 * @param y Vertical position.
 */
void DrawCargoIconOverlays(std::span<const CargoIconOverlay> overlays, int y)
{
	for (const auto &cio : overlays) {
		if (cio.cargo_cap == 0) continue;
		DrawCargoIconOverlay((cio.left + cio.right) / 2, y, cio.cargo_type);
	}
}

static GUIVehicleGroupList::FilterFunction * const _vehicle_group_filter_funcs[] = {
	&CargoFilter,
};

/**
 * Set cargo filter for the vehicle group list.
 * @param cargo_type The cargo to be set.
 */
void BaseVehicleListWindow::SetCargoFilter(CargoType cargo_type)
{
	if (this->cargo_filter_criteria != cargo_type) {
		this->cargo_filter_criteria = cargo_type;
		/* Deactivate filter if criteria is 'Show All', activate it otherwise. */
		this->vehgroups.SetFilterState(this->cargo_filter_criteria != CargoFilterCriteria::CF_ANY);
		this->vehgroups.SetFilterType(0);
		this->vehgroups.ForceRebuild();
	}
}

/**
 *Populate the filter list and set the cargo filter criteria.
 */
void BaseVehicleListWindow::SetCargoFilterArray()
{
	this->cargo_filter_criteria = CargoFilterCriteria::CF_ANY;
	this->vehgroups.SetFilterFuncs(_vehicle_group_filter_funcs);
	this->vehgroups.SetFilterState(this->cargo_filter_criteria != CargoFilterCriteria::CF_ANY);
}

/**
 *Filter the engine list against the currently selected cargo filter.
 */
void BaseVehicleListWindow::FilterVehicleList()
{
	this->vehgroups.Filter(this->cargo_filter_criteria);
	if (this->vehicles.empty()) {
		/* No vehicle passed through the filter, invalidate the previously selected vehicle */
		this->vehicle_sel = VehicleID::Invalid();
	} else if (this->vehicle_sel != VehicleID::Invalid() && std::ranges::find(this->vehicles, Vehicle::Get(this->vehicle_sel)) == this->vehicles.end()) { // previously selected engine didn't pass the filter, remove selection
		this->vehicle_sel = VehicleID::Invalid();
	}
}

/**
 * Compute the size for the Action dropdown.
 * @param show_autoreplace If true include the autoreplace item.
 * @param show_group If true include group-related stuff.
 * @param show_create If true include group-create item.
 * @return Required size.
 */
Dimension BaseVehicleListWindow::GetActionDropdownSize(bool show_autoreplace, bool show_group, bool show_create)
{
	Dimension d = {0, 0};

	if (show_autoreplace) d = maxdim(d, GetStringBoundingBox(STR_VEHICLE_LIST_REPLACE_VEHICLES));
	d = maxdim(d, GetStringBoundingBox(STR_VEHICLE_LIST_SEND_FOR_SERVICING));
	d = maxdim(d, GetStringBoundingBox(this->vehicle_depot_name[this->vli.vtype]));

	if (show_group) {
		d = maxdim(d, GetStringBoundingBox(STR_GROUP_ADD_SHARED_VEHICLE));
		d = maxdim(d, GetStringBoundingBox(STR_GROUP_REMOVE_ALL_VEHICLES));
	} else if (show_create) {
		d = maxdim(d, GetStringBoundingBox(STR_VEHICLE_LIST_CREATE_GROUP));
	}

	return d;
}

void BaseVehicleListWindow::OnInit()
{
	this->order_arrow_width = std::max(GetStringBoundingBox(STR_JUST_LEFT_ARROW, FontSize::Small).width, GetStringBoundingBox(STR_JUST_RIGHT_ARROW, FontSize::Small).width);
	this->SetCargoFilterArray();
}

StringID BaseVehicleListWindow::GetCargoFilterLabel(CargoType cargo_type) const
{
	switch (cargo_type) {
		case CargoFilterCriteria::CF_ANY: return STR_CARGO_TYPE_FILTER_ALL;
		case CargoFilterCriteria::CF_FREIGHT: return STR_CARGO_TYPE_FILTER_FREIGHT;
		case CargoFilterCriteria::CF_NONE: return STR_CARGO_TYPE_FILTER_NONE;
		default: return CargoSpec::Get(cargo_type)->name;
	}
}

/**
 * Build drop down list for cargo filter selection.
 * @param full If true, build list with all cargo types, instead of only used cargo types.
 * @return Drop down list for cargo filter.
 */
DropDownList BaseVehicleListWindow::BuildCargoDropDownList(bool full) const
{
	DropDownList list;

	/* Add item for disabling filtering. */
	list.push_back(MakeDropDownListStringItem(this->GetCargoFilterLabel(CargoFilterCriteria::CF_ANY), CargoFilterCriteria::CF_ANY));
	/* Add item for freight (i.e. vehicles with cargo capacity and with no passenger capacity). */
	list.push_back(MakeDropDownListStringItem(this->GetCargoFilterLabel(CargoFilterCriteria::CF_FREIGHT), CargoFilterCriteria::CF_FREIGHT));
	/* Add item for vehicles not carrying anything, e.g. train engines. */
	list.push_back(MakeDropDownListStringItem(this->GetCargoFilterLabel(CargoFilterCriteria::CF_NONE), CargoFilterCriteria::CF_NONE));

	/* Add cargos */
	Dimension d = GetLargestCargoIconSize();
	for (const CargoSpec *cs : _sorted_cargo_specs) {
		if (!full && !this->used_cargoes.Test(cs->Index())) continue;
		list.push_back(MakeDropDownListIconItem(d, cs->GetCargoIcon(), PAL_NONE, cs->name, cs->Index(), false, !this->used_cargoes.Test(cs->Index())));
	}

	return list;
}

/**
 * Display the Action dropdown window.
 * @param show_autoreplace If true include the autoreplace item.
 * @param show_group If true include group-related stuff.
 * @param show_create If true include group-create item.
 * @return Itemlist for dropdown
 */
DropDownList BaseVehicleListWindow::BuildActionDropdownList(bool show_autoreplace, bool show_group, bool show_create)
{
	DropDownList list;

	/* Autoreplace actions. */
	if (show_autoreplace) {
		list.push_back(MakeDropDownListStringItem(STR_VEHICLE_LIST_REPLACE_VEHICLES, ADI_REPLACE));
		list.push_back(MakeDropDownListDividerItem());
	}

	/* Group actions. */
	if (show_group) {
		list.push_back(MakeDropDownListStringItem(STR_GROUP_ADD_SHARED_VEHICLE, ADI_ADD_SHARED));
		list.push_back(MakeDropDownListStringItem(STR_GROUP_REMOVE_ALL_VEHICLES, ADI_REMOVE_ALL));
		list.push_back(MakeDropDownListDividerItem());
	} else if (show_create) {
		list.push_back(MakeDropDownListStringItem(STR_VEHICLE_LIST_CREATE_GROUP, ADI_CREATE_GROUP));
		list.push_back(MakeDropDownListDividerItem());
	}

	/* Depot actions. */
	list.push_back(MakeDropDownListStringItem(STR_VEHICLE_LIST_SEND_FOR_SERVICING, ADI_SERVICE));
	list.push_back(MakeDropDownListStringItem(this->vehicle_depot_name[this->vli.vtype], ADI_DEPOT));

	return list;
}

/** Cached values for VehicleNameSorter to spare many GetString() calls. */
static const Vehicle *_last_vehicle[2] = { nullptr, nullptr };

void BaseVehicleListWindow::SortVehicleList()
{
	if (this->vehgroups.Sort()) return;

	/* invalidate cached values for name sorter - vehicle names could change */
	_last_vehicle[0] = _last_vehicle[1] = nullptr;
}

void DepotSortList(VehicleList *list)
{
	if (list->size() < 2) return;
	std::sort(list->begin(), list->end(), &VehicleNumberSorter);
}

/**
 * Draw the vehicle profit button in the vehicle list window.
 * @param age The age of the vehicle.
 * @param display_profit_last_year The profit last year.
 * @param num_vehicles The number of vehicles in the group.
 * @param x The X-coordinate to draw the button at.
 * @param y The Y-coordinate to draw the button at.
 */
static void DrawVehicleProfitButton(TimerGameEconomy::Date age, Money display_profit_last_year, uint num_vehicles, int x, int y)
{
	SpriteID spr;

	/* draw profit-based coloured icons */
	if (age <= VEHICLE_PROFIT_MIN_AGE) {
		spr = SPR_PROFIT_NA;
	} else if (display_profit_last_year < 0) {
		spr = SPR_PROFIT_NEGATIVE;
	} else if (display_profit_last_year < VEHICLE_PROFIT_THRESHOLD * num_vehicles) {
		spr = SPR_PROFIT_SOME;
	} else {
		spr = SPR_PROFIT_LOT;
	}
	DrawSprite(spr, PAL_NONE, x, y);
}

/** Maximum number of refit cycles we try, to prevent infinite loops. And we store only a byte anyway */
static const uint MAX_REFIT_CYCLE = 256;

/**
 * Get the best fitting subtype when 'cloning'/'replacing' \a v_from with \a v_for.
 * All articulated parts of both vehicles are tested to find a possibly shared subtype.
 * For \a v_for only vehicle refittable to \a dest_cargo_type are considered.
 * @param v_from the vehicle to match the subtype from
 * @param v_for  the vehicle to get the subtype for
 * @param dest_cargo_type Destination cargo type.
 * @return the best sub type
 */
uint8_t GetBestFittingSubType(Vehicle *v_from, Vehicle *v_for, CargoType dest_cargo_type)
{
	v_from = v_from->GetFirstEnginePart();
	v_for = v_for->GetFirstEnginePart();

	/* Create a list of subtypes used by the various parts of v_for */
	static std::vector<StringID> subtypes;
	subtypes.clear();
	for (; v_from != nullptr; v_from = v_from->HasArticulatedPart() ? v_from->GetNextArticulatedPart() : nullptr) {
		const Engine *e_from = v_from->GetEngine();
		if (!e_from->CanCarryCargo() || !e_from->info.callback_mask.Test(VehicleCallbackMask::CargoSuffix)) continue;
		include(subtypes, GetCargoSubtypeText(v_from));
	}

	uint8_t ret_refit_cyc = 0;
	bool success = false;
	if (!subtypes.empty()) {
		/* Check whether any articulated part is refittable to 'dest_cargo_type' with a subtype listed in 'subtypes' */
		for (Vehicle *v = v_for; v != nullptr; v = v->HasArticulatedPart() ? v->GetNextArticulatedPart() : nullptr) {
			const Engine *e = v->GetEngine();
			if (!e->CanCarryCargo() || !e->info.callback_mask.Test(VehicleCallbackMask::CargoSuffix)) continue;
			if (!e->info.refit_mask.Test(dest_cargo_type) && v->cargo_type != dest_cargo_type) continue;

			CargoType old_cargo_type = v->cargo_type;
			uint8_t old_cargo_subtype = v->cargo_subtype;

			/* Set the 'destination' cargo */
			v->cargo_type = dest_cargo_type;

			/* Cycle through the refits */
			for (uint refit_cyc = 0; refit_cyc < MAX_REFIT_CYCLE; refit_cyc++) {
				v->cargo_subtype = refit_cyc;

				/* Make sure we don't pick up anything cached. */
				v->First()->InvalidateNewGRFCache();
				v->InvalidateNewGRFCache();

				StringID subtype = GetCargoSubtypeText(v);
				if (subtype == STR_EMPTY) break;

				if (std::ranges::find(subtypes, subtype) == subtypes.end()) continue;

				/* We found something matching. */
				ret_refit_cyc = refit_cyc;
				success = true;
				break;
			}

			/* Reset the vehicle's cargo type */
			v->cargo_type    = old_cargo_type;
			v->cargo_subtype = old_cargo_subtype;

			/* Make sure we don't taint the vehicle. */
			v->First()->InvalidateNewGRFCache();
			v->InvalidateNewGRFCache();

			if (success) break;
		}
	}

	return ret_refit_cyc;
}

/** Option to refit a vehicle chain */
struct RefitOption {
	CargoType cargo;    ///< Cargo to refit to
	uint8_t subtype;     ///< Subcargo to use
	StringID string;  ///< GRF-local String to display for the cargo

	/**
	 * Equality operator for #RefitOption.
	 * @param other Compare to this #RefitOption.
	 * @return True if both #RefitOption are equal.
	 */
	inline bool operator == (const RefitOption &other) const
	{
		return other.cargo == this->cargo && other.string == this->string;
	}
};

using RefitOptions = std::map<CargoType, std::vector<RefitOption>, CargoTypeComparator>; ///< Available refit options (subtype and string) associated with each cargo type.

/**
 * Draw the list of available refit options for a consist and highlight the selected refit option (if any).
 * @param refits Available refit options for each (sorted) cargo.
 * @param sel   Selected refit option in the window
 * @param pos   Position of the selected item in caller widow
 * @param rows  Number of rows(capacity) in caller window
 * @param delta Step height in caller window
 * @param r     Rectangle of the matrix widget.
 */
static void DrawVehicleRefitWindow(const RefitOptions &refits, const RefitOption *sel, uint pos, uint rows, uint delta, const Rect &r)
{
	Rect ir = r.Shrink(WidgetDimensions::scaled.matrix);
	uint current = 0;

	bool rtl = _current_text_dir == TD_RTL;
	uint iconwidth = std::max(GetSpriteSize(SPR_CIRCLE_FOLDED).width, GetSpriteSize(SPR_CIRCLE_UNFOLDED).width);
	uint iconheight = GetSpriteSize(SPR_CIRCLE_FOLDED).height;
	PixelColour linecolour = GetColourGradient(Colours::Orange, Shade::Normal);

	int iconleft   = rtl ? ir.right - iconwidth     : ir.left;
	int iconcenter = rtl ? ir.right - iconwidth / 2 : ir.left + iconwidth / 2;
	int iconinner  = rtl ? ir.right - iconwidth     : ir.left + iconwidth;

	Rect tr = ir.Indent(iconwidth + WidgetDimensions::scaled.hsep_wide, rtl);

	/* Draw the list of subtypes for each cargo, and find the selected refit option (by its position). */
	for (const auto &pair : refits) {
		bool has_subtypes = pair.second.size() > 1;
		for (const RefitOption &refit : pair.second) {
			if (current >= pos + rows) break;

			/* Hide subtypes if selected cargo type does not match */
			if ((sel == nullptr || sel->cargo != refit.cargo) && refit.subtype != UINT8_MAX) continue;

			/* Refit options with a position smaller than pos don't have to be drawn. */
			if (current < pos) {
				current++;
				continue;
			}

			if (has_subtypes) {
				if (refit.subtype != UINT8_MAX) {
					/* Draw tree lines */
					int ycenter = tr.top + GetCharacterHeight(FontSize::Normal) / 2;
					GfxDrawLine(iconcenter, tr.top - WidgetDimensions::scaled.matrix.top, iconcenter, (&refit == &pair.second.back()) ? ycenter : tr.top - WidgetDimensions::scaled.matrix.top + delta - 1, linecolour);
					GfxDrawLine(iconcenter, ycenter, iconinner, ycenter, linecolour);
				} else {
					/* Draw expand/collapse icon */
					DrawSprite((sel != nullptr && sel->cargo == refit.cargo) ? SPR_CIRCLE_UNFOLDED : SPR_CIRCLE_FOLDED, PAL_NONE, iconleft, tr.top + (GetCharacterHeight(FontSize::Normal) - iconheight) / 2);
				}
			}

			TextColour colour = (sel != nullptr && sel->cargo == refit.cargo && sel->subtype == refit.subtype) ? TextColour::White : TextColour::Black;
			/* Get the cargo name */
			DrawString(tr, GetString(STR_JUST_STRING_STRING, CargoSpec::Get(refit.cargo)->name, refit.string), colour);

			tr.top += delta;
			current++;
		}
	}
}

/** Refit cargo window. */
struct RefitWindow : public Window {
	const RefitOption *selected_refit = nullptr; ///< Selected refit option.
	RefitOptions refit_list{}; ///< List of refit subtypes available for each sorted cargo.
	VehicleOrderID order = INVALID_VEH_ORDER_ID; ///< If not #INVALID_VEH_ORDER_ID, selection is part of a refit order (rather than execute directly).
	uint information_width = 0; ///< Width required for correctly displaying all cargoes in the information panel.
	Scrollbar *vscroll = nullptr; ///< The main scrollbar.
	Scrollbar *hscroll = nullptr; ///< Only used for long vehicles.
	int vehicle_width = 0; ///< Width of the vehicle being drawn.
	int sprite_left = 0; ///< Left position of the vehicle sprite.
	int sprite_right = 0; ///< Right position of the vehicle sprite.
	uint vehicle_margin = 0; ///< Margin to use while selecting vehicles when the vehicle image is centered.
	int click_x = 0; ///< Position of the first click while dragging.
	VehicleID selected_vehicle{}; ///< First vehicle in the current selection.
	uint8_t num_vehicles = 0; ///< Number of selected vehicles.
	bool auto_refit = false; ///< Select cargo for auto-refitting.
	bool has_config = false; ///< The vehicle's set offers details for the configurator (vehicle_config.h).

	/**
	 * Collects all (cargo, subcargo) refit options of a vehicle chain.
	 */
	/**
	 * Which cargoes a refit told to an order should offer: the ones the wagons
	 * that order is going to collect can take.
	 *
	 * Asking the train is no good here and that is the whole point. A
	 * collecting engine drives into the shed with nothing behind it -- the
	 * wagons are in the shed and it has come for them -- so the chain it
	 * arrives with can only ever answer "nothing can be refitted". What the
	 * order does know is which model it collects, and from the model the
	 * cargoes follow.
	 *
	 * Read from every collecting order back to the nearest one that puts
	 * wagons down, not from the one before this one: the orders are a ring and
	 * which one is "the one before" depends on where the train happens to be
	 * standing, while what it is carrying by the time it gets here does not.
	 * The player's own reading. Any of them naming no model at all means the
	 * train takes whatever comes, so every cargo is offered -- his rule, "if a
	 * type is missing even once, then every cargo".
	 *
	 * @param v          the train
	 * @param index      the order the refit is being told to
	 * @param[out] mask  the cargoes to offer
	 * @return whether this order is one of ours to answer for at all
	 */
	static bool CoupleRefitCargoes(const Vehicle *v, VehicleOrderID index, CargoTypes &mask)
	{
		const Order *here = v->GetOrder(index);
		if (here == nullptr || !here->ShouldGoToCouple() || !here->IsType(OT_GOTO_DEPOT)) return false;

		mask = {};
		uint count = v->GetNumOrders();
		for (uint step = 0; step < count; step++) {
			VehicleOrderID at = (VehicleOrderID)((index + count - step) % count);
			const Order *o = v->GetOrder(at);
			if (o == nullptr) continue;
			/* Where the wagons were put down, the run of collecting ends. */
			if (step != 0 && o->ShouldDecoupleOnDeparture()) break;
			if (!o->ShouldGoToCouple()) continue;
			const EngineID model = o->GetCoupleBuyEngine();
			if (model == EngineID::Invalid()) {
				mask.Set();
				return true;
			}
			mask |= GetUnionOfArticulatedRefitMasks(model, false);
		}
		return true;
	}

	void BuildRefitList()
	{
		/* Store the currently selected RefitOption. */
		std::optional<RefitOption> current_refit_option;
		if (this->selected_refit != nullptr) current_refit_option = *(this->selected_refit);
		this->selected_refit = nullptr;

		this->refit_list.clear();
		Vehicle *v = Vehicle::Get(this->window_number);

		/* A refit told to a collecting order is about the wagons it collects,
		 * not about what happens to be coupled at this moment. */
		if (CargoTypes couple_mask; this->order != INVALID_VEH_ORDER_ID && v->type == VehicleType::Train &&
				CoupleRefitCargoes(v, this->order, couple_mask)) {
			for (const auto &cs : _sorted_cargo_specs) {
				CargoType cargo_type = cs->Index();
				if (!couple_mask.Test(cargo_type)) continue;
				/* Road vehicles are fitted in a depot by hand and never by an
				 * order, the same rule the ordinary list below follows. */
				if (cargo_type == _road_vehicle_cargo) continue;
				this->refit_list[cargo_type].emplace_back(cargo_type, UINT8_MAX, STR_EMPTY);
			}
			this->RestoreRefitSelection(current_refit_option);
			return;
		}

		/* Check only the selected vehicles. */
		VehicleSet vehicles_to_refit;
		GetVehicleSet(vehicles_to_refit, Vehicle::Get(this->selected_vehicle), this->num_vehicles);

		do {
			if (v->type == VehicleType::Train && std::ranges::find(vehicles_to_refit, v->index) == vehicles_to_refit.end()) continue;
			const Engine *e = v->GetEngine();
			CargoTypes cmask = e->info.refit_mask;
			VehicleCallbackMasks callback_mask = e->info.callback_mask;

			/* Skip this engine if it does not carry anything */
			if (!e->CanCarryCargo()) continue;
			/* Skip this engine if we build the list for auto-refitting and engine doesn't allow it. */
			if (this->auto_refit && !e->info.misc_flags.Test(EngineMiscFlag::AutoRefit)) continue;

			/* Loop through all cargoes in the refit mask */
			for (const auto &cs : _sorted_cargo_specs) {
				CargoType cargo_type = cs->Index();
				/* Skip cargo type if it's not listed */
				if (!cmask.Test(cargo_type)) continue;
				/* Road vehicles (CT_ROLA) are fitted in a depot only: not by an
				 * order, not by auto-refit at a station (see RefitVehicle()). */
				if (cargo_type == _road_vehicle_cargo && (this->auto_refit || this->order != INVALID_VEH_ORDER_ID)) continue;

				auto &list = this->refit_list[cargo_type];
				bool first_vehicle = list.empty();
				if (first_vehicle) {
					/* Keeping the current subtype is always an option. It also serves as the option in case of no subtypes */
					list.emplace_back(cargo_type, UINT8_MAX, STR_EMPTY);
				}

				/* Check the vehicle's callback mask for cargo suffixes.
				 * This is not supported for ordered refits, since subtypes only have a meaning
				 * for a specific vehicle at a specific point in time, which conflicts with shared orders,
				 * autoreplace, autorenew, clone, order restoration, ... */
				if (this->order == INVALID_VEH_ORDER_ID && callback_mask.Test(VehicleCallbackMask::CargoSuffix)) {
					/* Make a note of the original cargo type. It has to be
					 * changed to test the cargo & subtype... */
					CargoType temp_cargo = v->cargo_type;
					uint8_t temp_subtype  = v->cargo_subtype;

					v->cargo_type = cargo_type;

					for (uint refit_cyc = 0; refit_cyc < MAX_REFIT_CYCLE; refit_cyc++) {
						v->cargo_subtype = refit_cyc;

						/* Make sure we don't pick up anything cached. */
						v->First()->InvalidateNewGRFCache();
						v->InvalidateNewGRFCache();

						StringID subtype = GetCargoSubtypeText(v);

						if (first_vehicle) {
							/* Append new subtype (don't add duplicates though) */
							if (subtype == STR_EMPTY) break;

							RefitOption option{cargo_type, static_cast<uint8_t>(refit_cyc), subtype};
							include(list, option);
						} else {
							/* Intersect the subtypes of earlier vehicles with the subtypes of this vehicle */
							if (subtype == STR_EMPTY) {
								/* No more subtypes for this vehicle, delete all subtypes >= refit_cyc */
								/* UINT8_MAX item is in front, other subtypes are sorted. So just truncate the list in the right spot */
								for (uint i = 1; i < list.size(); i++) {
									if (list[i].subtype >= refit_cyc) {
										list.erase(list.begin() + i, list.end());
										break;
									}
								}
								break;
							} else {
								/* Check whether the subtype matches with the subtype of earlier vehicles. */
								uint pos = 1;
								while (pos < list.size() && list[pos].subtype != refit_cyc) pos++;
								if (pos < list.size() && list[pos].string != subtype) {
									/* String mismatch, remove item keeping the order */
									list.erase(list.begin() + pos);
								}
							}
						}
					}

					/* Reset the vehicle's cargo type */
					v->cargo_type    = temp_cargo;
					v->cargo_subtype = temp_subtype;

					/* And make sure we haven't tainted the cache */
					v->First()->InvalidateNewGRFCache();
					v->InvalidateNewGRFCache();
				}
			}
		} while (v->IsGroundVehicle() && (v = v->Next()) != nullptr);

		/* And road vehicles (CT_ROLA), offered for any wagon in the set the
		 * way RefitVehicle() takes it: in no set's refit mask, so not found
		 * above, and only in a depot, so not for the order refit window. */
		if (this->order == INVALID_VEH_ORDER_ID && !this->auto_refit && IsValidCargoType(_road_vehicle_cargo) &&
				Vehicle::Get(this->window_number)->type == VehicleType::Train) {
			for (const Train *t = Train::Get(this->window_number); t != nullptr; t = t->Next()) {
				if (std::ranges::find(vehicles_to_refit, t->index) == vehicles_to_refit.end()) continue;
				if (t->IsArticulatedPart() || RailVehInfo(t->engine_type)->railveh_type != RailVehicleType::Wagon) continue;
				if (this->refit_list[_road_vehicle_cargo].empty()) this->refit_list[_road_vehicle_cargo].emplace_back(_road_vehicle_cargo, UINT8_MAX, STR_EMPTY);
				break;
			}
		}

		this->RestoreRefitSelection(current_refit_option);
	}

	/** Put the selection back on what it was on, now the list is made again. */
	void RestoreRefitSelection(const std::optional<RefitOption> &current_refit_option)
	{
		if (current_refit_option.has_value()) {
			for (const auto &pair : this->refit_list) {
				for (const auto &refit : pair.second) {
					if (refit.cargo == current_refit_option->cargo && refit.subtype == current_refit_option->subtype) {
						this->selected_refit = &refit;
						break;
					}
				}
				if (this->selected_refit != nullptr) break;
			}
		}

		this->SetWidgetDisabledState(WID_VR_REFIT, this->selected_refit == nullptr);
	}

	/**
	 * Refresh scrollbar after selection changed
	 */
	void RefreshScrollbar()
	{
		size_t scroll_row = 0;
		size_t rows = 0;
		CargoType cargo = this->selected_refit == nullptr ? INVALID_CARGO : this->selected_refit->cargo;

		for (const auto &pair : this->refit_list) {
			if (pair.first == cargo) {
				/* selected_refit points to an element in the vector so no need to search for it. */
				scroll_row = rows + (this->selected_refit - pair.second.data());
				rows += pair.second.size();
			} else {
				rows++; /* Unselected cargo type is collapsed into one row. */
			}
		}

		this->vscroll->SetCount(rows);
		this->vscroll->ScrollTowards(static_cast<int>(scroll_row));
	}

	/**
	 * Select a row.
	 * @param click_row Clicked row
	 */
	void SetSelection(uint click_row)
	{
		uint row = 0;

		for (const auto &pair : refit_list) {
			for (const RefitOption &refit : pair.second) {
				if (row == click_row) {
					this->selected_refit = &refit;
					return;
				}
				row++;
				/* If this cargo type is not already selected then its subtypes are not visible, so skip the rest. */
				if (this->selected_refit == nullptr || this->selected_refit->cargo != refit.cargo) break;
			}
		}

		/* No selection made */
		this->selected_refit = nullptr;
	}

	RefitWindow(WindowDesc &desc, const Vehicle *v, VehicleOrderID order, bool auto_refit) : Window(desc)
	{
		this->auto_refit = auto_refit;
		this->order = order;
		this->has_config = VehicleHasConfig(v);
		this->CreateNestedTree();

		this->vscroll = this->GetScrollbar(WID_VR_SCROLLBAR);
		this->hscroll = (v->IsGroundVehicle() ? this->GetScrollbar(WID_VR_HSCROLLBAR) : nullptr);
		this->GetWidget<NWidgetCore>(WID_VR_SELECT_HEADER)->SetToolTip(STR_REFIT_TRAIN_LIST_TOOLTIP + to_underlying(v->type));
		this->GetWidget<NWidgetCore>(WID_VR_MATRIX)->SetToolTip(STR_REFIT_TRAIN_LIST_TOOLTIP + to_underlying(v->type));
		NWidgetCore *nwi = this->GetWidget<NWidgetCore>(WID_VR_REFIT);
		nwi->SetStringTip(STR_REFIT_TRAIN_REFIT_BUTTON + to_underlying(v->type), STR_REFIT_TRAIN_REFIT_TOOLTIP + to_underlying(v->type));
		this->GetWidget<NWidgetStacked>(WID_VR_SHOW_HSCROLLBAR)->SetDisplayedPlane(v->IsGroundVehicle() ? 0 : SZSP_HORIZONTAL);
		this->GetWidget<NWidgetCore>(WID_VR_VEHICLE_PANEL_DISPLAY)->SetToolTip((v->type == VehicleType::Train) ? STR_REFIT_SELECT_VEHICLES_TOOLTIP : STR_NULL);

		this->FinishInitNested(v->index);
		this->SetWidgetDisabledState(WID_VR_DETAILS, this->order != INVALID_VEH_ORDER_ID || !this->has_config);
		this->owner = v->owner;

		this->SetWidgetDisabledState(WID_VR_REFIT, this->selected_refit == nullptr);
	}

	void OnInit() override
	{
		/* (Re)build the refit list */
		this->OnInvalidateData(VIWD_CONSIST_CHANGED);
	}

	void OnPaint() override
	{
		/* The configurator is for a vehicle, not for an order, and only where
		 * its set offers something to choose. */
		this->SetWidgetDisabledState(WID_VR_DETAILS, this->order != INVALID_VEH_ORDER_ID || !this->has_config);

		/* Determine amount of items for scroller. */
		if (this->hscroll != nullptr) this->hscroll->SetCount(this->vehicle_width);

		/* Calculate sprite position. */
		NWidgetCore *vehicle_panel_display = this->GetWidget<NWidgetCore>(WID_VR_VEHICLE_PANEL_DISPLAY);
		int sprite_width = std::max(0, ((int)vehicle_panel_display->current_x - this->vehicle_width) / 2);
		this->sprite_left = vehicle_panel_display->pos_x;
		this->sprite_right = vehicle_panel_display->pos_x + vehicle_panel_display->current_x - 1;
		if (_current_text_dir == TD_RTL) {
			this->sprite_right -= sprite_width;
			this->vehicle_margin = vehicle_panel_display->current_x - sprite_right;
		} else {
			this->sprite_left += sprite_width;
			this->vehicle_margin = sprite_left;
		}

		this->DrawWidgets();
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		switch (widget) {
			case WID_VR_MATRIX:
				fill.height = resize.height = GetCharacterHeight(FontSize::Normal) + padding.height;
				size.height = resize.height * 8;
				break;

			case WID_VR_VEHICLE_PANEL_DISPLAY:
				size.height = ScaleGUITrad(GetVehicleHeight(Vehicle::Get(this->window_number)->type));
				break;

			case WID_VR_INFO:
				size.width = this->information_width + padding.height;
				break;
		}
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_VR_CAPTION) return GetString(STR_REFIT_CAPTION, Vehicle::Get(this->window_number)->index);

		return this->Window::GetWidgetString(widget, stringid);
	}

	/**
	 * Gets the #StringID to use for displaying capacity.
	 * @param option Cargo and cargo subtype to check for capacity.
	 * @return INVALID_STRING_ID if there is no capacity. StringID to use in any other case.
	 * @post String parameters have been set.
	 */
	std::string GetCapacityString(const RefitOption &option) const
	{
		assert(_current_company == _local_company);
		auto [cost, refit_capacity, mail_capacity, cargo_capacities] = Command<Commands::RefitVehicle>::Do(DoCommandFlag::QueryCost, this->selected_vehicle, option.cargo, option.subtype, this->auto_refit, false, this->num_vehicles);

		if (cost.Failed()) return {};

		Money money = cost.GetCost();
		if (mail_capacity > 0) {
			if (this->order != INVALID_VEH_ORDER_ID) {
				/* No predictable cost */
				return GetString(STR_PURCHASE_INFO_AIRCRAFT_CAPACITY, option.cargo, refit_capacity, GetCargoTypeByLabel(CT_MAIL), mail_capacity);
			}

			if (money <= 0) {
				return GetString(STR_REFIT_NEW_CAPACITY_INCOME_FROM_AIRCRAFT_REFIT, option.cargo, refit_capacity, GetCargoTypeByLabel(CT_MAIL), mail_capacity, -money);
			}

			return GetString(STR_REFIT_NEW_CAPACITY_COST_OF_AIRCRAFT_REFIT, option.cargo, refit_capacity, GetCargoTypeByLabel(CT_MAIL), mail_capacity, money);
		}

		if (this->order != INVALID_VEH_ORDER_ID) {
			/* No predictable cost */
			return GetString(STR_PURCHASE_INFO_CAPACITY, option.cargo, refit_capacity, STR_EMPTY);
		}

		if (money <= 0) {
			return GetString(STR_REFIT_NEW_CAPACITY_INCOME_FROM_REFIT, option.cargo, refit_capacity, -money);
		}

		return GetString(STR_REFIT_NEW_CAPACITY_COST_OF_REFIT, option.cargo, refit_capacity, money);
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		switch (widget) {
			case WID_VR_VEHICLE_PANEL_DISPLAY: {
				Vehicle *v = Vehicle::Get(this->window_number);
				DrawVehicleImage(v, r.WithX(this->sprite_left, this->sprite_right),
					VehicleID::Invalid(), EngineImageType::InDetails, this->hscroll != nullptr ? this->hscroll->GetPosition() : 0);

				/* Highlight selected vehicles. */
				if (this->order != INVALID_VEH_ORDER_ID) break;
				int x = 0;
				switch (v->type) {
					case VehicleType::Train: {
						VehicleSet vehicles_to_refit;
						GetVehicleSet(vehicles_to_refit, Vehicle::Get(this->selected_vehicle), this->num_vehicles);

						int left = INT32_MIN;
						int width = 0;

						/* Determine top & bottom position of the highlight.*/
						const int height = ScaleSpriteTrad(12);
						const int highlight_top = CentreBounds(r.top, r.bottom, height);
						const int highlight_bottom = highlight_top + height - 1;

						for (Train *u = Train::From(v); u != nullptr; u = u->Next()) {
							/* Start checking. */
							const bool contained = std::ranges::find(vehicles_to_refit, u->index) != vehicles_to_refit.end();
							if (contained && left == INT32_MIN) {
								left = x - this->hscroll->GetPosition() + r.left + this->vehicle_margin;
								width = 0;
							}

							/* Draw a selection. */
							if ((!contained || u->Next() == nullptr) && left != INT32_MIN) {
								if (u->Next() == nullptr && contained) {
									int current_width = u->GetDisplayImageWidth();
									width += current_width;
									x += current_width;
								}

								int right = Clamp(left + width, 0, r.right);
								left = std::max(0, left);

								if (_current_text_dir == TD_RTL) {
									right = r.Width() - left;
									left = right - width;
								}

								if (left != right) {
									Rect hr = {left, highlight_top, right, highlight_bottom};
									DrawFrameRect(hr.Expand(WidgetDimensions::scaled.bevel), Colours::White, FrameFlag::BorderOnly);
								}

								left = INT32_MIN;
							}

							int current_width = u->GetDisplayImageWidth();
							width += current_width;
							x += current_width;
						}
						break;
					}

					default: break;
				}
				break;
			}

			case WID_VR_MATRIX:
				DrawVehicleRefitWindow(this->refit_list, this->selected_refit, this->vscroll->GetPosition(), this->vscroll->GetCapacity(), this->resize.step_height, r);
				break;

			case WID_VR_INFO:
				if (this->selected_refit != nullptr) {
					std::string string = this->GetCapacityString(*this->selected_refit);
					if (!string.empty()) {
						DrawStringMultiLine(r.Shrink(WidgetDimensions::scaled.framerect), string);
					}
				}
				break;
		}
	}

	/**
	 * Some data on this window has become invalid.
	 * @param data Information about the changed data.
	 * @param gui_scope Whether the call is done from GUI scope. You may not do everything when not in GUI scope. See #InvalidateWindowData() for details.
	 */
	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		switch (data) {
			case VIWD_AUTOREPLACE: // Autoreplace replaced the vehicle; selected_vehicle became invalid.
			case VIWD_CONSIST_CHANGED: { // The consist has changed; rebuild the entire list.
				/* Clear the selection. */
				Vehicle *v = Vehicle::Get(this->window_number);
				this->selected_vehicle = v->index;
				this->num_vehicles = UINT8_MAX;
				/* Other wagons, other details to choose (vehicle_config.h). */
				this->has_config = VehicleHasConfig(v);
				if (gui_scope) UpdateVehicleConfigWindowSelection(this->window_number, this->selected_vehicle, this->num_vehicles);
				[[fallthrough]];
			}

			case 2: { // The vehicle selection has changed; rebuild the entire list.
				if (!gui_scope) break;
				this->BuildRefitList();

				/* The vehicle width has changed too. */
				this->vehicle_width = GetVehicleWidth(Vehicle::Get(this->window_number), EngineImageType::InDetails);
				uint max_width = 0;

				/* Check the width of all cargo information strings. */
				for (const auto &list : this->refit_list) {
					for (const RefitOption &refit : list.second) {
						std::string string = this->GetCapacityString(refit);
						if (!string.empty()) {
							Dimension dim = GetStringBoundingBox(string);
							max_width = std::max(dim.width, max_width);
						}
					}
				}

				if (this->information_width < max_width) {
					this->information_width = max_width;
					this->ReInit();
				}
				[[fallthrough]];
			}

			case 1: // A new cargo has been selected.
				if (!gui_scope) break;
				this->RefreshScrollbar();
				break;
		}
	}

	int GetClickPosition(int click_x)
	{
		const NWidgetCore *matrix_widget = this->GetWidget<NWidgetCore>(WID_VR_VEHICLE_PANEL_DISPLAY);
		if (_current_text_dir == TD_RTL) click_x = matrix_widget->current_x - click_x;
		click_x -= this->vehicle_margin;
		if (this->hscroll != nullptr) click_x += this->hscroll->GetPosition();

		return click_x;
	}

	void SetSelectedVehicles(int drag_x)
	{
		drag_x = GetClickPosition(drag_x);

		int left_x  = std::min(this->click_x, drag_x);
		int right_x = std::max(this->click_x, drag_x);
		this->num_vehicles = 0;

		Vehicle *v = Vehicle::Get(this->window_number);
		/* Find the vehicle part that was clicked. */
		switch (v->type) {
			case VehicleType::Train: {
				/* Don't select anything if we are not clicking in the vehicle. */
				if (left_x >= 0) {
					const Train *u = Train::From(v);
					bool start_counting = false;
					for (; u != nullptr; u = u->Next()) {
						int current_width = u->GetDisplayImageWidth();
						left_x  -= current_width;
						right_x -= current_width;

						if (left_x < 0 && !start_counting) {
							this->selected_vehicle = u->index;
							start_counting = true;

							/* Count the first vehicle, even if articulated part */
							this->num_vehicles++;
						} else if (start_counting && !u->IsArticulatedPart()) {
							/* Do not count articulated parts */
							this->num_vehicles++;
						}

						if (right_x < 0) break;
					}
				}

				/* If the selection is not correct, clear it. */
				if (this->num_vehicles != 0) {
					if (_ctrl_pressed) this->num_vehicles = UINT8_MAX;
					break;
				}
				[[fallthrough]];
			}

			default:
				/* Clear the selection. */
				this->selected_vehicle = v->index;
				this->num_vehicles = UINT8_MAX;
				break;
		}
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_VR_VEHICLE_PANEL_DISPLAY: { // Vehicle image.
				if (this->order != INVALID_VEH_ORDER_ID) break;
				NWidgetBase *nwi = this->GetWidget<NWidgetBase>(WID_VR_VEHICLE_PANEL_DISPLAY);
				this->click_x = GetClickPosition(pt.x - nwi->pos_x);
				this->SetSelectedVehicles(pt.x - nwi->pos_x);
				UpdateVehicleConfigWindowSelection(this->window_number, this->selected_vehicle, this->num_vehicles);
				this->SetWidgetDirty(WID_VR_VEHICLE_PANEL_DISPLAY);
				if (!_ctrl_pressed) {
					SetObjectToPlaceWnd(SPR_CURSOR_MOUSE, PAL_NONE, HT_DRAG, this);
				} else {
					/* The vehicle selection has changed. */
					this->InvalidateData(2);
				}
				break;
			}

			case WID_VR_DETAILS: // the configurator, for the vehicles selected
				ShowVehicleConfigWindow(Vehicle::Get(this->window_number), this, this->selected_vehicle, this->num_vehicles);
				break;

			case WID_VR_MATRIX: { // listbox
				this->SetSelection(this->vscroll->GetScrolledRowFromWidget(pt.y, this, WID_VR_MATRIX));
				this->SetWidgetDisabledState(WID_VR_REFIT, this->selected_refit == nullptr);
				this->InvalidateData(1);

				if (click_count == 1) break;
				[[fallthrough]];
			}

			case WID_VR_REFIT: // refit button
				if (this->selected_refit != nullptr) {
					const Vehicle *v = Vehicle::Get(this->window_number);

					if (this->order == INVALID_VEH_ORDER_ID) {
						bool delete_window = this->selected_vehicle == v->index && this->num_vehicles == UINT8_MAX;
						if (Command<Commands::RefitVehicle>::Post(GetCmdRefitVehMsg(v), v->tile, this->selected_vehicle, this->selected_refit->cargo, this->selected_refit->subtype, false, false, this->num_vehicles) && delete_window) this->Close();
					} else {
						if (Command<Commands::OrderRefit>::Post(v->tile, v->index, this->order, this->selected_refit->cargo)) this->Close();
					}
				}
				break;
		}
	}

	void OnMouseDrag(Point pt, WidgetID widget) override
	{
		switch (widget) {
			case WID_VR_VEHICLE_PANEL_DISPLAY: { // Vehicle image.
				if (this->order != INVALID_VEH_ORDER_ID) break;
				NWidgetBase *nwi = this->GetWidget<NWidgetBase>(WID_VR_VEHICLE_PANEL_DISPLAY);
				this->SetSelectedVehicles(pt.x - nwi->pos_x);
				UpdateVehicleConfigWindowSelection(this->window_number, this->selected_vehicle, this->num_vehicles);
				this->SetWidgetDirty(WID_VR_VEHICLE_PANEL_DISPLAY);
				break;
			}
		}
	}

	void OnDragDrop(Point pt, WidgetID widget) override
	{
		switch (widget) {
			case WID_VR_VEHICLE_PANEL_DISPLAY: { // Vehicle image.
				if (this->order != INVALID_VEH_ORDER_ID) break;
				NWidgetBase *nwi = this->GetWidget<NWidgetBase>(WID_VR_VEHICLE_PANEL_DISPLAY);
				this->SetSelectedVehicles(pt.x - nwi->pos_x);
				UpdateVehicleConfigWindowSelection(this->window_number, this->selected_vehicle, this->num_vehicles);
				this->InvalidateData(2);
				break;
			}
		}
	}

	void OnResize() override
	{
		this->vehicle_width = GetVehicleWidth(Vehicle::Get(this->window_number), EngineImageType::InDetails);
		this->vscroll->SetCapacityFromWidget(this, WID_VR_MATRIX);
		if (this->hscroll != nullptr) this->hscroll->SetCapacityFromWidget(this, WID_VR_VEHICLE_PANEL_DISPLAY);
	}
};

static constexpr std::initializer_list<NWidgetPart> _nested_vehicle_refit_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_VR_CAPTION),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
	EndContainer(),
	/* Vehicle display + scrollbar. */
	NWidget(NWID_VERTICAL),
		NWidget(WWT_PANEL, Colours::Grey, WID_VR_VEHICLE_PANEL_DISPLAY), SetMinimalSize(228, 14), SetResize(1, 0), SetScrollbar(WID_VR_HSCROLLBAR), EndContainer(),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_VR_SHOW_HSCROLLBAR),
			NWidget(NWID_HSCROLLBAR, Colours::Grey, WID_VR_HSCROLLBAR),
		EndContainer(),
	EndContainer(),
	NWidget(WWT_TEXTBTN, Colours::Grey, WID_VR_SELECT_HEADER), SetStringTip(STR_REFIT_TITLE), SetResize(1, 0),
	/* Matrix + scrollbar. */
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_MATRIX, Colours::Grey, WID_VR_MATRIX), SetMinimalSize(228, 112), SetResize(1, 14), SetFill(1, 1), SetMatrixDataTip(1, 0), SetScrollbar(WID_VR_SCROLLBAR),
		NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_VR_SCROLLBAR),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey, WID_VR_INFO), SetMinimalTextLines(2, WidgetDimensions::unscaled.framerect.Vertical()), SetResize(1, 0), EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_VR_DETAILS), SetFill(1, 0), SetResize(1, 0), SetStringTip(STR_REFIT_DETAILS_BUTTON, STR_REFIT_DETAILS_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_VR_REFIT), SetFill(1, 0), SetResize(1, 0),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

/** Window definition for the vehicle refit window. */
static WindowDesc _vehicle_refit_desc(
	WindowPosition::Automatic, "view_vehicle_refit", 240, 174,
	WindowClass::VehicleRefit, WindowClass::VehicleView,
	WindowDefaultFlag::Construction,
	_nested_vehicle_refit_widgets
);

/**
 * Show the refit window for a vehicle
 * @param *v The vehicle to show the refit window for
 * @param order of the vehicle to assign refit to, or INVALID_VEH_ORDER_ID to refit the vehicle now
 * @param parent the parent window of the refit window
 * @param auto_refit Choose cargo for auto-refitting
 */
/**
 * Which cargoes the refit window offers for an order, as a line for the rig.
 *
 * The one thing that could not be read from outside: the list is built inside
 * the window and the window is a picture. What it holds is now a question of
 * the order rather than of the train -- the wagons it collects, not the ones
 * behind it at this moment -- and that is worth being able to ask.
 *
 * @param v     the vehicle
 * @param order which of its orders
 * @return the cargo names, comma separated
 */
std::string RefitOfferForOrder(const Vehicle *v, VehicleOrderID order)
{
	RefitWindow *w = new RefitWindow(_vehicle_refit_desc, v, order, false);
	std::string names;
	for (const auto &pair : w->refit_list) {
		if (!names.empty()) names += ", ";
		names += GetString(CargoSpec::Get(pair.first)->name);
	}
	w->Close();
	return names.empty() ? "nic" : names;
}

void ShowVehicleRefitWindow(const Vehicle *v, VehicleOrderID order, Window *parent, bool auto_refit)
{
	CloseWindowById(WindowClass::VehicleRefit, v->index);
	RefitWindow *w = new RefitWindow(_vehicle_refit_desc, v, order, auto_refit);
	w->parent = parent;
}

/**
 * The "refittable to" line of an engine's purchase information, or nothing
 * when it cannot be refitted.
 * @param engine the engine
 * @return the line, empty for none
 */
std::string GetRefitOptionsString(EngineID engine)
{
	/* List of cargo types of this engine */
	CargoTypes present = GetUnionOfArticulatedRefitMasks(engine, false);

	/* Draw nothing if the engine is not refittable */
	if (present.Count() <= 1) return {};

	/* More than this many cargoes and the list is not written out: "carries
	 * almost everything" instead. With a hundred and more cargoes in a game the
	 * list of a lorry that takes most of them filled the whole purchase window,
	 * scrolled, and said nothing a player reads -- the player's word: write that
	 * it carries almost everything, and that is it. */
	static constexpr uint LISTED_AT_MOST = 7;

	/* The cargo for road vehicles on wagons (CT_ROLA) is only for the car
	 * carriers; a vehicle that is not one is not short of it, and "all but road
	 * vehicles" told a player nothing. */
	CargoTypes all = _cargo_mask;
	extern CargoType _road_vehicle_cargo;
	if (IsValidCargoType(_road_vehicle_cargo) && !present.Test(_road_vehicle_cargo)) all.Reset(_road_vehicle_cargo);

	std::string str;
	if (present == all) {
		/* Engine can be refitted to all types in this climate */
		str = GetString(STR_PURCHASE_INFO_REFITTABLE_TO, STR_PURCHASE_INFO_ALL_TYPES, std::monostate{});
	} else {
		/* Check if we are able to refit to more cargo types and unable to. If
		 * so, invert the cargo types to list those that we can't refit to. */
		CargoTypes excluded = CargoTypes{present}.Flip(all);
		uint num_excluded = excluded.Count();
		if (num_excluded < present.Count() && num_excluded <= LISTED_AT_MOST) {
			str = GetString(STR_PURCHASE_INFO_REFITTABLE_TO, STR_PURCHASE_INFO_ALL_BUT, excluded);
		} else if (present.Count() > LISTED_AT_MOST) {
			str = GetString(STR_PURCHASE_INFO_REFITTABLE_TO, STR_PURCHASE_INFO_CARRIES_EVERYTHING, std::monostate{});
		} else {
			str = GetString(STR_PURCHASE_INFO_REFITTABLE_TO, STR_JUST_CARGO_LIST, present);
		}
	}

	return str;
}

/**
 * Display list of cargo types of the engine, for the purchase information window.
 * @param left The left bound of the area to draw in.
 * @param right The right bound of the area to draw in.
 * @param y The top bound of the area to draw in.
 * @param engine The engine to draw the options for.
 * @return The bottom of the area that was drawn to.
 */
uint ShowRefitOptionsList(int left, int right, int y, EngineID engine)
{
	std::string str = GetRefitOptionsString(engine);
	if (str.empty()) return y;
	return DrawStringMultiLine(left, right, y, INT32_MAX, str);
}

/**
 * Get the cargo subtype text from NewGRF for the vehicle details window.
 * @param v The vehicle to get the text for.
 * @return The text or STR_EMPTY.
 */
StringID GetCargoSubtypeText(const Vehicle *v)
{
	if (!EngInfo(v->engine_type)->callback_mask.Test(VehicleCallbackMask::CargoSuffix)) return STR_EMPTY;
	std::array<int32_t, 1> regs100;
	uint16_t cb = GetVehicleCallback(CBID_VEHICLE_CARGO_SUFFIX, 0, 0, v->engine_type, v, regs100);
	if (v->GetGRF()->grf_version < 8 && cb == 0xFF) return STR_EMPTY;
	if (cb == CALLBACK_FAILED || cb == 0x400) return STR_EMPTY;
	if (cb == 0x40F) {
		return GetGRFStringID(v->GetGRFID(), static_cast<GRFStringID>(regs100[0]));
	}
	if (cb > 0x400) {
		ErrorUnknownCallbackResult(v->GetGRFID(), CBID_VEHICLE_CARGO_SUFFIX, cb);
		return STR_EMPTY;
	}
	return GetGRFStringID(v->GetGRFID(), GRFSTR_MISC_GRF_TEXT + cb);
}

/** Sort vehicle groups by the number of vehicles in the group. @copydoc GUIList::Sorter */
static bool VehicleGroupLengthSorter(const GUIVehicleGroup &a, const GUIVehicleGroup &b)
{
	return a.NumVehicles() < b.NumVehicles();
}

/** Sort vehicle groups by the total profit this year. @copydoc GUIList::Sorter */
static bool VehicleGroupTotalProfitThisYearSorter(const GUIVehicleGroup &a, const GUIVehicleGroup &b)
{
	return a.GetDisplayProfitThisYear() < b.GetDisplayProfitThisYear();
}

/** Sort vehicle groups by the total profit last year. @copydoc GUIList::Sorter */
static bool VehicleGroupTotalProfitLastYearSorter(const GUIVehicleGroup &a, const GUIVehicleGroup &b)
{
	return a.GetDisplayProfitLastYear() < b.GetDisplayProfitLastYear();
}

/** Sort vehicle groups by the average profit this year. @copydoc GUIList::Sorter */
static bool VehicleGroupAverageProfitThisYearSorter(const GUIVehicleGroup &a, const GUIVehicleGroup &b)
{
	return a.GetDisplayProfitThisYear() * static_cast<uint>(b.NumVehicles()) < b.GetDisplayProfitThisYear() * static_cast<uint>(a.NumVehicles());
}

/** Sort vehicle groups by the average profit last year. @copydoc GUIList::Sorter */
static bool VehicleGroupAverageProfitLastYearSorter(const GUIVehicleGroup &a, const GUIVehicleGroup &b)
{
	return a.GetDisplayProfitLastYear() * static_cast<uint>(b.NumVehicles()) < b.GetDisplayProfitLastYear() * static_cast<uint>(a.NumVehicles());
}

/** Sort vehicles by their number. @copydoc GUIList::Sorter */
static bool VehicleNumberSorter(const Vehicle * const &a, const Vehicle * const &b)
{
	return a->unitnumber < b->unitnumber;
}

/** Sort vehicles by their name. @copydoc GUIList::Sorter */
static bool VehicleNameSorter(const Vehicle * const &a, const Vehicle * const &b)
{
	static std::string last_name[2] = { {}, {} };

	if (a != _last_vehicle[0]) {
		_last_vehicle[0] = a;
		last_name[0] = GetString(STR_VEHICLE_NAME, a->index);
	}

	if (b != _last_vehicle[1]) {
		_last_vehicle[1] = b;
		last_name[1] = GetString(STR_VEHICLE_NAME, b->index);
	}

	int r = StrNaturalCompare(last_name[0], last_name[1]); // Sort by name (natural sorting).
	return (r != 0) ? r < 0: VehicleNumberSorter(a, b);
}

/** Sort vehicles by their age. @copydoc GUIList::Sorter */
static bool VehicleAgeSorter(const Vehicle * const &a, const Vehicle * const &b)
{
	auto r = a->age - b->age;
	return (r != 0) ? r < 0 : VehicleNumberSorter(a, b);
}

/** Sort vehicles by this year profit. @copydoc GUIList::Sorter */
static bool VehicleProfitThisYearSorter(const Vehicle * const &a, const Vehicle * const &b)
{
	int r = ClampTo<int32_t>(a->GetDisplayProfitThisYear() - b->GetDisplayProfitThisYear());
	return (r != 0) ? r < 0 : VehicleNumberSorter(a, b);
}

/** Sort vehicles by last year profit. @copydoc GUIList::Sorter */
static bool VehicleProfitLastYearSorter(const Vehicle * const &a, const Vehicle * const &b)
{
	int r = ClampTo<int32_t>(a->GetDisplayProfitLastYear() - b->GetDisplayProfitLastYear());
	return (r != 0) ? r < 0 : VehicleNumberSorter(a, b);
}

/** Sort vehicles by their cargo. @copydoc GUIList::Sorter */
static bool VehicleCargoSorter(const Vehicle * const &a, const Vehicle * const &b)
{
	const Vehicle *v;
	CargoArray diff{};

	/* Append the cargo of the connected waggons */
	for (v = a; v != nullptr; v = v->Next()) diff[v->cargo_type] += v->cargo_cap;
	for (v = b; v != nullptr; v = v->Next()) diff[v->cargo_type] -= v->cargo_cap;

	int r = 0;
	for (uint d : diff) {
		r = d;
		if (r != 0) break;
	}

	return (r != 0) ? r < 0 : VehicleNumberSorter(a, b);
}

/** Sort vehicles by their reliability. @copydoc GUIList::Sorter */
static bool VehicleReliabilitySorter(const Vehicle * const &a, const Vehicle * const &b)
{
	int r = a->reliability - b->reliability;
	return (r != 0) ? r < 0 : VehicleNumberSorter(a, b);
}

/** Sort vehicles by their max speed. @copydoc GUIList::Sorter */
static bool VehicleMaxSpeedSorter(const Vehicle * const &a, const Vehicle * const &b)
{
	int r = a->vcache.cached_max_speed - b->vcache.cached_max_speed;
	return (r != 0) ? r < 0 : VehicleNumberSorter(a, b);
}

/** Sort vehicles by model. @copydoc GUIList::Sorter */
static bool VehicleModelSorter(const Vehicle * const &a, const Vehicle * const &b)
{
	int r = a->engine_type.base() - b->engine_type.base();
	return (r != 0) ? r < 0 : VehicleNumberSorter(a, b);
}

/** Sort vehicles by their value. @copydoc GUIList::Sorter */
static bool VehicleValueSorter(const Vehicle * const &a, const Vehicle * const &b)
{
	const Vehicle *u;
	Money diff = 0;

	for (u = a; u != nullptr; u = u->Next()) diff += u->value;
	for (u = b; u != nullptr; u = u->Next()) diff -= u->value;

	int r = ClampTo<int32_t>(diff);
	return (r != 0) ? r < 0 : VehicleNumberSorter(a, b);
}

/** Sort vehicles by their length. @copydoc GUIList::Sorter */
static bool VehicleLengthSorter(const Vehicle * const &a, const Vehicle * const &b)
{
	int r = a->GetGroundVehicleCache()->cached_total_length - b->GetGroundVehicleCache()->cached_total_length;
	return (r != 0) ? r < 0 : VehicleNumberSorter(a, b);
}

/** Sort vehicles by the time they can still live. @copydoc GUIList::Sorter */
static bool VehicleTimeToLiveSorter(const Vehicle * const &a, const Vehicle * const &b)
{
	int r = ClampTo<int32_t>((a->max_age - a->age) - (b->max_age - b->age));
	return (r != 0) ? r < 0 : VehicleNumberSorter(a, b);
}

/** Sort vehicles by the timetable delay. @copydoc GUIList::Sorter */
static bool VehicleTimetableDelaySorter(const Vehicle * const &a, const Vehicle * const &b)
{
	int r = a->lateness_counter - b->lateness_counter;
	return (r != 0) ? r < 0 : VehicleNumberSorter(a, b);
}

void InitializeGUI()
{
	_grouping = {};
	_sorting = {};
}

/**
 * Assign a vehicle window a new vehicle
 * @param window_class WindowClass to search for
 * @param from_index the old vehicle ID
 * @param to_index the new vehicle ID
 */
static inline void ChangeVehicleWindow(WindowClass window_class, VehicleID from_index, VehicleID to_index)
{
	Window *w = FindWindowById(window_class, from_index);
	if (w != nullptr) {
		/* Update window_number */
		w->window_number = to_index;
		if (w->viewport != nullptr) w->viewport->follow_vehicle = to_index;

		/* Update vehicle drag data */
		if (_thd.window_class == window_class && _thd.window_number == from_index) {
			_thd.window_number = to_index;
		}

		/* Notify the window. */
		w->InvalidateData(VIWD_AUTOREPLACE, false);
	}
}

/**
 * Report a change in vehicle IDs (due to autoreplace) to affected vehicle windows.
 * @param from_index the old vehicle ID
 * @param to_index the new vehicle ID
 */
void ChangeVehicleViewWindow(VehicleID from_index, VehicleID to_index)
{
	ChangeVehicleWindow(WindowClass::VehicleView, from_index, to_index);
	ChangeVehicleWindow(WindowClass::VehicleOrders, from_index, to_index);
	ChangeVehicleWindow(WindowClass::VehicleRefit, from_index, to_index);
	ChangeVehicleWindow(WindowClass::VehicleDetails, from_index, to_index);
	ChangeVehicleWindow(WindowClass::VehicleTimetable, from_index, to_index);
}

static constexpr std::initializer_list<NWidgetPart> _nested_vehicle_list = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_VL_CAPTION_SELECTION),
			NWidget(WWT_CAPTION, Colours::Grey, WID_VL_CAPTION),
			NWidget(NWID_HORIZONTAL),
				NWidget(WWT_CAPTION, Colours::Grey, WID_VL_CAPTION_SHARED_ORDERS),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_VL_ORDER_VIEW), SetMinimalSize(61, 14), SetStringTip(STR_GOTO_ORDER_VIEW, STR_GOTO_ORDER_VIEW_TOOLTIP),
			EndContainer(),
		EndContainer(),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),

	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_VERTICAL, NWidContainerFlag::EqualSize),
			NWidget(WWT_TEXTBTN, Colours::Grey, WID_VL_GROUP_ORDER), SetMinimalSize(0, 12), SetFill(1, 1), SetStringTip(STR_STATION_VIEW_GROUP, STR_TOOLTIP_GROUP_ORDER),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_VL_SORT_ORDER), SetMinimalSize(0, 12), SetFill(1, 1), SetStringTip(STR_BUTTON_SORT_BY, STR_TOOLTIP_SORT_ORDER),
		EndContainer(),
		NWidget(NWID_VERTICAL, NWidContainerFlag::EqualSize),
			NWidget(WWT_DROPDOWN, Colours::Grey, WID_VL_GROUP_BY_PULLDOWN), SetMinimalSize(0, 12), SetFill(1, 1), SetToolTip(STR_TOOLTIP_GROUP_ORDER),
			NWidget(WWT_DROPDOWN, Colours::Grey, WID_VL_SORT_BY_PULLDOWN), SetMinimalSize(0, 12), SetFill(1, 1), SetToolTip(STR_TOOLTIP_SORT_CRITERIA),
		EndContainer(),
		NWidget(NWID_VERTICAL, NWidContainerFlag::EqualSize),
			NWidget(WWT_PANEL, Colours::Grey), SetMinimalSize(0, 12), SetFill(1, 1), SetResize(1, 0), EndContainer(),
			NWidget(NWID_HORIZONTAL),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_VL_FILTER_BY_CARGO_SEL),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_VL_FILTER_BY_CARGO), SetMinimalSize(0, 12), SetFill(0, 1), SetToolTip(STR_TOOLTIP_FILTER_CRITERIA),
				EndContainer(),
				NWidget(WWT_PANEL, Colours::Grey), SetMinimalSize(0, 12), SetFill(1, 1), SetResize(1, 0), EndContainer(),
			EndContainer(),
		EndContainer(),
	EndContainer(),

	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_MATRIX, Colours::Grey, WID_VL_LIST), SetMinimalSize(248, 0), SetFill(1, 0), SetResize(1, 1), SetMatrixDataTip(1, 0), SetScrollbar(WID_VL_SCROLLBAR),
		NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_VL_SCROLLBAR),
	EndContainer(),

	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_VL_HIDE_BUTTONS),
			NWidget(NWID_HORIZONTAL),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_VL_AVAILABLE_VEHICLES), SetMinimalSize(106, 12), SetFill(0, 1),
								SetToolTip(STR_VEHICLE_LIST_AVAILABLE_ENGINES_TOOLTIP),
				NWidget(WWT_PANEL, Colours::Grey), SetMinimalSize(0, 12), SetResize(1, 0), SetFill(1, 1), EndContainer(),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_VL_MANAGE_VEHICLES_DROPDOWN), SetMinimalSize(118, 12), SetFill(0, 1),
								SetStringTip(STR_VEHICLE_LIST_MANAGE_LIST, STR_VEHICLE_LIST_MANAGE_LIST_TOOLTIP),
				NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_VL_STOP_ALL), SetAspect(WidgetDimensions::ASPECT_VEHICLE_FLAG), SetFill(0, 1),
								SetSpriteTip(SPR_FLAG_VEH_STOPPED, STR_VEHICLE_LIST_MASS_STOP_LIST_TOOLTIP),
				NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_VL_START_ALL), SetAspect(WidgetDimensions::ASPECT_VEHICLE_FLAG), SetFill(0, 1),
								SetSpriteTip(SPR_FLAG_VEH_RUNNING, STR_VEHICLE_LIST_MASS_START_LIST_TOOLTIP),
			EndContainer(),
			/* Widget to be shown for other companies hiding the previous 5 widgets. */
			NWidget(WWT_PANEL, Colours::Grey), SetFill(1, 1), SetResize(1, 0), EndContainer(),
		EndContainer(),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

static void DrawSmallOrderList(const Vehicle *v, int left, int right, int y, uint order_arrow_width, VehicleOrderID start)
{
	auto orders = v->Orders();
	if (orders.empty()) return;

	bool rtl = _current_text_dir == TD_RTL;
	int l_offset = rtl ? 0 : order_arrow_width;
	int r_offset = rtl ? order_arrow_width : 0;
	int i = 0;
	VehicleOrderID oid = start;

	do {
		if (oid == v->cur_real_order_index) DrawString(left, right, y, rtl ? STR_JUST_LEFT_ARROW : STR_JUST_RIGHT_ARROW, TextColour::Black, AlignmentH::Start, false, FontSize::Small);

		if (orders[oid].IsType(OT_GOTO_STATION)) {
			DrawString(left + l_offset, right - r_offset, y, GetString(STR_STATION_NAME, orders[oid].GetDestination()), TextColour::Black, AlignmentH::Start, false, FontSize::Small);

			y += GetCharacterHeight(FontSize::Small);
			if (++i == 4) break;
		}

		oid = v->orders->GetNext(oid);
	} while (oid != start);
}

/**
 * Draw small order list in the vehicle GUI, but without the little black arrow. This is used for shared order groups.
 * @param orderlist The list of orders to draw.
 * @param left The left bound of the area to draw in.
 * @param right The right bound of the area to draw in.
 * @param y The top bound of the area to draw in.
 * @param order_arrow_width The width of the order arrow.
 */
static void DrawSmallOrderList(const OrderList *orderlist, int left, int right, int y, uint order_arrow_width)
{
	if (orderlist == nullptr) return;

	bool rtl = _current_text_dir == TD_RTL;
	int l_offset = rtl ? 0 : order_arrow_width;
	int r_offset = rtl ? order_arrow_width : 0;
	int i = 0;

	for (const Order &order : orderlist->GetOrders()) {
		if (order.IsType(OT_GOTO_STATION)) {
			DrawString(left + l_offset, right - r_offset, y, GetString(STR_STATION_NAME, order.GetDestination()), TextColour::Black, AlignmentH::Start, false, FontSize::Small);

			y += GetCharacterHeight(FontSize::Small);
			if (++i == 4) break;
		}
	}
}

/**
 * Draws an image of a vehicle chain
 * @param v         Front vehicle
 * @param r         Rect to draw at
 * @param selection Selected vehicle to draw a frame around
 * @param image_type Context where the image is being drawn.
 * @param skip      Number of pixels to skip at the front (for scrolling)
 */
void DrawVehicleImage(const Vehicle *v, const Rect &r, VehicleID selection, EngineImageType image_type, int skip)
{
	switch (v->type) {
		case VehicleType::Train:    DrawTrainImage(Train::From(v), r, selection, image_type, skip); break;
		case VehicleType::Road:     DrawRoadVehImage(v, r, selection, image_type, skip);  break;
		case VehicleType::Ship:     DrawShipImage(v, r, selection, image_type);     break;
		case VehicleType::Aircraft: DrawAircraftImage(v, r, selection, image_type); break;
		default: NOT_REACHED();
	}
}

/**
 * Get the height of a vehicle in the vehicle list GUIs.
 * @param type    the vehicle type to look at
 * @param divisor the resulting height must be dividable by this
 * @return the height
 */
uint GetVehicleListHeight(VehicleType type, uint divisor)
{
	/* Name + vehicle + profit */
	uint base = ScaleGUITrad(GetVehicleHeight(type)) + 2 * GetCharacterHeight(FontSize::Small) + WidgetDimensions::scaled.matrix.Vertical();
	/* Drawing of the 4 small orders + profit*/
	if (type >= VehicleType::Ship) base = std::max(base, 6U * GetCharacterHeight(FontSize::Small) + WidgetDimensions::scaled.matrix.Vertical());

	if (divisor == 1) return base;

	/* Make sure the height is dividable by divisor */
	uint rem = base % divisor;
	return base + (rem == 0 ? 0 : divisor - rem);
}

/**
 * Get width required for the formatted unit number display.
 * @param digits Number of digits required for unit number.
 * @return Required width in pixels.
 */
static int GetUnitNumberWidth(int digits)
{
	return GetStringBoundingBox(GetString(STR_JUST_COMMA, GetParamMaxDigits(digits))).width;
}

/**
 * Draw all the vehicle list items.
 * @param selected_vehicle The vehicle that is to be highlighted.
 * @param line_height      Height of a single item line.
 * @param r                Rectangle with edge positions of the matrix widget.
 */
void BaseVehicleListWindow::DrawVehicleListItems(VehicleID selected_vehicle, int line_height, const Rect &r) const
{
	Rect ir = r.WithHeight(line_height).Shrink(WidgetDimensions::scaled.matrix, RectPadding::zero);
	bool rtl = _current_text_dir == TD_RTL;

	Dimension profit = GetSpriteSize(SPR_PROFIT_LOT);
	int text_offset = std::max<int>(profit.width, GetUnitNumberWidth(this->unitnumber_digits)) + WidgetDimensions::scaled.hsep_normal;
	Rect tr = ir.Indent(text_offset, rtl);

	bool show_orderlist = this->vli.vtype >= VehicleType::Ship;
	Rect olr = ir.Indent(std::max(ScaleGUITrad(100) + text_offset, ir.Width() / 2), rtl);

	int image_left  = (rtl && show_orderlist) ? olr.right : tr.left;
	int image_right = (!rtl && show_orderlist) ? olr.left : tr.right;

	int vehicle_button_x = rtl ? ir.right - profit.width : ir.left;

	auto [first, last] = this->vscroll->GetVisibleRangeIterators(this->vehgroups);
	for (auto it = first; it != last; ++it) {
		const GUIVehicleGroup &vehgroup = *it;

		DrawString(tr.left, tr.right, ir.bottom - GetCharacterHeight(FontSize::Small) - WidgetDimensions::scaled.framerect.bottom,
				GetString(TimerGameEconomy::UsingWallclockUnits() ? STR_VEHICLE_LIST_PROFIT_THIS_PERIOD_LAST_PERIOD : STR_VEHICLE_LIST_PROFIT_THIS_YEAR_LAST_YEAR,
						vehgroup.GetDisplayProfitThisYear(),
						vehgroup.GetDisplayProfitLastYear()));

		DrawVehicleProfitButton(vehgroup.GetOldestVehicleAge(), vehgroup.GetDisplayProfitLastYear(), vehgroup.NumVehicles(), vehicle_button_x, ir.top + GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_normal);

		switch (this->grouping) {
			case GB_NONE: {
				const Vehicle *v = vehgroup.GetSingleVehicle();

				if (v->vehicle_flags.Test(VehicleFlag::PathfinderLost)) {
					DrawSprite(SPR_WARNING_SIGN, PAL_NONE, vehicle_button_x, ir.top + GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_normal + profit.height);
				}

				DrawVehicleImage(v, ir.WithX(image_left, image_right), selected_vehicle, EngineImageType::InList, 0);

				if (_settings_client.gui.show_cargo_in_vehicle_lists) {
					/* Get the cargoes the vehicle can carry */
					CargoTypes vehicle_cargoes{};

					for (auto u = v; u != nullptr; u = u->Next()) {
						if (u->cargo_cap == 0) continue;

						vehicle_cargoes.Set(u->cargo_type);
					}

					if (!v->name.empty()) {
						/* The vehicle got a name so we will print it and the cargoes */
						DrawString(tr.left, tr.right, ir.top,
								GetString(STR_VEHICLE_LIST_NAME_AND_CARGO, STR_VEHICLE_NAME, v->index, STR_VEHICLE_LIST_CARGO, vehicle_cargoes),
								TextColour::Black, AlignmentH::Start, false, FontSize::Small);
					} else if (v->group_id != DEFAULT_GROUP) {
						/* The vehicle has no name, but is member of a group, so print group name and the cargoes */
						DrawString(tr.left, tr.right, ir.top,
								GetString(STR_VEHICLE_LIST_NAME_AND_CARGO, STR_GROUP_NAME, v->group_id, STR_VEHICLE_LIST_CARGO, vehicle_cargoes),
								TextColour::Black, AlignmentH::Start, false, FontSize::Small);
					} else {
						/* The vehicle has no name, and is not a member of a group, so just print the cargoes */
						DrawString(tr.left, tr.right, ir.top, GetString(STR_VEHICLE_LIST_CARGO, vehicle_cargoes), TextColour::Black, AlignmentH::Start, false, FontSize::Small);
					}
				} else if (!v->name.empty()) {
					/* The vehicle got a name so we will print it */
					DrawString(tr.left, tr.right, ir.top, GetString(STR_VEHICLE_NAME, v->index), TextColour::Black, AlignmentH::Start, false, FontSize::Small);
				} else if (v->group_id != DEFAULT_GROUP) {
					/* The vehicle has no name, but is member of a group, so print group name */
					DrawString(tr.left, tr.right, ir.top, GetString(STR_GROUP_NAME, v->group_id), TextColour::Black, AlignmentH::Start, false, FontSize::Small);
				}

				if (show_orderlist) DrawSmallOrderList(v, olr.left, olr.right, ir.top + GetCharacterHeight(FontSize::Small), this->order_arrow_width, v->cur_real_order_index);

				TextColour tc;
				if (v->IsChainInDepot()) {
					tc = TextColour::Blue;
				} else {
					tc = (v->age > v->max_age - CalendarTime::DAYS_IN_LEAP_YEAR) ? TextColour::Red : TextColour::Black;
				}

				DrawString(ir.left, ir.right, ir.top + WidgetDimensions::scaled.framerect.top, GetString(STR_JUST_COMMA, v->unitnumber), tc);
				break;
			}

			case GB_SHARED_ORDERS:
				assert(vehgroup.NumVehicles() > 0);

				for (int i = 0; i < static_cast<int>(vehgroup.NumVehicles()); ++i) {
					if (image_left + WidgetDimensions::scaled.hsep_wide * i >= image_right) break; // Break if there is no more space to draw any more vehicles anyway.
					DrawVehicleImage(vehgroup.vehicles_begin[i], ir.WithX(image_left + WidgetDimensions::scaled.hsep_wide * i, image_right), selected_vehicle, EngineImageType::InList, 0);
				}

				if (show_orderlist) DrawSmallOrderList(vehgroup.vehicles_begin[0]->orders, olr.left, olr.right, ir.top + GetCharacterHeight(FontSize::Small), this->order_arrow_width);

				DrawString(ir.left, ir.right, ir.top + WidgetDimensions::scaled.framerect.top, GetString(STR_JUST_COMMA, vehgroup.NumVehicles()), TextColour::Black);
				break;

			default:
				NOT_REACHED();
		}

		ir = ir.Translate(0, line_height);
	}
}

void BaseVehicleListWindow::UpdateSortingFromGrouping()
{
	/* Set up sorting. Make the window-specific _sorting variable
	 * point to the correct global _sorting struct so we are freed
	 * from having conditionals during window operation */
	switch (this->vli.vtype) {
		case VehicleType::Train:    this->sorting = &_sorting[this->grouping].train; break;
		case VehicleType::Road:     this->sorting = &_sorting[this->grouping].roadveh; break;
		case VehicleType::Ship:     this->sorting = &_sorting[this->grouping].ship; break;
		case VehicleType::Aircraft: this->sorting = &_sorting[this->grouping].aircraft; break;
		default: NOT_REACHED();
	}
	this->vehgroups.SetSortFuncs(this->GetVehicleSorterFuncs());
	this->vehgroups.SetListing(*this->sorting);
	this->vehgroups.ForceRebuild();
	this->vehgroups.NeedResort();
}

void BaseVehicleListWindow::UpdateVehicleGroupBy(GroupBy group_by)
{
	if (this->grouping != group_by) {
		/* Save the old sorting option, so that if we change the grouping option back later on,
		 * UpdateSortingFromGrouping() will automatically restore the saved sorting option. */
		*this->sorting = this->vehgroups.GetListing();

		this->grouping = group_by;
		_grouping[this->vli.type][this->vli.vtype] = group_by;
		this->UpdateSortingFromGrouping();
	}
}

/**
 * Window for the (old) vehicle listing.
 * See #VehicleListIdentifier::Pack for the contents of the window number.
 */
struct VehicleListWindow : public BaseVehicleListWindow {
private:
	/** Enumeration of planes of the button row at the bottom. */
	enum ButtonPlanes : uint8_t {
		BP_SHOW_BUTTONS, ///< Show the buttons.
		BP_HIDE_BUTTONS, ///< Show the empty panel.
	};

	/** Enumeration of planes of the title row at the top. */
	enum CaptionPlanes : uint8_t {
		BP_NORMAL,        ///< Show shared orders caption and buttons.
		BP_SHARED_ORDERS, ///< Show the normal caption.
	};

public:
	VehicleListWindow(WindowDesc &desc, WindowNumber window_number, const VehicleListIdentifier &vli) : BaseVehicleListWindow(desc, vli)
	{
		this->CreateNestedTree();

		this->GetWidget<NWidgetStacked>(WID_VL_FILTER_BY_CARGO_SEL)->SetDisplayedPlane((this->vli.type == VehicleListType::VehicleSharedOrders) ? SZSP_NONE : 0);

		this->vscroll = this->GetScrollbar(WID_VL_SCROLLBAR);

		/* Set up the window widgets */
		this->GetWidget<NWidgetCore>(WID_VL_LIST)->SetToolTip(STR_VEHICLE_LIST_TRAIN_LIST_TOOLTIP + to_underlying(this->vli.vtype));

		NWidgetStacked *nwi = this->GetWidget<NWidgetStacked>(WID_VL_CAPTION_SELECTION);
		if (this->vli.type == VehicleListType::VehicleSharedOrders) {
			this->GetWidget<NWidgetCore>(WID_VL_CAPTION_SHARED_ORDERS)->SetString(STR_VEHICLE_LIST_SHARED_ORDERS_LIST_CAPTION);
			/* If we are in the shared orders window, then disable the group-by dropdown menu.
			 * Remove this when the group-by dropdown menu has another option apart from grouping by shared orders. */
			this->SetWidgetDisabledState(WID_VL_GROUP_ORDER, true);
			this->SetWidgetDisabledState(WID_VL_GROUP_BY_PULLDOWN, true);
			nwi->SetDisplayedPlane(BP_SHARED_ORDERS);
		} else {
			this->GetWidget<NWidgetCore>(WID_VL_CAPTION)->SetString(STR_VEHICLE_LIST_TRAIN_CAPTION + to_underlying(this->vli.vtype));
			nwi->SetDisplayedPlane(BP_NORMAL);
		}

		this->FinishInitNested(window_number);
		if (this->vli.company != OWNER_NONE) this->owner = this->vli.company;

		this->BuildVehicleList();
		this->SortVehicleList();
	}

	/** Save the last sorting state. */
	~VehicleListWindow() override
	{
		*this->sorting = this->vehgroups.GetListing();
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		switch (widget) {
			case WID_VL_LIST:
				fill.height = resize.height = GetVehicleListHeight(this->vli.vtype, 1);

				switch (this->vli.vtype) {
					case VehicleType::Train:
					case VehicleType::Road:
						size.height = 6 * resize.height;
						break;
					case VehicleType::Ship:
					case VehicleType::Aircraft:
						size.height = 4 * resize.height;
						break;
					default: NOT_REACHED();
				}
				break;

			case WID_VL_SORT_ORDER: {
				Dimension d = GetStringBoundingBox(this->GetWidget<NWidgetCore>(widget)->GetString());
				d.width += padding.width + Window::SortButtonWidth() * 2; // Doubled since the string is centred and it also looks better.
				d.height += padding.height;
				size = maxdim(size, d);
				break;
			}

			case WID_VL_GROUP_BY_PULLDOWN:
				size.width = GetStringListWidth(this->vehicle_group_by_names) + padding.width;
				break;

			case WID_VL_SORT_BY_PULLDOWN:
				size.width = GetStringListWidth(this->vehicle_group_none_sorter_names_calendar);
				size.width = std::max(size.width, GetStringListWidth(this->vehicle_group_none_sorter_names_wallclock));
				size.width = std::max(size.width, GetStringListWidth(this->vehicle_group_shared_orders_sorter_names_calendar));
				size.width = std::max(size.width, GetStringListWidth(this->vehicle_group_shared_orders_sorter_names_wallclock));
				size.width += padding.width;
				break;

			case WID_VL_FILTER_BY_CARGO:
				size.width = std::max(size.width, GetDropDownListDimension(this->BuildCargoDropDownList(true)).width + padding.width);
				break;

			case WID_VL_MANAGE_VEHICLES_DROPDOWN: {
				Dimension d = this->GetActionDropdownSize(this->vli.type == VehicleListType::Company, false, true);
				d.height += padding.height;
				d.width  += padding.width;
				size = maxdim(size, d);
				break;
			}
		}
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		switch (widget) {
			case WID_VL_AVAILABLE_VEHICLES:
				return GetString(STR_VEHICLE_LIST_AVAILABLE_TRAINS + to_underlying(this->vli.vtype));

			case WID_VL_GROUP_BY_PULLDOWN:
				return GetString(std::data(this->vehicle_group_by_names)[this->grouping]);

			case WID_VL_SORT_BY_PULLDOWN:
				return GetString(this->GetVehicleSorterNames()[this->vehgroups.SortType()]);

			case WID_VL_FILTER_BY_CARGO:
				return GetString(this->GetCargoFilterLabel(this->cargo_filter_criteria));

			case WID_VL_CAPTION:
			case WID_VL_CAPTION_SHARED_ORDERS: {
				switch (this->vli.type) {
					case VehicleListType::VehicleSharedOrders: // Shared Orders
						return GetString(stringid, this->vehicles.size());

					case VehicleListType::Company: // Company Name
						return GetString(stringid, STR_COMPANY_NAME, this->vli.ToCompanyID(), std::monostate{}, this->vehicles.size());

					case VehicleListType::Station: // Station/Waypoint Name
						return GetString(stringid, Station::IsExpected(BaseStation::Get(this->vli.ToStationID())) ? STR_STATION_NAME : STR_WAYPOINT_NAME, this->vli.ToStationID(), std::monostate{}, this->vehicles.size());

					case VehicleListType::Depot:
						return GetString(stringid, STR_DEPOT_CAPTION, this->vli.vtype, this->vli.ToDestinationID(), this->vehicles.size());

					default: NOT_REACHED();
				}
			}

			default:
				return this->Window::GetWidgetString(widget, stringid);
		}
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		switch (widget) {
			case WID_VL_SORT_ORDER:
				/* draw arrow pointing up/down for ascending/descending sorting */
				this->DrawSortButton(widget, this->vehgroups.IsDescSortOrder());
				break;

			case WID_VL_LIST:
				this->DrawVehicleListItems(VehicleID::Invalid(), this->resize.step_height, r);
				break;
		}
	}

	void OnPaint() override
	{
		this->BuildVehicleList();
		this->SortVehicleList();

		if (this->vehicles.empty() && this->IsWidgetLowered(WID_VL_MANAGE_VEHICLES_DROPDOWN)) {
			this->CloseChildWindows(WindowClass::DropdownMenu);
		}

		/* Hide the widgets that we will not use in this window
		 * Some windows contains actions only fit for the owner */
		int plane_to_show = (this->owner == _local_company) ? BP_SHOW_BUTTONS : BP_HIDE_BUTTONS;
		NWidgetStacked *nwi = this->GetWidget<NWidgetStacked>(WID_VL_HIDE_BUTTONS);
		if (plane_to_show != nwi->shown_plane) {
			nwi->SetDisplayedPlane(plane_to_show);
			nwi->SetDirty(this);
		}
		if (this->owner == _local_company) {
			this->SetWidgetDisabledState(WID_VL_AVAILABLE_VEHICLES, this->vli.type != VehicleListType::Company);
			this->SetWidgetsDisabledState(this->vehicles.empty(),
				WID_VL_MANAGE_VEHICLES_DROPDOWN,
				WID_VL_STOP_ALL,
				WID_VL_START_ALL);
		}

		this->DrawWidgets();
	}

	bool last_overlay_state = false;
	void OnMouseLoop() override
	{
		if (last_overlay_state != ShowCargoIconOverlay()) {
			last_overlay_state = ShowCargoIconOverlay();
			this->SetDirty();
		}
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
		    case WID_VL_ORDER_VIEW: // Open the shared orders window
				assert(this->vli.type == VehicleListType::VehicleSharedOrders);
				assert(!this->vehicles.empty());
				ShowOrdersWindow(this->vehicles[0]);
				break;

			case WID_VL_SORT_ORDER: // Flip sorting method ascending/descending
				this->vehgroups.ToggleSortOrder();
				this->SetDirty();
				break;

			case WID_VL_GROUP_BY_PULLDOWN: // Select sorting criteria dropdown menu
				ShowDropDownMenu(this, this->vehicle_group_by_names, this->grouping, WID_VL_GROUP_BY_PULLDOWN, 0, 0);
				return;

			case WID_VL_SORT_BY_PULLDOWN: // Select sorting criteria dropdown menu
				ShowDropDownMenu(this, this->GetVehicleSorterNames(), this->vehgroups.SortType(), WID_VL_SORT_BY_PULLDOWN, 0,
						(this->vli.vtype == VehicleType::Train || this->vli.vtype == VehicleType::Road) ? 0 : (1 << 10));
				return;

			case WID_VL_FILTER_BY_CARGO: { // Cargo filter dropdown
				static std::string cargo_filter;
				ShowDropDownList(this, this->BuildCargoDropDownList(false), this->cargo_filter_criteria, widget, 0, DropDownOption::Filterable, &cargo_filter);
				break;
			}

			case WID_VL_LIST: { // Matrix to show vehicles
				auto it = this->vscroll->GetScrolledItemFromWidget(this->vehgroups, pt.y, this, WID_VL_LIST);
				if (it == this->vehgroups.end()) return; // click out of list bound

				const GUIVehicleGroup &vehgroup = *it;
				switch (this->grouping) {
					case GB_NONE: {
						const Vehicle *v = vehgroup.GetSingleVehicle();
						if (!VehicleClicked(v)) {
							if (_ctrl_pressed) {
								ShowCompanyGroupForVehicle(v);
							} else {
								ShowVehicleViewWindow(v);
							}
						}
						break;
					}

					case GB_SHARED_ORDERS: {
						assert(vehgroup.NumVehicles() > 0);
						if (!VehicleClicked(vehgroup)) {
							const Vehicle *v = vehgroup.vehicles_begin[0];
							if (_ctrl_pressed) {
								ShowOrdersWindow(v);
							} else {
								if (vehgroup.NumVehicles() == 1) {
									ShowVehicleViewWindow(v);
								} else {
									ShowVehicleListWindow(v);
								}
							}
						}
						break;
					}

					default: NOT_REACHED();
				}

				break;
			}

			case WID_VL_AVAILABLE_VEHICLES:
				ShowBuildVehicleWindow(INVALID_TILE, this->vli.vtype);
				break;

			case WID_VL_MANAGE_VEHICLES_DROPDOWN: {
				ShowDropDownList(this, this->BuildActionDropdownList(this->vli.type == VehicleListType::Company, false, true), 0, WID_VL_MANAGE_VEHICLES_DROPDOWN);
				break;
			}

			case WID_VL_STOP_ALL:
			case WID_VL_START_ALL:
				Command<Commands::MassStartStop>::Post(TileIndex{}, widget == WID_VL_START_ALL, true, this->vli);
				break;
		}
	}

	void OnDropdownSelect(WidgetID widget, int index, int) override
	{
		switch (widget) {
			case WID_VL_GROUP_BY_PULLDOWN:
				this->UpdateVehicleGroupBy(static_cast<GroupBy>(index));
				break;

			case WID_VL_SORT_BY_PULLDOWN:
				this->vehgroups.SetSortType(index);
				break;

			case WID_VL_FILTER_BY_CARGO:
				this->SetCargoFilter(static_cast<CargoType>(index));
				break;

			case WID_VL_MANAGE_VEHICLES_DROPDOWN:
				assert(!this->vehicles.empty());

				switch (index) {
					case ADI_REPLACE: // Replace window
						ShowReplaceGroupVehicleWindow(ALL_GROUP, this->vli.vtype);
						break;
					case ADI_SERVICE: // Send for servicing
					case ADI_DEPOT: // Send to Depots
						Command<Commands::SendVehicleToDepot>::Post(GetCmdSendToDepotMsg(this->vli.vtype), VehicleID::Invalid(), (index == ADI_SERVICE ? DepotCommandFlag::Service : DepotCommandFlags{}) | DepotCommandFlag::MassSend, this->vli);
						break;

					case ADI_CREATE_GROUP: // Create group
						Command<Commands::AddVehicleToGroup>::Post(CcAddVehicleNewGroup, NEW_GROUP, VehicleID::Invalid(), false, this->vli);
						break;

					default: NOT_REACHED();
				}
				break;

			default: NOT_REACHED();
		}
		this->SetDirty();
	}

	void OnGameTick() override
	{
		if (this->vehgroups.NeedResort()) {
			StationID station = (this->vli.type == VehicleListType::Station) ? this->vli.ToStationID() : StationID::Invalid();

			Debug(misc, 3, "Periodic resort {} list company {} at station {}", this->vli.vtype, this->owner, station);
			this->SetDirty();
		}
	}

	void OnResize() override
	{
		this->vscroll->SetCapacityFromWidget(this, WID_VL_LIST);
	}

	/**
	 * Some data on this window has become invalid.
	 * @param data Information about the changed data.
	 * @param gui_scope Whether the call is done from GUI scope. You may not do everything when not in GUI scope. See #InvalidateWindowData() for details.
	 */
	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (!gui_scope && HasBit(data, 31) && this->vli.type == VehicleListType::VehicleSharedOrders) {
			/* Needs to be done in command-scope, so everything stays valid */
			this->vli.SetIndex(GB(data, 0, 20));
			this->window_number = this->vli.ToWindowNumber();
			this->vehgroups.ForceRebuild();
			return;
		}

		if (data == 0) {
			/* This needs to be done in command-scope to enforce rebuilding before resorting invalid data */
			this->vehgroups.ForceRebuild();
		} else {
			this->vehgroups.ForceResort();
		}
	}
};

/** Window definitions for the vehicle list windows. */
static VehicleTypeIndexArray<WindowDesc> _vehicle_list_desc = {{
	WindowDesc{
		WindowPosition::Automatic, "list_vehicles_train", 325, 246,
		WindowClass::TrainList, WindowClass::None,
		{},
		_nested_vehicle_list
	},
	WindowDesc{
		WindowPosition::Automatic, "list_vehicles_roadveh", 260, 246,
		WindowClass::RoadVehicleList, WindowClass::None,
		{},
		_nested_vehicle_list
	},
	WindowDesc{
		WindowPosition::Automatic, "list_vehicles_ship", 260, 246,
		WindowClass::ShipList, WindowClass::None,
		{},
		_nested_vehicle_list
	},
	WindowDesc{
		WindowPosition::Automatic, "list_vehicles_aircraft", 260, 246,
		WindowClass::AircraftList, WindowClass::None,
		{},
		_nested_vehicle_list
	}
}};

static void ShowVehicleListWindowLocal(CompanyID company, VehicleListType vlt, VehicleType vehicle_type, uint32_t unique_number)
{
	if (!Company::IsValidID(company) && company != OWNER_NONE) return;

	assert(IsCompanyBuildableVehicleType(vehicle_type));
	VehicleListIdentifier vli(vlt, vehicle_type, company, unique_number);
	AllocateWindowDescFront<VehicleListWindow>(_vehicle_list_desc[vehicle_type], vli.ToWindowNumber(), vli);
}

void ShowVehicleListWindow(CompanyID company, VehicleType vehicle_type)
{
	/* If _settings_client.gui.advanced_vehicle_list > 1, display the Advanced list
	 * if _settings_client.gui.advanced_vehicle_list == 1, display Advanced list only for local company
	 * if _ctrl_pressed, do the opposite action (Advanced list x Normal list)
	 */

	if ((_settings_client.gui.advanced_vehicle_list > (uint)(company != _local_company)) != _ctrl_pressed) {
		ShowCompanyGroup(company, vehicle_type);
	} else {
		ShowVehicleListWindowLocal(company, VehicleListType::Company, vehicle_type, company.base());
	}
}

void ShowVehicleListWindow(const Vehicle *v)
{
	ShowVehicleListWindowLocal(v->owner, VehicleListType::VehicleSharedOrders, v->type, v->FirstShared()->index.base());
}

void ShowVehicleListWindow(CompanyID company, VehicleType vehicle_type, StationID station)
{
	ShowVehicleListWindowLocal(company, VehicleListType::Station, vehicle_type, station.base());
}

void ShowVehicleListWindow(CompanyID company, VehicleType vehicle_type, TileIndex depot_tile)
{
	ShowVehicleListWindowLocal(company, VehicleListType::Depot, vehicle_type, GetDepotDestinationIndex(depot_tile).base());
}


/* Unified vehicle GUI - Vehicle Details Window */

static_assert(WID_VD_DETAILS_CARGO_CARRIED    == WID_VD_DETAILS_CARGO_CARRIED + TDW_TAB_CARGO   );
static_assert(WID_VD_DETAILS_TRAIN_VEHICLES   == WID_VD_DETAILS_CARGO_CARRIED + TDW_TAB_INFO    );
static_assert(WID_VD_DETAILS_CAPACITY_OF_EACH == WID_VD_DETAILS_CARGO_CARRIED + TDW_TAB_CAPACITY);
static_assert(WID_VD_DETAILS_TOTAL_CARGO      == WID_VD_DETAILS_CARGO_CARRIED + TDW_TAB_TOTALS  );

/** Vehicle details widgets (other than train). */
static constexpr std::initializer_list<NWidgetPart> _nested_nontrain_vehicle_details_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_VD_CAPTION),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey, WID_VD_TOP_DETAILS), SetMinimalSize(405, 42), SetResize(1, 0), EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey, WID_VD_MIDDLE_DETAILS), SetMinimalSize(405, 45), SetResize(1, 0), EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PUSHARROWBTN, Colours::Grey, WID_VD_DECREASE_SERVICING_INTERVAL), SetFill(0, 1),
				SetArrowWidgetTypeTip(ArrowWidgetType::Decrease),
		NWidget(WWT_PUSHARROWBTN, Colours::Grey, WID_VD_INCREASE_SERVICING_INTERVAL), SetFill(0, 1),
				SetArrowWidgetTypeTip(ArrowWidgetType::Increase),
		NWidget(WWT_DROPDOWN, Colours::Grey, WID_VD_SERVICE_INTERVAL_DROPDOWN), SetFill(0, 1),
				SetStringTip(STR_EMPTY, STR_SERVICE_INTERVAL_DROPDOWN_TOOLTIP),
		NWidget(WWT_PANEL, Colours::Grey, WID_VD_SERVICING_INTERVAL), SetFill(1, 1), SetResize(1, 0), EndContainer(),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

/** Train details widgets. */
static constexpr std::initializer_list<NWidgetPart> _nested_train_vehicle_details_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_VD_CAPTION), SetStringTip(STR_VEHICLE_DETAILS_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey, WID_VD_TOP_DETAILS), SetResize(1, 0), SetMinimalSize(405, 42), EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_MATRIX, Colours::Grey, WID_VD_MATRIX), SetResize(1, 1), SetMinimalSize(393, 45), SetMatrixDataTip(1, 0), SetFill(1, 0), SetScrollbar(WID_VD_SCROLLBAR),
		NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_VD_SCROLLBAR),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PUSHARROWBTN, Colours::Grey, WID_VD_DECREASE_SERVICING_INTERVAL), SetFill(0, 1),
				SetArrowWidgetTypeTip(ArrowWidgetType::Decrease),
		NWidget(WWT_PUSHARROWBTN, Colours::Grey, WID_VD_INCREASE_SERVICING_INTERVAL), SetFill(0, 1),
				SetArrowWidgetTypeTip(ArrowWidgetType::Increase),
		NWidget(WWT_DROPDOWN, Colours::Grey, WID_VD_SERVICE_INTERVAL_DROPDOWN), SetFill(0, 1),
				SetStringTip(STR_EMPTY, STR_SERVICE_INTERVAL_DROPDOWN_TOOLTIP),
		NWidget(WWT_PANEL, Colours::Grey, WID_VD_SERVICING_INTERVAL), SetFill(1, 1), SetResize(1, 0), EndContainer(),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_VD_DETAILS_CARGO_CARRIED), SetMinimalSize(96, 12),
				SetStringTip(STR_VEHICLE_DETAIL_TAB_CARGO, STR_VEHICLE_DETAILS_TRAIN_CARGO_TOOLTIP), SetFill(1, 0), SetResize(1, 0),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_VD_DETAILS_TRAIN_VEHICLES), SetMinimalSize(99, 12),
				SetStringTip(STR_VEHICLE_DETAIL_TAB_INFORMATION, STR_VEHICLE_DETAILS_TRAIN_INFORMATION_TOOLTIP), SetFill(1, 0), SetResize(1, 0),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_VD_DETAILS_CAPACITY_OF_EACH), SetMinimalSize(99, 12),
				SetStringTip(STR_VEHICLE_DETAIL_TAB_CAPACITIES, STR_VEHICLE_DETAILS_TRAIN_CAPACITIES_TOOLTIP), SetFill(1, 0), SetResize(1, 0),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_VD_DETAILS_TOTAL_CARGO), SetMinimalSize(99, 12),
				SetStringTip(STR_VEHICLE_DETAIL_TAB_TOTAL_CARGO, STR_VEHICLE_DETAILS_TRAIN_TOTAL_CARGO_TOOLTIP), SetFill(1, 0), SetResize(1, 0),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};


extern int GetTrainDetailsWndVScroll(VehicleID veh_id, TrainDetailsWindowTabs det_tab);
extern void DrawTrainDetails(const Train *v, const Rect &r, int vscroll_pos, uint16_t vscroll_cap, TrainDetailsWindowTabs det_tab);
extern void DrawRoadVehDetails(const Vehicle *v, const Rect &r);
extern void DrawShipDetails(const Vehicle *v, const Rect &r);
extern void DrawAircraftDetails(const Aircraft *v, const Rect &r);

static const StringID _service_interval_dropdown_calendar[] = {
	STR_VEHICLE_DETAILS_DEFAULT,
	STR_VEHICLE_DETAILS_DAYS,
	STR_VEHICLE_DETAILS_PERCENT,
};

static const StringID _service_interval_dropdown_wallclock[] = {
	STR_VEHICLE_DETAILS_DEFAULT,
	STR_VEHICLE_DETAILS_MINUTES,
	STR_VEHICLE_DETAILS_PERCENT,
};

/** Class for managing the vehicle details window. */
struct VehicleDetailsWindow : Window {
	TrainDetailsWindowTabs tab = TDW_TAB_CARGO; ///< For train vehicles: which tab is displayed.
	Scrollbar *vscroll = nullptr;

	/**
	 * Initialize a newly created vehicle details window.
	 * @param desc The configuration of the window.
	 * @param window_number The unique number of the window within the class.
	 */
	VehicleDetailsWindow(WindowDesc &desc, WindowNumber window_number) : Window(desc)
	{
		const Vehicle *v = Vehicle::Get(window_number);

		this->CreateNestedTree();
		this->vscroll = (v->type == VehicleType::Train ? this->GetScrollbar(WID_VD_SCROLLBAR) : nullptr);
		this->FinishInitNested(window_number);

		this->owner = v->owner;
	}

	/**
	 * Some data on this window has become invalid.
	 * @param data Information about the changed data.
	 * @param gui_scope Whether the call is done from GUI scope. You may not do everything when not in GUI scope. See #InvalidateWindowData() for details.
	 */
	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (data == VIWD_AUTOREPLACE) {
			/* Autoreplace replaced the vehicle.
			 * Nothing to do for this window. */
			return;
		}
		if (!gui_scope) return;
		const Vehicle *v = Vehicle::Get(this->window_number);
		if (v->type == VehicleType::Road) {
			const NWidgetBase *nwid_info = this->GetWidget<NWidgetBase>(WID_VD_MIDDLE_DETAILS);
			uint aimed_height = this->GetRoadVehDetailsHeight(v);
			/* If the number of articulated parts changes, the size of the window must change too. */
			if (aimed_height != nwid_info->current_y) {
				this->ReInit();
			}
		}
	}

	/**
	 * Gets the desired height for the road vehicle details panel.
	 * @param v Road vehicle being shown.
	 * @return Desired height in pixels.
	 */
	uint GetRoadVehDetailsHeight(const Vehicle *v)
	{
		uint desired_height;
		if (v->HasArticulatedPart()) {
			/* An articulated RV has its text drawn under the sprite instead of after it, hence 15 pixels extra. */
			desired_height = ScaleGUITrad(15) + 3 * GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_normal * 2;
			/* Add space for the cargo amount for each part. */
			for (const Vehicle *u = v; u != nullptr; u = u->Next()) {
				if (u->cargo_cap != 0) desired_height += GetCharacterHeight(FontSize::Normal);
			}
		} else {
			desired_height = 4 * GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_normal * 2;
		}
		return desired_height;
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		switch (widget) {
			case WID_VD_TOP_DETAILS: {
				Dimension dim = { 0, 0 };
				size.height = 4 * GetCharacterHeight(FontSize::Normal) + padding.height;

				uint64_t max_value = GetParamMaxValue(INT16_MAX);
				dim = maxdim(dim, GetStringBoundingBox(GetString(STR_VEHICLE_INFO_MAX_SPEED, max_value)));
				dim = maxdim(dim, GetStringBoundingBox(GetString(STR_VEHICLE_INFO_WEIGHT_POWER_MAX_SPEED, max_value, max_value, max_value)));
				dim = maxdim(dim, GetStringBoundingBox(GetString(STR_VEHICLE_INFO_WEIGHT_POWER_MAX_SPEED_MAX_TE, max_value, max_value, max_value, max_value)));
				dim = maxdim(dim, GetStringBoundingBox(GetString(STR_VEHICLE_INFO_PROFIT_THIS_YEAR_LAST_YEAR_MIN_PERFORMANCE, max_value, max_value, max_value)));
				dim = maxdim(dim, GetStringBoundingBox(GetString(STR_VEHICLE_INFO_PROFIT_THIS_PERIOD_LAST_PERIOD_MIN_PERFORMANCE, max_value, max_value, max_value)));
				dim = maxdim(dim, GetStringBoundingBox(GetString(STR_VEHICLE_INFO_RELIABILITY_BREAKDOWNS, max_value, max_value, max_value)));
				dim = maxdim(dim, GetStringBoundingBox(GetString(TimerGameEconomy::UsingWallclockUnits() ? STR_VEHICLE_INFO_AGE_RUNNING_COST_PERIOD : STR_VEHICLE_INFO_AGE_RUNNING_COST_YR, STR_VEHICLE_INFO_AGE, max_value, max_value, max_value)));
				size.width = dim.width + padding.width;
				break;
			}

			case WID_VD_MIDDLE_DETAILS: {
				const Vehicle *v = Vehicle::Get(this->window_number);
				switch (v->type) {
					case VehicleType::Road:
						size.height = this->GetRoadVehDetailsHeight(v) + padding.height;
						break;

					case VehicleType::Ship:
						size.height = 4 * GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_normal * 2 + padding.height;
						break;

					case VehicleType::Aircraft:
						size.height = 5 * GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_normal * 2 + padding.height;
						break;

					default:
						NOT_REACHED(); // Train uses WID_VD_MATRIX instead.
				}
				break;
			}

			case WID_VD_MATRIX:
				fill.height = resize.height = std::max<uint>(ScaleGUITrad(14), GetCharacterHeight(FontSize::Normal) + padding.height);
				size.height = 4 * resize.height;
				break;

			case WID_VD_SERVICE_INTERVAL_DROPDOWN: {
				Dimension d = maxdim(GetStringListBoundingBox(_service_interval_dropdown_calendar), GetStringListBoundingBox(_service_interval_dropdown_wallclock));
				d.width += padding.width;
				d.height += padding.height;
				size = maxdim(size, d);
				break;
			}

			case WID_VD_SERVICING_INTERVAL:
				/* Do we show the last serviced value as a date or minutes since service? */
				auto params = TimerGameEconomy::UsingWallclockUnits()
					? MakeParameters(GetParamMaxValue(MAX_SERVINT_DAYS), STR_VEHICLE_DETAILS_LAST_SERVICE_MINUTES_AGO, EconomyTime::MAX_DATE)
					: MakeParameters(GetParamMaxValue(MAX_SERVINT_DAYS), STR_VEHICLE_DETAILS_LAST_SERVICE_DATE, TimerGameEconomy::DateAtStartOfYear(EconomyTime::MAX_YEAR));

				size.width = std::max(size.width, GetStringBoundingBox(GetStringWithArgs(STR_VEHICLE_DETAILS_SERVICING_INTERVAL_PERCENT, params)).width);
				PrepareArgsForNextRun(params);
				size.width = std::max(size.width, GetStringBoundingBox(GetStringWithArgs(STR_VEHICLE_DETAILS_SERVICING_INTERVAL_DAYS, params)).width);

				size.width += padding.width;
				size.height = GetCharacterHeight(FontSize::Normal) + padding.height;
				break;
		}
	}

	/**
	 * Checks whether service interval is enabled for the vehicle.
	 * @param vehicle_type The vehicle type class (train, road vehicle, ship, aircraft).
	 * @param company_id The company to consider.
	 * @return \c true iff service interval are enabled for the given vehicle type and company.
	 */
	static bool IsVehicleServiceIntervalEnabled(const VehicleType vehicle_type, CompanyID company_id)
	{
		if (_local_company != company_id) return false;

		const VehicleDefaultSettings *vds = &Company::Get(company_id)->settings.vehicle;
		switch (vehicle_type) {
			default: NOT_REACHED();
			case VehicleType::Train: return vds->servint_trains != 0;
			case VehicleType::Road: return vds->servint_roadveh != 0;
			case VehicleType::Ship: return vds->servint_ships != 0;
			case VehicleType::Aircraft: return vds->servint_aircraft != 0;
		}
	}

	/**
	 * Draw the details for the given vehicle at the position of the Details windows
	 *
	 * @param v     current vehicle
	 * @param r     the Rect to draw within
	 * @param vscroll_pos Position of scrollbar (train only)
	 * @param vscroll_cap Number of lines currently displayed (train only)
	 * @param det_tab Selected details tab (train only)
	 */
	static void DrawVehicleDetails(const Vehicle *v, const Rect &r, int vscroll_pos, uint vscroll_cap, TrainDetailsWindowTabs det_tab)
	{
		switch (v->type) {
			case VehicleType::Train: DrawTrainDetails(Train::From(v), r, vscroll_pos, vscroll_cap, det_tab); break;
			case VehicleType::Road: DrawRoadVehDetails(v, r); break;
			case VehicleType::Ship: DrawShipDetails(v, r); break;
			case VehicleType::Aircraft: DrawAircraftDetails(Aircraft::From(v), r); break;
			default: NOT_REACHED();
		}
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_VD_CAPTION) {
			const Vehicle *v = Vehicle::Get(this->window_number);
			/* Same as the view window's caption, and for the same reason: a
			 * rake of wagons has no unit number to be called by. That belongs
			 * to the engine that left it here and went on without it. */
			if (IsWaitingWagonChain(v)) return GetString(STR_VEHICLE_VIEW_WAGONS_CAPTION);
			return GetString(STR_VEHICLE_DETAILS_CAPTION, v->index);
		}

		return this->Window::GetWidgetString(widget, stringid);
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		const Vehicle *v = Vehicle::Get(this->window_number);

		switch (widget) {
			case WID_VD_TOP_DETAILS: {
				Rect tr = r.Shrink(WidgetDimensions::scaled.framerect);

				/* Draw running cost */
				DrawString(tr,
					GetString(TimerGameEconomy::UsingWallclockUnits() ? STR_VEHICLE_INFO_AGE_RUNNING_COST_PERIOD : STR_VEHICLE_INFO_AGE_RUNNING_COST_YR,
						(v->age + CalendarTime::DAYS_IN_YEAR < v->max_age) ? STR_VEHICLE_INFO_AGE : STR_VEHICLE_INFO_AGE_RED,
						TimerGameCalendar::DateToYear(v->age),
						TimerGameCalendar::DateToYear(v->max_age),
						v->GetDisplayRunningCost()));
				tr.top += GetCharacterHeight(FontSize::Normal);

				/* Draw max speed */
				uint64_t max_speed = PackVelocity(v->GetDisplayMaxSpeed(), v->type);
				if (v->type == VehicleType::Train ||
						(v->type == VehicleType::Road && _settings_game.vehicle.roadveh_acceleration_model != AccelerationModel::Original)) {
					const GroundVehicleCache *gcache = v->GetGroundVehicleCache();
					if (v->type == VehicleType::Train && (_settings_game.vehicle.train_acceleration_model == AccelerationModel::Original ||
							Train::From(v)->GetAccelerationType() == VehicleAccelerationModel::Maglev)) {
						DrawString(tr, GetString(STR_VEHICLE_INFO_WEIGHT_POWER_MAX_SPEED, gcache->cached_weight, gcache->cached_power, max_speed));
					} else {
						DrawString(tr, GetString(STR_VEHICLE_INFO_WEIGHT_POWER_MAX_SPEED_MAX_TE, gcache->cached_weight, gcache->cached_power, max_speed, gcache->cached_max_te));
					}
				} else if (v->type == VehicleType::Aircraft) {
					StringID type = v->GetEngine()->GetAircraftTypeText();
					if (Aircraft::From(v)->GetRange() > 0) {
						DrawString(tr, GetString(STR_VEHICLE_INFO_MAX_SPEED_TYPE_RANGE, max_speed, type, Aircraft::From(v)->GetRange()));
					} else {
						DrawString(tr, GetString(STR_VEHICLE_INFO_MAX_SPEED_TYPE, max_speed, type));
					}
				} else {
					DrawString(tr, GetString(STR_VEHICLE_INFO_MAX_SPEED, max_speed));
				}
				tr.top += GetCharacterHeight(FontSize::Normal);

				/* Draw profit */
				if (v->IsGroundVehicle()) {
					DrawString(tr,
						GetString(TimerGameEconomy::UsingWallclockUnits() ? STR_VEHICLE_INFO_PROFIT_THIS_PERIOD_LAST_PERIOD_MIN_PERFORMANCE : STR_VEHICLE_INFO_PROFIT_THIS_YEAR_LAST_YEAR_MIN_PERFORMANCE,
							v->GetDisplayProfitThisYear(),
							v->GetDisplayProfitLastYear(),
							v->GetDisplayMinPowerToWeight()));
				} else {
					DrawString(tr,
						GetString(TimerGameEconomy::UsingWallclockUnits() ? STR_VEHICLE_INFO_PROFIT_THIS_PERIOD_LAST_PERIOD : STR_VEHICLE_INFO_PROFIT_THIS_YEAR_LAST_YEAR,
							v->GetDisplayProfitThisYear(),
							v->GetDisplayProfitLastYear()));
				}
				tr.top += GetCharacterHeight(FontSize::Normal);

				/* Draw breakdown & reliability */
				DrawString(tr, GetString(STR_VEHICLE_INFO_RELIABILITY_BREAKDOWNS, ToPercent16(v->reliability), ToPercent16(v->GetEngine()->reliability), v->breakdowns_since_last_service));
				break;
			}

			case WID_VD_MATRIX: {
				/* For trains only. */
				DrawVehicleDetails(v, r.Shrink(WidgetDimensions::scaled.matrix, RectPadding::zero).WithHeight(this->resize.step_height), this->vscroll->GetPosition(), this->vscroll->GetCapacity(), this->tab);
				break;
			}

			case WID_VD_MIDDLE_DETAILS: {
				/* For other vehicles, at the place of the matrix. */
				bool rtl = _current_text_dir == TD_RTL;
				uint sprite_width = GetSingleVehicleWidth(v, EngineImageType::InDetails) + WidgetDimensions::scaled.framerect.Horizontal();
				Rect tr = r.Shrink(WidgetDimensions::scaled.framerect);

				/* Articulated road vehicles use a complete line. */
				if (v->type == VehicleType::Road && v->HasArticulatedPart()) {
					DrawVehicleImage(v, tr.WithHeight(ScaleGUITrad(GetVehicleHeight(v->type)), false), VehicleID::Invalid(), EngineImageType::InDetails, 0);
				} else {
					Rect sr = tr.WithWidth(sprite_width, rtl);
					DrawVehicleImage(v, sr.WithHeight(ScaleGUITrad(GetVehicleHeight(v->type)), false), VehicleID::Invalid(), EngineImageType::InDetails, 0);
				}

				DrawVehicleDetails(v, tr.Indent(sprite_width, rtl), 0, 0, this->tab);
				break;
			}

			case WID_VD_SERVICING_INTERVAL: {
				/* Draw service interval text */
				Rect tr = r.Shrink(WidgetDimensions::scaled.framerect);

				/* We're using wallclock units. Show minutes since last serviced. */
				if (TimerGameEconomy::UsingWallclockUnits()) {
					int minutes_since_serviced = (TimerGameEconomy::date - v->date_of_last_service).base() / EconomyTime::DAYS_IN_ECONOMY_MONTH;
					DrawString(tr.left, tr.right, CentreBounds(r.top, r.bottom, GetCharacterHeight(FontSize::Normal)),
							GetString(v->ServiceIntervalIsPercent() ? STR_VEHICLE_DETAILS_SERVICING_INTERVAL_PERCENT : STR_VEHICLE_DETAILS_SERVICING_INTERVAL_MINUTES,
									v->GetServiceInterval(), STR_VEHICLE_DETAILS_LAST_SERVICE_MINUTES_AGO, minutes_since_serviced));
					break;
				}

				/* We're using calendar dates. Show the date of last service. */
				DrawString(tr.left, tr.right, CentreBounds(r.top, r.bottom, GetCharacterHeight(FontSize::Normal)),
						GetString(v->ServiceIntervalIsPercent() ? STR_VEHICLE_DETAILS_SERVICING_INTERVAL_PERCENT : STR_VEHICLE_DETAILS_SERVICING_INTERVAL_DAYS,
								v->GetServiceInterval(), STR_VEHICLE_DETAILS_LAST_SERVICE_DATE, v->date_of_last_service));
				break;
			}
		}
	}

	/** Repaint vehicle details window. */
	void OnPaint() override
	{
		const Vehicle *v = Vehicle::Get(this->window_number);

		if (v->type == VehicleType::Train) {
			this->LowerWidget(WID_VD_DETAILS_CARGO_CARRIED + this->tab);
			this->vscroll->SetCount(GetTrainDetailsWndVScroll(v->index, this->tab));
		}

		/* Disable service-scroller when interval is set to disabled.
		 *
		 * A rake of wagons has no servicing interval to set: an interval is a
		 * thing a vehicle carries to the depot on its own, and a rake goes
		 * nowhere by itself. The command would refuse it anyway -- it asks for
		 * a primary vehicle -- so the controls are dark rather than dead. What
		 * the player opened this window for is on the tabs below: what is in
		 * these wagons and how much more would go in. */
		bool wagons = IsWaitingWagonChain(v);
		this->SetWidgetsDisabledState(wagons || !IsVehicleServiceIntervalEnabled(v->type, v->owner),
			WID_VD_INCREASE_SERVICING_INTERVAL,
			WID_VD_DECREASE_SERVICING_INTERVAL);

		StringID str =
			!v->ServiceIntervalIsCustom() ? STR_VEHICLE_DETAILS_DEFAULT :
			v->ServiceIntervalIsPercent() ? STR_VEHICLE_DETAILS_PERCENT :
			TimerGameEconomy::UsingWallclockUnits() ? STR_VEHICLE_DETAILS_MINUTES : STR_VEHICLE_DETAILS_DAYS;
		this->GetWidget<NWidgetCore>(WID_VD_SERVICE_INTERVAL_DROPDOWN)->SetString(str);
		this->SetWidgetDisabledState(WID_VD_SERVICE_INTERVAL_DROPDOWN, wagons || v->owner != _local_company);

		this->DrawWidgets();
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_VD_INCREASE_SERVICING_INTERVAL:   // increase int
			case WID_VD_DECREASE_SERVICING_INTERVAL: { // decrease int
				const Vehicle *v = Vehicle::Get(this->window_number);
				int mod;
				if (!v->ServiceIntervalIsPercent() && TimerGameEconomy::UsingWallclockUnits()) {
					mod = _ctrl_pressed ? 1 : 5;
				} else {
					mod = _ctrl_pressed ? 5 : 10;
				}

				mod = (widget == WID_VD_DECREASE_SERVICING_INTERVAL) ? -mod : mod;
				mod = GetServiceIntervalClamped(mod + v->GetServiceInterval(), v->ServiceIntervalIsPercent());
				if (mod == v->GetServiceInterval()) return;

				Command<Commands::ChangeServiceInterval>::Post(STR_ERROR_CAN_T_CHANGE_SERVICING, v->index, mod, true, v->ServiceIntervalIsPercent());
				break;
			}

			case WID_VD_SERVICE_INTERVAL_DROPDOWN: {
				const Vehicle *v = Vehicle::Get(this->window_number);
				ShowDropDownMenu(this,
					TimerGameEconomy::UsingWallclockUnits() ? _service_interval_dropdown_wallclock : _service_interval_dropdown_calendar,
					v->ServiceIntervalIsCustom() ? (v->ServiceIntervalIsPercent() ? 2 : 1) : 0, widget, 0, 0);
				break;
			}

			case WID_VD_DETAILS_CARGO_CARRIED:
			case WID_VD_DETAILS_TRAIN_VEHICLES:
			case WID_VD_DETAILS_CAPACITY_OF_EACH:
			case WID_VD_DETAILS_TOTAL_CARGO:
				this->SetWidgetsLoweredState(false,
					WID_VD_DETAILS_CARGO_CARRIED,
					WID_VD_DETAILS_TRAIN_VEHICLES,
					WID_VD_DETAILS_CAPACITY_OF_EACH,
					WID_VD_DETAILS_TOTAL_CARGO);

				this->tab = (TrainDetailsWindowTabs)(widget - WID_VD_DETAILS_CARGO_CARRIED);
				this->SetDirty();
				break;
		}
	}

	bool OnTooltip([[maybe_unused]] Point pt, WidgetID widget, TooltipCloseCondition close_cond) override
	{
		if (widget == WID_VD_INCREASE_SERVICING_INTERVAL || widget == WID_VD_DECREASE_SERVICING_INTERVAL) {
			const Vehicle *v = Vehicle::Get(this->window_number);
			StringID tool_tip;
			if (v->ServiceIntervalIsPercent()) {
				tool_tip = widget == WID_VD_INCREASE_SERVICING_INTERVAL ? STR_VEHICLE_DETAILS_INCREASE_SERVICING_INTERVAL_TOOLTIP_PERCENT : STR_VEHICLE_DETAILS_DECREASE_SERVICING_INTERVAL_TOOLTIP_PERCENT;
			} else if (TimerGameEconomy::UsingWallclockUnits()) {
				tool_tip = widget == WID_VD_INCREASE_SERVICING_INTERVAL ? STR_VEHICLE_DETAILS_INCREASE_SERVICING_INTERVAL_TOOLTIP_MINUTES : STR_VEHICLE_DETAILS_DECREASE_SERVICING_INTERVAL_TOOLTIP_MINUTES;
			} else {
				tool_tip = widget == WID_VD_INCREASE_SERVICING_INTERVAL ? STR_VEHICLE_DETAILS_INCREASE_SERVICING_INTERVAL_TOOLTIP_DAYS : STR_VEHICLE_DETAILS_DECREASE_SERVICING_INTERVAL_TOOLTIP_DAYS;
			}
			GuiShowTooltips(this, GetEncodedString(tool_tip), close_cond);
			return true;
		}

		return false;
	}

	void OnDropdownSelect(WidgetID widget, int index, int) override
	{
		switch (widget) {
			case WID_VD_SERVICE_INTERVAL_DROPDOWN: {
				const Vehicle *v = Vehicle::Get(this->window_number);
				bool iscustom = index != 0;
				bool ispercent = iscustom ? (index == 2) : Company::Get(v->owner)->settings.vehicle.servint_ispercent;
				uint16_t interval = GetServiceIntervalClamped(v->GetServiceInterval(), ispercent);
				Command<Commands::ChangeServiceInterval>::Post(STR_ERROR_CAN_T_CHANGE_SERVICING, v->index, interval, iscustom, ispercent);
				break;
			}
		}
	}

	void OnResize() override
	{
		NWidgetCore *nwi = this->GetWidget<NWidgetCore>(WID_VD_MATRIX);
		if (nwi != nullptr) {
			this->vscroll->SetCapacityFromWidget(this, WID_VD_MATRIX);
		}
	}
};

/** Vehicle details window descriptor. */
static WindowDesc _train_vehicle_details_desc(
	WindowPosition::Automatic, "view_vehicle_details_train", 405, 178,
	WindowClass::VehicleDetails, WindowClass::VehicleView,
	{},
	_nested_train_vehicle_details_widgets
);

/** Vehicle details window descriptor for other vehicles than a train. */
static WindowDesc _nontrain_vehicle_details_desc(
	WindowPosition::Automatic, "view_vehicle_details", 405, 113,
	WindowClass::VehicleDetails, WindowClass::VehicleView,
	{},
	_nested_nontrain_vehicle_details_widgets
);

/**
 * Shows the vehicle details window of the given vehicle.
 * @param v The vehicle to show the window for.
 */
static void ShowVehicleDetailsWindow(const Vehicle *v)
{
	CloseWindowById(WindowClass::VehicleOrders, v->index, false);
	CloseWindowById(WindowClass::VehicleTimetable, v->index, false);
	AllocateWindowDescFront<VehicleDetailsWindow>((v->type == VehicleType::Train) ? _train_vehicle_details_desc : _nontrain_vehicle_details_desc, v->index);
}


/* Unified vehicle GUI - Vehicle View Window */

/** Vehicle view widgets. */
static constexpr std::initializer_list<NWidgetPart> _nested_vehicle_view_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_VV_RENAME), SetAspect(WidgetDimensions::ASPECT_RENAME), SetSpriteTip(SPR_RENAME),
		NWidget(WWT_CAPTION, Colours::Grey, WID_VV_CAPTION),
		NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_VV_LOCATION), SetAspect(WidgetDimensions::ASPECT_LOCATION), SetSpriteTip(SPR_GOTO_LOCATION),
		NWidget(WWT_DEBUGBOX, Colours::Grey),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey),
			NWidget(WWT_INSET, Colours::Grey), SetPadding(2, 2, 2, 2),
				NWidget(NWID_VIEWPORT, Colours::Invalid, WID_VV_VIEWPORT), SetMinimalSize(226, 84), SetResize(1, 1),
			EndContainer(),
		EndContainer(),
		NWidget(NWID_VERTICAL),
			NWidget(NWID_SELECTION, Colours::Invalid, WID_VV_SELECT_DEPOT_CLONE),
				NWidget(WWT_IMGBTN, Colours::Grey, WID_VV_GOTO_DEPOT), SetMinimalSize(18, 18), SetSpriteTip(SPR_EMPTY /* filled later */),
				NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_VV_CLONE), SetMinimalSize(18, 18), SetSpriteTip(SPR_EMPTY /* filled later */),
				/* Third plane, trains only: the rescue button takes the clone
				 * button's place while a train can be put on call, and is not in
				 * the window otherwise. The two never show together. See
				 * ShowsRescueEngineButton() and FEATURE_DESIGN_COUPLING_TOW.md. */
				NWidget(WWT_IMGBTN, Colours::Grey, WID_VV_RESCUE_ENGINE), SetMinimalSize(18, 18),
											SetSpriteTip(SPR_IMG_RESCUE_ENGINE, STR_VEHICLE_VIEW_TRAIN_RESCUE_ENGINE_TOOLTIP),
			EndContainer(),
			/* For trains only, 'ignore signal' button. */
			NWidget(NWID_SELECTION, Colours::Invalid, WID_VV_FORCE_PROCEED_SEL),
				NWidget(WWT_IMGBTN, Colours::Grey, WID_VV_FORCE_PROCEED), SetMinimalSize(18, 18),
											SetSpriteTip(SPR_IGNORE_SIGNALS, STR_VEHICLE_VIEW_TRAIN_IGNORE_SIGNAL_TOOLTIP),
			EndContainer(),
			/* Refit and turn-around have a row each rather than taking turns in
			 * one, so both are reachable whatever the vehicle is doing and the
			 * column does not rearrange itself underneath the player. Turning
			 * sits between refit and the orders button. See
			 * FEATURE_DESIGN_COUPLING_TOW.md. */
			NWidget(NWID_SELECTION, Colours::Invalid, WID_VV_SELECT_REFIT_TURN),
				NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_VV_REFIT), SetMinimalSize(18, 18), SetSpriteTip(SPR_REFIT_VEHICLE),
				/* Second plane: selling. Refitting is only ever on offer to a
				 * train standing in a shed, so out on the line that button sat
				 * there dark and the row was wasted -- and selling is exactly
				 * what a player wants of a train out on the line that he is
				 * done with. A rake of wagons gets the same button for the
				 * same reason: its column is nearly empty. The two never show
				 * together, because the one is only useful where the other is
				 * not. The player's own reading of the space. */
				NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_VV_SELL), SetMinimalSize(18, 18), SetSpriteTip(SPR_SELL_TRAIN),
			EndContainer(),
			NWidget(NWID_SELECTION, Colours::Invalid, WID_VV_SELECT_TURN),
				NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_VV_TURN_AROUND), SetMinimalSize(18, 18),
												SetSpriteTip(SPR_FORCE_VEHICLE_TURN, STR_VEHICLE_VIEW_ROAD_VEHICLE_REVERSE_TOOLTIP),
			EndContainer(),
			/* The crosshair, on a row of its own so the buttons that were
			 * there before stay where they were: a row appears under them
			 * rather than one of them being taken away. Only in the window
			 * when the player has asked for it -- see _show_industry_health
			 * and ShowsRaidButton(). */
			NWidget(NWID_SELECTION, Colours::Invalid, WID_VV_SELECT_RAID),
				NWidget(WWT_IMGBTN, Colours::Grey, WID_VV_RAID), SetMinimalSize(18, 18),
											SetSpriteTip(SPR_IMG_CROSSHAIR, STR_VEHICLE_VIEW_AIRCRAFT_RAID_TOOLTIP),
			EndContainer(),
			NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_VV_SHOW_ORDERS), SetMinimalSize(18, 18), SetSpriteTip(SPR_SHOW_ORDERS),
			NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_VV_SHOW_DETAILS), SetMinimalSize(18, 18), SetSpriteTip(SPR_SHOW_VEHICLE_DETAILS),
			NWidget(WWT_PANEL, Colours::Grey), SetMinimalSize(18, 0), SetResize(0, 1), EndContainer(),
		EndContainer(),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PUSHBTN, Colours::Grey, WID_VV_START_STOP), SetResize(1, 0), SetFill(1, 0),
		NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_VV_ORDER_LOCATION), SetAspect(WidgetDimensions::ASPECT_LOCATION), SetSpriteTip(SPR_GOTO_LOCATION, STR_VEHICLE_VIEW_ORDER_LOCATION_TOOLTIP),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

/* Just to make sure, nobody has changed the vehicle type constants, as we are
	 using them for array indexing in a number of places here. */
static_assert(to_underlying(VehicleType::Train) == 0);
static_assert(to_underlying(VehicleType::Road) == 1);
static_assert(to_underlying(VehicleType::Ship) == 2);
static_assert(to_underlying(VehicleType::Aircraft) == 3);

/** Zoom levels for vehicle views indexed by vehicle type. */
static constexpr VehicleTypeIndexArray<const ZoomLevel> _vehicle_view_zoom_levels = {
	ZoomLevel::Train,
	ZoomLevel::RoadVehicle,
	ZoomLevel::Ship,
	ZoomLevel::Aircraft,
};

/** @{
 * Constants for geometry of vehicle view viewport. */
static const int VV_INITIAL_VIEWPORT_WIDTH = 226;
static const int VV_INITIAL_VIEWPORT_HEIGHT = 84;
static const int VV_INITIAL_VIEWPORT_HEIGHT_TRAIN = 102;
/** @} */

/** Command indices for the _vehicle_command_translation_table. */
enum VehicleCommandTranslation : uint8_t {
	VCT_CMD_START_STOP = 0,
	VCT_CMD_CLONE_VEH,
	VCT_CMD_TURN_AROUND,
};

/** Command codes for the shared buttons indexed by VehicleCommandTranslation and vehicle type. */
static constexpr VehicleTypeIndexArray<const StringID> _vehicle_msg_translation_table[] = {
	{ // VCT_CMD_START_STOP
		STR_ERROR_CAN_T_STOP_START_TRAIN,
		STR_ERROR_CAN_T_STOP_START_ROAD_VEHICLE,
		STR_ERROR_CAN_T_STOP_START_SHIP,
		STR_ERROR_CAN_T_STOP_START_AIRCRAFT
	},
	{ // VCT_CMD_CLONE_VEH
		STR_ERROR_CAN_T_BUY_TRAIN,
		STR_ERROR_CAN_T_BUY_ROAD_VEHICLE,
		STR_ERROR_CAN_T_BUY_SHIP,
		STR_ERROR_CAN_T_BUY_AIRCRAFT
	},
	{ // VCT_CMD_TURN_AROUND
		STR_ERROR_CAN_T_REVERSE_DIRECTION_TRAIN,
		STR_ERROR_CAN_T_MAKE_ROAD_VEHICLE_TURN,
		INVALID_STRING_ID, // invalid for ships
		INVALID_STRING_ID  // invalid for aircraft
	},
};

/**
 * This is the Callback method after attempting to start/stop a vehicle
 * @param result the result of the start/stop command
 * @param veh_id Vehicle ID.
 */
void CcStartStopVehicle(Commands, const CommandCost &result, VehicleID veh_id, bool)
{
	if (result.Failed()) return;

	const Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || v->owner != _local_company) return;
	if (!v->IsPrimaryVehicle() && !IsWaitingWagonChain(v)) return;

	StringID msg = v->vehstatus.Test(VehState::Stopped) ? STR_VEHICLE_COMMAND_STOPPED : STR_VEHICLE_COMMAND_STARTED;
	const Vehicle *moving_front = v->GetMovingFront();
	Point pt = RemapCoords(moving_front->x_pos, moving_front->y_pos, moving_front->z_pos);
	AddTextEffect(GetEncodedString(msg), pt.x, pt.y, Ticks::DAY_TICKS, TextEffectMode::Rising);
}

/**
 * Executes #Commands::StartStopVehicle for given vehicle.
 * @param v Vehicle to start/stop
 * @param texteffect Should a texteffect be shown?
 */
void StartStopVehicle(const Vehicle *v, bool texteffect)
{
	/* Wagons left standing on a platform to be collected load cargo like any
	 * other vehicle at a station, so they can be told to stop doing it. See
	 * IsWaitingWagonChain(). */
	assert(v->IsPrimaryVehicle() || IsWaitingWagonChain(v));
	Command<Commands::StartStopVehicle>::Post(_vehicle_msg_translation_table[VCT_CMD_START_STOP][v->type], texteffect ? CcStartStopVehicle : nullptr, v->tile, v->index, false);
}

/**
 * Checks whether the vehicle may be refitted at the moment.
 * @param v The vehicle to consider.
 * @return \c true iff the vehicle may be refitted now.
 */
static bool IsVehicleRefittable(const Vehicle *v)
{
	if (!v->IsStoppedInDepot()) return false;

	/* Road vehicles (CT_ROLA) are in no set's refit mask, the cargo being ours
	 * and not theirs, so IsEngineRefittable() says no for a rake of wagons that
	 * carry one cargo each -- and the button that opens the refit window was
	 * therefore grey in front of wagons that can perfectly well be fitted to
	 * carry a lorry. Asked here and not in IsEngineRefittable(), because that
	 * one is asked from everywhere: a lorry goes on in a depot and nowhere
	 * else, and this is the depot's own question. See road_on_rail.h. */
	if (v->type == VehicleType::Train && IsValidCargoType(_road_vehicle_cargo)) {
		for (const Train *t = Train::From(v); t != nullptr; t = t->Next()) {
			if (t->IsArticulatedPart() || RailVehInfo(t->engine_type)->railveh_type != RailVehicleType::Wagon) continue;
			return true;
		}
	}

	do {
		if (IsEngineRefittable(v->engine_type)) return true;
	} while (v->IsGroundVehicle() && (v = v->Next()) != nullptr);

	return false;
}

/**
 * Should the vehicle view window offer the rescue-engine button at all?
 *
 * The button is not greyed out when it cannot be used -- it is not there.
 * Either a train can be put on call, in which case the button is shown and the
 * clone button steps aside for it, or it cannot, in which case the window is
 * the vanilla one, clone button and all. A dead button that is only ever grey
 * for most trains tells the player nothing and takes the clone button's place
 * for nothing.
 *
 * A rescue engine leaves at a moment's notice and brings a train back, so it
 * has to be waiting in a depot with nothing else to do and nothing already in
 * tow: orders rule it out, and so do wagons. Outside a depot the window is
 * left exactly as vanilla draws it.
 *
 * @param v The vehicle the window is showing.
 * @return Whether the button belongs in the window.
 */
/**
 * Does this vehicle's window carry the crosshair button?
 *
 * Only when the player has asked to see it (the console switch), only their
 * own aircraft, and only one standing on the ground with nothing aboard --
 * the player's rule. A plane in the air is flying somewhere, and one with
 * cargo in it is carrying it.
 *
 * @param v the vehicle the window is for
 * @return whether the button belongs in it
 */
static bool ShowsRaidButton(const Vehicle *v)
{
	if (!_show_industry_health) return false;
	if (v->owner != _local_company) return false;
	if (v->type != VehicleType::Aircraft && v->type != VehicleType::Ship) return false;

	/* One at a time, aircraft and ships together: while anybody is out on an
	 * errand, no other window offers the crosshair, and the one that is out
	 * does not offer it twice. */
	extern bool IsAnyoneRaiding(const Vehicle *except);
	if (IsAnyoneRaiding(nullptr)) return false;

	/* A ship is a ship: loaded or empty, in a shed or at sea, it shoots from
	 * the water and goes back to what it was doing. Nothing more to ask. */
	if (v->type == VehicleType::Ship) return true;

	if (!Aircraft::From(v)->IsNormalAircraft()) return false;

	const Aircraft *a = Aircraft::From(v);
	if (a->state >= TAKEOFF && a->state <= HELIENDLANDING) return false;

	/* Loaded with a car of explosives, it is loaded with the bomb: the
	 * crosshair is on offer whatever else is aboard (CmdRaid()). */
	if (CarriesExplosiveCar(a)) return true;
	for (const Vehicle *u = v; u != nullptr; u = u->Next()) {
		if (u->cargo.TotalCount() != 0) return false;
	}
	return true;
}

/**
 * The tow button on a train or rake of another company standing on the tracks of the local one without its leave: it
 * calls the local company's tow for it (rail_sharing.h). 0 not shown, 1 shown, 2 shown and called.
 */
static int ForeignTowButton(const Vehicle *v)
{
	if (v->type != VehicleType::Train || v->owner == _local_company || !Company::IsValidID(_local_company)) return 0;
	const Train *head = Train::From(v)->First();
	if (head->foreign_tow_by == _local_company) return 2;
	return RailSharingForeignTowPossible(head, _local_company) ? 1 : 0;
}

static bool ShowsRescueEngineButton(const Vehicle *v)
{
	if (v->type != VehicleType::Train) return false;

	/* One that has been called out is out on the line, and calling it back has
	 * to stay possible from here -- it is the only place that says so. */
	if (IsOnRescueRun(Train::From(v))) return true;

	if (!v->IsInDepot()) return false;

	/* One that is already on call has to be able to stand down again, and by
	 * then it is unbraked and waiting rather than stopped, so it fails the
	 * conditions for taking the job on in the first place. */
	if (v->vehicle_flags.Test(VehicleFlag::RescueEngine)) return true;

	if (!v->vehstatus.Test(VehState::Stopped)) return false;
	if (v->GetNumOrders() != 0) return false;
	return Train::From(v)->GetNextUnit() == nullptr;
}

/** Window manager class for viewing a vehicle. */
struct VehicleViewWindow : Window {
private:
	/** Display planes available in the vehicle view window. */
	enum PlaneSelections : uint8_t {
		SEL_DC_GOTO_DEPOT,  ///< Display 'goto depot' button in #WID_VV_SELECT_DEPOT_CLONE stacked widget.
		SEL_DC_CLONE,       ///< Display 'clone vehicle' button in #WID_VV_SELECT_DEPOT_CLONE stacked widget.
		SEL_DC_RESCUE,      ///< Display 'rescue engine' button in #WID_VV_SELECT_DEPOT_CLONE stacked widget, in place of 'clone'.

		SEL_DC_BASEPLANE = SEL_DC_GOTO_DEPOT, ///< First plane of the #WID_VV_SELECT_DEPOT_CLONE stacked widget.

		SEL_RS_REFIT = 0,   ///< Display the 'refit' button in #WID_VV_SELECT_REFIT_TURN.
		SEL_RS_SELL = 1,    ///< Display the 'sell' button there instead.
	};
	bool mouse_over_start_stop = false;

public:
	VehicleViewWindow(WindowDesc &desc, WindowNumber window_number) : Window(desc)
	{
		this->flags.Set(WindowFlag::DisableVpScroll);
		this->CreateNestedTree();

		/* Sprites for the 'send to depot' button indexed by vehicle type. */
		static constexpr VehicleTypeIndexArray<const SpriteID> vehicle_view_goto_depot_sprites = {
			SPR_SEND_TRAIN_TODEPOT,
			SPR_SEND_ROADVEH_TODEPOT,
			SPR_SEND_SHIP_TODEPOT,
			SPR_SEND_AIRCRAFT_TODEPOT,
		};
		const Vehicle *v = Vehicle::Get(window_number);
		this->GetWidget<NWidgetCore>(WID_VV_GOTO_DEPOT)->SetSprite(vehicle_view_goto_depot_sprites[v->type]);

		/* Sprites for the 'clone vehicle' button indexed by vehicle type. */
		static constexpr VehicleTypeIndexArray<const SpriteID> vehicle_view_clone_sprites = {
			SPR_CLONE_TRAIN,
			SPR_CLONE_ROADVEH,
			SPR_CLONE_SHIP,
			SPR_CLONE_AIRCRAFT,
		};
		this->GetWidget<NWidgetCore>(WID_VV_CLONE)->SetSprite(vehicle_view_clone_sprites[v->type]);

		switch (v->type) {
			case VehicleType::Train:
				this->GetWidget<NWidgetCore>(WID_VV_TURN_AROUND)->SetToolTip(STR_VEHICLE_VIEW_TRAIN_REVERSE_TOOLTIP);
				this->GetWidget<NWidgetStacked>(WID_VV_FORCE_PROCEED_SEL)->SetDisplayedPlane(0);
				break;

			case VehicleType::Road:
				this->GetWidget<NWidgetStacked>(WID_VV_FORCE_PROCEED_SEL)->SetDisplayedPlane(SZSP_NONE);
				break;

			case VehicleType::Ship:
			case VehicleType::Aircraft:
				this->GetWidget<NWidgetStacked>(WID_VV_FORCE_PROCEED_SEL)->SetDisplayedPlane(SZSP_NONE);
				break;

			default: NOT_REACHED();
		}

		/* Which rows this window has is worked out in UpdatePlanes, which runs
		 * below and on every invalidate after that. The first answer has to be
		 * in before FinishInitNested, though, or the window is laid out around
		 * rows that are not there. */
		this->UpdateRowPlanes(v);

		this->FinishInitNested(window_number);
		this->owner = v->owner;
		this->GetWidget<NWidgetViewport>(WID_VV_VIEWPORT)->InitializeViewport(this, static_cast<VehicleID>(this->window_number), ScaleZoomGUI(_vehicle_view_zoom_levels[v->type]));

		this->GetWidget<NWidgetCore>(WID_VV_START_STOP)->SetToolTip(STR_VEHICLE_VIEW_TRAIN_STATUS_START_STOP_TOOLTIP + to_underlying(v->type));
		this->GetWidget<NWidgetCore>(WID_VV_RENAME)->SetToolTip(STR_VEHICLE_DETAILS_TRAIN_RENAME + to_underlying(v->type));
		this->GetWidget<NWidgetCore>(WID_VV_LOCATION)->SetToolTip(STR_VEHICLE_VIEW_TRAIN_CENTER_TOOLTIP + to_underlying(v->type));
		this->GetWidget<NWidgetCore>(WID_VV_REFIT)->SetToolTip(STR_VEHICLE_VIEW_TRAIN_REFIT_TOOLTIP + to_underlying(v->type));
		this->GetWidget<NWidgetCore>(WID_VV_GOTO_DEPOT)->SetToolTip(STR_VEHICLE_VIEW_TRAIN_SEND_TO_DEPOT_TOOLTIP + to_underlying(v->type));
		this->GetWidget<NWidgetCore>(WID_VV_SHOW_ORDERS)->SetToolTip(STR_VEHICLE_VIEW_TRAIN_ORDERS_TOOLTIP + to_underlying(v->type));
		this->GetWidget<NWidgetCore>(WID_VV_SHOW_DETAILS)->SetToolTip(STR_VEHICLE_VIEW_TRAIN_SHOW_DETAILS_TOOLTIP + to_underlying(v->type));
		this->GetWidget<NWidgetCore>(WID_VV_CLONE)->SetToolTip(STR_VEHICLE_VIEW_CLONE_TRAIN_INFO + to_underlying(v->type));
		/* The same button, with the tow's icon, does the other half of the job
		 * on a rake of waiting wagons: it calls the tow for them. */
		if (IsWaitingWagonChain(v)) this->GetWidget<NWidgetCore>(WID_VV_RESCUE_ENGINE)->SetToolTip(STR_VEHICLE_VIEW_TOW_WAGONS_TOOLTIP);

		this->UpdatePlanes();
		this->UpdateButtons();
	}

	void Close([[maybe_unused]] int data = 0) override
	{
		CloseWindowById(WindowClass::VehicleOrders, this->window_number, false);
		CloseWindowById(WindowClass::VehicleRefit, this->window_number, false);
		CloseWindowById(WindowClass::VehicleDetails, this->window_number, false);
		CloseWindowById(WindowClass::VehicleTimetable, this->window_number, false);
		this->Window::Close();
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		const Vehicle *v = Vehicle::Get(this->window_number);
		switch (widget) {
			case WID_VV_START_STOP:
				size.height = std::max<uint>({size.height, (uint)GetCharacterHeight(FontSize::Normal), GetScaledSpriteSize(SPR_WARNING_SIGN).height, GetScaledSpriteSize(SPR_FLAG_VEH_STOPPED).height, GetScaledSpriteSize(SPR_FLAG_VEH_RUNNING).height}) + padding.height;
				break;

			case WID_VV_FORCE_PROCEED:
				if (v->type != VehicleType::Train) {
					size.height = 0;
					size.width = 0;
				}
				break;

			case WID_VV_VIEWPORT:
				size.width = VV_INITIAL_VIEWPORT_WIDTH;
				size.height = (v->type == VehicleType::Train) ? VV_INITIAL_VIEWPORT_HEIGHT_TRAIN : VV_INITIAL_VIEWPORT_HEIGHT;
				break;
		}
	}

	/** Update buttons state to match shown vehicle. */
	void UpdateButtons()
	{
		const Vehicle *v = Vehicle::Get(this->window_number);
		bool is_localcompany = v->owner == _local_company;
		bool refittable_and_stopped_in_depot = IsVehicleRefittable(v);

		/* Wagons waiting to be collected keep only the buttons that mean
		 * something for them; the rest of the column is not in the window at
		 * all (see UpdatePlanes) and the two that are not in a selection
		 * widget are greyed instead. There are no orders to show and no
		 * details page that would say anything an engineless rake can act on. */
		if (IsWaitingWagonChain(v)) {
			this->SetWidgetDisabledState(WID_VV_RENAME, true);
			/* The orders button stays: a rake carries the one order the engine
			 * left it with, and opening it is how the player says "never mind
			 * the load, take them away". */
			this->SetWidgetDisabledState(WID_VV_SHOW_ORDERS, !is_localcompany);
			/* The details window is theirs as much as any vehicle's: what is
			 * in these wagons and how much more would go in them is the whole
			 * question the player opened them for. It used to be dark because
			 * the window had never been opened on anything without an engine;
			 * what in it does not apply to a rake is left out there. */
			this->SetWidgetDisabledState(WID_VV_SHOW_DETAILS, false);
			this->SetWidgetDisabledState(WID_VV_ORDER_LOCATION, v->current_order.GetLocation(v) == INVALID_TILE);
			/* Sold, and the tow already coming for them: there is nothing left
			 * to decide. Pressed once more this button would call the tow off,
			 * and the wagons the player has already sold would stand there for
			 * good with nobody coming. His own words: once it is sold he must
			 * not be able to press anything. */
			this->SetWidgetDisabledState(WID_VV_RESCUE_ENGINE, !is_localcompany || Train::From(v)->IsSoldForScrap());
			this->SetWidgetLoweredState(WID_VV_RESCUE_ENGINE, IsWagonTowRequested(Train::From(v)));
			/* Sold and waiting is not a thing to press twice; the tow is
			 * already coming and the sale is already made. */
			this->SetWidgetDisabledState(WID_VV_SELL, !is_localcompany || Train::From(v)->IsSoldForScrap());
			this->GetWidget<NWidgetCore>(WID_VV_SELL)->SetToolTip(STR_VEHICLE_VIEW_WAGONS_SELL_TOOLTIP);
			this->UpdateForeignTowButton(v);
			return;
		}

		this->SetWidgetDisabledState(WID_VV_RENAME, !is_localcompany);
		this->SetWidgetDisabledState(WID_VV_GOTO_DEPOT, !is_localcompany);
		this->SetWidgetDisabledState(WID_VV_REFIT, !refittable_and_stopped_in_depot || !is_localcompany);
		/* The button says why it cannot be pressed by not being pressable, and
		 * the window that opens on a press says it in words: both ask
		 * SellTrainForScrapRefusal(), so they can never disagree. */
		if (v->type == VehicleType::Train) {
			this->SetWidgetDisabledState(WID_VV_SELL, !is_localcompany || SellTrainForScrapRefusal(Train::From(v)) != STR_NULL);
			this->GetWidget<NWidgetCore>(WID_VV_SELL)->SetToolTip(STR_VEHICLE_VIEW_TRAIN_SELL_TOOLTIP);
		}
		this->SetWidgetDisabledState(WID_VV_CLONE, !is_localcompany);

		/* Lower the Send To Depot button when clicking it would cause the
		 * vehicle to NOT go to the depot. */
		this->SetWidgetLoweredState(WID_VV_GOTO_DEPOT, v->current_order.IsType(OT_GOTO_DEPOT) && v->current_order.GetDepotActionType().Test(OrderDepotActionFlag::Halt));

		if (v->type == VehicleType::Train) {
			this->SetWidgetLoweredState(WID_VV_FORCE_PROCEED, Train::From(v)->force_proceed == TFP_SIGNAL);
			this->SetWidgetDisabledState(WID_VV_FORCE_PROCEED, !is_localcompany);
			/* Whether a train can be put on call at all decides whether this
			 * button is in the window (see ShowsRescueEngineButton), so where
			 * it is shown it is usable, and all that is left to check is who
			 * owns the train. */
			/* One that is already towing a casualty has to bring it in before it
			 * can be stood down, so the button is there but dead until it has. */
			const Train *in_tow = Train::GetIfValid(Train::From(v)->rescue_target);
			bool towing = in_tow != nullptr && in_tow != v && in_tow->First() == v;
			this->SetWidgetDisabledState(WID_VV_RESCUE_ENGINE, !is_localcompany || towing);
			this->SetWidgetLoweredState(WID_VV_RESCUE_ENGINE, v->vehicle_flags.Test(VehicleFlag::RescueEngine));
		}

		if (v->type == VehicleType::Train || v->type == VehicleType::Road) {
			this->SetWidgetDisabledState(WID_VV_TURN_AROUND, !is_localcompany);
		}

		this->SetWidgetDisabledState(WID_VV_ORDER_LOCATION, v->current_order.GetLocation(v) == INVALID_TILE);
		this->UpdateForeignTowButton(v);
	}

	/** The tow button over another company's train standing on the local one's tracks (ForeignTowButton()). */
	void UpdateForeignTowButton(const Vehicle *v)
	{
		this->foreign_tow = ForeignTowButton(v);
		if (this->foreign_tow == 0) return;
		this->SetWidgetDisabledState(WID_VV_RESCUE_ENGINE, false);
		this->SetWidgetLoweredState(WID_VV_RESCUE_ENGINE, this->foreign_tow == 2);
		this->GetWidget<NWidgetCore>(WID_VV_RESCUE_ENGINE)->SetToolTip(STR_VEHICLE_VIEW_FOREIGN_TOW_TOOLTIP);
	}

	/** What ForeignTowButton() said when the buttons were last set. */
	int foreign_tow = 0;

	void OnPaint() override
	{
		const Vehicle *v = Vehicle::Get(this->window_number);

		const Window *mainwindow = GetMainWindow();
		if (mainwindow->viewport->follow_vehicle == v->index) {
			this->LowerWidget(WID_VV_LOCATION);
		}

		/* The crosshair is red on a ship or an aircraft with a car of
		 * explosives aboard: its raid drops a bomb, not smoke -- the player's
		 * sign that it is loaded. Asked at every painting, since cars get in
		 * and out without telling the window of the vessel they ride in. */
		if (v->type == VehicleType::Aircraft || v->type == VehicleType::Ship) {
			this->GetWidget<NWidgetCore>(WID_VV_RAID)->SetSprite(CarriesExplosiveCar(v) ? SPR_IMG_CROSSHAIR_ARMED : SPR_IMG_CROSSHAIR);
		}

		this->DrawWidgets();
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget != WID_VV_CAPTION) return this->Window::GetWidgetString(widget, stringid);

		const Vehicle *v = Vehicle::Get(this->window_number);
		/* A rake of wagons has no unit number to be called by -- that belongs
		 * to the engine that left it here and went on without it. */
		if (IsWaitingWagonChain(v)) return GetString(STR_VEHICLE_VIEW_WAGONS_CAPTION);
		/* The driver's name after the train's, when the player gave him one
		 * (the driver window, TrainDriverWindow). */
		if (v->type == VehicleType::Train && Train::From(v)->IsFrontEngine() && !Train::From(v)->driver_name.empty()) {
			return GetString(STR_VEHICLE_VIEW_CAPTION_DRIVER, v->index, Train::From(v)->driver_name);
		}
		return GetString(STR_VEHICLE_VIEW_CAPTION, v->index);
	}

	/**
	 * Get the status of the vehicle.
	 * @param v The vehicle to check.
	 * @param[out] text_colour The text colour.
	 * @return The status as string.
	 */
	std::string GetVehicleStatusString(const Vehicle *v, ExtendedTextColour &text_colour) const
	{
		text_colour = TextColour::Black;

		if (v->vehstatus.Test(VehState::Crashed) || v->IsWrecked()) return GetString(STR_VEHICLE_STATUS_CRASHED);

		/* Sold to the scrapyard, waiting for the engine that will take it to a
		 * depot to be broken up. Ahead of the orders, the same as a breakdown
		 * and a crash are: what the train is waiting for is written on its
		 * running order, but what the player needs to read is why it is standing
		 * there. And if nobody can come, the line says so -- a sold train waits
		 * for ever, so "nobody is coming" is something he has to be told rather
		 * than left to work out. See CmdSellTrainForScrap(). */
		if (v->IsSoldForScrap()) {
			text_colour = TextColour::Orange;
			if (v->type == VehicleType::Train && !IsAnyRescueEngineAvailable(Train::From(v))) return GetString(STR_VEHICLE_STATUS_SOLD_NO_TOW);
			return GetString(STR_VEHICLE_STATUS_SOLD);
		}

		if (v->type != VehicleType::Aircraft && v->breakdown_ctr == 1) return GetString(STR_VEHICLE_STATUS_BROKEN_DOWN);

		/* A road vehicle on a train, or standing at its stop waiting for one:
		 * neither is anything the order line could say. See road_on_rail.h. */
		if (v->type == VehicleType::Road) {
			const RoadVehicle *rv = RoadVehicle::From(v);
			if (rv->IsCarried()) {
				const Vehicle *carrier = Vehicle::GetIfValid(rv->First()->carried_by);
				text_colour = TextColour::Orange;
				if (carrier == nullptr) return GetString(STR_VEHICLE_STATUS_ON_TRAIN, 0);
				switch (carrier->type) {
					case VehicleType::Ship: return GetString(STR_VEHICLE_STATUS_ON_SHIP, carrier->unitnumber);
					case VehicleType::Aircraft: return GetString(STR_VEHICLE_STATUS_ON_PLANE, carrier->unitnumber);
					default: return GetString(STR_VEHICLE_STATUS_ON_TRAIN, carrier->First()->unitnumber);
				}
			}
			/* A train, a ship or an aircraft: the same wait, in words that fit
			 * all three. It said "a train" while the car stood waiting for a
			 * ship. */
			if (IsWaitingToBoardTrain(rv)) {
				text_colour = TextColour::Orange;
				return GetString(STR_VEHICLE_STATUS_WAITING_FOR_RIDE);
			}
		}

		/* A rescue engine waiting in its depot is not idle, it is on call, and
		 * saying so is the only way to tell one apart from a train that has
		 * simply been parked and forgotten. It says it only once the player
		 * has released the brake, though: a train that is stopped says it is
		 * stopped, because that is the plain truth and the flag is still on
		 * in the background. Releasing the brake is what puts it on call, and
		 * it is the player who does that. See FEATURE_DESIGN_COUPLING_TOW.md. */
		if (v->type == VehicleType::Train && v->vehicle_flags.Test(VehicleFlag::RescueEngine)) {
			/* One that has been called out says so, whether it is on its way to
			 * the casualty or bringing it in. Neither is anything the ordinary
			 * order line could describe, since a rescue engine has no orders. */
			if (IsOnRescueRun(Train::From(v))) {
				const Train *casualty = Train::GetIfValid(Train::From(v)->rescue_target);
				bool in_tow = casualty != nullptr && casualty->First() == v;
				if (in_tow) {
					/* Towing and standing still with nowhere to take it are not
					 * the same thing, and the difference is the whole of what
					 * the player can see: an engine that has coupled up and then
					 * cannot find a depot to reach looks exactly like one that is
					 * about to set off. Read back from the code that asks, so the
					 * window cannot say one thing while the game does another. */
					if (Train::From(v)->rescue_hold == RescueHold::NoDepot) return GetString(STR_VEHICLE_STATUS_RESCUE_NO_DEPOT);
					return GetString(STR_VEHICLE_STATUS_RESCUE_TOWING);
				}

				/* On its way is not the same as still standing in the shed with
				 * the job in its hand. Saying "on the way" for both leaves the
				 * player watching an engine that says it is going somewhere and
				 * plainly is not, with nothing to report but that. Being given
				 * the job and getting out of the door are two different things
				 * and they fail for different reasons -- and which reason it is
				 * is read back from the gate that held it (CheckTrainStayInDepot),
				 * not worked out a second time here. */
				if (v->IsInDepot()) {
					switch (Train::From(v)->rescue_hold) {
						case RescueHold::CannotCouple: return GetString(STR_VEHICLE_STATUS_RESCUE_CANNOT_COUPLE);
						case RescueHold::ExitBlocked: return GetString(STR_VEHICLE_STATUS_RESCUE_EXIT_BLOCKED);
						case RescueHold::NoPath: return GetString(STR_VEHICLE_STATUS_RESCUE_NO_PATH);
						default: return GetString(STR_VEHICLE_STATUS_RESCUE_CANNOT_LEAVE);
					}
				}
				return GetString(STR_VEHICLE_STATUS_RESCUE_ON_THE_WAY);
			}
			if (v->IsInDepot() && !v->vehstatus.Test(VehState::Stopped)) {
				/* And why it is still standing here, if something is keeping it.
				 * Read back from the code that decides rather than worked out a
				 * second time, so the window cannot say one thing while the game
				 * does another. */
				switch (Train::From(v)->rescue_hold) {
					case RescueHold::CannotCouple: return GetString(STR_VEHICLE_STATUS_RESCUE_CANNOT_COUPLE);
					case RescueHold::HasOrders: return GetString(STR_VEHICLE_STATUS_RESCUE_HOLD_ORDERS);
					case RescueHold::AllTaken: return GetString(STR_VEHICLE_STATUS_RESCUE_HOLD_TAKEN);
						case RescueHold::CloserOne: return GetString(STR_VEHICLE_STATUS_RESCUE_HOLD_CLOSER);
					case RescueHold::NotEligible: return GetString(STR_VEHICLE_STATUS_RESCUE_HOLD_NOT_ELIGIBLE);
					case RescueHold::NobodyWaiting: return GetString(STR_VEHICLE_STATUS_RESCUE_ON_CALL);
					default: return GetString(STR_VEHICLE_STATUS_RESCUE_ON_CALL);
				}
			}
		}

		/* An aircraft on its errand says so, whatever else it is doing: the
		 * player let it go and wants to see that it went. */
		if (v->type == VehicleType::Aircraft && Aircraft::From(v)->raid_target != INVALID_TILE) {
			const Aircraft *a = Aircraft::From(v);
			return GetString(a->state == FLYING ? STR_VEHICLE_STATUS_RAID_FLYING : STR_VEHICLE_STATUS_RAID_TAKEOFF);
		}
		if (v->type == VehicleType::Ship && Ship::From(v)->raid_target != INVALID_TILE) {
			return GetString(STR_VEHICLE_STATUS_RAID_SAILING);
		}

		if (v->vehstatus.Test(VehState::Stopped) && (!mouse_over_start_stop || v->IsStoppedInDepot())) {
			if (v->type != VehicleType::Train) return GetString(STR_VEHICLE_STATUS_STOPPED);
			if (v->cur_speed != 0) return GetString(STR_VEHICLE_STATUS_TRAIN_STOPPING_VEL, PackVelocity(v->GetDisplaySpeed(), v->type));
			/* Wagons standing on their own have no engine and are not waiting
			 * for one to be added -- they are waiting for one to come and
			 * fetch them. Telling the player they have no power would be
			 * reporting the obvious as a fault. */
			if (Train::From(v)->gcache.cached_power == 0 && !IsWaitingWagonChain(v)) return GetString(STR_VEHICLE_STATUS_TRAIN_NO_POWER);
			return GetString(STR_VEHICLE_STATUS_STOPPED);
		}

		if (v->IsInDepot() && v->IsWaitingForUnbunching()) return GetString(STR_VEHICLE_STATUS_WAITING_UNBUNCHING);

		if (v->type == VehicleType::Train && Train::From(v)->flags.Test(VehicleRailFlag::Stuck) && !v->current_order.IsType(OT_LOADING)) return GetString(STR_VEHICLE_STATUS_TRAIN_STUCK);

		if (v->type == VehicleType::Aircraft && Aircraft::From(v)->flags.Test(VehicleAirFlag::DestinationTooFar) && !v->current_order.IsType(OT_LOADING)) return GetString(STR_VEHICLE_STATUS_AIRCRAFT_TOO_FAR);

		/* A rake waiting out the timetabled stay of the order that put it down
		 * stands idle on purpose; without a word it looks abandoned. The days
		 * are counted the way the player set them, so they can see the stay
		 * running out. */
		if (v->type == VehicleType::Train && Train::From(v)->IsFreeWagon() && Train::From(v)->wait_counter > 0) {
			return GetString(STR_VEHICLE_STATUS_RAKE_TIMETABLE_HOLD, (Train::From(v)->wait_counter + Ticks::DAY_TICKS - 1) / Ticks::DAY_TICKS);
		}

		/* Standing because a shed will not take what its order does there:
		 * read back from the code that refused (SetDepotHold()), so the window
		 * cannot say one thing while the game does another. */
		if (v->type == VehicleType::Train) {
			switch (Train::From(v)->depot_hold) {
				case DepotHold::BuyFull: return GetString(STR_VEHICLE_STATUS_DEPOT_FULL_NO_BUY);
				case DepotHold::DecoupleFull: return GetString(STR_VEHICLE_STATUS_DEPOT_FULL_NO_DECOUPLE);
				case DepotHold::BuyNeverFull: return GetString(STR_VEHICLE_STATUS_BUY_NEVER_FULL);
				default: break;
			}
		}

		/* Vehicle is in a "normal" state, show current order. */
		if (mouse_over_start_stop) {
			if (v->vehstatus.Test(VehState::Stopped)) {
				text_colour = ExtendedTextColour{TextColour::Red, ExtendedTextColourFlag::Forced};
			} else if (v->type == VehicleType::Train && Train::From(v)->flags.Test(VehicleRailFlag::Stuck) && !v->current_order.IsType(OT_LOADING)) {
				text_colour = ExtendedTextColour{TextColour::Orange, ExtendedTextColourFlag::Forced};
			}
		}

		switch (v->current_order.GetType()) {
			case OT_GOTO_STATION:
				/* The lost flag used to be asked about here as well, so that a
				 * train that could not find its way said so. A collector waiting
				 * for its wagons has no way to find -- that is what waiting is
				 * (see Vehicle::HandlePathfindingResult()) -- and the word for
				 * what it is doing is better than the word for what it cannot
				 * do, so the couple order answers for itself. */
				if (v->type == VehicleType::Train && v->current_order.ShouldGoToCouple()) {
					/* A train told to go and collect wagons does not set off
					 * until there are wagons for it to collect that nobody else
					 * is already on the way for. Standing still with no reason
					 * given looks like a fault, so give the reason. */
					if (!HasCoupleTarget(Train::From(v))) return GetString(STR_VEHICLE_STATUS_WAITING_FOR_WAGONS);
					/* A feeder that came to grow a rake but pulled up to it engine
					 * first stands there refused (see CmdCoupleTrains()); with no
					 * word it looks like a train that has simply stopped. */
					if (IsFoundingHeldEngineFirst(Train::From(v))) return GetString(STR_VEHICLE_STATUS_FOUNDING_ENGINE_FIRST);
					/* An engine with its tender that pulled up nose first: the
					 * two are one vehicle and wagons can only hang off the
					 * tender, so it is refused the same way (CmdCoupleTrains()). */
					if (IsCoupleHeldNoseFirst(Train::From(v))) return GetString(STR_VEHICLE_STATUS_COUPLE_NOSE_FIRST);
					return GetString(STR_VEHICLE_STATUS_HEADING_FOR_COUPLE_VEL, v->current_order.GetDestination(), PackVelocity(v->GetDisplaySpeed(), v->type));
				}
				return GetString(v->vehicle_flags.Test(VehicleFlag::PathfinderLost) ? STR_VEHICLE_STATUS_CANNOT_REACH_STATION_VEL : STR_VEHICLE_STATUS_HEADING_FOR_STATION_VEL,
					v->current_order.GetDestination(), PackVelocity(v->GetDisplaySpeed(), v->type));

			case OT_GOTO_DEPOT: {
				/* This case *only* happens when multiple nearest depot orders
				 * follow each other (including an order list only one order: a
				 * nearest depot order) and there are no reachable depots.
				 * It is primarily to guard for the case that there is no
				 * depot with index 0, which would be used as fallback for
				 * evaluating the string in the status bar. */
				if (v->current_order.GetDestination() == DepotID::Invalid()) return {};

				auto params = MakeParameters(v->type, v->current_order.GetDestination(), PackVelocity(v->GetDisplaySpeed(), v->type));
				if (v->current_order.GetDepotActionType().Test(OrderDepotActionFlag::Halt)) {
					return GetStringWithArgs(v->vehicle_flags.Test(VehicleFlag::PathfinderLost) ? STR_VEHICLE_STATUS_CANNOT_REACH_DEPOT_VEL : STR_VEHICLE_STATUS_HEADING_FOR_DEPOT_VEL, params);
				}

				if (v->current_order.GetDepotActionType().Test(OrderDepotActionFlag::Unbunch)) {
					return GetStringWithArgs(v->vehicle_flags.Test(VehicleFlag::PathfinderLost) ? STR_VEHICLE_STATUS_CANNOT_REACH_DEPOT_SERVICE_VEL : STR_VEHICLE_STATUS_HEADING_FOR_DEPOT_UNBUNCH_VEL, params);
				}

				return GetStringWithArgs(v->vehicle_flags.Test(VehicleFlag::PathfinderLost) ? STR_VEHICLE_STATUS_CANNOT_REACH_DEPOT_SERVICE_VEL : STR_VEHICLE_STATUS_HEADING_FOR_DEPOT_SERVICE_VEL, params);
			}

			case OT_LOADING:
				if (v->type == VehicleType::Train && (v->current_order.ShouldWaitForCouple() || v->current_order.ShouldGoToCouple())) {
					/* Wagons that have called for a tow say whether one is coming
					 * -- the one thing about the call that is otherwise invisible. */
					if (IsWaitingWagonChain(v) && IsWagonTowRequested(Train::From(v))) {
						const Train *tow = Train::GetIfValid(Train::From(v)->couple_claim);
						if (tow != nullptr && tow->First()->vehicle_flags.Test(VehicleFlag::RescueEngine)) {
							return GetString(STR_VEHICLE_STATUS_TOW_WAGONS_COMING, tow->First()->unitnumber);
						}
						return GetString(STR_VEHICLE_STATUS_TOW_WAGONS_NONE);
					}
					/* Wagons standing here on their own are working through the
					 * cargo handling the engine that left them here was working
					 * through, which is the one thing about them the player
					 * cannot read off anywhere else -- they have no order list
					 * to look in. */
					if (v->current_order.IsFullLoadOrder()) return GetString(STR_VEHICLE_STATUS_WAITING_FOR_COUPLE_FULL_LOAD);
					if (v->current_order.GetLoadType() == OrderLoadType::NoLoad) return GetString(STR_VEHICLE_STATUS_WAITING_FOR_COUPLE_NO_LOAD);
					return GetString(STR_VEHICLE_STATUS_WAITING_FOR_COUPLE);
				}
				return GetString(STR_VEHICLE_STATUS_LOADING_UNLOADING);

			case OT_GOTO_WAYPOINT:
				assert(v->type == VehicleType::Train || v->type == VehicleType::Road || v->type == VehicleType::Ship);
				/* Standing short of a station waypoint for wagons to collect
				 * behind it; "heading for" would say the opposite of what it
				 * does. */
				if (v->type == VehicleType::Train && IsHoldingShortOfStationWaypoint(Train::From(v))) return GetString(STR_VEHICLE_STATUS_WAITING_FOR_WAGONS);
				return GetString(v->vehicle_flags.Test(VehicleFlag::PathfinderLost) ? STR_VEHICLE_STATUS_CANNOT_REACH_WAYPOINT_VEL : STR_VEHICLE_STATUS_HEADING_FOR_WAYPOINT_VEL,
					v->current_order.GetDestination(),PackVelocity(v->GetDisplaySpeed(), v->type));

			case OT_LEAVESTATION:
				if (v->type != VehicleType::Aircraft) {
					return GetString(STR_VEHICLE_STATUS_LEAVING);
				}
				[[fallthrough]];

			default:
				if (v->GetNumManualOrders() == 0) {
					return GetString(STR_VEHICLE_STATUS_NO_ORDERS_VEL, PackVelocity(v->GetDisplaySpeed(), v->type));
				}

				return {};
		}
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_VV_START_STOP) return;

		/* Draw the flag plus orders. */
		bool rtl = (_current_text_dir == TD_RTL);
		uint icon_width = std::max({GetScaledSpriteSize(SPR_WARNING_SIGN).width, GetScaledSpriteSize(SPR_FLAG_VEH_STOPPED).width, GetScaledSpriteSize(SPR_FLAG_VEH_RUNNING).width});
		Rect tr = r.Shrink(WidgetDimensions::scaled.framerect);

		const Vehicle *v = Vehicle::Get(this->window_number);
		SpriteID image = v->vehstatus.Test(VehState::Stopped) ? SPR_FLAG_VEH_STOPPED : (v->vehicle_flags.Test(VehicleFlag::PathfinderLost)) ? SPR_WARNING_SIGN : SPR_FLAG_VEH_RUNNING;
		DrawSpriteIgnorePadding(image, PAL_NONE, tr.WithWidth(icon_width, rtl), {AlignmentH::Centre, AlignmentV::Middle});

		tr = tr.Indent(icon_width + WidgetDimensions::scaled.imgbtn.Horizontal(), rtl);

		ExtendedTextColour text_colour{TextColour::FromString};
		std::string str = GetVehicleStatusString(v, text_colour);

		/* Which way round the train is running, spelled out for testing. Appended
		 * here rather than written into each of the two dozen status strings,
		 * because it belongs to every one of them equally.
		 *
		 * Two letters for the two things a train is described by, which are
		 * independent of each other and which no part of the screen shows:
		 * whether the head or the tail of the list goes first, and whether the
		 * head vehicle's nose points away from the train or into it. Nearly every
		 * fault in coupling has been those two disagreeing, and until now the only
		 * way to see it was to watch the train move. See train.h. */
		if (_show_train_orientation && v->type == VehicleType::Train) {
			const Train *t = Train::From(v);

			std::string mark = t->vehicle_flags.Test(VehicleFlag::DrivingBackwards) ? " Z" : " H";

			const Train *next = t->GetNextVehicle();
			if (next != nullptr) {
				TileIndexDiffC nose = TileIndexDiffCByDir(t->direction);
				int away_x = t->x_pos - next->x_pos;
				int away_y = t->y_pos - next->y_pos;
				mark += (nose.x * away_x + nose.y * away_y >= 0) ? " DP" : " DZ";
			}

			/* And who has spoken for it, for a rake that is standing waiting to be
			 * collected: a claim is the one thing about it that decides whether
			 * anybody is coming, and it is invisible everywhere else. */
			const Train *claimer = Train::GetIfValid(t->couple_claim);
			if (claimer != nullptr) mark += fmt::format(" R{}", claimer->First()->unitnumber);

			str += mark;
		}

		DrawString(tr.left, tr.right, CentreBounds(tr.top, tr.bottom, GetCharacterHeight(FontSize::Normal)), str, text_colour, AlignmentH::Centre);
	}

	/**
	 * The player clicked the train's name: its driver's settings open --
	 * "brake, fail to brake and crash" and the braking table, for this one
	 * engine. The player's place for it: the name is the one thing in the
	 * window that did nothing when clicked, and dragging it still moves the
	 * window. Trains of the player's own only; a rake of wagons has no driver.
	 */
	void OnCaptionClick() override
	{
		const Vehicle *v = Vehicle::Get(this->window_number);
		if (v->type != VehicleType::Train || v->owner != _local_company || !Train::From(v)->IsFrontEngine()) return;
		ShowTrainDriverWindow(v);
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		const Vehicle *v = Vehicle::Get(this->window_number);

		switch (widget) {
			case WID_VV_RENAME: { // rename
				ShowQueryString(GetString(STR_VEHICLE_NAME, v->index), STR_QUERY_RENAME_TRAIN_CAPTION + to_underlying(v->type),
						MAX_LENGTH_VEHICLE_NAME_CHARS, this, CS_ALPHANUMERAL, {QueryStringFlag::EnableDefault, QueryStringFlag::LengthIsInChars});
				break;
			}

			case WID_VV_START_STOP: // start stop
				StartStopVehicle(v, false);
				break;

			case WID_VV_ORDER_LOCATION: {
				/* Scroll to current order destination */
				TileIndex tile = v->current_order.GetLocation(v);
				if (tile == INVALID_TILE) break;

				if (_ctrl_pressed) {
					ShowExtraViewportWindow(tile);
				} else {
					ScrollMainWindowToTile(tile);
				}
				break;
			}

			case WID_VV_LOCATION: // center main view
				if (_ctrl_pressed) {
					ShowExtraViewportWindow(TileVirtXY(v->x_pos, v->y_pos));
				} else {
					const Window *mainwindow = GetMainWindow();
					if (click_count > 1) {
						/* main window 'follows' vehicle */
						mainwindow->viewport->follow_vehicle = v->index;
					} else {
						if (mainwindow->viewport->follow_vehicle == v->index) mainwindow->viewport->follow_vehicle = VehicleID::Invalid();
						const Vehicle *moving_front = v->GetMovingFront();
						ScrollMainWindowTo(moving_front->x_pos, moving_front->y_pos, moving_front->z_pos);
					}
				}
				break;

			case WID_VV_GOTO_DEPOT: // goto hangar
				/* Sending it to the shed calls the errand off, whichever kind
				 * of errand it is; the player has to ask for the crosshair
				 * again. */
				if (v->type == VehicleType::Aircraft && Aircraft::From(v)->raid_target != INVALID_TILE) {
					Aircraft::From(const_cast<Vehicle *>(v))->raid_target = INVALID_TILE;
					_show_industry_health = false;
					SetWindowClassesDirty(WindowClass::VehicleView);
					InvalidateWindowClassesData(WindowClass::VehicleView);
				}
				if (v->type == VehicleType::Ship && Ship::From(v)->raid_target != INVALID_TILE) {
					Ship *s = Ship::From(const_cast<Vehicle *>(v));
					s->raid_target = INVALID_TILE;
					s->raid_sail_to = INVALID_TILE;
					s->raid_return_to = INVALID_TILE;
					_show_industry_health = false;
					SetWindowClassesDirty(WindowClass::VehicleView);
					InvalidateWindowClassesData(WindowClass::VehicleView);
				}
				Command<Commands::SendVehicleToDepot>::Post(GetCmdSendToDepotMsg(v), v->index, _ctrl_pressed ? DepotCommandFlag::Service : DepotCommandFlags{}, {});
				break;
			case WID_VV_REFIT: // refit
				ShowVehicleRefitWindow(v, INVALID_VEH_ORDER_ID, this);
				break;
			case WID_VV_SHOW_ORDERS: // show orders
				if (_ctrl_pressed) {
					ShowTimetableWindow(v);
				} else {
					ShowOrdersWindow(v);
				}
				break;
			case WID_VV_SHOW_DETAILS: // show details
				if (_ctrl_pressed) {
					ShowCompanyGroupForVehicle(v);
				} else {
					ShowVehicleDetailsWindow(v);
				}
				break;
			case WID_VV_CAPTION: // a click on the train's name (see OnCaptionClick())
				break;
			case WID_VV_CLONE: // clone vehicle
				/* Suppress the vehicle GUI when share-cloning.
				 * There is no point to it except for starting the vehicle.
				 * For starting the vehicle the player has to open the depot GUI, which is
				 * most likely already open, but is also visible in the vehicle viewport. */
				Command<Commands::CloneVehicle>::Post(_vehicle_msg_translation_table[VCT_CMD_CLONE_VEH][v->type],
										_ctrl_pressed ? nullptr : CcCloneVehicle,
										v->tile, v->index, _ctrl_pressed);
				break;
			case WID_VV_TURN_AROUND: // turn around
				assert(v->IsGroundVehicle());
				if (v->type == VehicleType::Road) {
					Command<Commands::TurnRoadVehicle>::Post(_vehicle_msg_translation_table[VCT_CMD_TURN_AROUND][v->type], v->tile, v->index);
				} else {
					Command<Commands::ReverseTrainDirection>::Post(_vehicle_msg_translation_table[VCT_CMD_TURN_AROUND][v->type], v->tile, v->index, false);
				}
				break;
				assert(v->type == VehicleType::Train);
				Command<Commands::ReverseTrainDirection>::Post(_vehicle_msg_translation_table[VCT_CMD_TURN_AROUND][v->type], v->tile, v->index, false);
				break;
			case WID_VV_FORCE_PROCEED: // force proceed
				assert(v->type == VehicleType::Train);
				Command<Commands::ForceTrainProceed>::Post(STR_ERROR_CAN_T_MAKE_TRAIN_PASS_SIGNAL, v->tile, v->index);
				break;
			case WID_VV_RAID: // point the crosshair at a spot on the map
				/* Pressed again, or with the crosshair already out, puts it
				 * away. One press, one raid: the mode ends itself when the
				 * spot is picked (see OnPlaceObject), so nothing is left
				 * armed behind the player's back. */
				if (this->IsWidgetLowered(WID_VV_RAID)) {
					ResetObjectToPlace();
				} else {
					SetObjectToPlaceWnd(SPR_CURSOR_CROSSHAIR, PAL_NONE, HT_POINT, this);
					this->SetWidgetLoweredState(WID_VV_RAID, true);
					this->SetWidgetDirty(WID_VV_RAID);
				}
				break;

			case WID_VV_SELL: { // sell this train, or these wagons, and let a tow come for them
				assert(v->type == VehicleType::Train);
				/* Asked about first, either way. Selling wagons the player
				 * left standing is as final as selling a whole train -- his
				 * own reading, and he is right: from the yes onwards they are
				 * not his. The icon above this one, which only calls a tow to
				 * take them to a shed, asks nothing, because nothing is lost
				 * by it. The game's own yes/no window, which is red with
				 * yellow buttons -- the colours an important question is asked
				 * in here. */
				bool wagons = IsWaitingWagonChain(v);
				ShowQuery(GetEncodedString(wagons ? STR_ORDER_SELL_WAGONS_CAPTION : STR_ORDER_SELL_TRAIN_CAPTION),
						GetEncodedString(wagons ? STR_ORDER_SELL_WAGONS_QUERY : STR_ORDER_SELL_TRAIN_QUERY),
						this, VehicleViewWindow::SellTrainCallback);
				break;
			}

			case WID_VV_RESCUE_ENGINE: // station here as a rescue engine, or stand down; on wagons: call a tow for them
				assert(v->type == VehicleType::Train);
				if (v->owner != _local_company) {
					/* Another company's on the local one's tracks: its tow called for it, or called off (rail_sharing.h). */
					Command<Commands::SetForeignTow>::Post(STR_ERROR_CAN_T_REQUEST_TOW, v->tile, v->index, ForeignTowButton(v) != 2);
					break;
				}
				if (IsWaitingWagonChain(v)) {
					Command<Commands::RequestWagonTow>::Post(STR_ERROR_CAN_T_REQUEST_TOW, v->tile, v->index, !IsWagonTowRequested(Train::From(v)), false);
					break;
				}
				Command<Commands::SetRescueEngine>::Post(STR_ERROR_CAN_T_MAKE_RESCUE_ENGINE, v->tile, v->index,
						!v->vehicle_flags.Test(VehicleFlag::RescueEngine));
				break;
		}
	}

	/**
	 * The answer to "sell the train?". Nothing happens on a no, and on a yes
	 * the sale goes through the ordinary command, which asks all the questions
	 * again for itself -- the train may have broken down or crashed in the
	 * seconds the window stood open.
	 */
	static void SellTrainCallback(Window *w, bool confirmed)
	{
		if (!confirmed) return;
		const Vehicle *v = Vehicle::GetIfValid(static_cast<VehicleViewWindow *>(w)->window_number);
		if (v == nullptr) return;
		/* A rake of wagons is sold by calling the tow with the sale on the end
		 * of it: there is no engine in it to sell a train with. */
		if (IsWaitingWagonChain(v)) {
			Command<Commands::RequestWagonTow>::Post(STR_ERROR_CAN_T_REQUEST_TOW, v->tile, v->index, true, true);
			return;
		}
		Command<Commands::SellTrainForScrap>::Post(STR_ERROR_CAN_T_SELL_TRAIN, v->tile, v->index);
	}

	EventState OnHotkey(int hotkey) override
	{
		/* If the hotkey is not for any widget in the UI (i.e. for honking) */
		if (hotkey == WID_VV_HONK_HORN) {
			const Window *mainwindow = GetMainWindow();
			const Vehicle *v = Vehicle::Get(window_number);
			/* Only play the sound if we're following this vehicle */
			if (mainwindow->viewport->follow_vehicle == v->index) {
				v->PlayLeaveStationSound(true);
			}
		}
		return Window::OnHotkey(hotkey);
	}

	void OnQueryTextFinished(std::optional<std::string> str) override
	{
		if (!str.has_value()) return;

		Command<Commands::RenameVehicle>::Post(STR_ERROR_CAN_T_RENAME_TRAIN + to_underlying(Vehicle::Get(this->window_number)->type), static_cast<VehicleID>(this->window_number), *str);
	}

	/** The crosshair has been put down somewhere: that is the raid. */
	void OnPlaceObject([[maybe_unused]] Point pt, TileIndex tile) override
	{
		Command<Commands::Raid>::Post(STR_ERROR_CAN_T_RAID_HERE, tile, static_cast<VehicleID>(this->window_number));
		/* One press, one raid. The player asked that nothing stay armed: the
		 * mode ends here whether the raid came off or not, and the button
		 * comes back up with it (see OnPlaceObjectAbort). */
		ResetObjectToPlace();
	}

	/** The crosshair has been put away, however that happened. */
	void OnPlaceObjectAbort() override
	{
		this->SetWidgetLoweredState(WID_VV_RAID, false);
		this->SetWidgetDirty(WID_VV_RAID);
	}

	void OnMouseOver([[maybe_unused]] Point pt, WidgetID widget) override
	{
		bool start_stop = widget == WID_VV_START_STOP;
		if (start_stop != mouse_over_start_stop) {
			mouse_over_start_stop = start_stop;
			this->SetWidgetDirty(WID_VV_START_STOP);
		}
	}

	void OnMouseWheel(int wheel, WidgetID widget) override
	{
		if (widget != WID_VV_VIEWPORT) return;
		if (_settings_client.gui.scrollwheel_scrolling != ScrollWheelScrolling::Off) {
			DoZoomInOutWindow(wheel < 0 ? ZOOM_IN : ZOOM_OUT, this);
		}
	}

	void OnResize() override
	{
		if (this->viewport != nullptr) {
			NWidgetViewport *nvp = this->GetWidget<NWidgetViewport>(WID_VV_VIEWPORT);
			nvp->UpdateViewportCoordinates(this);
		}
	}

	/**
	 * Decide which rows the button column has, and what is in each.
	 *
	 * The column reads, top to bottom: send-to-depot (or clone, or the rescue
	 * button in clone's place), ignore-signal, refit, turn around, orders,
	 * details. Refit and turning have a row each instead of taking turns in
	 * one, so both stay reachable whatever the vehicle is doing -- turning a
	 * train by hand has to work in a depot, since a depot never turns one by
	 * itself -- and the column does not rearrange itself under the player's
	 * finger as the vehicle drives in and out.
	 *
	 * The rescue button and the clone button are the two states of the top
	 * row, and never both: a train that can be put on call shows the rescue
	 * button, and anything else shows exactly what vanilla shows. A dead
	 * button that is only ever grey for most trains tells the player nothing
	 * and takes the clone button's place for nothing.
	 *
	 * Wagons waiting to be collected keep none of it. They have no orders, no
	 * engine and nowhere of their own to go; what is left is the viewport, the
	 * status line and the start/stop bar. See FEATURE_DESIGN_COUPLING_TOW.md.
	 *
	 * @param v The vehicle the window is showing.
	 * @return Whether any row appeared or disappeared, so the window has to be
	 *         laid out again.
	 */
	bool UpdateRowPlanes(const Vehicle *v)
	{
		bool wagons = IsWaitingWagonChain(v);

		int depot_clone = SZSP_NONE;
		if (ForeignTowButton(v) != 0) {
			depot_clone = SEL_DC_RESCUE - SEL_DC_BASEPLANE;
		} else if (wagons) {
			/* The tow button: these wagons can ask to be taken away. */
			depot_clone = SEL_DC_RESCUE - SEL_DC_BASEPLANE;
		} else {
			if (ShowsRescueEngineButton(v)) {
				depot_clone = SEL_DC_RESCUE - SEL_DC_BASEPLANE;
			} else if (v->IsStoppedInDepot()) {
				depot_clone = SEL_DC_CLONE - SEL_DC_BASEPLANE;
			} else {
				depot_clone = SEL_DC_GOTO_DEPOT - SEL_DC_BASEPLANE;
			}
		}

		/* While the crosshair is out, or while the aircraft is away on the
		 * errand, the orders button is dark: the errand is not an order and
		 * the two must not be mixed up half way through. */
		bool on_errand = (v->type == VehicleType::Aircraft && Aircraft::From(v)->raid_target != INVALID_TILE) ||
				(v->type == VehicleType::Ship && Ship::From(v)->raid_target != INVALID_TILE);
		bool aiming = on_errand || ((v->type == VehicleType::Aircraft || v->type == VehicleType::Ship) &&
				this->IsWidgetLowered(WID_VV_RAID));
		this->SetWidgetDisabledState(WID_VV_SHOW_ORDERS, aiming);

		bool changed = this->GetWidget<NWidgetStacked>(WID_VV_SELECT_DEPOT_CLONE)->SetDisplayedPlane(depot_clone);
		changed |= this->GetWidget<NWidgetStacked>(WID_VV_FORCE_PROCEED_SEL)->SetDisplayedPlane(!wagons && v->type == VehicleType::Train ? 0 : SZSP_NONE);
		/* Refit or sell, in the one row. A train standing in a shed can be
		 * refitted and is not what anybody sells from here -- it is already
		 * where selling is an ordinary thing to do. Anywhere else refitting is
		 * refused, so the row would be a dark button; selling takes it over.
		 * Wagons had no row at all and now have this one, with selling in it.
		 * Only trains: the tow that comes for what is sold is a train's. */
		int refit_sell = SZSP_NONE;
		if (v->type == VehicleType::Train) {
			refit_sell = (!wagons && IsVehicleRefittable(v)) ? SEL_RS_REFIT : SEL_RS_SELL;
		} else if (!wagons) {
			refit_sell = SEL_RS_REFIT;
		}
		changed |= this->GetWidget<NWidgetStacked>(WID_VV_SELECT_REFIT_TURN)->SetDisplayedPlane(refit_sell);
		changed |= this->GetWidget<NWidgetStacked>(WID_VV_SELECT_TURN)->SetDisplayedPlane(!wagons && v->IsGroundVehicle() ? 0 : SZSP_NONE);
		changed |= this->GetWidget<NWidgetStacked>(WID_VV_SELECT_RAID)->SetDisplayedPlane(ShowsRaidButton(v) ? 0 : SZSP_NONE);
		return changed;
	}

	/** Set when a row has come or gone and the window has yet to be rebuilt. */
	bool rows_changed = false;

	/** Selects appropriate plane for current state of the shown vehicle. */
	void UpdatePlanes()
	{
		/* A row appearing or disappearing changes the window's size, which only
		 * a re-layout works out; selecting a plane on its own would leave the
		 * old size behind.
		 *
		 * But not here. This runs from inside a click being handed to this
		 * very window, and a re-layout throws away every widget in it -- the
		 * one the click is still being delivered to included, which the code
		 * that delivered it goes on to use. That is a read of freed memory
		 * and it is what took the game down twice on the player's machine:
		 * once on a click meant for the crosshair that landed on the button
		 * beside it, once on the orders button after the errand was over and
		 * the crosshair row was on its way out. Same shape as the couple
		 * filter row in the orders window (see OrdersWindow::OnMouseLoop):
		 * note it here and rebuild between frames. */
		if (this->UpdateRowPlanes(Vehicle::Get(this->window_number))) this->rows_changed = true;
	}

	void OnMouseLoop() override
	{
		/* Between frames, with no click on its way in and nothing being drawn:
		 * the one safe moment to move every widget in the window. */
		/* Another company's train stopping or leaving tells this window nothing; asked here. */
		if (ForeignTowButton(Vehicle::Get(this->window_number)) != this->foreign_tow) {
			this->UpdatePlanes();
			this->UpdateButtons();
			this->SetDirty();
		}
		if (this->rows_changed) {
			this->rows_changed = false;
			this->ReInit();
		}
	}

	/**
	 * Some data on this window has become invalid.
	 * @param data Information about the changed data.
	 * @param gui_scope Whether the call is done from GUI scope. You may not do everything when not in GUI scope. See #InvalidateWindowData() for details.
	 */
	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (data == VIWD_AUTOREPLACE) {
			/* Autoreplace replaced the vehicle.
			 * Nothing to do for this window. */
			return;
		}

		this->UpdatePlanes();
		this->UpdateButtons();
		this->SetDirty();
	}

	bool IsNewGRFInspectable() const override
	{
		return ::IsNewGRFInspectable(GetGrfSpecFeature(Vehicle::Get(this->window_number)->type), this->window_number);
	}

	void ShowNewGRFInspectWindow() const override
	{
		::ShowNewGRFInspectWindow(GetGrfSpecFeature(Vehicle::Get(this->window_number)->type), this->window_number);
	}

	static inline HotkeyList hotkeys{"vehicleview", {
		Hotkey('H', "honk", WID_VV_HONK_HORN),
	}};
};

/** Vehicle view window descriptor for all vehicles but trains. */
static WindowDesc _vehicle_view_desc(
	WindowPosition::Automatic, "view_vehicle", 250, 116,
	WindowClass::VehicleView, WindowClass::None,
	{},
	_nested_vehicle_view_widgets,
	&VehicleViewWindow::hotkeys
);

/**
 * Vehicle view window descriptor for trains. Only minimum_height and
 *  default_height are different for train view.
 */
static WindowDesc _train_view_desc(
	WindowPosition::Automatic, "view_vehicle_train", 250, 134,
	WindowClass::VehicleView, WindowClass::None,
	{},
	_nested_vehicle_view_widgets,
	&VehicleViewWindow::hotkeys
);

/**
 * Shows the vehicle view window of the given vehicle.
 * @param v The vehicle to show the view for.
 */
void ShowVehicleViewWindow(const Vehicle *v)
{
	/* This window is built for something that can be given orders and sent
	 * places, which a headless rake of wagons cannot. But wagons left standing
	 * on a platform waiting to be collected do load cargo, and the player has
	 * to be able to see that and put a stop to it, so they get the window too
	 * -- with everything that does not apply to them left out of it, see
	 * VehicleViewWindow::UpdatePlanes. Anything else without an engine at the
	 * front has no window at all; vanilla never had to say so, because free
	 * wagons only ever existed inside a depot, where they cannot be clicked on
	 * to open one in the first place. */
	if (!v->IsPrimaryVehicle() && !IsWaitingWagonChain(v)) return;

	AllocateWindowDescFront<VehicleViewWindow>((v->type == VehicleType::Train) ? _train_view_desc : _vehicle_view_desc, v->index);
}

/**
 * Dispatch a "vehicle selected" event if any window waits for it.
 * @param v selected vehicle;
 * @return did any window accept vehicle selection?
 */
bool VehicleClicked(const Vehicle *v)
{
	assert(v != nullptr);
	if (!(_thd.place_mode & HT_VEHICLE)) return false;

	v = v->First();
	if (!v->IsPrimaryVehicle()) return false;

	return _thd.GetCallbackWnd()->OnVehicleSelect(v);
}

/**
 * Dispatch a "vehicle group selected" event if any window waits for it.
 * @param begin iterator to the start of the range of vehicles
 * @param end iterator to the end of the range of vehicles
 * @return did any window accept vehicle group selection?
 */
bool VehicleClicked(VehicleList::const_iterator begin, VehicleList::const_iterator end)
{
	assert(begin != end);
	if (!(_thd.place_mode & HT_VEHICLE)) return false;

	/* If there is only one vehicle in the group, act as if we clicked a single vehicle */
	if (begin + 1 == end) return _thd.GetCallbackWnd()->OnVehicleSelect(*begin);

	return _thd.GetCallbackWnd()->OnVehicleSelect(begin, end);
}

/**
 * Dispatch a "vehicle group selected" event if any window waits for it.
 * @param vehgroup the GUIVehicleGroup representing the vehicle group
 * @return did any window accept vehicle group selection?
 */
bool VehicleClicked(const GUIVehicleGroup &vehgroup)
{
	return VehicleClicked(vehgroup.vehicles_begin, vehgroup.vehicles_end);
}

void StopGlobalFollowVehicle(const Vehicle *v)
{
	Window *w = GetMainWindow();
	if (w->viewport->follow_vehicle == v->index) {
		const Vehicle *moving_front = v->GetMovingFront();
		ScrollMainWindowTo(moving_front->x_pos, moving_front->y_pos, moving_front->z_pos, true); // lock the main view on the vehicle's last position
		w->viewport->CancelFollow(*w);
	}
}


/**
 * This is the Callback method after the construction attempt of a primary vehicle
 * @param result indicates completion (or not) of the operation
 * @param new_veh_id ID of the new vehicle.
 */
void CcBuildPrimaryVehicle(Commands, const CommandCost &result, VehicleID new_veh_id, uint, uint16_t, CargoArray)
{
	if (result.Failed()) return;

	const Vehicle *v = Vehicle::Get(new_veh_id);
	ShowVehicleViewWindow(v);
	/* Its 3D object made ready for the map while it stands in the depot, at the zoom of its window too. */
	PrepareThreeDVehicleObjectOnMap(v);
}

/**
 * Get the width of a vehicle (part) in pixels.
 * @param v Vehicle to get the width for.
 * @param image_type Context where the image is being drawn.
 * @return Width of the vehicle.
 */
int GetSingleVehicleWidth(const Vehicle *v, EngineImageType image_type)
{
	switch (v->type) {
		case VehicleType::Train:
			return Train::From(v)->GetDisplayImageWidth();

		case VehicleType::Road:
			return RoadVehicle::From(v)->GetDisplayImageWidth();

		default:
			bool rtl = _current_text_dir == TD_RTL;
			VehicleSpriteSeq seq;
			v->GetImage(rtl ? Direction::E : Direction::W, image_type, &seq);
			Rect rec;
			seq.GetBounds(&rec);
			return UnScaleGUI(rec.Width());
	}
}

/**
 * Get the width of a vehicle (including all parts of the consist) in pixels.
 * @param v Vehicle to get the width for.
 * @param image_type Context where the image is being drawn.
 * @return Width of the vehicle.
 */
int GetVehicleWidth(const Vehicle *v, EngineImageType image_type)
{
	if (v->type == VehicleType::Train || v->type == VehicleType::Road) {
		int vehicle_width = 0;
		for (const Vehicle *u = v; u != nullptr; u = u->Next()) {
			vehicle_width += GetSingleVehicleWidth(u, image_type);
		}
		return vehicle_width;
	} else {
		return GetSingleVehicleWidth(v, image_type);
	}
}

/**
 * Set the mouse cursor to look like a vehicle.
 * @param v Vehicle
 * @param image_type Type of vehicle image to use.
 */
void SetMouseCursorVehicle(const Vehicle *v, EngineImageType image_type)
{
	bool rtl = _current_text_dir == TD_RTL;

	_cursor.sprites.clear();
	int total_width = 0;
	int y_offset = 0;
	bool rotor_seq = false; // Whether to draw the rotor of the vehicle in this step.
	bool is_ground_vehicle = v->IsGroundVehicle();

	while (v != nullptr) {
		if (total_width >= ScaleSpriteTrad(2 * (int)VEHICLEINFO_FULL_VEHICLE_WIDTH)) break;

		PaletteID pal = (v->vehstatus.Test(VehState::Crashed) || v->IsWrecked()) ? PALETTE_CRASH : GetVehiclePalette(v);
		VehicleSpriteSeq seq;

		if (rotor_seq) {
			GetCustomRotorSprite(Aircraft::From(v), image_type, &seq);
			if (!seq.IsValid()) seq.Set(SPR_ROTOR_STOPPED);
			y_offset = -ScaleSpriteTrad(5);
		} else {
			v->GetImage(rtl ? Direction::E : Direction::W, image_type, &seq);
		}

		int x_offs = 0;
		if (v->type == VehicleType::Train) x_offs = Train::From(v)->GetCursorImageOffset();

		for (uint i = 0; i < seq.count; ++i) {
			PaletteID pal2 = v->vehstatus.Test(VehState::Crashed) || v->IsWrecked() || !seq.seq[i].pal ? pal : seq.seq[i].pal;
			_cursor.sprites.emplace_back(seq.seq[i].sprite, pal2, rtl ? (-total_width + x_offs) : (total_width + x_offs), y_offset);
		}

		if (v->type == VehicleType::Aircraft && v->subtype == AIR_HELICOPTER && !rotor_seq) {
			/* Draw rotor part in the next step. */
			rotor_seq = true;
		} else {
			total_width += GetSingleVehicleWidth(v, image_type);
			v = v->HasArticulatedPart() ? v->GetNextArticulatedPart() : nullptr;
		}
	}

	if (is_ground_vehicle) {
		/* Center trains and road vehicles on the front vehicle */
		int offs = (ScaleSpriteTrad(VEHICLEINFO_FULL_VEHICLE_WIDTH) - total_width) / 2;
		if (rtl) offs = -offs;
		for (auto &cs : _cursor.sprites) {
			cs.pos.x += offs;
		}
	}

	UpdateCursorSize();
}
