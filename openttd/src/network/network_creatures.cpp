/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file network_creatures.cpp The creatures the same for every player: the host runs them, the others draw them (network_creatures.h). */

#include "../stdafx.h"
#include "network_creatures.h"
#include "network_walkers.h"
#include "network.h"
#include "network_base.h"
#include "network_client.h"
#include "network_server.h"
#include "network_func.h"
#include "../debug.h"
#include "../three_d_objects.h"

#include <cmath>

#include "../safeguards.h"

bool FirstPersonWalkerAt(double &x, double &y);

void CreatureWriter::Str(std::string_view s)
{
	const size_t n = std::min<size_t>(s.size(), 255);
	this->U8(static_cast<uint8_t>(n));
	this->data.insert(this->data.end(), s.begin(), s.begin() + n);
}

std::string CreatureReader::Str()
{
	const size_t n = this->U8();
	if (this->at + n > this->data.size()) {
		this->ok = false;
		this->at = this->data.size();
		return {};
	}
	std::string s(reinterpret_cast<const char *>(this->data.data() + this->at), n);
	this->at += n;
	return s;
}

/** Whether the creatures are shared over the network at all: a network game. */
bool NetworkCreaturesShared()
{
	return _networking;
}

/**
 * Whether this computer runs the creatures: out of a network game always; in one the client of the lowest id (the
 * oldest of the game, the same for everyone: they all know the clients). The server is one of them always, dedicated or
 * not, and a client cannot tell which: so the server's own player only with no client in the game, a dedicated server
 * never.
 */
bool NetworkCreaturesHere()
{
	if (!_networking) return true;
	if (_network_dedicated) return false;
	const ClientID own = _network_server ? ClientID::Server : _network_own_client_id;
	ClientID lowest = ClientID::Invalid;
	for (const NetworkClientInfo *ci : NetworkClientInfo::Iterate()) {
		if (ci->client_id == ClientID::Server) continue;
		if (lowest == ClientID::Invalid || to_underlying(ci->client_id) < to_underlying(lowest)) lowest = ci->client_id;
	}
	if (lowest == ClientID::Invalid) return _network_server;
	return lowest == own;
}

/**
 * A message of the creatures to the others (to ClientID::Invalid: everyone) over the server; nothing out of a network
 * game.
 */
void NetworkSendCreatures(ClientID to, NetworkCreatureTopic topic, const std::vector<uint8_t> &data)
{
	if (!_networking || data.size() > NETWORK_CREATURES_MAX_BYTES) return;
	if (_network_server) {
		NetworkServerSendCreatures(ClientID::Server, to, topic, data);
	} else {
		MyClient::SendCreatures(to, topic, data);
	}
}

/** A message of the creatures heard of (from the server, or this server's own clients' relayed to it). */
void NetworkCreaturesHeard(ClientID from, NetworkCreatureTopic topic, std::span<const uint8_t> data)
{
	CreatureReader r{data};
	switch (topic) {
		case NetworkCreatureTopic::Dragons:
			/* Only the host's: another's (two thinking they are, a moment as one goes) is not taken. */
			if (!NetworkCreaturesHere()) ReadThreeDDragons(r);
			break;
		case NetworkCreatureTopic::HitDragon: {
			const uint32_t id = r.U32();
			const int damage = r.U8();
			if (r.ok && NetworkCreaturesHere()) HitThreeDDragonById(id, damage);
			break;
		}
		case NetworkCreatureTopic::Witches:
			if (!NetworkCreaturesHere()) ReadThreeDWitches(r);
			break;
		case NetworkCreatureTopic::HitWitch: {
			const uint32_t id = r.U32();
			if (r.ok && NetworkCreaturesHere()) HitThreeDWitchById(id);
			break;
		}
		case NetworkCreatureTopic::Animals:
			if (!NetworkCreaturesHere()) ReadThreeDAnimals(r);
			break;
		case NetworkCreatureTopic::HitAnimal: {
			const uint32_t id = r.U32();
			const int damage = r.U8();
			if (r.ok && NetworkCreaturesHere()) HitThreeDAnimalById(id, damage);
			break;
		}
		case NetworkCreatureTopic::HurtPlayer: {
			const uint damage = r.U8();
			if (r.ok && !NetworkCreaturesHere()) AddThreeDCreatureDamage(damage);
			break;
		}
		default:
			break;
	}
	(void)from;
}

/** The walkers the creatures go for: this player's own (in the view from the eyes) and the other players'. */
std::vector<CreatureTarget> CreatureTargets()
{
	std::vector<CreatureTarget> out;
	double x, y;
	if (FirstPersonWalkerAt(x, y)) out.push_back({ClientID::Invalid, x, y});
	if (!_networking) return out;
	for (const NetworkRemoteWalker &rw : NetworkRemoteWalkers()) {
		NetworkWalkerState st;
		/* In the world: one in a cell (the pub's club) is not there for them, whichever this player's walker is in. */
		if (NetworkRemoteWalkerNow(rw, st, true) && st.cell == UINT32_MAX) out.push_back({rw.client_id, st.x, st.y});
	}
	return out;
}

/** Whether a creature there is near one of the walkers (the priority synchronisation, NETWORK_CREATURES_NEAR_M). */
bool CreatureNearTargets(double x, double y, const std::vector<CreatureTarget> &targets)
{
	for (const CreatureTarget &t : targets) {
		if (std::hypot(t.x - x, t.y - y) < NETWORK_CREATURES_NEAR_M * OBJECT_UNITS_PER_METRE) return true;
	}
	return false;
}

/** A creature hit a walker: this player's own takes it here, another's is told it (HurtPlayer). */
void HurtCreatureTarget(const CreatureTarget &t, uint damage)
{
	if (damage == 0) return;
	if (t.client == ClientID::Invalid) {
		AddThreeDCreatureDamage(damage);
		return;
	}
	CreatureWriter w;
	w.U8(static_cast<uint8_t>(std::min(damage, 255u)));
	NetworkSendCreatures(t.client, NetworkCreatureTopic::HurtPlayer, w.data);
}
