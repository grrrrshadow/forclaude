/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file order_cmd.cpp Handling of orders. */

#include "stdafx.h"
#include "debug.h"
#include "command_func.h"
#include "console_func.h"
#include "company_func.h"
#include "news_func.h"
#include "strings_func.h"
#include "timetable.h"
#include "vehicle_func.h"
#include "depot_base.h"
#include "core/pool_func.hpp"
#include "aircraft.h"
#include "roadveh.h"
#include "station_base.h"
#include "waypoint_base.h"
#include "company_base.h"
#include "order_backup.h"
#include "cheat_type.h"
#include "order_cmd.h"
#include "train.h"
#include "roadveh.h"
#include "road_on_rail.h"
#include "articulated_vehicles.h"
#include "train_cmd.h"

#include "table/strings.h"

#include "train.h"

#include "rail_sharing.h"

#include "safeguards.h"

/* DestinationID must be at least as large as every these below, because it can
 * be any of them
 */
static_assert(sizeof(DestinationID) >= sizeof(DepotID));
static_assert(sizeof(DestinationID) >= sizeof(StationID));

OrderListPool _orderlist_pool("OrderList");
INSTANTIATE_POOL_METHODS(OrderList)

/**
 * 'Free' the order
 * @note ONLY use on "current_order" vehicle orders!
 */
void Order::Free()
{
	this->type  = OT_NOTHING;
	this->flags = 0;
	this->dest  = 0;
}

/**
 * Makes this order a Go To Station order.
 * @param destination the station to go to.
 */
void Order::MakeGoToStation(StationID destination)
{
	this->type = OT_GOTO_STATION;
	this->flags = 0;
	this->dest = destination;
}

/**
 * Makes this order a Go To Depot order.
 * @param destination   the depot to go to.
 * @param order         is this order a 'default' order, or an overridden vehicle order?
 * @param non_stop_type how to get to the depot?
 * @param action        what to do in the depot?
 * @param cargo         the cargo type to change to.
 */
void Order::MakeGoToDepot(DestinationID destination, OrderDepotTypeFlags order, OrderNonStopFlags non_stop_type, OrderDepotActionFlags action, CargoType cargo)
{
	this->type = OT_GOTO_DEPOT;
	this->SetDepotOrderType(order);
	this->SetDepotActionType(action);
	this->SetNonStopType(non_stop_type);
	this->dest = destination;
	this->SetRefit(cargo);
}

/**
 * Makes this order a Go To Waypoint order.
 * @param destination the waypoint to go to.
 */
void Order::MakeGoToWaypoint(StationID destination)
{
	this->type = OT_GOTO_WAYPOINT;
	this->flags = 0;
	this->dest = destination;
}

/**
 * Makes this order a Loading order.
 * @param ordered is this an ordered stop?
 */
void Order::MakeLoading(bool ordered)
{
	this->type = OT_LOADING;
	if (!ordered) this->flags = 0;
}

/**
 * Makes this order a Leave Station order.
 */
void Order::MakeLeaveStation()
{
	this->type = OT_LEAVESTATION;
	this->flags = 0;
}

/**
 * Makes this order a Dummy order.
 */
void Order::MakeDummy()
{
	this->type = OT_DUMMY;
	this->flags = 0;
}

/**
 * Makes this order an conditional order.
 * @param order the order to jump to.
 */
void Order::MakeConditional(VehicleOrderID order)
{
	this->type = OT_CONDITIONAL;
	this->flags = order;
	this->dest = 0;
}

/**
 * Makes this order an implicit order.
 * @param destination the station to go to.
 */
void Order::MakeImplicit(StationID destination)
{
	this->type = OT_IMPLICIT;
	this->dest = destination;
}

/**
 * Make this depot/station order also a refit order.
 * @param cargo   the cargo type to change to.
 * @pre IsType(OT_GOTO_DEPOT) || IsType(OT_GOTO_STATION).
 */
void Order::SetRefit(CargoType cargo)
{
	this->refit_cargo = cargo;
}

/**
 * Does this order have the same type, flags and destination?
 * @param other the second order to compare to.
 * @return true if the type, flags and destination match.
 */
bool Order::Equals(const Order &other) const
{
	/* In case of go to nearest depot orders we need "only" compare the flags
	 * with the other and not the nearest depot order bit or the actual
	 * destination because those get clear/filled in during the order
	 * evaluation. If we do not do this the order will continuously be seen as
	 * a different order and it will try to find a "nearest depot" every tick. */
	if ((this->IsType(OT_GOTO_DEPOT) && this->type == other.type) &&
			(this->GetDepotActionType().Test(OrderDepotActionFlag::NearestDepot) ||
			 other.GetDepotActionType().Test(OrderDepotActionFlag::NearestDepot))) {
		return this->GetDepotOrderType() == other.GetDepotOrderType() &&
				this->GetDepotActionType().Reset(OrderDepotActionFlag::NearestDepot) == other.GetDepotActionType().Reset(OrderDepotActionFlag::NearestDepot);
	}

	/* The dedicated fields are part of what an order asks for, so orders that
	 * differ only in them are different orders. They live outside `flags` (see
	 * their declarations), and left out of this comparison, two neighbouring
	 * orders to the same destination differing only in one of them read as
	 * "unchanged" to ProcessOrders -- which then keeps the stale current_order
	 * and the second order's work never reaches the train. Couple here, then
	 * decouple here, written on one platform, was the visible case: the
	 * decouple ran once through the loading state of a plain arrival and never
	 * through the follow-up order.
	 *
	 * The two coupling fields are deliberately not compared. On current_order
	 * they are execution state, not a request: concluding a coupling clears
	 * them in place (see CmdCoupleTrains), and a collector that finds nothing
	 * to collect turns its "go" into a "wait" the same way. Compared here,
	 * the very next ProcessOrders tick would find current_order differing
	 * from the order list, copy the list entry back in, and resurrect the
	 * coupling that has just been concluded. */
	return this->type == other.type && this->flags == other.flags && this->dest == other.dest &&
			this->decouple == other.decouple &&
			this->decouple_keep_wagons == other.decouple_keep_wagons &&
			this->decouple_whole_train == other.decouple_whole_train &&
			this->reverse_out_of_station == other.reverse_out_of_station &&
			this->automatic_departure == other.automatic_departure &&
			this->board_mode == other.board_mode &&
			this->turn_around_in_depot == other.turn_around_in_depot;
}

/**
 * Compare with another order the way the player wrote them, coupling and all.
 *
 * Equals() leaves the two coupling fields out on purpose, because on a current
 * order they are execution state rather than a request (see the note there).
 * Anything that asks about the order *list* wants the other question: is this
 * the same thing the player asked for? Without the coupling fields a list that
 * begins "go here and couple" and ends "go here" answers yes, and the order
 * review then tells the player about duplicate orders that are nothing of the
 * sort.
 *
 * @param other The order to compare with.
 * @return Whether both orders ask for the same thing.
 */
bool Order::EqualsAsWritten(const Order &other) const
{
	return this->Equals(other) &&
			this->wait_for_couple == other.wait_for_couple &&
			this->go_to_couple == other.go_to_couple;
}

/**
 * Pack this order into a 16 bits integer as close to the TTD
 * representation as possible.
 * @return the TTD-like packed representation.
 */
uint16_t Order::MapOldOrder() const
{
	uint16_t order = this->GetType();
	switch (this->GetType()) {
		case OT_GOTO_STATION:
			if (this->GetUnloadType() == OrderUnloadType::Unload) SetBit(order, 5);
			if (this->IsFullLoadOrder()) SetBit(order, 6);
			if (this->GetNonStopType().Test(OrderNonStopFlag::NonStop)) SetBit(order, 7);
			order |= GB(this->GetDestination().value, 0, 8) << 8;
			break;
		case OT_GOTO_DEPOT:
			if (!this->GetDepotOrderType().Test(OrderDepotTypeFlag::PartOfOrders)) SetBit(order, 6);
			SetBit(order, 7);
			order |= GB(this->GetDestination().value, 0, 8) << 8;
			break;
		case OT_LOADING:
			if (this->IsFullLoadOrder()) SetBit(order, 6);
			/* If both "no load" and "no unload" are set, return nothing order instead */
			if (this->GetLoadType() == OrderLoadType::NoLoad && this->GetUnloadType() == OrderUnloadType::NoUnload) {
				order = OT_NOTHING;
			}
			break;
		default:
			break;
	}
	return order;
}

/**
 * Updates the widgets of a vehicle which contains the order-data
 * @param v The vehicle to update the widgets for.
 * @param data The arbitrary data to send to the widgets.
 */
void InvalidateVehicleOrder(const Vehicle *v, int data)
{
	InvalidateWindowData(WindowClass::VehicleView, v->index);

	if (data != 0) {
		/* Calls SetDirty() too */
		InvalidateWindowData(WindowClass::VehicleOrders, v->index, data);
		InvalidateWindowData(WindowClass::VehicleTimetable, v->index, data);
		return;
	}

	SetWindowDirty(WindowClass::VehicleOrders, v->index);
	SetWindowDirty(WindowClass::VehicleTimetable, v->index);
}

/**
 *
 * Assign data to an order (from another order)
 *   This function makes sure that the index is maintained correctly
 * @param other the data to copy (except next pointer).
 *
 */
void Order::AssignOrder(const Order &other)
{
	this->type  = other.type;
	this->flags = other.flags;
	this->dest  = other.dest;

	this->refit_cargo   = other.refit_cargo;

	this->wait_time   = other.wait_time;
	this->travel_time = other.travel_time;
	this->max_speed   = other.max_speed;
}

/**
 * Recomputes everything.
 * @param v one of vehicle that is using this orderlist
 */
void OrderList::Initialize(Vehicle *v)
{
	this->first_shared = v;

	this->num_manual_orders = 0;
	this->num_vehicles = 1;
	this->timetable_duration = 0;

	for (const Order &o : this->orders) {
		if (!o.IsType(OT_IMPLICIT)) ++this->num_manual_orders;
		this->total_duration += o.GetWaitTime() + o.GetTravelTime();
	}

	this->RecalculateTimetableDuration();

	for (Vehicle *u = this->first_shared->PreviousShared(); u != nullptr; u = u->PreviousShared()) {
		++this->num_vehicles;
		this->first_shared = u;
	}

	for (const Vehicle *u = v->NextShared(); u != nullptr; u = u->NextShared()) ++this->num_vehicles;
}

/**
 * Recomputes Timetable duration.
 * Split out into a separate function so it can be used by afterload.
 */
void OrderList::RecalculateTimetableDuration()
{
	this->timetable_duration = 0;
	for (const Order &o : this->orders) {
		this->timetable_duration += o.GetTimetabledWait() + o.GetTimetabledTravel();
	}
}

/**
 * Free a complete order chain.
 * @param keep_orderlist If this is true only delete the orders, otherwise also delete the OrderList.
 * @note do not use on "current_order" vehicle orders!
 */
void OrderList::FreeChain(bool keep_orderlist)
{
	/* We can visit oil rigs and buoys that are not our own. They will be shown in
	 * the list of stations. So, we need to invalidate that window if needed. */
	for (Order &order: this->orders) {
		if (order.IsType(OT_GOTO_STATION) || order.IsType(OT_GOTO_WAYPOINT)) {
			BaseStation *bs = BaseStation::GetIfValid(order.GetDestination().ToStationID());
			if (bs != nullptr && bs->owner == OWNER_NONE) {
				InvalidateWindowClassesData(WindowClass::StationList, 0);
				break;
			}
		}
	}

	if (keep_orderlist) {
		this->orders.clear();
		this->num_manual_orders = 0;
		this->timetable_duration = 0;
	} else {
		delete this;
	}
}

/**
 * Get the next order which will make the given vehicle stop at a station
 * or refit at a depot or evaluate a non-trivial condition.
 * @param next The order to start looking at.
 * @param hops The number of orders we have already looked at.
 * @return Either of
 *         \li a station order
 *         \li a refitting depot order
 *         \li a non-trivial conditional order
 *         \li INVALID_VEH_ORDER_ID if the vehicle won't stop anymore.
 */
VehicleOrderID OrderList::GetNextDecisionNode(VehicleOrderID next, uint hops) const
{
	if (hops > this->GetNumOrders() || next >= this->GetNumOrders()) return INVALID_VEH_ORDER_ID;

	const Order &order_next = this->orders[next];
	if (order_next.IsType(OT_CONDITIONAL)) {
		if (order_next.GetConditionVariable() != OrderConditionVariable::Unconditionally) return next;

		/* We can evaluate trivial conditions right away. They're conceptually
		 * the same as regular order progression. */
		return this->GetNextDecisionNode(
				order_next.GetConditionSkipToOrder(),
				hops + 1);
	}

	if (order_next.IsType(OT_GOTO_DEPOT)) {
		if (order_next.GetDepotActionType().Test(OrderDepotActionFlag::Halt)) return INVALID_VEH_ORDER_ID;
		if (order_next.IsRefit()) return next;
	}

	if (!order_next.CanLoadOrUnload()) {
		return this->GetNextDecisionNode(this->GetNext(next), hops + 1);
	}

	return next;
}

/**
 * Recursively determine the next deterministic station to stop at.
 * @param next_station The next stations that we have already seen, and might be adding to.
 * @param v The vehicle we're looking at.
 * @param first Order to start searching at or INVALID_VEH_ORDER_ID to start at cur_implicit_order_index + 1.
 * @param hops Number of orders we have already looked at.
 * @pre The vehicle is currently loading and v->last_station_visited is meaningful.
 * @note This function may draw a random number. Don't use it from the GUI.
 */
void OrderList::GetNextStoppingStation(std::vector<StationID> &next_station, const Vehicle *v, VehicleOrderID first, uint hops) const
{
	VehicleOrderID next = first;
	if (first == INVALID_VEH_ORDER_ID) {
		next = v->cur_implicit_order_index;
		if (next >= this->GetNumOrders()) {
			next = this->GetFirstOrder();
			if (next == INVALID_VEH_ORDER_ID) return;
		} else {
			/* GetNext never returns INVALID_VEH_ORDER_ID if there is a valid station in the list.
			 * As the given "next" is already valid and a station in the list, we
			 * don't have to check for INVALID_VEH_ORDER_ID here. */
			next = this->GetNext(next);
			assert(next != INVALID_VEH_ORDER_ID);
		}
	}

	auto orders = v->Orders();
	do {
		next = this->GetNextDecisionNode(next, ++hops);

		/* Resolve possibly nested conditionals by estimation. */
		while (next != INVALID_VEH_ORDER_ID && orders[next].IsType(OT_CONDITIONAL)) {
			/* We return both options of conditional orders. */
			VehicleOrderID skip_to = this->GetNextDecisionNode(orders[next].GetConditionSkipToOrder(), hops);
			VehicleOrderID advance = this->GetNextDecisionNode(this->GetNext(next), hops);
			if (advance == INVALID_VEH_ORDER_ID || advance == first || skip_to == advance) {
				next = (skip_to == first) ? INVALID_VEH_ORDER_ID : skip_to;
			} else if (skip_to == INVALID_VEH_ORDER_ID || skip_to == first) {
				next = (advance == first) ? INVALID_VEH_ORDER_ID : advance;
			} else {
				this->GetNextStoppingStation(next_station, v, skip_to, hops);
				this->GetNextStoppingStation(next_station, v, advance, hops);
				return;
			}
			++hops;
		}

		/* Don't return a next stop if the vehicle has to unload everything. */
		if (next == INVALID_VEH_ORDER_ID || ((orders[next].IsType(OT_GOTO_STATION) || orders[next].IsType(OT_IMPLICIT)) &&
				orders[next].GetDestination() == v->last_station_visited &&
				(orders[next].GetUnloadType() == OrderUnloadType::Transfer || orders[next].GetUnloadType() == OrderUnloadType::Unload))) {
			return;
		}
	} while (orders[next].IsType(OT_GOTO_DEPOT) || orders[next].GetDestination() == v->last_station_visited);

	next_station.push_back(orders[next].GetDestination().ToStationID());
}

