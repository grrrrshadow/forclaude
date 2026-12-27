/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file network_creatures.h The creatures of the view from the eyes the same for every player of a network game (the
 * player, 27. 12.: "škola1203 musí vidět stejně jako Karel iv vidí draka a okolní zvířata , strašidla"). They live
 * outside the state of the game (real time, their own randomness), so one computer runs them -- the host, the player of
 * the lowest client id (the oldest of the game, NetworkCreaturesHere()) -- and tells the others where they are some 18
 * times a second over the server, as the walkers go (network_walkers.h); the others only draw them. A player hitting one
 * tells the host (NetworkCreatureTopic::HitDragon ...), a creature hitting a player the host tells that player
 * (HurtPlayer), whose own computer takes its health as from its own creatures. The host gone, the next one goes on with
 * the creatures as it last heard of them.
 */

#ifndef NETWORK_CREATURES_H
#define NETWORK_CREATURES_H

#include "network_type.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

/** What a message of the creatures is of. */
enum class NetworkCreatureTopic : uint8_t {
	Dragons,     ///< the host: the dragons as they are (three_d_dragons.cpp)
	HitDragon,   ///< a player to the host: it hit a dragon (its id, the damage)
	HurtPlayer,  ///< the host to a player: a creature took so much of its health
	Witches,     ///< the host: the witches and the ghosts on brooms (three_d_witches.cpp)
	HitWitch,    ///< a player to the host: it hit a witch
	Animals,     ///< the host: the animals, the ghosts and the people about (three_d_animals.cpp)
	HitAnimal,   ///< a player to the host: it hit an animal
	End,
};

/** A message of the creatures being written: numbers as they are sent, little endian. */
struct CreatureWriter {
	std::vector<uint8_t> data;
	void U8(uint8_t v) { this->data.push_back(v); }
	void U16(uint16_t v) { this->U8(static_cast<uint8_t>(v)); this->U8(static_cast<uint8_t>(v >> 8)); }
	void U32(uint32_t v) { this->U16(static_cast<uint16_t>(v)); this->U16(static_cast<uint16_t>(v >> 16)); }
	void Str(std::string_view s);
	void Place(double v) { this->U32(static_cast<uint32_t>(std::max(0.0, v * 16.0))); } ///< world units, to a 16th
	void Signed(double v, double scale) { this->U16(static_cast<uint16_t>(static_cast<int16_t>(std::max(-32000.0, std::min(32000.0, v * scale))))); }
};

/** A message of the creatures being read; past its end, zeroes and ok false. */
struct CreatureReader {
	std::span<const uint8_t> data;
	size_t at = 0;
	bool ok = true;
	uint8_t U8() { if (this->at >= this->data.size()) { this->ok = false; return 0; } return this->data[this->at++]; }
	uint16_t U16() { const uint16_t a = this->U8(); return static_cast<uint16_t>(a | (this->U8() << 8)); }
	uint32_t U32() { const uint32_t a = this->U16(); return a | (static_cast<uint32_t>(this->U16()) << 16); }
	std::string Str();
	double Place() { return this->U32() / 16.0; }
	double Signed(double scale) { return static_cast<int16_t>(this->U16()) / scale; }
};

/** At most so long a message of the creatures (it goes in one packet; more creatures: some of them). */
static constexpr size_t NETWORK_CREATURES_MAX_BYTES = 1400;

void NetworkServerSendCreatures(ClientID from, ClientID to, NetworkCreatureTopic topic, std::span<const uint8_t> data);

/*
 * Two synchronisations (the player, 27. 12.: "udělej dvě synchronizace, jednu prioritní a druhou méně důležitou"):
 * - the priority one: a hit or a hurt at once (HitDragon, HurtPlayer ...), and every NETWORK_CREATURES_NEAR_TICKS the
 *   creatures that matter now -- near a player's walker (NETWORK_CREATURES_NEAR_M), or fighting, falling; only they,
 *   the others kept as they were heard of;
 * - the less important one: every NETWORK_CREATURES_ALL_TICKS all of them, the list as it is (the gone ones go).
 */
static constexpr uint NETWORK_CREATURES_NEAR_TICKS = 2;   ///< about 18 times a second
static constexpr uint NETWORK_CREATURES_ALL_TICKS = 16;   ///< about twice a second
static constexpr double NETWORK_CREATURES_NEAR_M = 60.0;  ///< a creature this near a walker is told often

bool CreatureNearTargets(double x, double y, const std::vector<struct CreatureTarget> &targets);

bool NetworkCreaturesHere();
bool NetworkCreaturesShared();
void NetworkSendCreatures(ClientID to, NetworkCreatureTopic topic, const std::vector<uint8_t> &data);
void NetworkCreaturesHeard(ClientID from, NetworkCreatureTopic topic, std::span<const uint8_t> data);

/** The walkers the creatures go for: this player's own and the others' as last heard of, world units. */
struct CreatureTarget {
	ClientID client; ///< whose; ClientID::Invalid this player's own
	double x, y;
};
std::vector<CreatureTarget> CreatureTargets();
void HurtCreatureTarget(const CreatureTarget &t, uint damage);

/* Of the kinds of creatures (three_d_dragons.cpp ...): what the others are told, what they heard. */
void WriteThreeDDragons(CreatureWriter &w, bool all, const std::vector<CreatureTarget> &targets);
void ReadThreeDDragons(CreatureReader &r);
void HitThreeDDragonById(uint32_t id, int damage);
void AddThreeDCreatureDamage(uint damage);
void WriteThreeDWitches(CreatureWriter &w, bool all, const std::vector<CreatureTarget> &targets);
void ReadThreeDWitches(CreatureReader &r);
void HitThreeDWitchById(uint32_t id);
void ReadThreeDAnimals(CreatureReader &r);
void HitThreeDAnimalById(uint32_t id, int damage);

#endif /* NETWORK_CREATURES_H */
