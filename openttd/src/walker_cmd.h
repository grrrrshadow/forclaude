/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file walker_cmd.h Commands of the walker's inventory (walker_inventory.h): buying a thing, using it. */

#ifndef WALKER_CMD_H
#define WALKER_CMD_H

#include "command_type.h"
#include "walker_inventory.h"
#include "vehicle_type.h"

CommandCost CmdBuyWalkerItem(DoCommandFlags flags, TileIndex tile, WalkerItem item);
CommandCost CmdUseWalkerItem(DoCommandFlags flags, WalkerItem item);
CommandCost CmdShootWalkerItem(DoCommandFlags flags, WalkerItem item);
CommandCost CmdFeedWalkerItem(DoCommandFlags flags, WalkerItem item);
CommandCost CmdHurtWalker(DoCommandFlags flags, uint8_t damage, VehicleID riding);
CommandCost CmdReviveWalker(DoCommandFlags flags, uint8_t health);
CommandCost CmdWalkerCheat(DoCommandFlags flags, uint16_t quiver);
CommandCost CmdBuyWalkerPet(DoCommandFlags flags, const std::string &name);
CommandCost CmdPickWalkerItem(DoCommandFlags flags, WalkerItem item);
CommandCost CmdPickWalkerMushroom(DoCommandFlags flags, uint64_t key);
CommandCost CmdSetWalkerQuickKey(DoCommandFlags flags, uint8_t key, WalkerItem item);
CommandCost CmdPlantWalkerSeedling(DoCommandFlags flags, int32_t x, int32_t y);
CommandCost CmdHarvestWalkerPlant(DoCommandFlags flags, int32_t x, int32_t y);
CommandCost CmdBuyWalkerNurse(DoCommandFlags flags, uint8_t months);
CommandCost CmdHealWalkerByNurse(DoCommandFlags flags, uint8_t health);
CommandCost CmdPitchWalkerTent(DoCommandFlags flags, TileIndex tile, WalkerItem item, uint16_t facing, uint8_t colour);
CommandCost CmdStrikeWalkerTent(DoCommandFlags flags, TileIndex tile);
Money WalkerPetPrice(std::string_view name);
Money WalkerNursePrice();
struct CompanyProperties;
bool WalkerInsured(const PlayerWalker &w);
CommandCost CmdClaimWalker(DoCommandFlags flags, const std::string &name);
CommandCost CmdHitPlayer(DoCommandFlags flags, uint32_t target, WalkerItem weapon, uint8_t share);
CommandCost CmdLeaveGrave(DoCommandFlags flags, int32_t x, int32_t y);
CommandCost CmdWalkerMeet(DoCommandFlags flags, uint32_t other, uint8_t choice, uint32_t stake);
CommandCost CmdGiveWalkerItem(DoCommandFlags flags, uint32_t other, WalkerItem item, uint16_t count);
CommandCost CmdSetWalkerFigure(DoCommandFlags flags, uint8_t figure);
CommandCost CmdEndWalkerDuel(DoCommandFlags flags, uint32_t a, uint32_t b, uint8_t result);
CommandCost CmdWalkerDuelClock(DoCommandFlags flags, uint32_t a, uint32_t b, uint32_t elapsed_ms, bool running, uint8_t cuts_a, uint8_t cuts_b);
CommandCost CmdClubLights(DoCommandFlags flags, uint32_t cell, uint8_t mode);

/** What the panel of a duel shows this player (the first person's view, top left): with whom, the time left, the stake, its cuts. */
struct OwnDuelPanel {
	std::string other;          ///< the other player's name
	bool clock = false;         ///< the time known (told by the server since this computer joined)
	uint32_t left_s = 0;        ///< the duel's time left, seconds
	bool running = true;        ///< its time running (stopped: a connection cut)
	uint32_t stake = 0;         ///< HOUBA each put in, 0 none
	int cuts = 0;               ///< how many times this player's connection was cut in it
};
bool GetOwnDuelPanel(OwnDuelPanel &panel);
bool WalkerDueling(ClientID client);
uint PlayerHitDamage(WalkerItem weapon);
double PlayerHitReachM(WalkerItem weapon);
void HurtLocalSpectator(uint damage);

/** How often a client may hit another player at most, milliseconds (the server drops faster ones). */
static constexpr uint64_t NETWORK_HIT_MS = 150;

/* The rules of a duel (the player, 29. 12.: the pub is the ring, "vypni cheaty po dobu souboje"): kept by the server
 * outside the state of the game (NetworkServerWatchDuels()), ended by it with CmdEndWalkerDuel(). */
/* 30. 12. (the player: "kdo odejde ven prohrál. souboj který začne venku pokračuje kdekoli. 60 sekund na návrat zruš, ví
 * co dělá když zmačkne E a odejde, přerušení spojení je něco jiného, má 60 sekund na návrat, souboj je pausnutý čas
 * souboje dokud se nevrátí. 5 přerušení spojení u toho hráče ... prohrál"): out of the pub it began in, lost at once;
 * the connection cut, 60 s to be back (in the pub of the duel), the duel's time stopped meanwhile; the fifth cut lost. */