/**
 * Insert a new order into the order chain.
 * @param order Rvalue reference of the order to insert into the chain.
 * @param index is the position where the order is supposed to be inserted.
 */
void OrderList::InsertOrderAt(Order &&order, VehicleOrderID index)
{
	auto it = std::ranges::next(std::begin(this->orders), index, std::end(this->orders));
	auto new_order = this->orders.emplace(it, std::move(order));

	if (!new_order->IsType(OT_IMPLICIT)) ++this->num_manual_orders;
	this->timetable_duration += new_order->GetTimetabledWait() + new_order->GetTimetabledTravel();
	this->total_duration += new_order->GetWaitTime() + new_order->GetTravelTime();

	/* We can visit oil rigs and buoys that are not our own. They will be shown in
	 * the list of stations. So, we need to invalidate that window if needed. */
	if (new_order->IsType(OT_GOTO_STATION) || new_order->IsType(OT_GOTO_WAYPOINT)) {
		BaseStation *bs = BaseStation::Get(new_order->GetDestination().ToStationID());
		if (bs->owner == OWNER_NONE) InvalidateWindowClassesData(WindowClass::StationList, 0);
	}
}


/**
 * Remove an order from the order list and delete it.
 * @param index is the position of the order which is to be deleted.
 */
void OrderList::DeleteOrderAt(VehicleOrderID index)
{
	auto to_remove = std::ranges::next(std::begin(this->orders), index, std::end(this->orders));
	if (to_remove == std::end(this->orders)) return;

	if (!to_remove->IsType(OT_IMPLICIT)) --this->num_manual_orders;

	this->timetable_duration -= (to_remove->GetTimetabledWait() + to_remove->GetTimetabledTravel());
	this->total_duration -= (to_remove->GetWaitTime() + to_remove->GetTravelTime());

	this->orders.erase(to_remove);
}

/**
 * Move an order to another position within the order list.
 * @param from is the zero-based position of the order to move.
 * @param to is the zero-based position where the order is moved to.
 */
void OrderList::MoveOrder(VehicleOrderID from, VehicleOrderID to)
{
	if (from == to) return;
	if (from >= this->GetNumOrders()) return;
	if (to >= this->GetNumOrders()) return;

	auto it = std::begin(this->orders);
	if (from < to) {
		std::rotate(it + from, it + from + 1, it + to + 1);
	} else {
		std::rotate(it + to, it + from, it + from + 1);
	}
}

/**
 * Removes the vehicle from the shared order list.
 * @note This is supposed to be called when the vehicle is still in the chain
 * @param v vehicle to remove from the list
 */
void OrderList::RemoveVehicle(Vehicle *v)
{
	--this->num_vehicles;
	if (v == this->first_shared) this->first_shared = v->NextShared();
}

/**
 * Checks whether all orders of the list have a filled timetable.
 * @return whether all orders have a filled timetable.
 */
bool OrderList::IsCompleteTimetable() const
{
	for (const Order &o : this->orders) {
		/* Implicit orders are, by definition, not timetabled. */
		if (o.IsType(OT_IMPLICIT)) continue;
		if (!o.IsCompletelyTimetabled()) return false;
	}
	return true;
}

#ifdef WITH_ASSERT
/**
 * Checks for internal consistency of order list. Triggers assertion if something is wrong.
 */
void OrderList::DebugCheckSanity() const
{
	VehicleOrderID check_num_orders = 0;
	VehicleOrderID check_num_manual_orders = 0;
	uint check_num_vehicles = 0;
	TimerGameTick::Ticks check_timetable_duration = 0;
	TimerGameTick::Ticks check_total_duration = 0;

	Debug(misc, 6, "Checking OrderList {} for sanity...", this->index);

	for (const Order &o : this->orders) {
		++check_num_orders;
		if (!o.IsType(OT_IMPLICIT)) ++check_num_manual_orders;
		check_timetable_duration += o.GetTimetabledWait() + o.GetTimetabledTravel();
		check_total_duration += o.GetWaitTime() + o.GetTravelTime();
	}
	assert(this->GetNumOrders() == check_num_orders);
	assert(this->num_manual_orders == check_num_manual_orders);
	assert(this->timetable_duration == check_timetable_duration);
	assert(this->total_duration == check_total_duration);

	for (const Vehicle *v = this->first_shared; v != nullptr; v = v->NextShared()) {
		++check_num_vehicles;
		assert(v->orders == this);
	}
	assert(this->num_vehicles == check_num_vehicles);
	Debug(misc, 6, "... detected {} orders ({} manual), {} vehicles, {} timetabled, {} total",
			(uint)this->GetNumOrders(), (uint)this->num_manual_orders,
			this->num_vehicles, this->timetable_duration, this->total_duration);
}
#endif

/**
 * Checks whether the order goes to a station or not, i.e. whether the
 * destination is a station
 * @param v the vehicle to check for
 * @param o the order to check
 * @return true if the destination is a station
 */
static inline bool OrderGoesToStation(const Vehicle *v, const Order &o)
{
	return o.IsType(OT_GOTO_STATION) ||
			(v->type == VehicleType::Aircraft && o.IsType(OT_GOTO_DEPOT) && o.GetDestination() != StationID::Invalid());
}

/**
 * Delete all news items regarding defective orders about a vehicle
 * This could kill still valid warnings (for example about void order when just
 * another order gets added), but assume the company will notice the problems,
 * when they're changing the orders.
 * @param v The vehicle to remove the order news for.
 */
static void DeleteOrderWarnings(const Vehicle *v)
{
	DeleteVehicleNews(v->index, AdviceType::Order);
}

/**
 * Returns a tile somewhat representing the order destination (not suitable for pathfinding).
 * @param v The vehicle to get the location for.
 * @param airport Get the airport tile and not the station location for aircraft.
 * @return destination of order, or INVALID_TILE if none.
 */
TileIndex Order::GetLocation(const Vehicle *v, bool airport) const
{
	switch (this->GetType()) {
		case OT_GOTO_WAYPOINT:
		case OT_GOTO_STATION:
		case OT_IMPLICIT:
			if (airport && v->type == VehicleType::Aircraft) return Station::Get(this->GetDestination().ToStationID())->AircraftTile();
			return BaseStation::Get(this->GetDestination().ToStationID())->xy;

		case OT_GOTO_DEPOT:
			if (this->GetDestination() == DepotID::Invalid()) return INVALID_TILE;
			return (v->type == VehicleType::Aircraft) ? Station::Get(this->GetDestination().ToStationID())->xy : Depot::Get(this->GetDestination().ToDepotID())->xy;

		default:
			return INVALID_TILE;
	}
}

/**
 * Get the distance between two orders of a vehicle. Conditional orders are resolved
 * and the bigger distance of the two order branches is returned.
 * @param prev Origin order.
 * @param cur Destination order.
 * @param v The vehicle to get the distance for.
 * @param conditional_depth Internal param for resolving conditional orders.
 * @return Maximum distance between the two orders.
 */
uint GetOrderDistance(VehicleOrderID prev, VehicleOrderID cur, const Vehicle *v, int conditional_depth)
{
	assert(v->orders != nullptr);
	const OrderList &orderlist = *v->orders;
	auto orders = orderlist.GetOrders();

	if (orders[cur].IsType(OT_CONDITIONAL)) {
		if (conditional_depth > v->GetNumOrders()) return 0;

		conditional_depth++;

		int dist1 = GetOrderDistance(prev, orders[cur].GetConditionSkipToOrder(), v, conditional_depth);
		int dist2 = GetOrderDistance(prev, orderlist.GetNext(cur), v, conditional_depth);
		return std::max(dist1, dist2);
	}

	TileIndex prev_tile = orders[prev].GetLocation(v, true);
	TileIndex cur_tile = orders[cur].GetLocation(v, true);
	if (prev_tile == INVALID_TILE || cur_tile == INVALID_TILE) return 0;
	return v->type == VehicleType::Aircraft ? DistanceSquare(prev_tile, cur_tile) : DistanceManhattan(prev_tile, cur_tile);
}

/**
 * Add an order to the orderlist of a vehicle.
 * @param flags operation to perform
 * @param veh ID of the vehicle
 * @param sel_ord the selected order (if any). If the last order is given,
 *                        the order will be inserted before that one
 *                        the maximum vehicle order id is 254.
 * @param new_order order to insert
 * @return the cost of this operation or an error
 */
