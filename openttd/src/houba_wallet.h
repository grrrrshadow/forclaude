/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file houba_wallet.h The wallet of the Houba coin in the game (the player, 30. 12.: "dame ten wallet do hry a je to";
 * grrrrf hra/3d/HOUBA-PENEZENKA-VE-HRE.md). Its seed is 12 English words of BIP39, as in the other wallets of Solana
 * (m/44'/501'/0'/0'), kept only in a file of the player's own folder, never in the settings, a save, a log, a command, the
 * chat or on a server. The server of the coin makes the transactions; the game reads each before it signs it, and signs
 * only what it was asked for.
 */

#ifndef HOUBA_WALLET_H
#define HOUBA_WALLET_H

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace HoubaWallet {

using Bytes32 = std::array<uint8_t, 32>;

/* The seed and the key. */
bool SystemRandom(std::span<uint8_t> buf);
std::vector<std::string> NewWords();

/** What is wrong with words typed in as a seed. */
enum class SeedProblem : uint8_t {
	None,     ///< good
	Count,    ///< not 12, 15, 18, 21 or 24 words
	Word,     ///< a word not of the list
	Checksum, ///< all words of the list, but their sum does not fit
};
SeedProblem ParseWords(std::string_view text, std::vector<std::string> &words, std::string &bad_word);
std::vector<std::string_view> WordsStartingWith(std::string_view prefix, size_t most);
std::array<uint8_t, 64> WordsToSeed(const std::vector<std::string> &words);
Bytes32 SeedToSecret(const std::array<uint8_t, 64> &seed);
Bytes32 PublicKey(const Bytes32 &secret);
std::array<uint8_t, 64> Sign(const Bytes32 &secret, std::span<const uint8_t> message);
void Wipe(void *data, size_t size);

/* Texts of bytes. */
std::string Base58(std::span<const uint8_t> data);
bool FromBase58(std::string_view text, std::vector<uint8_t> &out);
std::string Base64(std::span<const uint8_t> data);
bool FromBase64(std::string_view text, std::vector<uint8_t> &out);
std::string Hex(std::span<const uint8_t> data);
bool OnCurve(const Bytes32 &point);
Bytes32 TokenAccount(const Bytes32 &owner);

/** What a transaction of the server is to be for (CheckAndSign()). */
enum class TxKind : uint8_t {
	Claim,     ///< a drawing: the coins from the server's wallet to this one, the server pays for them
	Gift,      ///< coins of this wallet to another player's
	Stake,     ///< a stake of a duel into the vault
	StakeBack, ///< a stake taken back from the vault
};

/** What the transaction must be, besides its kind. */
struct TxExpect {
	TxKind kind = TxKind::Claim;
	uint64_t amount = 0;        ///< Gift: base units; Stake: base units (n * 10^6)
	Bytes32 to{};               ///< Gift: the other player's wallet
	std::array<uint8_t, 16> duel{}; ///< Stake: the vault's duel
	uint8_t side = 0;           ///< Stake: its side
};

bool CheckAndSign(std::vector<uint8_t> &tx, const Bytes32 &secret, const TxExpect &expect);
bool SelfTest(std::string &report);

/* The wallet of this computer: its file in the player's own folder. */
bool Exists();
std::string Address();
bool Copied();
void SetCopied();
bool Create(std::vector<std::string> &words);
bool Import(const std::vector<std::string> &words);
bool LoadWords(std::vector<std::string> &words);
bool LoadSecret(Bytes32 &secret);

} // namespace HoubaWallet

#endif /* HOUBA_WALLET_H */
