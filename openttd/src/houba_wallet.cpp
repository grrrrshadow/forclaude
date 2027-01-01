/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file houba_wallet.cpp The wallet of the Houba coin in the game: its seed, key, file and the check of a transaction before it is signed. */

#include "stdafx.h"
#include "houba_wallet.h"
#include "core/format.hpp"
#include "fileio_func.h"
#include "network/network.h"
#include "3rdparty/monocypher/monocypher-ed25519.h"
#include "table/houba_bip39_words.h"

#include <filesystem>
#include <fstream>
#if defined(_WIN32)
#	include <windows.h>
#	include <bcrypt.h>
#else
#	include <fcntl.h>
#	include <unistd.h>
#	include <sys/stat.h>
#endif

#include "safeguards.h"

extern std::string _config_file; ///< this build's own config file (fileio.cpp), the wallet beside it

namespace HoubaWallet {

/* ---------------------------------------------------------------- the system's random */

/**
 * Bytes of the system's own random, never the game's (the seed of a wallet): BCryptGenRandom on Windows, arc4random on
 * Apple's and the BSDs, /dev/urandom elsewhere (Linux, Android). No weaker one in its place: false, and no wallet made.
 * @param buf where
 */
bool SystemRandom(std::span<uint8_t> buf)
{
#if defined(_WIN32)
	return BCryptGenRandom(nullptr, static_cast<PUCHAR>(buf.data()), static_cast<ULONG>(buf.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
#elif defined(__APPLE__) || defined(__NetBSD__) || defined(__FreeBSD__) || defined(__OpenBSD__)
	arc4random_buf(buf.data(), buf.size());
	return true;
#else
	const int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd < 0) return false;
	size_t got = 0;
	while (got < buf.size()) {
		const ssize_t n = read(fd, buf.data() + got, buf.size() - got);
		if (n <= 0) break;
		got += static_cast<size_t>(n);
	}
	close(fd);
	return got == buf.size();
#endif
}

/** Overwrite memory of a secret so the compiler keeps it. */
void Wipe(void *data, size_t size)
{
	crypto_wipe(data, size);
}

/* ---------------------------------------------------------------- SHA-256 (the address of a token account) */

static void Sha256(std::span<const uint8_t> data, uint8_t out[32])
{
	static constexpr uint32_t K[64] = {
		0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
		0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
		0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
		0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
		0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
		0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
		0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
		0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
	uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	std::vector<uint8_t> m(data.begin(), data.end());
	const uint64_t bits = static_cast<uint64_t>(data.size()) * 8;
	m.push_back(0x80);
	while (m.size() % 64 != 56) m.push_back(0);
	for (int i = 7; i >= 0; i--) m.push_back(static_cast<uint8_t>(bits >> (i * 8)));
	auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
	for (size_t off = 0; off < m.size(); off += 64) {
		uint32_t w[64];
		for (int i = 0; i < 16; i++) w[i] = (uint32_t{m[off + i * 4]} << 24) | (uint32_t{m[off + i * 4 + 1]} << 16) | (uint32_t{m[off + i * 4 + 2]} << 8) | m[off + i * 4 + 3];
		for (int i = 16; i < 64; i++) {
			const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
			const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int i = 0; i < 64; i++) {
			const uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
			const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
			hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
	}
	for (int i = 0; i < 8; i++) {
		for (int j = 0; j < 4; j++) out[i * 4 + j] = static_cast<uint8_t>(h[i] >> (24 - j * 8));
	}
}

/* ---------------------------------------------------------------- whether 32 bytes are a point of ed25519 (TweetNaCl's unpackneg) */

using Gf = int64_t[16];
static const Gf GF1 = {1};
static const Gf GF_D = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070, 0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203};
static const Gf GF_I = {0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43, 0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83};

static void GfSet(Gf r, const Gf a) { for (int i = 0; i < 16; i++) r[i] = a[i]; }
static void GfCarry(Gf o)
{
	for (int i = 0; i < 16; i++) {
		o[i] += (int64_t{1} << 16);
		const int64_t c = o[i] >> 16;
		o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
		o[i] -= c * (int64_t{1} << 16);
	}
}
static void GfSel(Gf p, Gf q, int b)
{
	const int64_t c = ~(b - 1);
	for (int i = 0; i < 16; i++) {
		const int64_t t = c & (p[i] ^ q[i]);
		p[i] ^= t;
		q[i] ^= t;
	}
}
static void GfPack(uint8_t o[32], const Gf n)
{
	Gf m, t;
	GfSet(t, n);
	GfCarry(t); GfCarry(t); GfCarry(t);
	for (int j = 0; j < 2; j++) {
		m[0] = t[0] - 0xffed;
		for (int i = 1; i < 15; i++) {
			m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
			m[i - 1] &= 0xffff;
		}
		m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
		const int b = static_cast<int>((m[15] >> 16) & 1);
		m[14] &= 0xffff;
		GfSel(t, m, 1 - b);
	}
	for (int i = 0; i < 16; i++) {
		o[2 * i] = static_cast<uint8_t>(t[i] & 0xff);
		o[2 * i + 1] = static_cast<uint8_t>(t[i] >> 8);
	}
}
static bool GfNeq(const Gf a, const Gf b)
{
	uint8_t c[32], d[32];
	GfPack(c, a);
	GfPack(d, b);
	return !std::equal(c, c + 32, d);
}
static void GfUnpack(Gf o, const uint8_t n[32])
{
	for (int i = 0; i < 16; i++) o[i] = n[2 * i] + (int64_t{n[2 * i + 1]} << 8);
	o[15] &= 0x7fff;
}
static void GfAdd(Gf o, const Gf a, const Gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static void GfSub(Gf o, const Gf a, const Gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] - b[i]; }
static void GfMul(Gf o, const Gf a, const Gf b)
{
	int64_t t[31] = {};
	for (int i = 0; i < 16; i++) {
		for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
	}
	for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
	for (int i = 0; i < 16; i++) o[i] = t[i];
	GfCarry(o);
	GfCarry(o);
}
static void GfSquare(Gf o, const Gf a) { GfMul(o, a, a); }
static void GfPow2523(Gf o, const Gf i)
{
	Gf c;
	GfSet(c, i);
	for (int a = 250; a >= 0; a--) {
		GfSquare(c, c);
		if (a != 1) GfMul(c, c, i);
	}
	GfSet(o, c);
}

/**
 * Whether 32 bytes are a point of the curve ed25519 (as Solana's PublicKey.isOnCurve): an address off it belongs to a
 * program (a token account), one on it can be a wallet.
 * @param point the bytes
 */
bool OnCurve(const Bytes32 &point)
{
	Gf x, y, z, num, den, den2, den4, den6, chk, t;
	GfSet(z, GF1);
	GfUnpack(y, point.data());
	GfSquare(num, y);
	GfMul(den, num, GF_D);
	GfSub(num, num, z);
	GfAdd(den, z, den);
	GfSquare(den2, den);
	GfSquare(den4, den2);
	GfMul(den6, den4, den2);
	GfMul(t, den6, num);
	GfMul(t, t, den);
	GfPow2523(t, t);
	GfMul(t, t, num);
	GfMul(t, t, den);
	GfMul(t, t, den);
	GfMul(x, t, den);
	GfSquare(chk, x);
	GfMul(chk, chk, den);
	if (GfNeq(chk, num)) GfMul(x, x, GF_I);
	GfSquare(chk, x);
	GfMul(chk, chk, den);
	return !GfNeq(chk, num);
}

/* ---------------------------------------------------------------- texts of bytes */

static constexpr std::string_view BASE58_ALPHABET = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

std::string Base58(std::span<const uint8_t> data)
{
	size_t zeros = 0;
	while (zeros < data.size() && data[zeros] == 0) zeros++;
	std::vector<uint8_t> digits; // base 58, the lowest first
	for (size_t i = zeros; i < data.size(); i++) {
		uint32_t carry = data[i];
		for (uint8_t &d : digits) {
			carry += static_cast<uint32_t>(d) << 8;
			d = static_cast<uint8_t>(carry % 58);
			carry /= 58;
		}
		while (carry > 0) {
			digits.push_back(static_cast<uint8_t>(carry % 58));
			carry /= 58;
		}
	}
	std::string out(zeros, '1');
	for (auto it = digits.rbegin(); it != digits.rend(); ++it) out += BASE58_ALPHABET[*it];
	return out;
}

bool FromBase58(std::string_view text, std::vector<uint8_t> &out)
{
	out.clear();
	size_t zeros = 0;
	while (zeros < text.size() && text[zeros] == '1') zeros++;
	std::vector<uint8_t> bytes; // base 256, the lowest first
	for (size_t i = zeros; i < text.size(); i++) {
		const size_t v = BASE58_ALPHABET.find(text[i]);
		if (v == std::string_view::npos) return false;
		uint32_t carry = static_cast<uint32_t>(v);
		for (uint8_t &b : bytes) {
			carry += static_cast<uint32_t>(b) * 58;
			b = static_cast<uint8_t>(carry & 0xff);
			carry >>= 8;
		}
		while (carry > 0) {
			bytes.push_back(static_cast<uint8_t>(carry & 0xff));
			carry >>= 8;
		}
	}
	out.assign(zeros, 0);
	out.insert(out.end(), bytes.rbegin(), bytes.rend());
	return true;
}

static constexpr std::string_view BASE64_ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string Base64(std::span<const uint8_t> data)
{
	std::string out;
	for (size_t i = 0; i < data.size(); i += 3) {
		const uint32_t n = (uint32_t{data[i]} << 16) | (i + 1 < data.size() ? uint32_t{data[i + 1]} << 8 : 0) | (i + 2 < data.size() ? data[i + 2] : 0);
		out += BASE64_ALPHABET[(n >> 18) & 63];
		out += BASE64_ALPHABET[(n >> 12) & 63];
		out += i + 1 < data.size() ? BASE64_ALPHABET[(n >> 6) & 63] : '=';
		out += i + 2 < data.size() ? BASE64_ALPHABET[n & 63] : '=';
	}
	return out;
}

bool FromBase64(std::string_view text, std::vector<uint8_t> &out)
{
	out.clear();
	uint32_t acc = 0;
	int bits = 0;
	for (char ch : text) {
		if (ch == '=') break;
		const size_t v = BASE64_ALPHABET.find(ch);
		if (v == std::string_view::npos) return false;
		acc = (acc << 6) | static_cast<uint32_t>(v);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out.push_back(static_cast<uint8_t>((acc >> bits) & 0xff));
		}
	}
	return true;
}

std::string Hex(std::span<const uint8_t> data)
{
	std::string out;
	for (uint8_t b : data) out += fmt::format("{:02x}", b);
	return out;
}

/** An address of Solana written in base58, as bytes (the constants of the programs). */
static Bytes32 Key(std::string_view text)
{
	std::vector<uint8_t> v;
	Bytes32 k{};
	if (FromBase58(text, v) && v.size() == 32) std::copy(v.begin(), v.end(), k.begin());
	return k;
}

static const Bytes32 PROGRAM_COMPUTE_BUDGET = Key("ComputeBudget111111111111111111111111111111");
static const Bytes32 PROGRAM_TOKEN_ACCOUNT = Key("ATokenGPvbdGVxr1b2hvZbsiqW5xWH25efTNsLJA8knL");
static const Bytes32 PROGRAM_TOKEN = Key("TokenzQdBNbLqP5VEhdkAS6EPFLC1PHnBqCXEpPxuEb");
static const Bytes32 PROGRAM_VAULT = Key("G6tKzNeb4smAsYoWUtFdbf4ygvFxkHiWQVRzcScwaQwR");
static const Bytes32 HOUBA_MINT = Key("6b8BsBkx3YCrjmkWhbXaEMK8vdtg7Fva38pDxdMKjzeA");

/**
 * The account of HOUBA of a wallet: the address the program of token accounts derives of it, the token program and the
 * mint (findProgramAddress: the highest bump whose hash is off the curve).
 * @param owner the wallet
 */
Bytes32 TokenAccount(const Bytes32 &owner)
{
	static constexpr std::string_view MARK = "ProgramDerivedAddress";
	for (int bump = 255; bump >= 0; bump--) {
		std::vector<uint8_t> in;
		in.insert(in.end(), owner.begin(), owner.end());
		in.insert(in.end(), PROGRAM_TOKEN.begin(), PROGRAM_TOKEN.end());
		in.insert(in.end(), HOUBA_MINT.begin(), HOUBA_MINT.end());
		in.push_back(static_cast<uint8_t>(bump));
		in.insert(in.end(), PROGRAM_TOKEN_ACCOUNT.begin(), PROGRAM_TOKEN_ACCOUNT.end());
		in.insert(in.end(), MARK.begin(), MARK.end());
		Bytes32 h;
		Sha256(in, h.data());
		if (!OnCurve(h)) return h;
	}
	return {};
}

/* ---------------------------------------------------------------- the seed */

/** The index of a word of the list, -1 none. */
static int WordIndex(std::string_view word)
{
	const auto it = std::lower_bound(std::begin(HOUBA_BIP39_WORDS), std::end(HOUBA_BIP39_WORDS), word, [](const char *a, std::string_view b) { return std::string_view(a) < b; });
	if (it == std::end(HOUBA_BIP39_WORDS) || std::string_view(*it) != word) return -1;
	return static_cast<int>(it - std::begin(HOUBA_BIP39_WORDS));
}

/**
 * Words of the list beginning so (the player typing a seed: four letters tell a word of BIP39 for sure).
 * @param prefix the beginning, small letters
 * @param most at most so many
 */
std::vector<std::string_view> WordsStartingWith(std::string_view prefix, size_t most)
{
	std::vector<std::string_view> out;
	if (prefix.empty()) return out;
	auto it = std::lower_bound(std::begin(HOUBA_BIP39_WORDS), std::end(HOUBA_BIP39_WORDS), prefix, [](const char *a, std::string_view b) { return std::string_view(a) < b; });
	for (; it != std::end(HOUBA_BIP39_WORDS) && std::string_view(*it).starts_with(prefix) && out.size() < most; ++it) out.emplace_back(*it);
	return out;
}

/** Words of a number of bits of random (BIP39): the bits, then the first bits of their SHA-256, 11 bits a word. */
static std::vector<std::string> EntropyToWords(std::span<const uint8_t> entropy)
{
	uint8_t hash[32];
	Sha256(entropy, hash);
	std::vector<bool> bits;
	for (uint8_t b : entropy) for (int i = 7; i >= 0; i--) bits.push_back((b >> i) & 1);
	for (size_t i = 0; i < entropy.size() * 8 / 32; i++) bits.push_back((hash[i / 8] >> (7 - i % 8)) & 1);
	std::vector<std::string> words;
	for (size_t w = 0; w + 11 <= bits.size(); w += 11) {
		int idx = 0;
		for (size_t i = 0; i < 11; i++) idx = (idx << 1) | (bits[w + i] ? 1 : 0);
		words.emplace_back(HOUBA_BIP39_WORDS[idx]);
	}
	Wipe(hash, sizeof(hash));
	return words;
}

/** A new seed: 12 words of 128 bits of the system's random; empty when there is no random of the system. */
std::vector<std::string> NewWords()
{
	std::array<uint8_t, 16> entropy;
	if (!SystemRandom(entropy)) return {};
	std::vector<std::string> words = EntropyToWords(entropy);
	Wipe(entropy.data(), entropy.size());
	return words;
}

/**
 * Words typed in as a seed: the size of the letters and spaces more do not matter, a word may be given by its first four
 * letters (or more) when no other word of the list begins so.
 * @param text what was typed
 * @param[out] words the words, whole, when they are good
 * @param[out] bad_word with SeedProblem::Word, the word not of the list
 */
SeedProblem ParseWords(std::string_view text, std::vector<std::string> &words, std::string &bad_word)
{
	words.clear();
	std::string cur;
	auto flush = [&]() {
		if (!cur.empty()) words.push_back(std::move(cur));
		cur.clear();
	};
	for (char ch : text) {
		if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == ',' || ch == ';') {
			flush();
		} else {
			cur += (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
		}
	}
	flush();
	for (std::string &w : words) {
		if (WordIndex(w) >= 0) continue;
		const auto starts = WordsStartingWith(w, 2);
		if (w.size() >= 4 && starts.size() == 1) {
			w = std::string(starts[0]);
			continue;
		}
		bad_word = w;
		return SeedProblem::Word;
	}
	if (words.size() < 12 || words.size() > 24 || words.size() % 3 != 0) return SeedProblem::Count;
	/* Its sum: the last bits of the words are the first of the SHA-256 of the rest. */
	std::vector<bool> bits;
	for (const std::string &w : words) {
		const int idx = WordIndex(w);
		for (int i = 10; i >= 0; i--) bits.push_back((idx >> i) & 1);
	}
	const size_t check_bits = bits.size() / 33, ent_bits = bits.size() - check_bits;
	std::vector<uint8_t> entropy(ent_bits / 8, 0);
	for (size_t i = 0; i < ent_bits; i++) if (bits[i]) entropy[i / 8] |= static_cast<uint8_t>(1 << (7 - i % 8));
	uint8_t hash[32];
	Sha256(entropy, hash);
	bool good = true;
	for (size_t i = 0; i < check_bits; i++) {
		if (bits[ent_bits + i] != (((hash[i / 8] >> (7 - i % 8)) & 1) != 0)) good = false;
	}
	Wipe(entropy.data(), entropy.size());
	Wipe(hash, sizeof(hash));
	return good ? SeedProblem::None : SeedProblem::Checksum;
}

/** The seed of BIP39 of the words, with no password: PBKDF2-HMAC-SHA512, the salt "mnemonic", 2048 rounds, 64 bytes. */
std::array<uint8_t, 64> WordsToSeed(const std::vector<std::string> &words)
{
	std::string phrase;
	for (const std::string &w : words) {
		if (!phrase.empty()) phrase += ' ';
		phrase += w;
	}
	const uint8_t *pw = reinterpret_cast<const uint8_t *>(phrase.data());
	static constexpr uint8_t SALT[] = {'m', 'n', 'e', 'm', 'o', 'n', 'i', 'c', 0, 0, 0, 1};
	std::array<uint8_t, 64> u, out;
	crypto_sha512_hmac(u.data(), pw, phrase.size(), SALT, sizeof(SALT));
	out = u;
	for (int r = 1; r < 2048; r++) {
		crypto_sha512_hmac(u.data(), pw, phrase.size(), u.data(), u.size());
		for (size_t i = 0; i < out.size(); i++) out[i] ^= u[i];
	}
	Wipe(u.data(), u.size());
	Wipe(phrase.data(), phrase.size());
	return out;
}

/** The secret key of the seed as the wallets of Solana derive it: SLIP-0010 ed25519, m/44'/501'/0'/0'. */
Bytes32 SeedToSecret(const std::array<uint8_t, 64> &seed)
{
	static constexpr std::string_view CURVE = "ed25519 seed";
	std::array<uint8_t, 64> i;
	crypto_sha512_hmac(i.data(), reinterpret_cast<const uint8_t *>(CURVE.data()), CURVE.size(), seed.data(), seed.size());
	for (uint32_t index : {44u, 501u, 0u, 0u}) {
		const uint32_t h = index | 0x80000000u;
		std::array<uint8_t, 37> data;
		data[0] = 0;
		std::copy_n(i.begin(), 32, data.begin() + 1);
		data[33] = static_cast<uint8_t>(h >> 24);
		data[34] = static_cast<uint8_t>(h >> 16);
		data[35] = static_cast<uint8_t>(h >> 8);
		data[36] = static_cast<uint8_t>(h);
		std::array<uint8_t, 64> next;
		crypto_sha512_hmac(next.data(), i.data() + 32, 32, data.data(), data.size());
		i = next;
		Wipe(next.data(), next.size());
		Wipe(data.data(), data.size());
	}
	Bytes32 secret;
	std::copy_n(i.begin(), 32, secret.begin());
	Wipe(i.data(), i.size());
	return secret;
}

/** The public key, the address, of a secret key (ed25519 with SHA-512, as Solana's). */
Bytes32 PublicKey(const Bytes32 &secret)
{
	uint8_t seed[32], sk[64];
	Bytes32 pub;
	std::copy(secret.begin(), secret.end(), seed);
	crypto_ed25519_key_pair(sk, pub.data(), seed); // it wipes the seed
	Wipe(sk, sizeof(sk));
	return pub;
}

/** A signature of ed25519 with SHA-512 (Solana's), not Monocypher's own crypto_eddsa of BLAKE2b. */
std::array<uint8_t, 64> Sign(const Bytes32 &secret, std::span<const uint8_t> message)
{
	uint8_t seed[32], sk[64], pub[32];
	std::copy(secret.begin(), secret.end(), seed);
	crypto_ed25519_key_pair(sk, pub, seed);
	std::array<uint8_t, 64> sig;
	crypto_ed25519_sign(sig.data(), sk, message.data(), message.size());
	Wipe(sk, sizeof(sk));
	return sig;
}

/* ---------------------------------------------------------------- the check of a transaction */

/** Reads the bytes of a transaction, false once past its end. */
struct TxReader {
	std::span<const uint8_t> data;
	size_t pos = 0;
	bool ok = true;

	uint8_t Byte()
	{
		if (pos >= data.size()) {
			ok = false;
			return 0;
		}
		return data[pos++];
	}

	/** A number of Solana's compact-u16. */
	uint32_t Compact()
	{
		uint32_t v = 0;
		for (int i = 0; i < 3; i++) {
			const uint8_t b = this->Byte();
			v |= static_cast<uint32_t>(b & 0x7f) << (7 * i);
			if ((b & 0x80) == 0) return v;
		}
		ok = false;
		return 0;
	}

	std::span<const uint8_t> Take(size_t n)
	{
		if (pos + n > data.size()) {
			ok = false;
			pos = data.size();
			return {};
		}
		auto s = data.subspan(pos, n);
		pos += n;
		return s;
	}
};

static uint64_t ReadU64(std::span<const uint8_t> d, size_t at)
{
	uint64_t v = 0;
	for (int i = 7; i >= 0; i--) v = (v << 8) | d[at + i];
	return v;
}

/**
 * Read a transaction the server made before signing it (grrrrf HOUBA-PENEZENKA-VE-HRE.md, "Podpis a kontrola před ním"),
 * and sign it only when everything fits: the old format, this wallet pays its fee, only the programs of a drawing, a
 * gift or the vault, small fees, and its one work just the one asked for. The signature goes in its place, the others
 * (the server's, the referee's) stay. So not even a broken server of the coin gets anything more out of the wallet.
 * @param[in,out] tx the transaction, signed when true
 * @param secret this wallet's key
 * @param expect what it is to be
 * @return whether it was signed
 */
bool CheckAndSign(std::vector<uint8_t> &tx, const Bytes32 &secret, const TxExpect &expect)
{
	const Bytes32 me = PublicKey(secret);
	TxReader r{tx};
	const uint32_t nsig = r.Compact();
	const size_t sig_at = r.pos;
	r.Take(static_cast<size_t>(nsig) * 64);
	const size_t msg_at = r.pos;
	if (!r.ok || nsig == 0 || msg_at >= tx.size()) return false;
	const uint8_t head = r.Byte();
	if ((head & 0x80) != 0 || head != nsig) return false; // a versioned message, or not as many signatures as it asks
	r.Byte();
	r.Byte();
	const uint32_t naccounts = r.Compact();
	if (!r.ok || naccounts == 0 || naccounts > 64) return false;
	std::vector<Bytes32> accounts(naccounts);
	for (Bytes32 &a : accounts) {
		auto s = r.Take(32);
		if (!r.ok) return false;
		std::copy(s.begin(), s.end(), a.begin());
	}
	if (accounts[0] != me) return false; // this wallet pays the fee: its signature in place 0
	for (uint32_t i = 1; i < naccounts; i++) if (accounts[i] == me && i < nsig) return false;
	r.Take(32); // the blockhash
	const uint32_t ninstr = r.Compact();
	if (!r.ok || ninstr == 0 || ninstr > 16) return false;
	int token_work = 0, vault_work = 0, new_accounts = 0;
	bool kind_ok = false;
	for (uint32_t k = 0; k < ninstr; k++) {
		const uint8_t prog = r.Byte();
		const uint32_t nacc = r.Compact();
		std::vector<uint8_t> acc;
		for (uint32_t i = 0; i < nacc && r.ok; i++) acc.push_back(r.Byte());
		const uint32_t ndata = r.Compact();
		const auto data = r.Take(ndata);
		if (!r.ok || prog >= naccounts) return false;
		for (uint8_t a : acc) if (a >= naccounts) return false;
		const Bytes32 &program = accounts[prog];
		auto account = [&](size_t i) -> const Bytes32 & { return accounts[acc[i]]; };
		if (program == PROGRAM_COMPUTE_BUDGET) {
			if (data.empty()) return false;
			if (data[0] == 2) {
				if (data.size() < 5) return false;
				const uint32_t units = data[1] | (uint32_t{data[2]} << 8) | (uint32_t{data[3]} << 16) | (uint32_t{data[4]} << 24);
				if (units > 200000) return false;
			} else if (data[0] == 3) {
				if (data.size() < 9 || ReadU64(data, 1) > 1000000) return false;
			} else {
				return false;
			}
		} else if (program == PROGRAM_TOKEN_ACCOUNT) {
			/* A token account made if it is not there yet (this wallet's, or the other player's at a first gift), of HOUBA only. */
			if (data.size() != 1 || data[0] != 1 || acc.size() < 4 || account(3) != HOUBA_MINT) return false;
			if (++new_accounts > 2) return false;
		} else if (program == PROGRAM_TOKEN) {
			if (data.size() < 9 || data[0] != 12 || acc.size() < 4) return false;
			token_work++;
			if (expect.kind == TxKind::Claim) {
				kind_ok = account(3) != me; // the server's wallet pays out, not this one
			} else if (expect.kind == TxKind::Gift) {
				kind_ok = account(1) == HOUBA_MINT && account(3) == me && ReadU64(data, 1) == expect.amount && account(2) == TokenAccount(expect.to);
			}
		} else if (program == PROGRAM_VAULT) {
			if (data.empty()) return false;
			vault_work++;
			if (expect.kind == TxKind::Stake) {
				kind_ok = data.size() >= 26 && data[0] == 2 && std::equal(expect.duel.begin(), expect.duel.end(), data.begin() + 1) && data[17] == expect.side && ReadU64(data, 18) == expect.amount;
			} else if (expect.kind == TxKind::StakeBack) {
				kind_ok = data[0] == 3 || data[0] == 5;
			}
		} else {
			return false; // no other program, not even the system's (a transfer of SOL)
		}
	}
	if (!r.ok || r.pos != tx.size()) return false;
	const bool token_kind = expect.kind == TxKind::Claim || expect.kind == TxKind::Gift;
	if (token_kind ? (token_work != 1 || vault_work != 0) : (vault_work != 1 || token_work != 0)) return false;
	if (!kind_ok) return false;
	const auto sig = Sign(secret, std::span<const uint8_t>(tx).subspan(msg_at));
	std::copy(sig.begin(), sig.end(), tx.begin() + sig_at);
	return true;
}

/* ---------------------------------------------------------------- the test of the numbers of the contract */

/**
 * The known seeds of the contract, all the way to the signature of "houba" (the console's 'penezenka test'). Only these
 * public words, never the player's.
 * @param[out] report what came out
 */
bool SelfTest(std::string &report)
{
	struct Vector { const char *words, *seed, *secret, *address, *sig; };
	static constexpr Vector V[] = {
		{"abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about",
			"5eb00bbddcf069084889a8ab9155568165f5c453ccb85e70811aaed6f6da5fc19a5ac40b389cd370d086206dec8aa6c43daea6690f20ad3d8d48b2d2ce9e38e4",
			"37df573b3ac4ad5b522e064e25b63ea16bcbe79d449e81a0268d1047948bb445", "HAgk14JpMQLgt6rVgv7cBQFJWFto5Dqxi472uT3DKpqk",
			"183fb8fec2e03cc0455171f0533fd9554cd1f0b0da8a375e8053eb91e35cc531eacf9e9b9b945312473e7612bf2a19e501e31283eb8e087e14c581a4b860910b"},
		{"legal winner thank year wave sausage worth useful legal winner thank yellow",
			"878386efb78845b3355bd15ea4d39ef97d179cb712b77d5c12b6be415fffeffe5f377ba02bf3f8544ab800b955e51fbff09828f682052a20faa6addbbddfb096",
			"6987bdb06aa8a243a3019f41489ffa8e609c953a885a748d1849a8df760aa479", "BLeUXTx9thHGT7VJUtF9vHEmfMDgW1nnKZ9UVer2CoLX",
			"8a189ae143fa402bdcddab519e824cf6f0e1b7a905352524f4cb675b0544f37c8bd96c3385802b916c34c8e43a52bf2f4a4009cddc31c5b2cd3e7e46bb474207"},
	};
	bool all = true;
	for (const Vector &v : V) {
		std::vector<std::string> words;
		std::string bad;
		const SeedProblem p = ParseWords(v.words, words, bad);
		const auto seed = WordsToSeed(words);
		const Bytes32 secret = SeedToSecret(seed);
		const std::string addr = Base58(PublicKey(secret));
		static constexpr std::string_view HOUBA = "houba";
		const auto sig = Sign(secret, std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(HOUBA.data()), HOUBA.size()));
		const bool ok = p == SeedProblem::None && Hex(seed) == v.seed && Hex(secret) == v.secret && addr == v.address && Hex(sig) == v.sig;
		report += fmt::format("{} {}: slova {}, seed {}, klic {}, adresa {}, podpis {}\n", ok ? "ok" : "CHYBA", v.address, p == SeedProblem::None ? "ok" : "chyba",
				Hex(seed) == v.seed ? "ok" : "chyba", Hex(secret) == v.secret ? "ok" : "chyba", addr == v.address ? "ok" : addr, Hex(sig) == v.sig ? "ok" : "chyba");
		all &= ok;
	}
	/* A changed word: its sum does not fit; an unknown word; a short seed; the first four letters. */
	std::vector<std::string> w;
	std::string bad;
	const bool sum = ParseWords("abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon", w, bad) == SeedProblem::Checksum;
	const bool word = ParseWords("abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon houba", w, bad) == SeedProblem::Word && bad == "houba";
	const bool count = ParseWords("abandon about", w, bad) == SeedProblem::Count;
	const bool four = ParseWords("  ABAN aban Aband abandon abandon abandon abandon abandon abandon abandon abandon abou ", w, bad) == SeedProblem::None && w.back() == "about";
	report += fmt::format("{} kontrola slov: soucet {}, nezname slovo {}, pocet {}, ctyri pismena {}\n", sum && word && count && four ? "ok" : "CHYBA", sum, word, count, four);
	all &= sum && word && count && four;
	const auto fresh = NewWords();
	const bool fresh_ok = fresh.size() == 12 && ParseWords([&] { std::string t; for (const auto &x : fresh) t += x + " "; return t; }(), w, bad) == SeedProblem::None;
	report += fmt::format("{} nova slova ze systemu: {} slov, soucet {}\n", fresh_ok ? "ok" : "CHYBA", fresh.size(), fresh_ok ? "sedi" : "nesedi");
	all &= fresh_ok;
	return all;
}

/* ---------------------------------------------------------------- the file of the wallet */

static constexpr std::string_view WALLET_FILE = "houba_penezenka.txt";

static std::string _address; ///< this computer's wallet's address, once read (public, not secret)
static int _copied = -1;     ///< the player said the words are written down: -1 not read yet

/**
 * Where the file is: beside this build's own config file (openttddecouple.cfg, in the game's portable folder; the player,
 * 1. 1. 2027: "kam jsi dal soubor peněženky? do adresaře vanilla ottd? my jsme odtantud všechno přesunuli do adresaře
 * portable hry ... domluvili jsme se adresař saves, dej wallet o adresař vejš k openttddecouple.cfg"), not in the personal
 * folder the game shares with the vanilla game.
 */
static std::string WalletPath()
{
	const size_t end = _config_file.find_last_of(PATHSEPCHAR);
	return (end == std::string::npos ? std::string() : _config_file.substr(0, end + 1)) + std::string(WALLET_FILE);
}

/** A file written whole, readable only by the player where the system can say so. */
static bool WriteRaw(const std::string &path, std::string_view text)
{
	bool ok = false;
#if defined(_WIN32)
	if (FILE *f = _wfopen(OTTD2FS(path).c_str(), L"wb"); f != nullptr) {
		ok = fwrite(text.data(), 1, text.size(), f) == text.size();
		ok &= fclose(f) == 0;
	}
#else
	const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd >= 0) {
		fchmod(fd, 0600);
		ok = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
		ok &= close(fd) == 0;
	}
#endif
	return ok;
}