CommandCost CmdInsertOrder(DoCommandFlags flags, VehicleID veh, VehicleOrderID sel_ord, const Order &new_order)
{
	Vehicle *v = Vehicle::GetIfValid(veh);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	/* Validate properties we don't want to have different from default as they are set by other commands. */
	if (new_order.GetRefitCargo() != CARGO_NO_REFIT || new_order.GetWaitTime() != 0 || new_order.GetTravelTime() != 0 || new_order.GetMaxSpeed() != UINT16_MAX) return CMD_ERROR;

	/* Check if the inserted order is to the correct destination (owner, type),
	 * and has the correct flags if any */
	switch (new_order.GetType()) {
		case OT_GOTO_STATION: {
			const Station *st = Station::GetIfValid(new_order.GetDestination().ToStationID());
			if (st == nullptr) return CMD_ERROR;

			/* A train may to the stations of the companies that let it on their tracks (rail_sharing.h). */
			if (st->owner != OWNER_NONE && !(v->type == VehicleType::Train && RailSharingAllows(v->owner, st->owner))) {
				ret = CheckOwnership(st->owner);
				if (ret.Failed()) return ret;
			}

			if (!CanVehicleUseStation(v, st)) return CommandCost(STR_ERROR_CAN_T_ADD_ORDER, GetVehicleCannotUseStationReason(v, st));
			for (Vehicle *u = v->FirstShared(); u != nullptr; u = u->NextShared()) {
				if (!CanVehicleUseStation(u, st)) return CommandCost(STR_ERROR_CAN_T_ADD_ORDER_SHARED, GetVehicleCannotUseStationReason(u, st));
			}

			/* Non stop only allowed for ground vehicles. */
			if (new_order.GetNonStopType().Any() && !v->IsGroundVehicle()) return CMD_ERROR;

			/* Filter invalid load/unload types. */
			switch (new_order.GetLoadType()) {
				case OrderLoadType::LoadIfPossible:
				case OrderLoadType::NoLoad:
					break;

				case OrderLoadType::FullLoad:
				case OrderLoadType::FullLoadAny:
					if (v->HasUnbunchingOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_FULL_LOAD);
					break;

				default:
					return CMD_ERROR;
			}
			switch (new_order.GetUnloadType()) {
				case OrderUnloadType::UnloadIfPossible:
				case OrderUnloadType::Unload:
				case OrderUnloadType::Transfer:
				case OrderUnloadType::NoUnload:
					break;

				default:
					return CMD_ERROR;
			}

			/* Filter invalid stop locations */
			switch (new_order.GetStopLocation()) {
				case OrderStopLocation::NearEnd:
				case OrderStopLocation::Middle:
					if (v->type != VehicleType::Train) return CMD_ERROR;
					[[fallthrough]];

				case OrderStopLocation::FarEnd:
					break;

				default:
					return CMD_ERROR;
			}

			break;
		}

		case OT_GOTO_DEPOT: {
			if (!new_order.GetDepotActionType().Test(OrderDepotActionFlag::NearestDepot)) {
				if (v->type == VehicleType::Aircraft) {
					const Station *st = Station::GetIfValid(new_order.GetDestination().ToStationID());

					if (st == nullptr) return CMD_ERROR;

					ret = CheckOwnership(st->owner);
					if (ret.Failed()) return ret;

					if (!CanVehicleUseStation(v, st) || !st->airport.HasHangar()) {
						return CMD_ERROR;
					}
				} else {
					const Depot *dp = Depot::GetIfValid(new_order.GetDestination().ToDepotID());

					if (dp == nullptr) return CMD_ERROR;

					if (!(v->type == VehicleType::Train && RailSharingAllows(v->owner, GetTileOwner(dp->xy)))) {
						ret = CheckOwnership(GetTileOwner(dp->xy));
						if (ret.Failed()) return ret;
					}

					switch (v->type) {
						case VehicleType::Train:
							if (!IsRailDepotTile(dp->xy)) return CMD_ERROR;
							break;

						case VehicleType::Road:
							if (!IsRoadDepotTile(dp->xy)) return CMD_ERROR;
							break;

						case VehicleType::Ship:
							if (!IsShipDepotTile(dp->xy)) return CMD_ERROR;
							break;

						default: return CMD_ERROR;
					}
				}
			}

			if (new_order.GetNonStopType().Any() && !v->IsGroundVehicle()) return CMD_ERROR;

			/* Check depot order type is valid. */
			OrderDepotTypeFlags depot_order_type = new_order.GetDepotOrderType();
			if (depot_order_type.Test(OrderDepotTypeFlag::PartOfOrders)) depot_order_type.Reset(OrderDepotTypeFlag::Service);
			depot_order_type.Reset(OrderDepotTypeFlag::PartOfOrders);
			if (depot_order_type.Any()) return CMD_ERROR;

			/* Check depot action type is valid. */
			if (new_order.GetDepotActionType().Reset({OrderDepotActionFlag::Halt, OrderDepotActionFlag::NearestDepot, OrderDepotActionFlag::Unbunch}).Any()) return CMD_ERROR;

			/* Vehicles cannot have a "service if needed" order that also has a depot action. */
			if (new_order.GetDepotOrderType().Test(OrderDepotTypeFlag::Service) && new_order.GetDepotActionType().Any({OrderDepotActionFlag::Halt, OrderDepotActionFlag::Unbunch})) return CMD_ERROR;

			/* Check if we're allowed to have a new unbunching order. */
			if (new_order.GetDepotActionType().Test(OrderDepotActionFlag::Unbunch)) {
				if (v->HasFullLoadOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_UNBUNCHING_FULL_LOAD);
				if (v->HasUnbunchingOrder()) return CommandCost(STR_ERROR_UNBUNCHING_ONLY_ONE_ALLOWED);
				if (v->HasConditionalOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_UNBUNCHING_CONDITIONAL);
			}
			break;
		}

		case OT_GOTO_WAYPOINT: {
			const Waypoint *wp = Waypoint::GetIfValid(new_order.GetDestination().ToStationID());
			if (wp == nullptr) return CMD_ERROR;

			switch (v->type) {
				default: return CMD_ERROR;

				case VehicleType::Train: {
					if (!wp->facilities.Test(StationFacility::Train)) return CommandCost(STR_ERROR_CAN_T_ADD_ORDER, STR_ERROR_NO_RAIL_WAYPOINT);

					if (!RailSharingAllows(v->owner, wp->owner)) {
						ret = CheckOwnership(wp->owner);
						if (ret.Failed()) return ret;
					}
					break;
				}

				case VehicleType::Road: {
					if (!wp->facilities.Test(StationFacility::BusStop) && !wp->facilities.Test(StationFacility::TruckStop)) return CommandCost(STR_ERROR_CAN_T_ADD_ORDER, STR_ERROR_NO_ROAD_WAYPOINT);

					ret = CheckOwnership(wp->owner);
					if (ret.Failed()) return ret;
					break;
				}

				case VehicleType::Ship:
					if (!wp->facilities.Test(StationFacility::Dock)) return CommandCost(STR_ERROR_CAN_T_ADD_ORDER, STR_ERROR_NO_BUOY);
					if (wp->owner != OWNER_NONE) {
						ret = CheckOwnership(wp->owner);
						if (ret.Failed()) return ret;
					}
					break;
			}

			/* Order flags can be any of the following for waypoints:
			 * [non-stop]
			 * non-stop orders (if any) are only valid for trains and road vehicles */
			if (new_order.GetNonStopType().Any() && !v->IsGroundVehicle()) return CMD_ERROR;
			break;
		}

		case OT_CONDITIONAL: {
			VehicleOrderID skip_to = new_order.GetConditionSkipToOrder();
			if (skip_to != 0 && skip_to >= v->GetNumOrders()) return CMD_ERROR; // Always allow jumping to the first (even when there is no order).
			if (new_order.GetConditionVariable() >= OrderConditionVariable::End) return CMD_ERROR;
			if (v->HasUnbunchingOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_CONDITIONAL);

			OrderConditionComparator occ = new_order.GetConditionComparator();
			if (occ >= OrderConditionComparator::End) return CMD_ERROR;
			switch (new_order.GetConditionVariable()) {
				case OrderConditionVariable::WagonCount:
				case OrderConditionVariable::TrainLength:
					/* Numbers like the others, but about things only a train
					 * has; asked of anything else they would have no answer. */
					if (v->type != VehicleType::Train) return CMD_ERROR;
					if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;

				case OrderConditionVariable::RoadVehiclesWaitingToBoard:
					/* About a queue of road vehicles, so only a road vehicle can be
					 * asked it; a number, like the counts above. */
					if (v->type != VehicleType::Road) return CMD_ERROR;
					if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;

				case OrderConditionVariable::DrivingBackwards:
				case OrderConditionVariable::NothingToCouple:
					if (v->type != VehicleType::Train) return CMD_ERROR;
					[[fallthrough]];

				case OrderConditionVariable::RequiresService:
					if (occ != OrderConditionComparator::IsTrue && occ != OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;

				case OrderConditionVariable::Unconditionally:
					if (occ != OrderConditionComparator::Equal) return CMD_ERROR;
					if (new_order.GetConditionValue() != 0) return CMD_ERROR;
					break;

				case OrderConditionVariable::LoadPercentage:
				case OrderConditionVariable::Reliability:
				case OrderConditionVariable::MaxReliability:
					if (new_order.GetConditionValue() > 100) return CMD_ERROR;
					[[fallthrough]];

				default:
					if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;
			}
			break;
		}

		default: return CMD_ERROR;
	}

	if (sel_ord > v->GetNumOrders()) return CMD_ERROR;

	if (v->GetNumOrders() >= MAX_VEH_ORDER_ID) return CommandCost(STR_ERROR_TOO_MANY_ORDERS);
	if (v->orders == nullptr && !OrderList::CanAllocateItem()) return CommandCost(STR_ERROR_NO_MORE_SPACE_FOR_ORDERS);

	if (flags.Test(DoCommandFlag::Execute)) {
		/* Giving a train orders takes it off rescue duty. A rescue engine is
		 * on call in its depot and has nowhere it is supposed to be going, so
		 * the two cannot both be true; standing it down here means the player
		 * simply writes orders and the train stops being a rescue engine,
		 * rather than being told it has to be stood down first. See
		 * FEATURE_DESIGN_COUPLING_TOW.md. */
		if (v->type == VehicleType::Train && v->vehicle_flags.Test(VehicleFlag::RescueEngine)) {
			v->vehicle_flags.Reset(VehicleFlag::RescueEngine);
			Train::From(v)->rescue_home_depot = INVALID_TILE;
			EndRescueErrand(Train::From(v));
			InvalidateWindowData(WindowClass::VehicleView, v->index);
		}

		InsertOrder(v, Order(new_order), sel_ord);
	}

	return CommandCost();
}

/**
 * Insert a new order but skip the validation.
 * @param v       The vehicle to insert the order to.
 * @param new_o   The new order.
 * @param sel_ord The position the order should be inserted at.
 */
void InsertOrder(Vehicle *v, Order &&new_o, VehicleOrderID sel_ord)
{
	/* Create new order and link in list */
	if (v->orders == nullptr) {
		v->orders = OrderList::Create(std::move(new_o), v);
	} else {
		v->orders->InsertOrderAt(std::move(new_o), sel_ord);
	}

	Vehicle *u = v->FirstShared();
	DeleteOrderWarnings(u);
	for (; u != nullptr; u = u->NextShared()) {
		assert(v->orders == u->orders);

		/* If there is added an order before the current one, we need
		 * to update the selected order. We do not change implicit/real order indices though.
		 * If the new order is between the current implicit order and real order, the implicit order will
		 * later skip the inserted order. */
		if (sel_ord <= u->cur_real_order_index) {
			uint cur = u->cur_real_order_index + 1;
			/* Check if we don't go out of bound */
			if (cur < u->GetNumOrders()) {
				u->cur_real_order_index = cur;
			}
		}
		if (sel_ord == u->cur_implicit_order_index && u->IsGroundVehicle()) {
			/* We are inserting an order just before the current implicit order.
			 * We do not know whether we will reach current implicit or the newly inserted order first.
			 * So, disable creation of implicit orders until we are on track again. */
			u->GetGroundVehicleFlags().Set(GroundVehicleFlag::SuppressImplicitOrders);
		}
		if (sel_ord <= u->cur_implicit_order_index) {
			uint cur = u->cur_implicit_order_index + 1;
			/* Check if we don't go out of bound */
			if (cur < u->GetNumOrders()) {
				u->cur_implicit_order_index = cur;
			}
		}
		/* Unbunching data is no longer valid. */
		u->ResetDepotUnbunching();

		/* Update any possible open window of the vehicle */
		InvalidateVehicleOrder(u, INVALID_VEH_ORDER_ID | (sel_ord << 8));
	}

	/* As we insert an order, the order to skip to will be 'wrong'. */
	VehicleOrderID cur_order_id = 0;
	for (Order &order : v->Orders()) {
		if (order.IsType(OT_CONDITIONAL)) {
			VehicleOrderID order_id = order.GetConditionSkipToOrder();
			if (order_id >= sel_ord) {
				order.SetConditionSkipToOrder(order_id + 1);
			}
			if (order_id == cur_order_id) {
				order.SetConditionSkipToOrder((order_id + 1) % v->GetNumOrders());
			}
		}
		cur_order_id++;
	}

	/* Make sure to rebuild the whole list */
	InvalidateWindowClassesData(GetWindowClassForVehicleType(v->type), 0);
}

/**
 * Declone an order-list
 * @param *dst delete the orders of this vehicle
 * @param flags execution flags
 * @return The command's costs.
 */
static CommandCost DecloneOrder(Vehicle *dst, DoCommandFlags flags)
{
	if (flags.Test(DoCommandFlag::Execute)) {
		DeleteVehicleOrders(dst);
		InvalidateVehicleOrder(dst, VIWD_REMOVE_ALL_ORDERS);
		InvalidateWindowClassesData(GetWindowClassForVehicleType(dst->type), 0);
	}
	return CommandCost();
}

/**
 * Delete an order from the orderlist of a vehicle.
 * @param flags operation to perform
 * @param veh_id the ID of the vehicle
 * @param sel_ord the order to delete (max 255)
 * @return the cost of this operation or an error
 */
CommandCost CmdDeleteOrder(DoCommandFlags flags, VehicleID veh_id, VehicleOrderID sel_ord)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);

	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	/* If we did not select an order, we maybe want to de-clone the orders */
	if (sel_ord >= v->GetNumOrders()) return DecloneOrder(v, flags);

	if (v->GetOrder(sel_ord) == nullptr) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) DeleteOrder(v, sel_ord);
	return CommandCost();
}

/**
 * Cancel the current loading order of the vehicle as the order was deleted.
 * @param v the vehicle
 */
static void CancelLoadingDueToDeletedOrder(Vehicle *v)
{
	assert(v->current_order.IsType(OT_LOADING));
	/* NON-stop flag is misused to see if a train is in a station that is
	 * on its order list or not */
	v->current_order.SetNonStopType({});
	/* When full loading, "cancel" that order so the vehicle doesn't
	 * stay indefinitely at this station anymore. */
	if (v->current_order.IsFullLoadOrder()) v->current_order.SetLoadType(OrderLoadType::LoadIfPossible);
}

/**
 * Delete an order but skip the parameter validation.
 * @param v       The vehicle to delete the order from.
 * @param sel_ord The id of the order to be deleted.
 */
void DeleteOrder(Vehicle *v, VehicleOrderID sel_ord)
{
	v->orders->DeleteOrderAt(sel_ord);

	Vehicle *u = v->FirstShared();
	DeleteOrderWarnings(u);
	for (; u != nullptr; u = u->NextShared()) {
		assert(v->orders == u->orders);

		if (sel_ord == u->cur_real_order_index && u->current_order.IsType(OT_LOADING)) {
			CancelLoadingDueToDeletedOrder(u);
		}

		if (sel_ord < u->cur_real_order_index) {
			u->cur_real_order_index--;
		} else if (sel_ord == u->cur_real_order_index) {
			u->UpdateRealOrderIndex();
		}

		if (sel_ord < u->cur_implicit_order_index) {
			u->cur_implicit_order_index--;
		} else if (sel_ord == u->cur_implicit_order_index) {
			/* Make sure the index is valid */
			if (u->cur_implicit_order_index >= u->GetNumOrders()) u->cur_implicit_order_index = 0;

			/* Skip non-implicit orders for the implicit-order-index (e.g. if the current implicit order was deleted */
			while (u->cur_implicit_order_index != u->cur_real_order_index && !u->GetOrder(u->cur_implicit_order_index)->IsType(OT_IMPLICIT)) {
				u->cur_implicit_order_index++;
				if (u->cur_implicit_order_index >= u->GetNumOrders()) u->cur_implicit_order_index = 0;
			}
		}
		/* Unbunching data is no longer valid. */
		u->ResetDepotUnbunching();

		/* Update any possible open window of the vehicle */
		InvalidateVehicleOrder(u, sel_ord | (INVALID_VEH_ORDER_ID << 8));
	}

	/* As we delete an order, the order to skip to will be 'wrong'. */
	VehicleOrderID cur_order_id = 0;
	for (Order &order : v->Orders()) {
		if (order.IsType(OT_CONDITIONAL)) {
			VehicleOrderID order_id = order.GetConditionSkipToOrder();
			if (order_id >= sel_ord) {
				order_id = std::max(order_id - 1, 0);
			}
			if (order_id == cur_order_id) {
				order_id = (order_id + 1) % v->GetNumOrders();
			}
			order.SetConditionSkipToOrder(order_id);
		}
		cur_order_id++;
	}

	InvalidateWindowClassesData(GetWindowClassForVehicleType(v->type), 0);
}

/**
 * Goto order of order-list.
 * @param flags operation to perform
 * @param veh_id The ID of the vehicle which order is skipped
 * @param sel_ord the selected order to which we want to skip
 * @return the cost of this operation or an error
 */
CommandCost CmdSkipToOrder(DoCommandFlags flags, VehicleID veh_id, VehicleOrderID sel_ord)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);

	if (v == nullptr || !IsCompanyBuildableVehicleType(v)) return CMD_ERROR;
	/* A rake of wagons waiting at a platform carries two orders -- the job the
	 * engine left it doing here, and waiting to be collected -- so that this
	 * button is how the player moves it from one to the other. It is not a
	 * primary vehicle and never will be, so it is named here. See
	 * TryDecoupleAtStation(). */
	bool waiting_wagons = IsWaitingWagonChain(v);
	if (!v->IsPrimaryVehicle() && !waiting_wagons) return CMD_ERROR;
	if (sel_ord == v->cur_implicit_order_index || sel_ord >= v->GetNumOrders() || v->GetNumOrders() < 2) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	if (flags.Test(DoCommandFlag::Execute)) {
		/* A rake stays where it is and goes on standing at the platform; what
		 * changes is which of its two orders it is working on. Leaving the
		 * station would be leaving for nowhere -- it has no engine. */
		if (waiting_wagons) {
			AdoptWagonRakeOrder(Train::From(v), sel_ord);
			return CommandCost();
		}

		if (v->current_order.IsType(OT_LOADING)) v->LeaveStation();

		v->cur_implicit_order_index = v->cur_real_order_index = sel_ord;
		v->UpdateRealOrderIndex();

		/* Skipping past a coupling order has to take the coupling with it.
		 *
		 * The order the train is working on is a copy, and the copy is what the
		 * game reads. A train told to go and collect wagons stands still until
		 * it has found some, and that waiting is decided from the copy -- so
		 * moving the list on underneath it changed nothing: the train went on
		 * waiting for wagons that its new order says nothing about, and never
		 * reached the point where a new order is picked up at all. From the
		 * player's side the engine simply froze the moment they tried to call
		 * the job off, which is the one moment they most needed it not to.
		 *
		 * The claim on a rake goes stale with it, so no rake is left spoken
		 * for by an engine that is not coming. See ReleaseCoupleErrand(),
		 * which the depot button goes through as well. */
		if (v->type == VehicleType::Train) ReleaseCoupleErrand(Train::From(v));

		/* Unbunching data is no longer valid. */
		v->ResetDepotUnbunching();

		InvalidateVehicleOrder(v, VIWD_MODIFY_ORDERS);

		/* We have an aircraft/ship, they have a mini-schedule, so update them all */
		if (v->type == VehicleType::Aircraft) SetWindowClassesDirty(WindowClass::AircraftList);
		if (v->type == VehicleType::Ship) SetWindowClassesDirty(WindowClass::ShipList);
	}

	return CommandCost();
}

/**
 * Move an order inside the orderlist
 * @param flags operation to perform
 * @param veh the ID of the vehicle
 * @param moving_order the order to move
 * @param target_order the target order
 * @return the cost of this operation or an error
 * @note The target order will move one place down in the orderlist
 *  if you move the order upwards else it'll move it one place down
 */