static constexpr uint64_t WALKER_DUEL_AWAY_MS = 60 * 1000;      ///< the connection cut so long (not back in the game, or not back in the pub it began in) the other wins
static constexpr int WALKER_DUEL_MOST_CUTS = 5;                 ///< the connection cut so many times in one duel: lost
static constexpr uint64_t WALKER_DUEL_LONGEST_MS = 15 * 60 * 1000; ///< a duel so long at most: then the one of more health wins, the same a draw

/** How a duel ended (CmdEndWalkerDuel()). */
enum WalkerDuelEnd : uint8_t {
	WALKER_DUEL_END_A_AWAY = 0, ///< a was away too long: b wins
	WALKER_DUEL_END_B_AWAY = 1, ///< b was away too long: a wins
	WALKER_DUEL_END_TIME = 2,   ///< the time up: the one of more health wins, the same health a draw
	WALKER_DUEL_END_BOTH_AWAY = 3, ///< both away too long: nobody wins (a stake of the Houba coin back to both)
	WALKER_DUEL_END_A_LEFT = 4, ///< a left the pub the duel began in (went out): b wins
	WALKER_DUEL_END_B_LEFT = 5, ///< b left it: a wins
	WALKER_DUEL_END_A_CUTS = 6, ///< a's connection cut the WALKER_DUEL_MOST_CUTS-th time: b wins
	WALKER_DUEL_END_B_CUTS = 7, ///< b's: a wins
	WALKER_DUEL_END_COUNT,
};

/** The setting of fights between the players (economy.walker_combat). */
enum WalkerCombat : uint8_t {
	WALKER_COMBAT_FORBIDDEN = 0, ///< never
	WALKER_COMBAT_CHALLENGE = 1, ///< only after a challenge: two walkers bumped into each other and both chose to fight (CmdWalkerMeet())
	WALKER_COMBAT_ANYTIME = 2,   ///< any time
};

/* The walker's health insurance (the player, 28. and 31. 10.: "the nurses will sell a monthly health insurance before
 * the church"; the price "is all the same to me"; "+10 every 3 s, yes"). */
static constexpr int64_t WALKER_NURSE_PRICE = 1000; ///< pounds a month of it, inflated as the dogs
static constexpr int WALKER_NURSE_DAYS = 30;        ///< a month of it, days of the economy
static constexpr uint8_t WALKER_NURSE_HEAL = 10;    ///< health the nurse gives back at a time ...
static constexpr uint WALKER_NURSE_HEAL_TICKS = 111; ///< ... every so many ticks of the game (3 s)

DEF_CMD_TRAIT(Commands::BuyWalkerItem, CmdBuyWalkerItem, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::UseWalkerItem, CmdUseWalkerItem, CommandFlag::Location, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::ShootWalkerItem, CmdShootWalkerItem, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::FeedWalkerItem, CmdFeedWalkerItem, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::HurtWalker, CmdHurtWalker, CommandFlag::Location, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::ReviveWalker, CmdReviveWalker, CommandFlag::Location, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::WalkerCheat, CmdWalkerCheat, {}, CommandType::Cheat)
DEF_CMD_TRAIT(Commands::BuyWalkerPet, CmdBuyWalkerPet, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::PickWalkerItem, CmdPickWalkerItem, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::PickWalkerMushroom, CmdPickWalkerMushroom, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::SetWalkerQuickKey, CmdSetWalkerQuickKey, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::PlantWalkerSeedling, CmdPlantWalkerSeedling, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::HarvestWalkerPlant, CmdHarvestWalkerPlant, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::BuyWalkerNurse, CmdBuyWalkerNurse, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::HealWalkerByNurse, CmdHealWalkerByNurse, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::PitchWalkerTent, CmdPitchWalkerTent, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::StrikeWalkerTent, CmdStrikeWalkerTent, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::ClaimWalker, CmdClaimWalker, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::HitPlayer, CmdHitPlayer, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::LeaveGrave, CmdLeaveGrave, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::WalkerMeet, CmdWalkerMeet, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::GiveWalkerItem, CmdGiveWalkerItem, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::SetWalkerFigure, CmdSetWalkerFigure, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::EndWalkerDuel, CmdEndWalkerDuel, CommandFlags({CommandFlag::Server, CommandFlag::Spectator}), CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::WalkerDuelClock, CmdWalkerDuelClock, CommandFlags({CommandFlag::Server, CommandFlag::Spectator}), CommandType::OtherManagement)
/* A spectator walking in the club switches them too (the visitor). */
DEF_CMD_TRAIT(Commands::ClubLights, CmdClubLights, CommandFlag::Spectator, CommandType::OtherManagement)

/** How near another player's walker must be to give it a thing, metres (the server checks it, network_server.cpp). */
static constexpr double WALKER_GIVE_REACH_M = 3.0;

#endif /* WALKER_CMD_H */