/**
 * The words in the file not as plain text (the player, 31. 12.: "ten soubor lehce zašifrujem ať nejde aspoň číst z
 * txt"): XOR with a stream of SHA-256 over the game's own key, the file's random salt and a counter. Light: the key is
 * in the game, so it keeps the words from an eye opening the file, not from someone who takes the game apart; what
 * matters are the words written down on paper. The same both ways (encrypt and decrypt).
 */
static void WalletCipher(std::span<uint8_t> data, std::span<const uint8_t> salt)
{
	static constexpr std::string_view KEY = "Decouple Houba coin penezenka 2026: slova nejsou k cteni";
	uint8_t block[32];
	for (size_t at = 0, n = 0; at < data.size(); n++) {
		std::vector<uint8_t> in(KEY.begin(), KEY.end());
		in.insert(in.end(), salt.begin(), salt.end());
		for (int k = 0; k < 4; k++) in.push_back(static_cast<uint8_t>(n >> (8 * k)));
		Sha256(in, block);
		Wipe(in.data(), in.size());
		for (size_t k = 0; k < 32 && at < data.size(); k++, at++) data[at] ^= block[k];
	}
	Wipe(block, sizeof(block));
}

static constexpr size_t WALLET_SALT = 16;

static bool FromHex(std::string_view text, std::vector<uint8_t> &out)
{
	out.clear();
	if (text.size() % 2 != 0) return false;
	auto nib = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
	for (size_t i = 0; i < text.size(); i += 2) {
		const int a = nib(text[i]), b = nib(text[i + 1]);
		if (a < 0 || b < 0) return false;
		out.push_back(static_cast<uint8_t>(a * 16 + b));
	}
	return true;
}

