/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file network_walkers.h The walkers of the other players in a network game (the player, 27. 12.: "když ve first person
 * view potká hráč hráče jak se uvidí? ... hrač svou postavu vidět nemusí ale ostatní hráče by měl vidět, nad
 * postavičku ... by sme mohli napsat jméno hráče"). Where a player's walker of the view from the first person stands,
 * looks and what it holds goes over the server to the others some 8 times a second, as a chat message goes: outside
 * the state of the game (nothing of it is synchronised, a lost or late one only moves a figure in a picture). What
 * happens to a player for real (a hit, a death, the grave) goes as a command of the game instead.
 */

#ifndef NETWORK_WALKERS_H
#define NETWORK_WALKERS_H

#include "network_type.h"
struct Packet;

#include <string>
#include <vector>

/** What a walker does, as the others draw it. */
enum class NetworkWalkerAction : uint8_t {
	Stands,  ///< stands still
	Walks,   ///< walks
	Swims,   ///< swims
	Swings,  ///< swings the thing in its hands (the hammer)
	Aims,    ///< aims the thing in its hands (the bow, the crossbow)
	Smokes,  ///< smokes (a gesture)
	Waves,   ///< raises its hand and waves (a gesture)
	End,
};

/** A walker as it is sent: where it stands, where it looks, what it does and holds. */
struct NetworkWalkerState {
	double x = 0, y = 0;   ///< where it stands, world units
	double z = 0;          ///< the height its feet are at, units of height
	double heading = 0;    ///< radians, the world direction it looks along
	double pitch = 0;      ///< radians, looking up (positive) or down
	NetworkWalkerAction action = NetworkWalkerAction::Stands;
	std::string held;      ///< the thing in its hands ("kladivo", "luk/napnuto"), empty for none
	float swing = 0;       ///< how far that thing is swung, degrees (ThreeDHeldThing::swing)

	void Send(Packet &p) const;
	void Recv(Packet &p);
};

/** A walker of another player as this computer has heard of it. */
struct NetworkRemoteWalker {
	ClientID client_id = ClientID::Invalid;
	NetworkWalkerState prev, cur; ///< the last two states heard
	uint64_t prev_ms = 0, cur_ms = 0; ///< when they were heard (the real time, milliseconds)
};

static constexpr uint NETWORK_WALKER_SEND_MS = 125;  ///< a walker's state goes out at most so often (8 times a second)
static constexpr uint NETWORK_WALKER_GONE_MS = 5000; ///< a walker not heard of for so long is gone from the others' pictures
static constexpr size_t NETWORK_WALKER_HELD_LENGTH = 64; ///< the longest name of a held thing taken

void NetworkSendOwnWalker(const NetworkWalkerState &state);
void NetworkSendOwnWalkerGone();
void NetworkRemoteWalkerHeard(ClientID client_id, const NetworkWalkerState &state);
void NetworkRemoteWalkerGone(ClientID client_id);
void NetworkClearRemoteWalkers();
bool NetworkRemoteWalkerNow(const NetworkRemoteWalker &w, NetworkWalkerState &out);
const std::vector<NetworkRemoteWalker> &NetworkRemoteWalkers();
std::string NetworkWalkerName(ClientID client_id);

#endif /* NETWORK_WALKERS_H */