CommandCost CmdMoveOrder(DoCommandFlags flags, VehicleID veh, VehicleOrderID moving_order, VehicleOrderID target_order)
{
	Vehicle *v = Vehicle::GetIfValid(veh);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	/* Don't make senseless movements */
	if (moving_order >= v->GetNumOrders() || target_order >= v->GetNumOrders() ||
			moving_order == target_order || v->GetNumOrders() <= 1) return CMD_ERROR;

	Order *moving_one = v->GetOrder(moving_order);
	/* Don't move an empty order */
	if (moving_one == nullptr) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		v->orders->MoveOrder(moving_order, target_order);

		/* Update shared list */
		Vehicle *u = v->FirstShared();

		DeleteOrderWarnings(u);

		for (; u != nullptr; u = u->NextShared()) {
			/* Update the current order.
			 * There are multiple ways to move orders, which result in cur_implicit_order_index
			 * and cur_real_order_index to not longer make any sense. E.g. moving another
			 * real order between them.
			 *
			 * Basically one could choose to preserve either of them, but not both.
			 * While both ways are suitable in this or that case from a human point of view, neither
			 * of them makes really sense.
			 * However, from an AI point of view, preserving cur_real_order_index is the most
			 * predictable and transparent behaviour.
			 *
			 * With that decision it basically does not matter what we do to cur_implicit_order_index.
			 * If we change orders between the implicit- and real-index, the implicit orders are mostly likely
			 * completely out-dated anyway. So, keep it simple and just keep cur_implicit_order_index as well.
			 * The worst which can happen is that a lot of implicit orders are removed when reaching current_order.
			 */
			if (u->cur_real_order_index == moving_order) {
				u->cur_real_order_index = target_order;
			} else if (u->cur_real_order_index > moving_order && u->cur_real_order_index <= target_order) {
				u->cur_real_order_index--;
			} else if (u->cur_real_order_index < moving_order && u->cur_real_order_index >= target_order) {
				u->cur_real_order_index++;
			}

			if (u->cur_implicit_order_index == moving_order) {
				u->cur_implicit_order_index = target_order;
			} else if (u->cur_implicit_order_index > moving_order && u->cur_implicit_order_index <= target_order) {
				u->cur_implicit_order_index--;
			} else if (u->cur_implicit_order_index < moving_order && u->cur_implicit_order_index >= target_order) {
				u->cur_implicit_order_index++;
			}
			/* Unbunching data is no longer valid. */
			u->ResetDepotUnbunching();


			assert(v->orders == u->orders);
			/* Update any possible open window of the vehicle */
			InvalidateVehicleOrder(u, moving_order | (target_order << 8));
		}

		/* As we move an order, the order to skip to will be 'wrong'. */
		for (Order &order : v->Orders()) {
			if (order.IsType(OT_CONDITIONAL)) {
				VehicleOrderID order_id = order.GetConditionSkipToOrder();
				if (order_id == moving_order) {
					order_id = target_order;
				} else if (order_id > moving_order && order_id <= target_order) {
					order_id--;
				} else if (order_id < moving_order && order_id >= target_order) {
					order_id++;
				}
				order.SetConditionSkipToOrder(order_id);
			}
		}

		/* Make sure to rebuild the whole list */
		InvalidateWindowClassesData(GetWindowClassForVehicleType(v->type), 0);
	}

	return CommandCost();
}

/**
 * Modify an order in the orderlist of a vehicle.
 * @param flags operation to perform
 * @param veh ID of the vehicle
 * @param sel_ord the selected order (if any). If the last order is given,
 *                the order will be inserted before that one
 *                the maximum vehicle order id is 254.
 * @param mof what data to modify (@see ModifyOrderFlags)
 * @param data the data to modify
 * @return the cost of this operation or an error
 */