/**
 * Read the file: its words and whether they are written down; false none or broken.
 */
static bool ReadFile(std::vector<std::string> &words, bool &copied)
{
	std::ifstream in(std::filesystem::path(OTTD2FS(WalletPath())), std::ios::binary);
	if (!in) return false;
	std::string line, text;
	copied = false;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		if (line.starts_with("sifra:")) {
			std::string_view rest = std::string_view(line).substr(6);
			while (rest.starts_with(' ')) rest.remove_prefix(1);
			const size_t space = rest.find(' ');
			std::vector<uint8_t> salt, data;
			if (space != std::string_view::npos && FromHex(rest.substr(0, space), salt) && salt.size() == WALLET_SALT && FromHex(rest.substr(space + 1), data)) {
				WalletCipher(data, salt);
				text.assign(data.begin(), data.end());
			}
			Wipe(data.data(), data.size());
		}
		if (line.starts_with("opsano:")) copied = line.find('1') != std::string::npos;
		Wipe(line.data(), line.size());
	}
	std::string bad;
	const bool ok = ParseWords(text, words, bad) == SeedProblem::None;
	Wipe(text.data(), text.size());
	return ok;
}

/** Write the file, readable only by the player where the system can say so. */
static bool WriteFile(const std::vector<std::string> &words, bool copied)
{
	if (_network_dedicated) return false;
	/* The words ciphered (WalletCipher()), a new salt each time it is written. */
	std::array<uint8_t, WALLET_SALT> salt{};
	if (!SystemRandom(salt)) return false;
	std::string plain;
	for (const std::string &w : words) plain += (plain.empty() ? "" : " ") + w;
	std::vector<uint8_t> data(plain.begin(), plain.end());
	Wipe(plain.data(), plain.size());
	WalletCipher(data, salt);
	std::string text = "# Penezenka Houba coin ve hre (zasifrovana). Klic k penezence jsou tvoje opsana slova; tenhle soubor nikomu neposilej.\n";
	text += "sifra: " + Hex(salt) + " " + Hex(data);
	text += fmt::format("\nopsano: {}\n", copied ? 1 : 0);
	Wipe(data.data(), data.size());
	const bool ok = WriteRaw(WalletPath(), text);
	Wipe(text.data(), text.size());
	return ok;
}

