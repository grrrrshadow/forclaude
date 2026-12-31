/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file houba_wallet_gui.h The windows of the wallet of the Houba coin, its talk with the server, and the addresses of the players (houba_wallet.h). */

#ifndef HOUBA_WALLET_GUI_H
#define HOUBA_WALLET_GUI_H

#include "command_type.h"
#include "company_type.h"
#include "network/network_type.h"

/** What the wallet is sending (one thing at a time). */
enum class WalletJobKind : uint8_t {
	None,
	Claim,     ///< a drawing of mushrooms (its ID)
	Gift,      ///< coins to another player
	Stake,     ///< a stake of a duel (the vault's duel ID)
	StakeBack, ///< a stake taken back (the vault's duel ID)
};

void ShowHoubaWalletWindow();
void ShowHoubaGiftWindow(CompanyID company);
bool HoubaWalletStartClaim(const std::string &id, uint32_t mushrooms);
bool HoubaWalletStartStake(const std::string &id, uint8_t side, uint32_t n);
bool HoubaWalletStartStakeBack(const std::string &id);
bool HoubaWalletStartGift(ClientID to, uint64_t base);
bool HoubaWalletBusy();
std::string HoubaWalletJobText(WalletJobKind kind, std::string_view key);
bool HoubaWalletSeedShown();
std::string HoubaWalletAddressOf(ClientID client);
bool HoubaWalletGiftPossible(CompanyID company);
void HoubaWalletAnnounceDue();
std::string RigHoubaWallet(std::string_view what, std::string_view arg);

CommandCost CmdWalletAddress(DoCommandFlags flags, const std::string &address);
DEF_CMD_TRAIT(Commands::WalletAddress, CmdWalletAddress, CommandFlags({}), CommandType::OtherManagement)

#endif /* HOUBA_WALLET_GUI_H */