CommandCost CmdModifyOrder(DoCommandFlags flags, VehicleID veh, VehicleOrderID sel_ord, ModifyOrderFlags mof, uint16_t data)
{
	if (mof >= MOF_END) return CMD_ERROR;

	Vehicle *v = Vehicle::GetIfValid(veh);
	/* A rake of wagons waiting at a platform carries one order so the player can
	 * read it and change it -- chiefly to say "never mind the load, take them
	 * away". It is not a primary vehicle and never will be, so it is named here
	 * rather than being let in by the general test. See TryDecoupleAtStation(). */
	if (v == nullptr || !IsCompanyBuildableVehicleType(v)) return CMD_ERROR;
	if (!v->IsPrimaryVehicle() && !IsWaitingWagonChain(v)) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	/* Is it a valid order? */
	if (sel_ord >= v->GetNumOrders()) return CMD_ERROR;

	Order *order = v->GetOrder(sel_ord);
	assert(order != nullptr);
	switch (order->GetType()) {
		case OT_GOTO_STATION:
			if (mof != MOF_NON_STOP && mof != MOF_STOP_LOCATION && mof != MOF_UNLOAD && mof != MOF_LOAD && mof != MOF_DECOUPLE && mof != MOF_DECOUPLE_COUNT && mof != MOF_DECOUPLE_WHOLE && mof != MOF_WAIT_COUPLE && mof != MOF_GOTO_COUPLE && mof != MOF_REVERSE_OUT &&
					mof != MOF_COUPLE_LOAD && mof != MOF_COUPLE_CARGO && mof != MOF_COUPLE_COUNT && mof != MOF_COUPLE_FOUND && mof != MOF_COUPLE_MIN &&
					mof != MOF_COUPLE_MAX && mof != MOF_AUTO_DEPARTURE && mof != MOF_BOARD_MODE &&
					mof != MOF_DECOUPLE_CARGO_DEST && mof != MOF_SELL_DECOUPLED &&
					mof != MOF_COUPLE_BUY && mof != MOF_COUPLE_SEARCH) return CMD_ERROR;
			break;

		case OT_GOTO_DEPOT:
			/* Decoupling and collecting work at a depot too: an engine can put
			 * wagons down in the shed or fetch a rake stored there, with the
			 * same filters a station order has. What a depot order never has is
			 * "wait to couple" -- trains couple at stations, in the open, where
			 * the player can see it; the only thing to couple to in a depot is
			 * a rake of stored wagons. */
			if (mof != MOF_NON_STOP && mof != MOF_DEPOT_ACTION && mof != MOF_TURN_AROUND_DEPOT && mof != MOF_DECOUPLE && mof != MOF_DECOUPLE_COUNT && mof != MOF_DECOUPLE_WHOLE && mof != MOF_GOTO_COUPLE &&
					mof != MOF_COUPLE_LOAD && mof != MOF_COUPLE_CARGO && mof != MOF_COUPLE_COUNT && mof != MOF_COUPLE_FOUND &&
					mof != MOF_SELL_DECOUPLED && mof != MOF_COUPLE_BUY && mof != MOF_COUPLE_BUY_ON) return CMD_ERROR;
			break;

		case OT_GOTO_WAYPOINT:
			if (mof != MOF_NON_STOP && mof != MOF_HONK) return CMD_ERROR;
			break;

		case OT_CONDITIONAL:
			if (mof != MOF_COND_VARIABLE && mof != MOF_COND_COMPARATOR && mof != MOF_COND_VALUE && mof != MOF_COND_DESTINATION) return CMD_ERROR;
			break;

		default:
			return CMD_ERROR;
	}

	switch (mof) {
		default: NOT_REACHED();

		case MOF_NON_STOP: {
			if (!v->IsGroundVehicle()) return CMD_ERROR;

			OrderNonStopFlags nonstop_flags = static_cast<OrderNonStopFlags>(data);
			if (nonstop_flags == order->GetNonStopType()) return CMD_ERROR;

			/* Test for invalid flags. */
			nonstop_flags.Reset({OrderNonStopFlag::NonStop, OrderNonStopFlag::GoVia});
			if (nonstop_flags.Any()) return CMD_ERROR;
			break;
		}

		case MOF_STOP_LOCATION:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (data >= to_underlying(OrderStopLocation::End)) return CMD_ERROR;
			break;

		case MOF_UNLOAD: {
			if (order->GetNonStopType().Test(OrderNonStopFlag::GoVia)) return CMD_ERROR;

			OrderUnloadType unload_type = static_cast<OrderUnloadType>(data);
			if (unload_type == order->GetUnloadType()) return CMD_ERROR;

			/* Test for invalid types. */
			switch (unload_type) {
				case OrderUnloadType::UnloadIfPossible:
				case OrderUnloadType::Unload:
				case OrderUnloadType::Transfer:
				case OrderUnloadType::NoUnload:
					break;

				default: return CMD_ERROR;
			}
			break;
		}

		case MOF_LOAD: {
			if (order->GetNonStopType().Test(OrderNonStopFlag::GoVia)) return CMD_ERROR;

			OrderLoadType load_type = static_cast<OrderLoadType>(data);
			if (load_type == order->GetLoadType()) return CMD_ERROR;

			/* Test for invalid types. */
			switch (load_type) {
				case OrderLoadType::LoadIfPossible:
				case OrderLoadType::NoLoad:
					break;

				case OrderLoadType::FullLoad:
				case OrderLoadType::FullLoadAny:
					if (v->HasUnbunchingOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_FULL_LOAD);
					break;

				default: return CMD_ERROR;
			}
			break;
		}

		case MOF_DEPOT_ACTION: {
			OrderDepotAction depot_action = static_cast<OrderDepotAction>(data);
			if (depot_action >= OrderDepotAction::End) return CMD_ERROR;
			/* Check if we are allowed to add unbunching. We are always allowed to remove it. */
			if (depot_action == OrderDepotAction::Unbunch) {
				/* Only one unbunching order is allowed in a vehicle's orders. If this order already has an unbunching action, no error is needed. */
				if (v->HasUnbunchingOrder() && !order->GetDepotActionType().Test(OrderDepotActionFlag::Unbunch)) return CommandCost(STR_ERROR_UNBUNCHING_ONLY_ONE_ALLOWED);
				/* We don't allow unbunching if the vehicle has a conditional order. */
				if (v->HasConditionalOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_UNBUNCHING_CONDITIONAL);
				/* We don't allow unbunching if the vehicle has a full load order. */
				if (v->HasFullLoadOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_UNBUNCHING_FULL_LOAD);
			}
			break;
		}

		case MOF_COND_VARIABLE: {
			OrderConditionVariable cond_variable = static_cast<OrderConditionVariable>(data);
			if (cond_variable >= OrderConditionVariable::End) return CMD_ERROR;
			if ((cond_variable == OrderConditionVariable::DrivingBackwards || cond_variable == OrderConditionVariable::WagonCount ||
					cond_variable == OrderConditionVariable::TrainLength || cond_variable == OrderConditionVariable::NothingToCouple) &&
					v->type != VehicleType::Train) {
				return CMD_ERROR;
			}
			if (cond_variable == OrderConditionVariable::RoadVehiclesWaitingToBoard && v->type != VehicleType::Road) return CMD_ERROR;
			break;
		}

		case MOF_COND_COMPARATOR: {
			OrderConditionComparator cond_comparator = static_cast<OrderConditionComparator>(data);
			if (cond_comparator >= OrderConditionComparator::End) return CMD_ERROR;
			switch (order->GetConditionVariable()) {
				case OrderConditionVariable::Unconditionally: return CMD_ERROR;

				case OrderConditionVariable::RequiresService:
				case OrderConditionVariable::DrivingBackwards:
				case OrderConditionVariable::NothingToCouple:
					if (cond_comparator != OrderConditionComparator::IsTrue && cond_comparator != OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;

				default:
					if (cond_comparator == OrderConditionComparator::IsTrue || cond_comparator == OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;
			}
			break;
		}

		case MOF_COND_VALUE:
			switch (order->GetConditionVariable()) {
				case OrderConditionVariable::Unconditionally:
				case OrderConditionVariable::RequiresService:
				case OrderConditionVariable::DrivingBackwards:
				case OrderConditionVariable::NothingToCouple:
					return CMD_ERROR;

				case OrderConditionVariable::LoadPercentage:
				case OrderConditionVariable::Reliability:
				case OrderConditionVariable::MaxReliability:
					if (data > 100) return CMD_ERROR;
					break;

				default:
					if (data > 2047) return CMD_ERROR;
					break;
			}
			break;

		case MOF_COND_DESTINATION:
			if (data >= v->GetNumOrders()) return CMD_ERROR;
			break;

		case MOF_DECOUPLE:
			/* What may not be combined with leaving wagons here is asked of the
			 * switch, which is the thing that says whether the order decouples
			 * at all. The number beside it is just a number. */
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (data != 0 && (order->ShouldWaitForCouple() ||
					(order->ShouldGoToCouple() && !order->IsType(OT_GOTO_DEPOT)))) return CMD_ERROR;
			break;

		case MOF_DECOUPLE_COUNT:
			/* Not validated against the vehicle's current length: the
			 * order can be edited ahead of the consist changing, and an
			 * unreachable count is handled leniently (decoupling is
			 * simply skipped) at execution time in Vehicle::LeaveStation,
			 * rather than rejected here. */
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (data > UINT8_MAX) return CMD_ERROR;
			break;

		case MOF_DECOUPLE_WHOLE:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			break;

		case MOF_SELL_DECOUPLED:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			break;

		case MOF_COUPLE_BUY_ON:
			/* Nothing to buy until a wagon has been named. */
			if (v->type != VehicleType::Train || !order->IsType(OT_GOTO_DEPOT)) return CMD_ERROR;
			if (data != 0 && order->GetCoupleBuyEngine() == EngineID::Invalid()) return CMD_ERROR;
			break;

		case MOF_COUPLE_BUY: {
			/* Which type of wagon this order works with. A shed can go on to
			 * buy that type when it is short of it; a platform cannot -- there
			 * is nothing there to buy into -- so at a platform the same setting
			 * only says which type to couple. Either way it belongs to an order
			 * that is going somewhere to collect. */
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_DEPOT) && !order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			if (!order->ShouldGoToCouple()) return CMD_ERROR;
			if (data == EngineID::Invalid().base()) break; // letting go of the wagon names none
			if (data > EngineID::Invalid().base()) return CMD_ERROR;
			const Engine *e = Engine::GetIfValid(static_cast<EngineID>(data));
			if (e == nullptr || e->type != VehicleType::Train) return CMD_ERROR;
			/* A wagon, because what the order is short of is wagons. */
			if (e->VehInfo<RailVehicleInfo>().railveh_type != RailVehicleType::Wagon) return CMD_ERROR;
			if (!e->company_avail.Test(v->owner)) return CMD_ERROR;
			break;
		}

		case MOF_COUPLE_FOUND:
			/* Rakes are founded on platforms, in the open; a shed is a store. */
			if (v->type != VehicleType::Train || !order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			break;

		case MOF_COUPLE_SEARCH:
			/* A platform's question: in a shed the two readings come to the
			 * same thing (Order::couple_search). */
			if (v->type != VehicleType::Train || !order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			break;

		case MOF_COUPLE_MIN:
			/* A number on a depot order is how many to take out of the store
			 * (see the count filter); "at least" is a question about a rake
			 * standing whole at a platform. */
			if (v->type != VehicleType::Train || !order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			break;

		case MOF_COUPLE_MAX:
			/* Same reason "at least" is a station's question only: a number on
			 * a depot order is how many vehicles to take out of the store, not
			 * which ready-made rake to pick, so neither end of it means
			 * anything there. */
			if (v->type != VehicleType::Train || !order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			break;

		/* Waiting to be collected is the opposite of going to collect, and a
		 * train that is waiting does not decide how it leaves either --
		 * whoever couples to it brings the orders, and reversing out is one of
		 * them. Nor does it hand anything over on the way: waiting rules out
		 * everything else on the order. The buttons grey each other out, but
		 * the rule belongs here as well: greying is how it is shown, this is
		 * what makes it true.
		 *
		 * Putting wagons down and taking wagons on are opposites at a station,
		 * where they are two pieces of work at opposite ends of one stop and
		 * one order does one of them. In a depot they are not: the train
		 * stands whole and hidden on a single tile with the brake on, both
		 * halves are the same piece of consist surgery done at the same safe
		 * moment in the tick, and a shed is exactly where a train goes to
		 * leave one rake and pick up another. So a depot order may carry both,
		 * and does them in the order the player would: leave first, then
		 * collect. */
		case MOF_WAIT_COUPLE:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (data != 0 && (order->ShouldGoToCouple() || order->ShouldReverseOutOfStation() || order->ShouldDecoupleOnDeparture())) return CMD_ERROR;
			break;

		case MOF_GOTO_COUPLE:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (data != 0 && (order->ShouldWaitForCouple() ||
					(order->ShouldDecoupleOnDeparture() && !order->IsType(OT_GOTO_DEPOT)))) return CMD_ERROR;
			break;

		case MOF_TURN_AROUND_DEPOT:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_DEPOT)) return CMD_ERROR;
			break;

		case MOF_BOARD_MODE:
			/* Road vehicles only, at a station: the boarding happens at a road
			 * stop of a station that also has a platform, see road_on_rail.h. */
			if (v->type != VehicleType::Road) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			if (data >= to_underlying(OrderBoardMode::End)) return CMD_ERROR;
			break;

		case MOF_REVERSE_OUT:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			if (data != 0 && (order->ShouldWaitForCouple() || order->ShouldDecoupleOnDeparture())) return CMD_ERROR;
			break;

		case MOF_AUTO_DEPARTURE:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			/* Same company as reversing out. On a couple order it is honoured
			 * where reversing out is, at the conclusion of the coupling -- see
			 * ConcludeCoupleOrderInPlace(). */
			if (data != 0 && (order->ShouldWaitForCouple() || order->ShouldDecoupleOnDeparture())) return CMD_ERROR;
			break;

		case MOF_HONK:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_WAYPOINT)) return CMD_ERROR;
			break;

		/* The three filters on what a coupling order will collect. They only
		 * mean anything to an order that is going to collect something, and
		 * each is free to be set or left alone independently of the others. */
		case MOF_COUPLE_LOAD:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (data >= to_underlying(OrderCoupleLoad::End)) return CMD_ERROR;
			break;

		case MOF_COUPLE_CARGO: {
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (CargoType(data) == INVALID_CARGO) break; // "every cargo"; the wagon stays as it is
			if (CargoType(data) >= NUM_CARGO) return CMD_ERROR;
			/* With a wagon named, the cargo is narrowed to what that wagon can
			 * be fitted for -- the player's rule. The list the player picks
			 * from is built that way already (BuildCoupleCargoDropDown()), but
			 * the rule belongs here as well: the rig and a client on the far
			 * end of a network game both come through this door, and a pair
			 * that can never match anything is not worth storing. */
			const Engine *named = Engine::GetIfValid(order->GetCoupleBuyEngine());
			if (named == nullptr) break;
			if (CargoType(data) == _road_vehicle_cargo) {
				if (!CanCarryRoadVehicles(named)) return CMD_ERROR;
			} else if (!GetUnionOfArticulatedRefitMasks(order->GetCoupleBuyEngine(), true).Test(CargoType(data))) {
				return CMD_ERROR;
			}
			break;
		}

		case MOF_COUPLE_COUNT:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (data > UINT8_MAX) return CMD_ERROR;
			break;

		/* Where the cargo the dropped wagons are to load is bound. A station of
		 * ours that still exists, or nothing at all; the order does not have to
		 * be a decoupling one yet, because the button that sets this sits beside
		 * the one that switches decoupling on and the player may press them in
		 * either order. */
		case MOF_DECOUPLE_CARGO_DEST:
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			if (StationID(data) != StationID::Invalid()) {
				const Station *st = Station::GetIfValid(StationID(data));
				if (st == nullptr) return CMD_ERROR;
				if (st->owner != OWNER_NONE && st->owner != v->owner) return CMD_ERROR;
			}
			break;
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		switch (mof) {
			case MOF_NON_STOP:
				order->SetNonStopType(static_cast<OrderNonStopFlags>(data));
				if (order->GetNonStopType().Test(OrderNonStopFlag::GoVia)) {
					order->SetRefit(CARGO_NO_REFIT);
					order->SetLoadType(OrderLoadType::LoadIfPossible);
					order->SetUnloadType(OrderUnloadType::UnloadIfPossible);
				}
				break;

			case MOF_STOP_LOCATION:
				order->SetStopLocation(static_cast<OrderStopLocation>(data));
				break;

			case MOF_UNLOAD:
				order->SetUnloadType(static_cast<OrderUnloadType>(data));
				break;

			case MOF_LOAD:
				order->SetLoadType(static_cast<OrderLoadType>(data));
				if (order->GetLoadType() == OrderLoadType::NoLoad) order->SetRefit(CARGO_NO_REFIT);
				break;

			case MOF_DEPOT_ACTION: {
				switch (static_cast<OrderDepotAction>(data)) {
					case OrderDepotAction::AlwaysGo:
						order->SetDepotOrderType(order->GetDepotOrderType().Reset(OrderDepotTypeFlag::Service));
						order->SetDepotActionType(order->GetDepotActionType().Reset({OrderDepotActionFlag::Halt, OrderDepotActionFlag::Unbunch}));
						break;

					case OrderDepotAction::Service:
						order->SetDepotOrderType(order->GetDepotOrderType().Set(OrderDepotTypeFlag::Service));
						order->SetDepotActionType(order->GetDepotActionType().Reset({OrderDepotActionFlag::Halt, OrderDepotActionFlag::Unbunch}));
						order->SetRefit(CARGO_NO_REFIT);
						break;

					case OrderDepotAction::Stop:
						order->SetDepotOrderType(order->GetDepotOrderType().Reset(OrderDepotTypeFlag::Service));
						order->SetDepotActionType(order->GetDepotActionType().Set(OrderDepotActionFlag::Halt).Reset(OrderDepotActionFlag::Unbunch));
						order->SetRefit(CARGO_NO_REFIT);
						break;

					case OrderDepotAction::Unbunch:
						order->SetDepotOrderType(order->GetDepotOrderType().Reset(OrderDepotTypeFlag::Service));
						order->SetDepotActionType(order->GetDepotActionType().Reset(OrderDepotActionFlag::Halt).Set(OrderDepotActionFlag::Unbunch));
						break;

					default:
						NOT_REACHED();
				}
				break;
			}

			case MOF_COND_VARIABLE: {
				order->SetConditionVariable((OrderConditionVariable)data);

				OrderConditionComparator occ = order->GetConditionComparator();
				switch (order->GetConditionVariable()) {
					case OrderConditionVariable::Unconditionally:
						order->SetConditionComparator(OrderConditionComparator::Equal);
						order->SetConditionValue(0);
						break;

					case OrderConditionVariable::RequiresService:
					case OrderConditionVariable::DrivingBackwards:
					case OrderConditionVariable::NothingToCouple:
						if (occ != OrderConditionComparator::IsTrue && occ != OrderConditionComparator::IsFalse) order->SetConditionComparator(OrderConditionComparator::IsTrue);
						order->SetConditionValue(0);
						break;

					case OrderConditionVariable::LoadPercentage:
					case OrderConditionVariable::Reliability:
					case OrderConditionVariable::MaxReliability:
						if (order->GetConditionValue() > 100) order->SetConditionValue(100);
						[[fallthrough]];

					default:
						if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) order->SetConditionComparator(OrderConditionComparator::Equal);
						break;
				}
				break;
			}

			case MOF_COND_COMPARATOR:
				order->SetConditionComparator((OrderConditionComparator)data);
				break;

			case MOF_COND_VALUE:
				order->SetConditionValue(data);
				break;

			case MOF_COND_DESTINATION:
				order->SetConditionSkipToOrder(data);
				break;

			case MOF_DECOUPLE:
				order->SetDecouple(data != 0);
				break;

			case MOF_DECOUPLE_COUNT:
				order->SetDecoupleCount(static_cast<uint8_t>(data));
				break;

			case MOF_DECOUPLE_WHOLE:
				order->SetDecoupleWholeTrain(data != 0);
				break;

			case MOF_COUPLE_BUY: {
				/* Naming a wagon says which type this order couples, and
				 * nothing more: buying it is a second choice, "Koupit" in the
				 * list, switched on by the player (MOF_COUPLE_BUY_ON). The
				 * player's rule -- he picks a type to say "couple this one",
				 * and a pick that went on to buy it as well bought wagons he
				 * never asked for. Letting go of it leaves the order with no
				 * wagon of its own, so there is nothing to buy either. */
				EngineID chosen = static_cast<EngineID>(data);
				order->SetCoupleBuyEngine(chosen);
				order->SetBuyWagons(false);
				/* And the cargo filter goes, for the reason given at
				 * MOF_COUPLE_CARGO: the two say different things and are meant
				 * to be said together -- this model, carrying that cargo. What
				 * the model cannot carry is dropped, because a filter nothing
				 * can ever meet is worse than no filter; and the list the
				 * model was picked from opened filtered to the cargo that was
				 * set, so in the ordinary way round there is nothing to drop. */
				if (chosen != EngineID::Invalid() && IsValidCargoType(order->GetCoupleCargo())) {
					const Engine *e = Engine::GetIfValid(chosen);
					bool carries = e != nullptr && (order->GetCoupleCargo() == _road_vehicle_cargo
							? CanCarryRoadVehicles(e)
							: GetUnionOfArticulatedRefitMasks(chosen, true).Test(order->GetCoupleCargo()));
					if (!carries) order->SetCoupleCargo(INVALID_CARGO);
				}
				/* The cargo a bought model is bought with is written in when
				 * buying is switched on (MOF_COUPLE_BUY_ON), not here: a pick
				 * buys nothing.
				 *
				 * And letting the model go takes the cargo with it: the cargo
				 * may have been written in for the model's buying, and one left
				 * standing after the model is gone would filter by something
				 * nobody picked. The other way round no longer holds: "every
				 * cargo" leaves the type alone (MOF_COUPLE_CARGO). */
				if (chosen == EngineID::Invalid()) order->SetCoupleCargo(INVALID_CARGO);
				break;
			}

			case MOF_COUPLE_SEARCH:
				/* Founding stays on beside it, on purpose: searching the rakes
				 * and finding nothing is exactly when a founding order founds
				 * one. Searching only changes which rake counts as one to
				 * couple to; what to do when there is none is founding's
				 * question, and it keeps its answer. */
				order->SetSearchInRake(data != 0);
				break;

			case MOF_COUPLE_BUY_ON:
				/* Buying off, wagon kept: from here the wagon says which ones
				 * this order will couple and nothing is bought -- the yard
				 * bought its wagons once and collects its own from now on. */
				order->SetBuyWagons(data != 0);
				/* And back on from the list, with "every cargo" standing: the
				 * wagon's own first cargo is written in, as when the wagon is
				 * named to be bought (MOF_COUPLE_BUY) -- whatever is bought has
				 * a cargo, and the cargo list is the wagon's already. */
				if (data != 0 && !IsValidCargoType(order->GetCoupleCargo())) {
					const Engine *e = Engine::GetIfValid(order->GetCoupleBuyEngine());
					if (e != nullptr) {
						CargoType first = e->GetDefaultCargoType();
						if (IsValidCargoType(first)) order->SetCoupleCargo(first);
					}
				}
				break;

			case MOF_SELL_DECOUPLED:
				order->SetSellDecoupled(data != 0);
				/* Wagons that are being sold are not being left for anybody,
				 * so where their cargo was bound stops meaning anything.
				 * Cleared rather than left set, so the order line does not go
				 * on saying it is putting a rake down for a station it is not
				 * putting anything down for. */
				if (data != 0) order->SetDecoupleCargoDest(StationID::Invalid());
				break;

			case MOF_COUPLE_FOUND:
				/* Founding reads the number as the rake's final size, which is
				 * the one thing "at least" cannot mean, so that one goes up.
				 * "At most" is left alone: it says the same thing founding
				 * implies, and a player who wants both may have both. */
				order->SetFoundRake(data != 0);
				if (data != 0) order->SetCoupleCountMinimum(false);
				break;

			case MOF_COUPLE_MIN:
				/* The two ends of the same number; only one of them at a time. */
				order->SetCoupleCountMinimum(data != 0);
				if (data != 0) {
					order->SetCoupleCountMaximum(false);
					order->SetFoundRake(false);
				}
				break;

			case MOF_COUPLE_MAX:
				order->SetCoupleCountMaximum(data != 0);
				if (data != 0) order->SetCoupleCountMinimum(false);
				break;

			case MOF_WAIT_COUPLE:
				order->SetWaitForCouple(data != 0);
				break;

			case MOF_BOARD_MODE:
				/* Four ways of getting carried on, and none, in one field:
				 * picking one is picking one. */
				order->SetBoardMode(static_cast<OrderBoardMode>(data));
				/* Boarding a train is not a cargo stop, the same way collecting
				 * wagons is not: the vehicle drives onto the platform's road
				 * stop and waits for its train, and what it carries stays
				 * aboard. Filled in as "no load, no unload" while the order
				 * boards, and put back when it stops boarding. */
				if (order->ShouldBoardAtStation()) {
					order->SetLoadType(OrderLoadType::NoLoad);
					order->SetUnloadType(OrderUnloadType::NoUnload);
				} else {
					order->SetLoadType(OrderLoadType::LoadIfPossible);
					order->SetUnloadType(OrderUnloadType::UnloadIfPossible);
				}
				break;

			case MOF_GOTO_COUPLE:
				order->SetGoToCouple(data != 0);
				/* A collecting run is not a cargo stop: the wagons come loaded
				 * or empty per the couple filter, and the engine couples and
				 * goes -- it neither loads nor unloads anything here. The
				 * vanilla load buttons are therefore filled in as "no load, no
				 * unload" the moment the order becomes a couple order (and the
				 * window greys them out), and put back to their defaults the
				 * moment it stops being one -- what fills itself in has to
				 * take itself back out. */
				if (order->IsType(OT_GOTO_STATION)) {
					if (data != 0) {
						order->SetLoadType(OrderLoadType::NoLoad);
						order->SetUnloadType(OrderUnloadType::NoUnload);
					} else {
						order->SetLoadType(OrderLoadType::LoadIfPossible);
						order->SetUnloadType(OrderUnloadType::UnloadIfPossible);
					}
				}
				break;

			case MOF_TURN_AROUND_DEPOT:
				order->SetTurnAroundInDepot(data != 0);
				break;

			case MOF_REVERSE_OUT:
				order->SetReverseOutOfStation(data != 0);
				/* One answer to "which way out" at a time. */
				if (data != 0) order->SetAutomaticDeparture(false);
				break;

			case MOF_AUTO_DEPARTURE:
				order->SetAutomaticDeparture(data != 0);
				if (data != 0) order->SetReverseOutOfStation(false);
				break;

			case MOF_HONK:
				order->SetHonk(data != 0);
				break;

			case MOF_COUPLE_LOAD:
				order->SetCoupleLoad(static_cast<OrderCoupleLoad>(data));
				break;

			case MOF_COUPLE_CARGO:
				/* The cargo is the cargo and nothing else: "every cargo" leaves
				 * the named wagon exactly where it is, bought or not. It used to
				 * let go of the wagon on a buying order, and the list said so
				 * ("lets the wagon go") on every order with a wagon named -- the
				 * player read that on a plain type filter, where it was not even
				 * true. His rule since: the cargo does not reach into the type,
				 * keep it simple. The type goes with the type button. */
				order->SetCoupleCargo(CargoType(data));
				break;

			case MOF_COUPLE_COUNT:
				order->SetCoupleCount(static_cast<uint8_t>(data));
				break;

			case MOF_DECOUPLE_CARGO_DEST:
				order->SetDecoupleCargoDest(StationID(data));
				break;

			default: NOT_REACHED();
		}

		/* Update the windows and full load flags, also for vehicles that share the same order list */
		Vehicle *u = v->FirstShared();
		DeleteOrderWarnings(u);
		for (; u != nullptr; u = u->NextShared()) {
			/* Toggle u->current_order "Full load" flag if it changed.
			 * However, as the same flag is used for depot orders, check
			 * whether we are not going to a depot as there are three
			 * cases where the full load flag can be active and only
			 * one case where the flag is used for depot orders. In the
			 * other cases for the OrderType the flags are not used,
			 * so do not care and those orders should not be active
			 * when this function is called.
			 */
			if (sel_ord == u->cur_real_order_index &&
					(u->current_order.IsType(OT_GOTO_STATION) || u->current_order.IsType(OT_LOADING)) &&
					u->current_order.GetLoadType() != order->GetLoadType()) {
				u->current_order.SetLoadType(order->GetLoadType());
			}

			/* The order just edited may be the one the vehicle is carrying out
			 * right now, and the coupling flags are read off current_order at
			 * the moment it arrives -- not off the order list. Keep the live
			 * copy in step, so a flag toggled while the train is already on
			 * its way still takes effect on this trip rather than the next
			 * one. See FEATURE_DESIGN_COUPLING_TOW.md. */
			if (sel_ord == u->cur_real_order_index && u->type == VehicleType::Train) {
				/* Whether the description of what to collect has changed. Asked
				 * before anything is copied over, because the copy is what the
				 * question is about. */
				/* Every part of the description, not the first four of it. The
				 * readings of the number, the founding, the model and the way
				 * the filters are asked were left out of this copy, so a train
				 * already waiting on the order went on reading the old ones:
				 * told "at least one" instead of "at least ninety-nine" it
				 * stood there wanting ninety-nine until the order came round
				 * again, and a probe reading the order list said it would go. */
				bool wanted_changed = u->current_order.ShouldGoToCouple() != order->ShouldGoToCouple() ||
						u->current_order.GetCoupleLoad() != order->GetCoupleLoad() ||
						u->current_order.GetCoupleCargo() != order->GetCoupleCargo() ||
						u->current_order.GetCoupleCount() != order->GetCoupleCount() ||
						u->current_order.IsCoupleCountMinimum() != order->IsCoupleCountMinimum() ||
						u->current_order.IsCoupleCountMaximum() != order->IsCoupleCountMaximum() ||
						u->current_order.ShouldFoundRake() != order->ShouldFoundRake() ||
						u->current_order.GetCoupleBuyEngine() != order->GetCoupleBuyEngine() ||
						u->current_order.ShouldBuyWagons() != order->ShouldBuyWagons() ||
						u->current_order.ShouldSearchInRake() != order->ShouldSearchInRake();
				auto copy_description = [&]() {
					u->current_order.SetCoupleLoad(order->GetCoupleLoad());
					u->current_order.SetCoupleCargo(order->GetCoupleCargo());
					u->current_order.SetCoupleCount(order->GetCoupleCount());
					u->current_order.SetCoupleCountMinimum(order->IsCoupleCountMinimum());
					u->current_order.SetCoupleCountMaximum(order->IsCoupleCountMaximum());
					u->current_order.SetFoundRake(order->ShouldFoundRake());
					u->current_order.SetCoupleBuyEngine(order->GetCoupleBuyEngine());
					u->current_order.SetBuyWagons(order->ShouldBuyWagons());
					u->current_order.SetSearchInRake(order->ShouldSearchInRake());
				};

				if (u->current_order.IsType(OT_GOTO_DEPOT) && order->IsType(OT_GOTO_DEPOT)) {
					u->current_order.SetTurnAroundInDepot(order->ShouldTurnAroundInDepot());
					/* And the collecting half of a depot order, for the same
					 * reason as the station one below -- which it did not have,
					 * and the hole showed: a train standing in a shed waiting
					 * for wagons its filter does not match went on waiting for
					 * ever after the filter was put right, because the filter it
					 * was reading was the copy taken when the order came up.
					 * Nothing said so, because from outside a train waiting for
					 * the wrong thing and a train waiting for the right thing
					 * that is not there look identical. */
					u->current_order.SetDecouple(order->ShouldDecoupleOnDeparture());
					u->current_order.SetDecoupleCount(order->GetDecoupleCount());
					u->current_order.SetGoToCouple(order->ShouldGoToCouple());
					copy_description();
				} else if ((u->current_order.IsType(OT_GOTO_STATION) || u->current_order.IsType(OT_LOADING)) && order->IsType(OT_GOTO_STATION)) {
					u->current_order.SetDecouple(order->ShouldDecoupleOnDeparture());
					u->current_order.SetDecoupleCount(order->GetDecoupleCount());
					u->current_order.SetWaitForCouple(order->ShouldWaitForCouple());
					u->current_order.SetGoToCouple(order->ShouldGoToCouple());
					u->current_order.SetReverseOutOfStation(order->ShouldReverseOutOfStation());
					u->current_order.SetAutomaticDeparture(order->ShouldDepartAutomatically());
					/* The couple toggle rewrites the order's load and unload;
					 * the live copy has to follow or the trip already under way
					 * still loads. */
					u->current_order.SetUnloadType(order->GetUnloadType());
					copy_description();
				}

				/* A rake already spoken for was chosen against the old
				 * description, so it is let go and the choice made again. The
				 * filter says what to fetch; change it and the answer has to be
				 * worked out afresh, or the train goes on fetching what the
				 * player has just told it not to. */
				Train *t = Train::From(u);
				if (wanted_changed && t->couple_target != VehicleID::Invalid()) {
					Train *claimed = Train::GetIfValid(t->couple_target);
					if (claimed != nullptr && claimed->couple_claim == t->index) {
						claimed->couple_claim = VehicleID::Invalid();
						MarkCoupleClaimChanged(claimed);
					}
					t->couple_target = VehicleID::Invalid();
				}
			}

			/* Unbunching data is no longer valid. */
			u->ResetDepotUnbunching();

			InvalidateVehicleOrder(u, VIWD_MODIFY_ORDERS);
		}
	}

	return CommandCost();
}

