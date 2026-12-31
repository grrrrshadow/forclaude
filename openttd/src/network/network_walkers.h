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
#include "../company_type.h"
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
	Hit,     ///< just hit, with nothing in its hands: raises its hands
	Handshake, ///< holds out its hand to shake (a gesture)
	WalksSmoking, ///< walks and smokes (the gesture, walking)
	End,
};

/**
 * One walking with a walker: its dog, its nurse (the player, 27. 12.: "Vlastního psa a ošetřovatelku ostatní hráči zatím
 * nevidí"). The others draw it as the walker's own computer moves it; nothing of it is in the state of the game.
 */
struct NetworkWalkerCompanion {
	std::string figure;    ///< its figure and pose, as the indices name it ("pes_jezevcik/chuze")
	float scale = 1;       ///< as big as it is drawn in the eyes
	double x = 0, y = 0;   ///< world units
	double z = 0;          ///< units of height
	float facing = 0;      ///< degrees, as the figures count it
	uint16_t frame = 0;    ///< its frame when sent (the others go on by time)
};
static constexpr size_t NETWORK_WALKER_COMPANIONS = 2; ///< the most sent with a walker (the dog and the nurse)

/** A walker as it is sent: where it stands, where it looks, what it does and holds. */
struct NetworkWalkerState {
	double x = 0, y = 0;   ///< where it stands, world units
	double z = 0;          ///< the height its feet are at, units of height
	double heading = 0;    ///< radians, the world direction it looks along
	double pitch = 0;      ///< radians, looking up (positive) or down
	NetworkWalkerAction action = NetworkWalkerAction::Stands;
	std::string held;      ///< the thing in its hands ("kladivo", "luk/napnuto"), empty for none
	float swing = 0;       ///< how far that thing is swung, degrees (ThreeDHeldThing::swing)
	/* Its last shot (the player, 27. 12.: "muže ta střela z raketometu vyetět a letět?"): the others fly it in their
	 * pictures too, harmless there -- the shooter's own decides what it hits (CmdHitPlayer()). */
	uint8_t shot_seq = 0;  ///< counts its shots; a new one when it changes
	std::string shot_thing; ///< the missile's thing of the indices ("sip", "raketa")
	double shot_x = 0, shot_y = 0, shot_z = 0;    ///< where it left, world units and units of height
	double shot_vx = 0, shot_vy = 0, shot_vz = 0; ///< how fast, metres a second
	bool shot_rocket = false; ///< a rocket: straight on, a blast where it ends
	std::vector<NetworkWalkerCompanion> companions; ///< its dog, its nurse
	/* In a vehicle (the player, 27. 12.: "svézt: ano"), a passenger or its driver: not drawn, hit, bumped into; its name
	 * over the vehicle; its getting out does not let go of the vehicle's steering for the one who drives (CabLetGo()). */
	uint32_t riding = UINT32_MAX; ///< the vehicle's front (VehicleID), UINT32_MAX walking
	/* In an industry's cell (the pub's club, FirstPersonEye::cell): seen, hit and bumped into only by those in the same
	 * one, x, y and z then the cell's own; never what the creatures go for. */
	uint32_t cell = UINT32_MAX; ///< the industry (IndustryID), or WALKER_HOUSE_CELL and a family house's north tile; UINT32_MAX in the world
	/* Its robot photographer (walker_robot.h; the player, 30. 12.: "robot fitograf ... bude za mnou čumět a chodit"),
	 * moved by its own computer only: where it stands and where its body and its head look. */
	bool robot = false;      ///< taken out, in the world
	double robot_x = 0, robot_y = 0; ///< world units
	double robot_z = 0;      ///< its feet, units of height
	float robot_body = 0;    ///< degrees, as the figures count it
	float robot_head = 0;    ///< degrees, its head
	float robot_tip = 0;     ///< radians its head looks down
	/* The robot whose view this player has open, logged in to it (the player: "E u robota přihlásí i ostatní hráče"):
	 * its owner's robot tries to have it in the picture too, and its photos come to it. */
	ClientID robot_login = ClientID::Invalid;
	uint8_t photo_seq = 0;   ///< counts the photos this player took; a new one when it changes
	ClientID photo_robot = ClientID::Invalid; ///< the robot of whose the last photo was (its owner)

	void Send(Packet &p) const;
	void Recv(Packet &p);
};

/** A walker of another player as this computer has heard of it. */
struct NetworkRemoteWalker {
	ClientID client_id = ClientID::Invalid;
	NetworkWalkerState prev, cur; ///< the last two states heard
	uint64_t prev_ms = 0, cur_ms = 0; ///< when they were heard (the real time, milliseconds)
	uint64_t swing_seen_ms = 0; ///< when its last swing was first heard of (the diary of the fights, souboj.log)
	uint64_t shot_seen_ms = 0;  ///< when its last shot was first heard of
};

static constexpr uint NETWORK_WALKER_SEND_MS = 125;  ///< a walker's state goes out at most so often (8 times a second)
static constexpr uint NETWORK_WALKER_GONE_MS = 5000; ///< a walker not heard of for so long is gone from the others' pictures
static constexpr size_t NETWORK_WALKER_HELD_LENGTH = 64; ///< the longest name of a held thing taken

void NetworkSendOwnWalker(const NetworkWalkerState &state);
void NetworkSendOwnWalkerGone();
void NetworkRemoteWalkerHeard(ClientID client_id, const NetworkWalkerState &state);
void NetworkRemoteWalkerGone(ClientID client_id);
void NetworkClearRemoteWalkers();
bool NetworkRemoteWalkerNow(const NetworkRemoteWalker &w, NetworkWalkerState &out, bool any_cell = false);
bool NetworkRemoteWalkerRiding(const NetworkRemoteWalker &w, uint32_t &vehicle);
bool NetworkVehicleRiddenByOthers(uint32_t vehicle, CompanyID company);
const std::vector<NetworkRemoteWalker> &NetworkRemoteWalkers();
std::string NetworkWalkerName(ClientID client_id);

#endif /* NETWORK_WALKERS_H */
