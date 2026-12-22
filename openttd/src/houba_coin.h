/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file houba_coin.h The Houba coin, a meme coin and a souvenir of the game: each mushroom the walker picks is one to
 * be drawn into a wallet by a QR code of Solana Pay (grrrrf hra/3d/HOUBA-COIN-PRO-HRU.md). The game never talks to
 * the blockchain: it shows the code, a server of the player's makes the transfer the wallet asks for.
 */

#ifndef HOUBA_COIN_H
#define HOUBA_COIN_H

#include "command_type.h"

static constexpr uint32_t HOUBA_COIN_DRAW_MIN = 10;  ///< mushrooms a drawing is for at least ...
static constexpr uint32_t HOUBA_COIN_DRAW_MAX = 200; ///< ... and at most; the rest waits for the next one (the server pays no more)
static constexpr size_t HOUBA_COIN_ID_LENGTH = 32;   ///< hex digits of a drawing's ID: 16 random bytes
/** The version of the game in the link ("&v="), raised by one in each version that goes out to the players: the server pays
 * the versions from its MIN_VERZE on, so an old one can be stopped without a new one of the game (grrrrf HOUBA-COIN-PRO-HRU.md, 3). */
static constexpr uint32_t HOUBA_COIN_VERZE = 1;
static constexpr const char *HOUBA_COIN_SERVER = "https://houbacoin.pages.dev"; ///< the server's address, the default of gui.houba_coin_server
static constexpr std::string_view HOUBA_COIN_OLD_SERVER = "https://houba.houbacoin.workers.dev"; ///< its first, still working for old builds; a config holding it is moved on

CommandCost CmdHoubaCoinStartDrawing(DoCommandFlags flags, const std::string &id);
CommandCost CmdHoubaCoinDone(DoCommandFlags flags, const std::string &id);

DEF_CMD_TRAIT(Commands::HoubaCoinStartDrawing, CmdHoubaCoinStartDrawing, {}, CommandType::OtherManagement)
DEF_CMD_TRAIT(Commands::HoubaCoinDone, CmdHoubaCoinDone, {}, CommandType::OtherManagement)

bool IsHoubaCoinId(std::string_view id);
std::string NewHoubaCoinId();
std::string HoubaCoinServer();
std::string HoubaCoinLink(std::string_view server, std::string_view id, uint32_t mushrooms);
bool HoubaCoinQR(std::string_view text, std::vector<bool> &modules, int &size);
bool SaveHoubaCoinQR(std::string_view text, const std::string &file);
void ShowHoubaCoinWindow();

/** What the server said of this version of the game (GET /verze, step 4). */
enum class HoubaCoinVersion : uint8_t {
	Asking,  ///< asked, no answer yet
	Pays,    ///< it pays this version out
	TooOld,  ///< this version is below its MIN_VERZE: no QR code, "download a new version"
	Stopped, ///< it pays nothing out now ("vyplaci": false)
	Unknown, ///< no answer (a network error, an odd reply): the QR code shown all the same, the server refuses an old one anyway
};

/** What the server said of a drawing (GET /status?id=, step 4). */
enum class HoubaCoinStatus : uint8_t {
	None,    ///< not answered yet
	Waiting, ///< not paid out yet ("ceka", "neznamy", anything else)
	Paid,    ///< paid out: the drawing is collected
	Error,   ///< a network error: nothing changes, only the text says so
};

void AskHoubaCoinVersion(std::string_view server);
HoubaCoinVersion HoubaCoinVersionAnswer();
void AskHoubaCoinStatus(std::string_view server, std::string_view id);
HoubaCoinStatus HoubaCoinStatusAnswer(std::string_view id);
HoubaCoinVersion ParseHoubaCoinVersion(std::string_view reply);
bool ParseHoubaCoinPaid(std::string_view reply);

#endif /* HOUBA_COIN_H */