/**
 * Check if an aircraft has enough range for an order list.
 * @param v_new Aircraft to check.
 * @param v_order Vehicle currently holding the order list.
 * @return True if the aircraft has enough range for the orders, false otherwise.
 */
static bool CheckAircraftOrderDistance(const Aircraft *v_new, const Vehicle *v_order)
{
	if (v_new->acache.cached_max_range == 0) return true;
	if (v_order->GetNumOrders() == 0) return true;

	const OrderList &orderlist = *v_order->orders;
	auto orders = orderlist.GetOrders();

	/* Iterate over all orders to check the distance between all
	 * 'goto' orders and their respective next order (of any type). */
	for (VehicleOrderID cur = 0; cur < orderlist.GetNumOrders(); ++cur) {
		switch (orders[cur].GetType()) {
			case OT_GOTO_STATION:
			case OT_GOTO_DEPOT:
			case OT_GOTO_WAYPOINT:
				/* If we don't have a next order, we've reached the end and must check the first order instead. */
				if (GetOrderDistance(cur, orderlist.GetNext(cur), v_order) > v_new->acache.cached_max_range_sqr) return false;
				break;

			default: break;
		}
	}

	return true;
}

/**
 * Clone/share/copy an order-list of another vehicle.
 * @param flags operation to perform
 * @param action action to perform
 * @param veh_dst destination vehicle to clone orders to
 * @param veh_src source vehicle to clone orders from, if any (none for CO_UNSHARE)
 * @return the cost of this operation or an error
 */
CommandCost CmdCloneOrder(DoCommandFlags flags, CloneOptions action, VehicleID veh_dst, VehicleID veh_src)
{
	Vehicle *dst = Vehicle::GetIfValid(veh_dst);
	if (dst == nullptr || !IsCompanyBuildableVehicleType(dst) || !dst->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(dst->owner);
	if (ret.Failed()) return ret;

	switch (action) {
		case CO_SHARE: {
			Vehicle *src = Vehicle::GetIfValid(veh_src);

			/* Sanity checks */
			if (src == nullptr || !IsCompanyBuildableVehicleType(src) || !src->IsPrimaryVehicle() || dst->type != src->type || dst == src) return CMD_ERROR;

			ret = CheckOwnership(src->owner);
			if (ret.Failed()) return ret;

			/* Trucks can't share orders with busses (and visa versa) */
			if (src->type == VehicleType::Road && RoadVehicle::From(src)->IsBus() != RoadVehicle::From(dst)->IsBus()) {
				return CMD_ERROR;
			}

			/* Is the vehicle already in the shared list? */
			if (src->FirstShared() == dst->FirstShared()) return CMD_ERROR;

			for (const Order &order : src->Orders()) {
				if (!OrderGoesToStation(dst, order)) continue;

				/* Allow copying unreachable destinations if they were already unreachable for the source.
				 * This is basically to allow cloning / autorenewing / autoreplacing vehicles, while the stations
				 * are temporarily invalid due to reconstruction. */
				const Station *st = Station::Get(order.GetDestination().ToStationID());
				if (CanVehicleUseStation(src, st) && !CanVehicleUseStation(dst, st)) {
					return CommandCost(STR_ERROR_CAN_T_COPY_SHARE_ORDER, GetVehicleCannotUseStationReason(dst, st));
				}
			}

			/* Check for aircraft range limits. */
			if (dst->type == VehicleType::Aircraft && !CheckAircraftOrderDistance(Aircraft::From(dst), src)) {
				return CommandCost(STR_ERROR_AIRCRAFT_NOT_ENOUGH_RANGE);
			}

			if (src->orders == nullptr && !OrderList::CanAllocateItem()) {
				return CommandCost(STR_ERROR_NO_MORE_SPACE_FOR_ORDERS);
			}

			if (flags.Test(DoCommandFlag::Execute)) {
				/* If the destination vehicle had a OrderList, destroy it.
				 * We only reset the order indices, if the new orders are obviously different.
				 * (We mainly do this to keep the order indices valid and in range.) */
				DeleteVehicleOrders(dst, false, dst->GetNumOrders() != src->GetNumOrders());

				dst->orders = src->orders;

				/* Link this vehicle in the shared-list */
				dst->AddToShared(src);

				InvalidateVehicleOrder(dst, VIWD_REMOVE_ALL_ORDERS);
				InvalidateVehicleOrder(src, VIWD_MODIFY_ORDERS);

				InvalidateWindowClassesData(GetWindowClassForVehicleType(dst->type), 0);
			}
			break;
		}

		case CO_COPY: {
			Vehicle *src = Vehicle::GetIfValid(veh_src);

			/* Sanity checks */
			if (src == nullptr || !IsCompanyBuildableVehicleType(src) || !src->IsPrimaryVehicle() || dst->type != src->type || dst == src) return CMD_ERROR;

			ret = CheckOwnership(src->owner);
			if (ret.Failed()) return ret;

			/* Trucks can't copy all the orders from busses (and visa versa),
			 * and neither can helicopters and aircraft. */
			for (const Order &order : src->Orders()) {
				if (!OrderGoesToStation(dst, order)) continue;
				Station *st = Station::Get(order.GetDestination().ToStationID());
				if (!CanVehicleUseStation(dst, st)) {
					return CommandCost(STR_ERROR_CAN_T_COPY_SHARE_ORDER, GetVehicleCannotUseStationReason(dst, st));
				}
			}

			/* Check for aircraft range limits. */
			if (dst->type == VehicleType::Aircraft && !CheckAircraftOrderDistance(Aircraft::From(dst), src)) {
				return CommandCost(STR_ERROR_AIRCRAFT_NOT_ENOUGH_RANGE);
			}

			/* make sure there are orders available */
			if (!OrderList::CanAllocateItem()) {
				return CommandCost(STR_ERROR_NO_MORE_SPACE_FOR_ORDERS);
			}

			if (flags.Test(DoCommandFlag::Execute)) {
				/* If the destination vehicle had an order list, destroy the chain but keep the OrderList.
				 * We only reset the order indices, if the new orders are obviously different.
				 * (We mainly do this to keep the order indices valid and in range.) */
				DeleteVehicleOrders(dst, true, dst->GetNumOrders() != src->GetNumOrders());

				std::vector<Order> dst_orders;
				for (const Order &order : src->Orders()) {
					dst_orders.emplace_back(order);
				}

				if (dst->orders != nullptr) {
					assert(dst->orders->GetNumOrders() == 0);
					assert(!dst->orders->IsShared());
					delete dst->orders;
				}

				assert(OrderList::CanAllocateItem());
				dst->orders = OrderList::Create(std::move(dst_orders), dst);

				InvalidateVehicleOrder(dst, VIWD_REMOVE_ALL_ORDERS);

				InvalidateWindowClassesData(GetWindowClassForVehicleType(dst->type), 0);
			}
			break;
		}

		case CO_UNSHARE: return DecloneOrder(dst, flags);
		default: return CMD_ERROR;
	}

	return CommandCost();
}

/**
 * Add/remove refit orders from an order
 * @param flags operation to perform
 * @param veh VehicleIndex of the vehicle having the order
 * @param order_number number of order to modify
 * @param cargo CargoType
 * @return the cost of this operation or an error
 */
CommandCost CmdOrderRefit(DoCommandFlags flags, VehicleID veh, VehicleOrderID order_number, CargoType cargo)
{
	if (cargo >= NUM_CARGO && cargo != CARGO_NO_REFIT && cargo != CARGO_AUTO_REFIT) return CMD_ERROR;

	const Vehicle *v = Vehicle::GetIfValid(veh);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;

	Order *order = v->GetOrder(order_number);
	if (order == nullptr) return CMD_ERROR;

	if (!order->IsType(OT_GOTO_DEPOT) && !order->IsType(OT_GOTO_STATION)) return CMD_ERROR;

	/* Automatic refit cargo is only supported for goto station orders. */
	if (cargo == CARGO_AUTO_REFIT && !order->IsType(OT_GOTO_STATION)) return CMD_ERROR;

	if (order->GetLoadType() == OrderLoadType::NoLoad) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		order->SetRefit(cargo);

		/* Make the depot order an 'always go' order. */
		if (cargo != CARGO_NO_REFIT && order->IsType(OT_GOTO_DEPOT)) {
			order->SetDepotOrderType(order->GetDepotOrderType().Reset(OrderDepotTypeFlag::Service));
			order->SetDepotActionType(order->GetDepotActionType().Reset(OrderDepotActionFlag::Halt));
		}

		for (Vehicle *u = v->FirstShared(); u != nullptr; u = u->NextShared()) {
			/* Update any possible open window of the vehicle */
			InvalidateVehicleOrder(u, VIWD_MODIFY_ORDERS);

			/* If the vehicle has already got the order to modify as the current order, then update the current order as well */
			if (u->cur_real_order_index == order_number && (!order->IsType(OT_GOTO_DEPOT) || u->current_order.GetDepotOrderType().Test(OrderDepotTypeFlag::PartOfOrders))) {
				u->current_order.SetRefit(cargo);
			}
		}
	}

	return CommandCost();
}


/**
 * Check the orders of a vehicle, to see if there are invalid orders and stuff
 * @param v The vehicle to check.
 */