/** The address of words. */
static std::string AddressOf(const std::vector<std::string> &words)
{
	auto seed = WordsToSeed(words);
	Bytes32 secret = SeedToSecret(seed);
	const std::string addr = Base58(PublicKey(secret));
	Wipe(seed.data(), seed.size());
	Wipe(secret.data(), secret.size());
	return addr;
}

/** Read the address and the mark of the file, once. */
static void Load()
{
	if (_copied >= 0) return;
	std::vector<std::string> words;
	bool copied = false;
	if (!_network_dedicated && ReadFile(words, copied)) {
		_address = AddressOf(words);
		_copied = copied ? 1 : 0;
	} else {
		_address.clear();
		_copied = 0;
	}
	for (std::string &w : words) Wipe(w.data(), w.size());
}

/** Whether this computer has a wallet (never a dedicated server). */
bool Exists()
{
	Load();
	return !_address.empty();
}

/** This wallet's address, empty none. */
std::string Address()
{
	Load();
	return _address;
}

/** Whether the player said its words are written down. */
bool Copied()
{
	Load();
	return _copied == 1;
}

/** The player wrote the words down (or opened them to): no more offer of it. */
void SetCopied()
{
	std::vector<std::string> words;
	if (!LoadWords(words)) return;
	if (WriteFile(words, true)) _copied = 1;
	for (std::string &w : words) Wipe(w.data(), w.size());
}

/**
 * A new wallet of the system's random, written to its file.
 * @param[out] words its words, to be shown once
 */
bool Create(std::vector<std::string> &words)
{
	words = NewWords();
	if (words.size() != 12 || !WriteFile(words, false)) return false;
	_address = AddressOf(words);
	_copied = 0;
	return true;
}

/** A wallet of words the player typed in (already good, ParseWords()), written to its file. */
bool Import(const std::vector<std::string> &words)
{
	if (!WriteFile(words, true)) return false;
	_address = AddressOf(words);
	_copied = 1;
	return true;
}

/** The words of this wallet (to show them on the player's wish); wipe them after. */
bool LoadWords(std::vector<std::string> &words)
{
	bool copied;
	return !_network_dedicated && ReadFile(words, copied);
}

/** The secret key of this wallet, for one signature; wipe it after. */
bool LoadSecret(Bytes32 &secret)
{
	std::vector<std::string> words;
	if (!LoadWords(words)) return false;
	auto seed = WordsToSeed(words);
	secret = SeedToSecret(seed);
	Wipe(seed.data(), seed.size());
	for (std::string &w : words) Wipe(w.data(), w.size());
	return true;
}

} // namespace HoubaWallet
