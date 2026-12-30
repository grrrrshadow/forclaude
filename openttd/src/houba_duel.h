/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file houba_duel.h A duel for the Houba coin (the player, 29. 12.: "budou se prát o houby ... vsaděj houby, vítěz
 * dostane 90% a 10% je fees", "jestli chtěj bojovat o houby musi to byt přes wallet, transakce"; 30. 12.: "limit 20 hub
 * zruš hned. bez stropu"; grrrrf hra/3d/HOUBA-SOUBOJE-PRO-HRU.md). Both choose the same stake in the offer of their
 * meeting (WALKER_MEET_DUEL_STAKE), the dedicated server makes the duel at the vault (POST /souboj), each pays its own
 * QR code, and only when the server has seen both paid (GET /souboj: "zamceno") does the duel begin; the server tells
 * the vault the winner (POST /vysledek). The key the server tells the vault by is only the server's, in a file next
 * to its settings, never anywhere else (HoubaDuelKey()). Nothing of the vault is the game's state: what the server
 * learns comes into the game by its command (CmdWalkerStake()).
 */

#ifndef HOUBA_DUEL_H
#define HOUBA_DUEL_H

#include "command_type.h"
#include "network/network_type.h"

static constexpr uint32_t HOUBA_DUEL_STAKE_MAX = 1'000'000; ///< HOUBA each at most: all there are (the vault's "max" may say less)
static constexpr uint64_t HOUBA_DUEL_PAY_MS = 5 * 60 * 1000;  ///< both must have paid so soon after the vault's duel is made, else it is called off
static constexpr int64_t HOUBA_DUEL_LOCK_LEFT_S = 20 * 60;    ///< the duel begins only while the vault holds the stakes so long still (its 15 minutes and the result)

/** Where a stake of two players is (WalkerStake). */
enum WalkerStakeState : uint8_t {
	WALKER_STAKE_ASKING = 0,    ///< agreed: the server makes the duel at the vault
	WALKER_STAKE_PAYING = 1,    ///< made: each pays its QR code
	WALKER_STAKE_LOCKED = 2,    ///< both paid, the vault holds the stakes: the duel begins (the stake gone, a duel of _walker_meetings)
	WALKER_STAKE_CANCELLED = 3, ///< called off (WalkerStakeWhy): who paid takes it back on the same link
	WALKER_STAKE_END,
};

/** Why a stake was called off. */
enum WalkerStakeWhy : uint8_t {
	WALKER_STAKE_WHY_NONE = 0,
	WALKER_STAKE_WHY_PLAYER,    ///< one of the two called it off
	WALKER_STAKE_WHY_NO_SERVER, ///< this server has no key to the vault (not our dedicated server), or the vault takes no duels now
	WALKER_STAKE_WHY_TOO_MUCH,  ///< over the vault's most
	WALKER_STAKE_WHY_NOT_PAID,  ///< not both paid within HOUBA_DUEL_PAY_MS
	WALKER_STAKE_WHY_LATE,      ///< paid, but the vault would hold the stakes too short a time
	WALKER_STAKE_WHY_VAULT,     ///< the vault gave the stakes back or called it off itself
	WALKER_STAKE_WHY_GONE,      ///< one of the two left the game
	WALKER_STAKE_WHY_END,
};

/** A stake two players agreed, till their duel begins: kept by every computer as the commands tell it, not saved (the server tells it again). */
struct WalkerStake {
	ClientID a = ClientID::Invalid; ///< the one player (the lower number): the vault's side 0
	ClientID b = ClientID::Invalid; ///< the other: side 1
	uint32_t n = 0;                 ///< HOUBA each puts in
	std::string id;                 ///< the vault's duel, once made (32 hex)
	uint8_t state = WALKER_STAKE_ASKING; ///< WalkerStakeState
	uint8_t paid = 0;               ///< bit 0 a paid, bit 1 b
	uint8_t why = WALKER_STAKE_WHY_NONE; ///< with WALKER_STAKE_CANCELLED
	uint16_t fee = UINT16_MAX;      ///< the vault's fee of this duel in hundredths of a percent ("poplatek"), UINT16_MAX not known yet
	uint64_t win = 0;               ///< HOUBA the winner gets, as the vault says ("vyhra"), 0 not known yet
};
extern std::vector<WalkerStake> _walker_stakes;
const WalkerStake *FindWalkerStake(ClientID x, ClientID y);
void WalkerStakeAgreed(ClientID a, ClientID b, uint32_t n);

CommandCost CmdWalkerStake(DoCommandFlags flags, uint32_t a, uint32_t b, uint32_t n, const std::string &id, uint8_t state, uint8_t paid, uint8_t why, uint16_t fee, uint64_t win);
CommandCost CmdWalkerStakeCancel(DoCommandFlags flags, uint32_t other);

DEF_CMD_TRAIT(Commands::WalkerStake, CmdWalkerStake, CommandFlags({CommandFlag::Server, CommandFlag::Spectator}), CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::WalkerStakeCancel, CmdWalkerStakeCancel, {}, CommandType::OtherManagement)

/* The client: what the vault offers (GET /verze "souboje"). */
bool HoubaDuelStakesOffered(uint32_t &max, uint16_t *fee = nullptr);
uint64_t HoubaDuelWin(uint32_t n, uint16_t fee);
std::string HoubaDuelFeeText(uint16_t fee);
std::string HoubaDuelPayLink(std::string_view id, int side);
void ShowWalkerStakeWindow(ClientID other);

/* The server (network_server.cpp). */
void NetworkServerWatchStakes();
void HoubaDuelServerOver(ClientID a, ClientID b, ClientID winner);
bool HoubaDuelServerHasKey();

#endif /* HOUBA_DUEL_H */