void CheckOrders(const Vehicle *v)
{
	/* Does the user want us to check things? */
	if (_settings_client.gui.order_review_system == OrderReviewSystem::Off) return;

	/* Ignore crashed vehicles. */
	if (v->vehstatus.Test(VehState::Crashed)) return;

	/* Maybe ignore stopped vehicles. */
	if (_settings_client.gui.order_review_system == OrderReviewSystem::ExcludeStopped && v->vehstatus.Test(VehState::Stopped)) return;

	/* Do nothing if we're not the first vehicle in a share-chain. */
	if (v->FirstShared() != v) return;

	/* And nothing at all for a vehicle whose orders use the coupling, the
	 * decoupling or the riding this build added.
	 *
	 * The review is vanilla's and it reads an order list the vanilla way: a
	 * station named twice is a mistake, a list that ends where it begins is a
	 * mistake. Neither holds here. A train that drops wagons at a station and
	 * comes back for them names it twice on purpose; a shunter's list begins
	 * and ends in the same place because that is its whole job. The player's
	 * word for it was that we cannot judge order lists we did not invent --
	 * and he is right: every warning this gave him was wrong, and a warning
	 * that is always wrong teaches a player to stop reading warnings.
	 *
	 * A list with none of our orders in it is still reviewed, exactly as
	 * before: there the vanilla reading is the right one. */
	for (const Order &o : v->Orders()) {
		if (o.ShouldGoToCouple() || o.ShouldWaitForCouple() || o.ShouldDecoupleOnDeparture() || o.ShouldBoardAtStation()) return;
	}

	/* Nor for a rescue engine, which has no orders on purpose. It waits in its
	 * shed until something goes wrong and then drives to wherever that was;
	 * where it goes is never written down in advance, because nobody knows it
	 * in advance. The review saw an empty list and said the one thing it says
	 * about empty lists -- "too few orders" -- at a train that is doing exactly
	 * what it was told to do. The player's report: "vlak 3 je odtahovka,
	 * odtahovka nema prikazy". Same for a train the player has sold: it is not
	 * going anywhere by itself either, and there is nothing he could do about a
	 * warning at it. */
	if (v->type == VehicleType::Train) {
		const Train *t = Train::From(v);
		if (t->vehicle_flags.Test(VehicleFlag::RescueEngine) || t->IsSoldForScrap()) return;
	}

	/* Only check every 20 days, so that we don't flood the message log */
	if (v->owner == _local_company && v->day_counter % 20 == 0) {
		StringID message = INVALID_STRING_ID;

		/* Check the order list */
		int n_st = 0;

		for (const Order &order : v->Orders()) {
			/* Dummy order? */
			if (order.IsType(OT_DUMMY)) {
				message = STR_NEWS_VEHICLE_HAS_VOID_ORDER;
				break;
			}
			/* Does station have a load-bay for this vehicle? */
			if (order.IsType(OT_GOTO_STATION)) {
				const Station *st = Station::Get(order.GetDestination().ToStationID());

				n_st++;
				if (!CanVehicleUseStation(v, st)) {
					message = STR_NEWS_VEHICLE_HAS_INVALID_ENTRY;
				} else if (v->type == VehicleType::Aircraft &&
							(AircraftVehInfo(v->engine_type)->subtype & AIR_FAST) &&
							st->airport.GetFTA()->flags.Test(AirportFTAClass::Flag::ShortStrip) &&
							!_cheats.no_jetcrash.value &&
							message == INVALID_STRING_ID) {
					message = STR_NEWS_PLANE_USES_TOO_SHORT_RUNWAY;
				}
			}
		}

		/* Check if the last and the first order are the same */
		if (v->GetNumOrders() > 1) {
			auto orders = v->Orders();

			/* Asked as the player wrote it, not as the order machinery reads
			 * it: a list that begins "go here and couple" and ends "go here"
			 * is two different orders, however alike they look. */
			if (orders.front().EqualsAsWritten(orders.back())) {
				message = STR_NEWS_VEHICLE_HAS_DUPLICATE_ENTRY;
			}
		}

		/* Do we only have 1 station in our order list? */
		if (n_st < 2 && message == INVALID_STRING_ID) message = STR_NEWS_VEHICLE_HAS_TOO_FEW_ORDERS;

#ifdef WITH_ASSERT
		if (v->orders != nullptr) v->orders->DebugCheckSanity();
#endif

		/* We don't have a problem */
		if (message == INVALID_STRING_ID) return;

		AddVehicleAdviceNewsItem(AdviceType::Order, GetEncodedString(message, v->index), v->index);
	}
}

/**
 * Removes an order from all vehicles. Triggers when, say, a station is removed.
 * @param type The type of the order (OT_GOTO_[STATION|DEPOT|WAYPOINT]).
 * @param destination The destination. Can be a StationID, DepotID or WaypointID.
 * @param hangar Only used for airports in the destination.
 *               When false, remove airport and hangar orders.
 *               When true, remove either airport or hangar order.
 */
void RemoveOrderFromAllVehicles(OrderType type, DestinationID destination, bool hangar)
{
	/* Aircraft have StationIDs for depot orders and never use DepotIDs
	 * This fact is handled specially below
	 */

	/* Go through all vehicles */
	for (Vehicle *v : Vehicle::Iterate()) {
		if ((v->type == VehicleType::Aircraft && v->current_order.IsType(OT_GOTO_DEPOT) && !hangar ? OT_GOTO_STATION : v->current_order.GetType()) == type &&
				(!hangar || v->type == VehicleType::Aircraft) && v->current_order.GetDestination() == destination) {
			v->current_order.MakeDummy();
			InvalidateWindowData(WindowClass::VehicleView, v->index);
		}

		if (v->orders == nullptr) continue;

		/* Clear the order from the order-list */
		for (VehicleOrderID id = 0, next_id = 0; id < v->GetNumOrders(); id = next_id) {
			next_id = id + 1;
			Order *order = v->orders->GetOrderAt(id);
			OrderType ot = order->GetType();
			if (ot == OT_GOTO_DEPOT && order->GetDepotActionType().Test(OrderDepotActionFlag::NearestDepot)) continue;
			if (ot == OT_GOTO_DEPOT && hangar && v->type != VehicleType::Aircraft) continue; // Not an aircraft? Can't have a hangar order.
			if (ot == OT_IMPLICIT || (v->type == VehicleType::Aircraft && ot == OT_GOTO_DEPOT && !hangar)) ot = OT_GOTO_STATION;
			if (ot == type && order->GetDestination() == destination) {
				/* We want to clear implicit orders, but we don't want to make them
				 * dummy orders. They should just vanish. Also check the actual order
				 * type as ot is currently OT_GOTO_STATION. */
				if (order->IsType(OT_IMPLICIT)) {
					DeleteOrder(v, id);
					next_id = id;
					continue;
				}

				/* Clear wait time */
				v->orders->UpdateTotalDuration(-order->GetWaitTime());
				if (order->IsWaitTimetabled()) {
					v->orders->UpdateTimetableDuration(-order->GetTimetabledWait());
					order->SetWaitTimetabled(false);
				}
				order->SetWaitTime(0);

				/* Clear order, preserving travel time */
				bool travel_timetabled = order->IsTravelTimetabled();
				order->MakeDummy();
				order->SetTravelTimetabled(travel_timetabled);

				for (const Vehicle *w = v->FirstShared(); w != nullptr; w = w->NextShared()) {
					/* In GUI, simulate by removing the order and adding it back */
					InvalidateVehicleOrder(w, id | (INVALID_VEH_ORDER_ID << 8));
					InvalidateVehicleOrder(w, (INVALID_VEH_ORDER_ID << 8) | id);
				}
			}
		}
	}

	OrderBackup::RemoveOrder(type, destination, hangar);
}

/**
 * Checks if a vehicle has a depot in its order list.
 * @return True iff at least one order is a depot order.
 */
bool Vehicle::HasDepotOrder() const
{
	return std::ranges::any_of(this->Orders(), [](const Order &order) { return order.IsType(OT_GOTO_DEPOT); });
}

/**
 * Delete all orders from a vehicle
 * @param v                   Vehicle whose orders to reset
 * @param keep_orderlist      If true, do not free the order list, only empty it.
 * @param reset_order_indices If true, reset cur_implicit_order_index and cur_real_order_index
 *                            and cancel the current full load order (if the vehicle is loading).
 *                            If false, _you_ have to make sure the order indices are valid after
 *                            your messing with them!
 */
void DeleteVehicleOrders(Vehicle *v, bool keep_orderlist, bool reset_order_indices)
{
	DeleteOrderWarnings(v);

	if (v->IsOrderListShared()) {
		/* Remove ourself from the shared order list. */
		v->RemoveFromShared();
		v->orders = nullptr;
	} else if (v->orders != nullptr) {
		/* Remove the orders */
		v->orders->FreeChain(keep_orderlist);
		if (!keep_orderlist) v->orders = nullptr;
	}

	/* Unbunching data is no longer valid. */
	v->ResetDepotUnbunching();

	if (reset_order_indices) {
		v->cur_implicit_order_index = v->cur_real_order_index = 0;
		if (v->current_order.IsType(OT_LOADING)) {
			CancelLoadingDueToDeletedOrder(v);
		}
	}
}

/**
 * Clamp the service interval to the correct min/max. The actual min/max values
 * depend on whether it's in days, minutes, or percent.
 * @param interval The proposed service interval.
 * @param ispercent Whether the interval is a percent.
 * @return The service interval clamped to use the chosen units.
 */
uint16_t GetServiceIntervalClamped(int interval, bool ispercent)
{
	/* Service intervals are in percents. */
	if (ispercent) return Clamp(interval, MIN_SERVINT_PERCENT, MAX_SERVINT_PERCENT);

	/* Service intervals are in minutes. */
	if (TimerGameEconomy::UsingWallclockUnits(_game_mode == GameMode::Menu)) return Clamp(interval, MIN_SERVINT_MINUTES, MAX_SERVINT_MINUTES);

	/* Service intervals are in days. */
	return Clamp(interval, MIN_SERVINT_DAYS, MAX_SERVINT_DAYS);
}

/**
 *
 * Check if a vehicle has any valid orders.
 * @param v The vehicle to check.
 * @return \c false iff there are no valid orders.
 * @note Conditional orders are not considered valid destination orders
 */
static bool CheckForValidOrders(const Vehicle *v)
{
	/* Check if vehicle has any valid orders.
	 * Function is only called for aircraft, no type check needed. */
	return std::ranges::any_of(v->Orders(), [](const Order &order) {
		return order.IsGotoOrder() && (!order.IsType(OT_GOTO_DEPOT) || !order.GetDepotActionType().Test(OrderDepotActionFlag::NearestDepot));
	});
}

/**
 * Compare the variable and value based on the given comparator.
 * @param occ The comparator to use.
 * @param variable The first parameter of the comparison.
 * @param value The second parameter.
 * @return The result of the comparator on the variable and value.
 */
static bool OrderConditionCompare(OrderConditionComparator occ, int variable, int value)
{
	switch (occ) {
		case OrderConditionComparator::Equal: return variable == value;
		case OrderConditionComparator::NotEqual: return variable != value;
		case OrderConditionComparator::LessThan: return variable < value;
		case OrderConditionComparator::LessThanOrEqual: return variable <= value;
		case OrderConditionComparator::MoreThan: return variable > value;
		case OrderConditionComparator::MoreThanOrEqual: return variable >= value;
		case OrderConditionComparator::IsTrue: return variable != 0;
		case OrderConditionComparator::IsFalse: return variable == 0;
		default: NOT_REACHED();
	}
}

static bool OrderConditionCompare(OrderConditionComparator occ, ConvertibleThroughBase auto variable, int value)
{
	return OrderConditionCompare(occ, variable.base(), value);
}

/**
 * The next "go to couple" order after this one in a vehicle's list.
 *
 * "Next" goes all the way round, so a condition written after the couple order
 * it is about still finds it -- on the following lap, which is when it matters.
 * Found by walking from the asking order itself rather than from whatever index
 * the caller happened to be working with, so the two cannot drift apart.
 *
 * @param v the vehicle
 * @param from the conditional order doing the asking
 * @return that couple order, or nullptr when the list holds none
 */
/**
 * The next "load onto train" order after this one in a road vehicle's list.
 *
 * Same walk as NextCoupleOrderAfter(), and for the same reason: a condition
 * asking about the boarding stop has to find the order that names it, all the
 * way round the list.
 *
 * @param v the vehicle
 * @param from the conditional order doing the asking
 * @return that boarding order, or nullptr when the list holds none
 */
static const Order *NextBoardingOrderAfter(const Vehicle *v, const Order *from)
{
	VehicleOrderID num = v->GetNumOrders();
	if (num == 0) return nullptr;

	VehicleOrderID at = 0;
	bool found = false;
	for (VehicleOrderID i = 0; i < num; i++) {
		if (v->GetOrder(i) == from) {
			at = i;
			found = true;
			break;
		}
	}
	if (!found) return nullptr;

	for (VehicleOrderID step = 1; step <= num; step++) {
		const Order *o = v->GetOrder((at + step) % num);
		if (o != nullptr && o->IsType(OT_GOTO_STATION) && o->ShouldBoardAtStation()) return o;
	}
	return nullptr;
}

static const Order *NextCoupleOrderAfter(const Vehicle *v, const Order *from)
{
	VehicleOrderID num = v->GetNumOrders();
	if (num == 0) return nullptr;

	VehicleOrderID at = 0;
	bool found = false;
	for (VehicleOrderID i = 0; i < num; i++) {
		if (v->GetOrder(i) == from) {
			at = i;
			found = true;
			break;
		}
	}
	if (!found) return nullptr;

	for (VehicleOrderID step = 1; step <= num; step++) {
		const Order *o = v->GetOrder((at + step) % num);
		if (o != nullptr && o->ShouldGoToCouple()) return o;
	}
	return nullptr;
}

/**
 * Process a conditional order and determine the next order.
 * @param order the order the vehicle currently has
 * @param v the vehicle to update
 * @return index of next order to jump to, or INVALID_VEH_ORDER_ID to use the next order
 */
VehicleOrderID ProcessConditionalOrder(const Order *order, const Vehicle *v)
{
	if (order->GetType() != OT_CONDITIONAL) return INVALID_VEH_ORDER_ID;

	bool skip_order = false;
	OrderConditionComparator occ = order->GetConditionComparator();
	uint16_t value = order->GetConditionValue();

	switch (order->GetConditionVariable()) {
		case OrderConditionVariable::LoadPercentage: skip_order = OrderConditionCompare(occ, CalcPercentVehicleFilled(v, nullptr), value); break;
		case OrderConditionVariable::Reliability: skip_order = OrderConditionCompare(occ, ToPercent16(v->reliability), value); break;
		case OrderConditionVariable::MaxReliability: skip_order = OrderConditionCompare(occ, ToPercent16(v->GetEngine()->reliability), value); break;
		case OrderConditionVariable::MaxSpeed: skip_order = OrderConditionCompare(occ, v->GetDisplayMaxSpeed() * 10 / 16, value); break;
		case OrderConditionVariable::Age: skip_order = OrderConditionCompare(occ, TimerGameCalendar::DateToYear(v->age), value); break;
		case OrderConditionVariable::RequiresService: skip_order = OrderConditionCompare(occ, v->NeedsServicing(), value); break;
		case OrderConditionVariable::Unconditionally: skip_order = true; break;
		case OrderConditionVariable::RemainingLifetime: skip_order = OrderConditionCompare(occ, std::max(TimerGameCalendar::DateToYear(v->max_age - v->age + CalendarTime::DAYS_IN_LEAP_YEAR - 1), TimerGameCalendar::Year(0)), value); break;
		case OrderConditionVariable::DrivingBackwards: skip_order = OrderConditionCompare(occ, v->IsDrivingBackwards(), value); break;
		/* The engine is not counted, so that this is the same number the player
		 * writes into a couple or a decouple order. */
		case OrderConditionVariable::WagonCount: skip_order = OrderConditionCompare(occ, WagonUnitsBehindEngine(Train::From(v)), value); break;
		/* Rounded up, because a train that sticks a pixel out of a platform
		 * does not fit on it -- the same rounding the game does everywhere it
		 * asks how many tiles a train takes up. */
		case OrderConditionVariable::TrainLength: skip_order = OrderConditionCompare(occ, CeilDiv(Train::From(v)->gcache.cached_total_length, TILE_SIZE), value); break;
		/* Asked of the next "go to couple" order in the list, with its own
		 * station, filter and count, so that what this train wants is written
		 * down in one place. See CoupleOrderWouldFindSomething(). */
		case OrderConditionVariable::NothingToCouple: {
			const Order *couple = NextCoupleOrderAfter(v, order);
			bool nothing = couple == nullptr || !CoupleOrderWouldFindSomething(Train::From(v), *couple);
			skip_order = OrderConditionCompare(occ, nothing, value);
			break;
		}
		/* How many road vehicles are standing at a stop waiting for a train, at
		 * the station the next "load onto train" order names. Asked of that
		 * order rather than carrying a station of its own, for the same reason
		 * the couple condition is: a second place to say which station is a
		 * second place to disagree with the first. Only those actually waiting
		 * are counted -- one already on a wagon is leaving, and the room it
		 * took goes with it (the player's ruling). */
		case OrderConditionVariable::RoadVehiclesWaitingToBoard: {
			const Order *board = NextBoardingOrderAfter(v, order);
			uint waiting = 0;
			if (board != nullptr) {
				StationID at = board->GetDestination().ToStationID();
				for (const RoadVehicle *rv : RoadVehicle::Iterate()) {
					if (!rv->IsFrontEngine() || rv->owner != v->owner) continue;
					if (rv->last_station_visited != at) continue;
					if (!IsWaitingToBoardTrain(rv)) continue;
					waiting++;
				}
			}
			skip_order = OrderConditionCompare(occ, waiting, value);
			break;
		}
		default: NOT_REACHED();
	}

	return skip_order ? order->GetConditionSkipToOrder() : (VehicleOrderID)INVALID_VEH_ORDER_ID;
}

