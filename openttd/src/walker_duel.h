/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file walker_duel.h The referee of a duel (the player, 29. 12.: "rozhodči - po zápasu ukázat okno, log souboje kdy kdo
 * čim udeřil a kolik ubral zdraví, vítěze, sázka kolik bylo hub"). Every hit of a duel is a command of the game
 * (CmdHitPlayer()), so every computer writes the same log as it executes it; kept only in memory, not saved (a player
 * joining in the middle of a duel has its log from then on). Shown to both fighters as the duel ends.
 */

#ifndef WALKER_DUEL_H
#define WALKER_DUEL_H

#include "network/network_type.h"
#include "walker_inventory.h"
#include "strings_type.h"

/** One hit of a duel, as the referee writes it. */
struct WalkerDuelHit {
	uint32_t seconds = 0; ///< since the duel began, seconds of the game (its ticks: the same everywhere, a pause stops them)
	bool by_a = false;    ///< the first fighter hit the second (else the second the first)
	WalkerItem weapon = WalkerItem::End;
	uint8_t damage = 0;   ///< health taken
	uint8_t health = 0;   ///< health the hit one had left
};

/** A duel as the referee keeps it. */
struct WalkerDuelLog {
	ClientID a = ClientID::Invalid, b = ClientID::Invalid;
	std::string name_a, name_b;
	uint64_t start_tick = 0;  ///< TimerGameTick::counter as it began
	uint32_t stake = 0;       ///< HOUBA each put in (a duel for the Houba coin), 0 none
	std::vector<WalkerDuelHit> hits;
	/* As it ended. */
	bool over = false;
	int winner = -1;          ///< 0 a, 1 b, -1 a draw
	StringID why = INVALID_STRING_ID; ///< how it ended
	uint32_t seconds = 0;     ///< how long it went
};

void WalkerDuelBegun(ClientID a, ClientID b);
void WalkerDuelHitLogged(ClientID by, ClientID on, WalkerItem weapon, uint damage, uint health);
void WalkerDuelOver(ClientID a, ClientID b, ClientID winner, StringID why);
void ShowWalkerDuelLogWindow(const WalkerDuelLog &log);
const WalkerDuelLog *LastWalkerDuelLog();
void WalkerDuelStake(ClientID a, ClientID b, uint32_t stake);

#endif /* WALKER_DUEL_H */