/**
 * Update the vehicle's destination tile from an order.
 * @param order the order the vehicle currently has
 * @param v the vehicle to update
 * @param conditional_depth the depth (amount of steps) to go with conditional orders. This to prevent infinite loops.
 * @param pbs_look_ahead Whether we are forecasting orders for pbs reservations in advance. If true, the order indices must not be modified.
 * @return \c true iff the order is suitable for reversing.
 */
bool UpdateOrderDest(Vehicle *v, const Order *order, int conditional_depth, bool pbs_look_ahead)
{
	if (conditional_depth > v->GetNumOrders()) {
		v->current_order.Free();
		v->SetDestTile(INVALID_TILE);
		return false;
	}

	switch (order->GetType()) {
		case OT_GOTO_STATION:
			v->SetDestTile(v->GetOrderStationLocation(order->GetDestination().ToStationID()));
			return true;

		case OT_GOTO_DEPOT:
			if (order->GetDepotOrderType().Test(OrderDepotTypeFlag::Service) && !v->NeedsServicing()) {
				assert(!pbs_look_ahead);
				UpdateVehicleTimetable(v, true);
				v->IncrementRealOrderIndex();
				break;
			}

			if (v->current_order.GetDepotActionType().Test(OrderDepotActionFlag::NearestDepot)) {
				/* If the vehicle can't find its destination, delay its next search.
				 * In case many vehicles are in this state, use the vehicle index to spread out pathfinder calls. */
				if (v->dest_tile == INVALID_TILE && TimerGameEconomy::date_fract != (v->index % Ticks::DAY_TICKS)) break;

				/* We need to search for the nearest depot (hangar). */
				ClosestDepot closest_depot = v->FindClosestDepot();

				if (closest_depot.found) {
					/* PBS reservations cannot reverse */
					if (pbs_look_ahead && closest_depot.reverse) return false;

					v->SetDestTile(closest_depot.location);
					v->current_order.SetDestination(closest_depot.destination);

					/* If there is no depot in front, reverse automatically (trains only) */
					if (v->type == VehicleType::Train && closest_depot.reverse) Command<Commands::ReverseTrainDirection>::Do(DoCommandFlag::Execute, v->index, false);

					if (v->type == VehicleType::Aircraft) {
						Aircraft *a = Aircraft::From(v);
						if (a->state == FLYING && a->targetairport != closest_depot.destination) {
							/* The aircraft is now heading for a different hangar than the next in the orders */
							AircraftNextAirportPos_and_Order(a);
						}
					}
					return true;
				}

				/* If there is no depot, we cannot help PBS either. */
				if (pbs_look_ahead) return false;

				UpdateVehicleTimetable(v, true);
				v->IncrementRealOrderIndex();
			} else {
				if (v->type != VehicleType::Aircraft) {
					v->SetDestTile(Depot::Get(order->GetDestination().ToStationID())->xy);
				} else {
					Aircraft *a = Aircraft::From(v);
					DestinationID destination = a->current_order.GetDestination();
					if (a->targetairport != destination) {
						/* The aircraft is now heading for a different hangar than the next in the orders */
						a->SetDestTile(a->GetOrderStationLocation(destination.ToStationID()));
					}
				}
				return true;
			}
			break;

		case OT_GOTO_WAYPOINT:
			v->SetDestTile(Waypoint::Get(order->GetDestination().ToStationID())->xy);
			return true;

		case OT_CONDITIONAL: {
			assert(!pbs_look_ahead);
			VehicleOrderID next_order = ProcessConditionalOrder(order, v);
			if (next_order != INVALID_VEH_ORDER_ID) {
				/* Jump to next_order. cur_implicit_order_index becomes exactly that order,
				 * cur_real_order_index might come after next_order. */
				UpdateVehicleTimetable(v, false);
				v->cur_implicit_order_index = v->cur_real_order_index = next_order;
				v->UpdateRealOrderIndex();
				v->current_order_time += v->GetOrder(v->cur_real_order_index)->GetTimetabledTravel();

				/* Disable creation of implicit orders.
				 * When inserting them we do not know that we would have to make the conditional orders point to them. */
				if (v->IsGroundVehicle()) {
					v->GetGroundVehicleFlags().Set(GroundVehicleFlag::SuppressImplicitOrders);
				}
			} else {
				UpdateVehicleTimetable(v, true);
				v->IncrementRealOrderIndex();
			}
			break;
		}

		default:
			v->SetDestTile(INVALID_TILE);
			return false;
	}

	assert(v->cur_implicit_order_index < v->GetNumOrders());
	assert(v->cur_real_order_index < v->GetNumOrders());

	/* Get the current order */
	order = v->GetOrder(v->cur_real_order_index);
	if (order != nullptr && order->IsType(OT_IMPLICIT)) {
		assert(v->GetNumManualOrders() == 0);
		order = nullptr;
	}

	if (order == nullptr) {
		v->current_order.Free();
		v->SetDestTile(INVALID_TILE);
		return false;
	}

	v->current_order = *order;
	return UpdateOrderDest(v, order, conditional_depth + 1, pbs_look_ahead);
}

/**
 * Handle the orders of a vehicle and determine the next place
 * to go to if needed.
 * @param v the vehicle to do this for.
 * @return true *if* the vehicle is eligible for reversing
 *              (basically only when leaving a station).
 */
bool ProcessOrders(Vehicle *v)
{
	/* A rescue engine on its way to a casualty is not working through an order
	 * list -- it has none, that is one of the conditions of being one. What it
	 * has is a tile to reach, because a casualty is a place on the map and an
	 * order names a station. Left to this function that tile would be wiped on
	 * the next tick as "no orders, nowhere to go", and the engine would wander.
	 * See TryDispatchRescueEngine() and FEATURE_DESIGN_COUPLING_TOW.md. */
	if (v->type == VehicleType::Train && v->GetNumOrders() == 0 && IsOnRescueRun(Train::From(v))) return false;

	switch (v->current_order.GetType()) {
		case OT_GOTO_DEPOT:
			/* Let a depot order in the orderlist interrupt. */
			if (!v->current_order.GetDepotOrderType().Test(OrderDepotTypeFlag::PartOfOrders)) return false;
			break;

		case OT_LOADING:
			return false;

		case OT_LEAVESTATION:
			if (v->type != VehicleType::Aircraft) return false;
			break;

		default: break;
	}

	/**
	 * Reversing because of order change is allowed only just after leaving a
	 * station (and the difficulty setting to allowed, of course)
	 * this can be detected because only after OT_LEAVESTATION, current_order
	 * will be reset to nothing. (That also happens if no order, but in that case
	 * it won't hit the point in code where may_reverse is checked)
	 */
	bool may_reverse = v->current_order.IsType(OT_NOTHING);
	Vehicle *moving_front = v->GetMovingFront();

	/* Check if we've reached a 'via' destination. The moving front is what
	 * normally crosses it first, but it is not the only end that counts: a
	 * train that ran its nose into a dead end turns its leading end around
	 * on the spot, in the same movement step that put the nose on the last
	 * tile -- when the destination waypoint IS that last tile, the end now
	 * standing on it is the trailing one, and the leading end will never
	 * touch it, because there is no more track to carry it there. The next
	 * path request then asks for a waypoint lying behind the train's back
	 * in a stub it cannot re-enter, and is refused for good. A waypoint any
	 * end of the train is standing on has been reached, whichever way the
	 * train is facing. */
	auto stands_on_via_dest = [&v, &moving_front]() {
		auto on_dest = [&v](TileIndex t) {
			return IsTileType(t, TileType::Station) && v->current_order.GetDestination() == GetStationIndex(t);
		};
		if (on_dest(moving_front->tile)) return true;
		return v->type == VehicleType::Train && (on_dest(v->tile) || on_dest(v->Last()->tile));
	};
	if (((v->current_order.IsType(OT_GOTO_STATION) && v->current_order.GetNonStopType().Test(OrderNonStopFlag::GoVia)) || v->current_order.IsType(OT_GOTO_WAYPOINT)) &&
			stands_on_via_dest()) {
		if (_show_train_orientation && v->type == VehicleType::Train) {
			IConsolePrint(CC_INFO, "Vlak {}: prujezdni cil splnen - rozkaz c.{} (cil {}), stojim na ({},{}){}",
					Train::From(v)->unitnumber, v->cur_real_order_index,
					v->current_order.GetDestination().ToStationID().base(),
					TileX(moving_front->tile), TileY(moving_front->tile),
					v->current_order.ShouldHonk() ? " - HOUKAM" : "");
		}
		/* The horn, if the waypoint asks for it: the same sound the train
		 * gives when it pulls out of a station. */
		if (v->type == VehicleType::Train && v->current_order.IsType(OT_GOTO_WAYPOINT) && v->current_order.ShouldHonk()) {
			v->PlayLeaveStationSound(true);
		}
		v->DeleteUnreachedImplicitOrders();
		/* We set the last visited station here because we do not want
		 * the train to stop at this 'via' station if the next order
		 * is a no-non-stop order; in that case not setting the last
		 * visited station will cause the vehicle to still stop. */
		v->last_station_visited = v->current_order.GetDestination().ToStationID();
		UpdateVehicleTimetable(v, true);
		v->IncrementImplicitOrderIndex();
	}

	/* Get the current order */
	assert(v->cur_implicit_order_index == 0 || v->cur_implicit_order_index < v->GetNumOrders());
	v->UpdateRealOrderIndex();

	const Order *order = v->GetOrder(v->cur_real_order_index);
	if (order != nullptr && order->IsType(OT_IMPLICIT)) {
		assert(v->GetNumManualOrders() == 0);
		order = nullptr;
	}

	/* If no order, do nothing. */
	if (order == nullptr || (v->type == VehicleType::Aircraft && !CheckForValidOrders(v))) {
		if (v->type == VehicleType::Aircraft) {
			/* Aircraft do something vastly different here, so handle separately */
			HandleMissingAircraftOrders(Aircraft::From(v));
			return false;
		}

		v->current_order.Free();
		v->SetDestTile(INVALID_TILE);
		return false;
	}

	/* A train whose leave on another company's tracks was taken back goes there no more ("odjede ven a zpátky ho to
	 * nepustí"): its orders to that company's stations, waypoints and depots are passed over (rail_sharing.h). */
	if (v->type == VehicleType::Train) {
		auto lets = [&](const Order *o) {
			Owner dest_owner = OWNER_NONE;
			if (o->IsType(OT_GOTO_STATION) || o->IsType(OT_GOTO_WAYPOINT)) {
				const BaseStation *st = BaseStation::GetIfValid(o->GetDestination().ToStationID());
				if (st != nullptr) dest_owner = st->owner;
			} else if (o->IsType(OT_GOTO_DEPOT) && !o->GetDepotActionType().Test(OrderDepotActionFlag::NearestDepot)) {
				const Depot *dp = Depot::GetIfValid(o->GetDestination().ToDepotID());
				if (dp != nullptr) dest_owner = GetTileOwner(dp->xy);
			}
			return RailSharingAllows(v->owner, dest_owner);
		};
		for (uint tries = v->GetNumOrders(); tries > 0 && !lets(order); --tries) {
			v->cur_implicit_order_index = v->cur_real_order_index;
			v->IncrementImplicitOrderIndex();
			v->UpdateRealOrderIndex();
			order = v->GetOrder(v->cur_real_order_index);
			if (order == nullptr || order->IsType(OT_IMPLICIT)) break;
		}
		if (order == nullptr || order->IsType(OT_IMPLICIT) || !lets(order)) {
			v->current_order.Free();
			v->SetDestTile(INVALID_TILE);
			return false;
		}
	}

	/* If it is unchanged, keep it. */
	if (order->Equals(v->current_order) && (v->type == VehicleType::Aircraft || v->dest_tile != INVALID_TILE) &&
			(v->type != VehicleType::Ship || !order->IsType(OT_GOTO_STATION) || Station::Get(order->GetDestination().ToStationID())->ship_station.tile != INVALID_TILE)) {
		return false;
	}

	/* Otherwise set it, and determine the destination tile. */
	v->current_order = *order;

	InvalidateVehicleOrder(v, VIWD_MODIFY_ORDERS);
	switch (v->type) {
		default:
			NOT_REACHED();

		case VehicleType::Road:
		case VehicleType::Train:
			break;

		case VehicleType::Aircraft:
		case VehicleType::Ship:
			SetWindowClassesDirty(GetWindowClassForVehicleType(v->type));
			break;
	}

	return UpdateOrderDest(v, order) && may_reverse;
}

/**
 * Check whether the given vehicle should stop at the given station
 * based on this order and the non-stop settings.
 * @param v       the vehicle that might be stopping.
 * @param station the station to stop at.
 * @return true if the vehicle should stop.
 */
bool Order::ShouldStopAtStation(const Vehicle *v, StationID station) const
{
	/* A rescue engine on a call stops nowhere but at its casualty: it booked
	 * the whole road for exactly that (see IsSafeWaitingPosition()). Stopping
	 * at a platform on the way also wrote the visit down as an implicit order,
	 * and an engine with orders is not on call any more -- the player found
	 * his rescue engine standing in its shed saying it had orders of its own.
	 * Same on the way home with the casualty in tow. */
	if (v->type == VehicleType::Train && IsOnRescueRun(Train::From(v)->First())) return false;

	bool is_dest_station = this->IsType(OT_GOTO_STATION) && this->dest == station;

	return (!this->IsType(OT_GOTO_DEPOT) || this->GetDepotOrderType().Test(OrderDepotTypeFlag::PartOfOrders)) &&
			v->last_station_visited != station && // Do stop only when we've not just been there
			/* Finally do stop when there is no non-stop flag set for this type of station. */
			!this->GetNonStopType().Test(is_dest_station ? OrderNonStopFlag::GoVia : OrderNonStopFlag::NonStop);
}

bool Order::CanLoadOrUnload() const
{
	return (this->IsType(OT_GOTO_STATION) || this->IsType(OT_IMPLICIT)) &&
			!this->GetNonStopType().Test(OrderNonStopFlag::GoVia) &&
			(this->GetLoadType() != OrderLoadType::NoLoad ||
			this->GetUnloadType() != OrderUnloadType::NoUnload);
}

/**
 * A vehicle can leave the current station with cargo if:
 * 1. it can load cargo here OR
 * 2a. it could leave the last station with cargo AND
 * 2b. it doesn't have to unload all cargo here.
 * @param has_cargo Whether the vehicle has cargo.
 * @return \c true iff the vehicle can leave.
 */
bool Order::CanLeaveWithCargo(bool has_cargo) const
{
	return this->GetLoadType() != OrderLoadType::NoLoad || (has_cargo &&
			this->GetUnloadType() != OrderUnloadType::Unload &&
			this->GetUnloadType() != OrderUnloadType::Transfer);
}
