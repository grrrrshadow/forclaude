/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file houba_duel.cpp A duel for the Houba coin: the stake's commands, the server and the vault, the window of paying (houba_duel.h). */

#include "stdafx.h"
#include "houba_duel.h"
#include "houba_wallet.h"
#include "houba_wallet_gui.h"
#include "houba_coin.h"
#include "walker_cmd.h"
#include "walker_duel.h"
#include "walker_inventory.h"
#include "command_func.h"
#include "window_gui.h"
#include "window_func.h"
#include "strings_func.h"
#include "gfx_func.h"
#include "zoom_func.h"
#include "error.h"
#include "fileio_func.h"
#include "debug.h"
#include "network/network.h"
#include "network/network_base.h"
#include "network/network_func.h"
#include "network/network_walkers.h"
#include "network/core/http.h"
#include "timer/timer.h"
#include "timer/timer_window.h"
#include "widgets/houba_duel_widget.h"
#include "3rdparty/fmt/format.h"
#include "3rdparty/nlohmann/json.hpp"

#include "table/strings.h"

#include "safeguards.h"

std::vector<WalkerStake> _walker_stakes;

/**
 * The stake of two players, nullptr none; either order. Its a is the vault's side 0: the lower client as it was agreed,
 * not always after a player came back with a new client (WalkerDuelClientBack()).
 */
const WalkerStake *FindWalkerStake(ClientID x, ClientID y)
{
	for (const WalkerStake &s : _walker_stakes) {
		if ((s.a == x && s.b == y) || (s.a == y && s.b == x)) return &s;
	}
	return nullptr;
}

/** This computer's side of the vault in the stake with another (0 or 1). */
static int OwnStakeSide(ClientID other)
{
	const WalkerStake *s = FindWalkerStake(OwnClientID(), other);
	if (s != nullptr) return s->b == OwnClientID() ? 1 : 0;
	return OwnClientID() < other ? 0 : 1;
}

static WalkerStake *FindWalkerStakeEdit(ClientID a, ClientID b)
{
	return const_cast<WalkerStake *>(FindWalkerStake(a, b));
}

/** Whether this computer's player is one of the two. */
static bool OwnStake(ClientID a, ClientID b)
{
	return OwnClientID() == a || OwnClientID() == b;
}

/**
 * Both chose the same stake in the offer (CmdWalkerMeet()): the stake waits for the server to make the duel at the
 * vault; the window of paying opens to both.
 * @param a the one player (the lower number)
 * @param b the other
 * @param n HOUBA each
 */
void WalkerStakeAgreed(ClientID a, ClientID b, uint32_t n)
{
	WalkerStake *s = FindWalkerStakeEdit(a, b);
	if (s == nullptr) s = &_walker_stakes.emplace_back();
	*s = WalkerStake{a, b, n};
	Debug(misc, 1, "Stake of clients #{} and #{} agreed: {} HOUBA each", a, b, n);
	if (OwnStake(a, b)) ShowWalkerStakeWindow(OwnClientID() == a ? b : a);
	InvalidateWindowClassesData(WindowClass::WalkerStake);
}

/**
 * The server tells where a stake is (NetworkServerWatchStakes()): made at the vault, paid, the duel begun, called off.
 * Whole each time, so a computer that missed one has it all the same.
 * @param flags operation to perform
 * @param a the one player (the lower number)
 * @param b the other
 * @param n HOUBA each
 * @param id the vault's duel, 32 hex; empty while it is being made
 * @param state WalkerStakeState
 * @param paid bit 0 a paid, bit 1 b
 * @param why WalkerStakeWhy, with WALKER_STAKE_CANCELLED
 * @return nothing, or an error: odd values
 */
CommandCost CmdWalkerStake(DoCommandFlags flags, uint32_t a, uint32_t b, uint32_t n, const std::string &id, uint8_t state, uint8_t paid, uint8_t why, uint16_t fee, uint64_t win)
{
	const ClientID ca = static_cast<ClientID>(a), cb = static_cast<ClientID>(b);
	if (ca == cb || n == 0 || n > HOUBA_DUEL_STAKE_MAX || state >= WALKER_STAKE_END || why >= WALKER_STAKE_WHY_END || paid > 3 || (fee != UINT16_MAX && fee > 10000) || win > 2ULL * n) return CMD_ERROR;
	if (!id.empty() && !IsHoubaCoinId(id)) return CMD_ERROR;
	if (!flags.Test(DoCommandFlag::Execute)) return CommandCost();

	WalkerStake *s = FindWalkerStakeEdit(ca, cb);
	const bool fresh = s == nullptr;
	if (fresh) s = &_walker_stakes.emplace_back();
	const uint8_t was = fresh ? WALKER_STAKE_END : s->state;
	*s = WalkerStake{ca, cb, n, id, state, paid, why, fee, win};
	if (state == WALKER_STAKE_LOCKED) {
		/* The duel begins: both paid, the vault holds the stakes. */
		std::erase_if(_walker_stakes, [&](const WalkerStake &x) { return (x.a == ca && x.b == cb) || (x.a == cb && x.b == ca); });
		if (!WalkersInDuel(ca, cb)) {
			_walker_meetings.push_back({ca, cb, WALKER_MEET_DUEL, WALKER_MEET_DUEL, true, n, n});
			WalkerDuelBegun(ca, cb);
		}
		WalkerDuelStake(ca, cb, n);
		if (OwnStake(ca, cb)) ShowErrorMessage(GetEncodedString(STR_WALKER_STAKE_LOCKED, n), {}, WarningLevel::Info);
		Debug(misc, 1, "Stake of clients #{} and #{} locked, {} HOUBA each: the duel begins", a, b, n);
		InvalidateWindowData(WindowClass::FirstPerson, 0);
	} else if (state == WALKER_STAKE_CANCELLED && was != WALKER_STAKE_CANCELLED) {
		Debug(misc, 1, "Stake of clients #{} and #{} called off ({})", a, b, why);
	}
	InvalidateWindowClassesData(WindowClass::WalkerStake);
	return CommandCost();
}

/**
 * One of the two calls the stake off before the duel began (the window of paying): the server tells the vault nobody
 * won, who paid takes it back on the same link.
 * @param flags operation to perform
 * @param other the other player's client
 * @return nothing, or an error: no such stake, already begun
 */
CommandCost CmdWalkerStakeCancel(DoCommandFlags flags, uint32_t other)
{
	const ClientID me = CurrentCommandClient(), them = static_cast<ClientID>(other);
	WalkerStake *s = FindWalkerStakeEdit(me, them);
	if (me == them || s == nullptr) return CMD_ERROR;
	if (s->state == WALKER_STAKE_CANCELLED) return CommandCost();
	if (s->state != WALKER_STAKE_ASKING && s->state != WALKER_STAKE_PAYING) return CMD_ERROR;
	if (flags.Test(DoCommandFlag::Execute)) {
		s->state = WALKER_STAKE_CANCELLED;
		s->why = WALKER_STAKE_WHY_PLAYER;
		InvalidateWindowClassesData(WindowClass::WalkerStake);
	}
	return CommandCost();
}

/* ---- The client: what the vault offers, the link to pay by. ---- */

/** The fee in hundredths of a percent from the vault's "poplatek" (a percent, may be 2.5), UINT16_MAX when none or wrong. */
static uint16_t FeeOf(const nlohmann::json &d)
{
	if (!d.contains("poplatek") || !d["poplatek"].is_number()) return UINT16_MAX;
	const double p = d["poplatek"].get<double>();
	if (!(p >= 0.0 && p <= 100.0)) return UINT16_MAX;
	return static_cast<uint16_t>(std::lround(p * 100.0));
}

/** What the winner gets by the vault's rule: 2 * n * (100 - fee) / 100, rounded down (the vault's "vyhra" is the truth). */
uint64_t HoubaDuelWin(uint32_t n, uint16_t fee)
{
	if (fee > 10000) return 0;
	return 2ULL * n * (10000 - fee) / 10000;
}

/** The fee as a player reads it: "10", "2,5" (the decimal point of the language left to the strings: a comma here). */
std::string HoubaDuelFeeText(uint16_t fee)
{
	std::string t = fmt::format("{}", fee / 100);
	if (fee % 100 != 0) {
		std::string f = fmt::format("{:02}", fee % 100);
		while (f.back() == '0') f.pop_back();
		t += GetString(STR_WALKER_STAKE_DECIMAL_SEP) + f;
	}
	return t;
}

bool HoubaDuelStakesOffered(uint32_t &max, uint16_t *fee)
{
	const std::string reply = HoubaCoinVersionReply();
	if (reply.empty()) return false;
	const nlohmann::json j = nlohmann::json::parse(reply, nullptr, false);
	if (j.is_discarded() || !j.is_object() || !j.contains("souboje") || !j["souboje"].is_object()) return false;
	const nlohmann::json &d = j["souboje"];
	if (!d.contains("zapnuto") || !d["zapnuto"].is_boolean() || !d["zapnuto"].get<bool>()) return false;
	max = HOUBA_DUEL_STAKE_MAX;
	if (d.contains("max") && d["max"].is_number_integer()) max = static_cast<uint32_t>(std::clamp<int64_t>(d["max"].get<int64_t>(), 1, HOUBA_DUEL_STAKE_MAX));
	if (fee != nullptr) *fee = FeeOf(d);
	return true;
}

/* ---- The server: the key and the vault. ---- */

/**
 * The key the server tells the vault by: only the dedicated server's, read from "houba_klic.txt" next to its settings
 * (on our server /srv/ottd/data, the rights 600, of the user ottd). Never in the settings (rcon lists them), the log, a
 * save, to a client or a repository (grrrrf HOUBA-COIN-MULTIPLAYER.md, B). Read once; empty: none, no stakes here.
 */
extern std::string _config_file;

static const std::string &HoubaDuelKey()
{
	static std::optional<std::string> key;
	if (key.has_value()) return *key;
	key.emplace();
	if (!_network_dedicated) return *key;
	std::string dir = _config_file;
	const size_t slash = dir.find_last_of(PATHSEPCHAR);
	dir = slash == std::string::npos ? std::string{} : dir.substr(0, slash + 1);
	const std::string path = dir + "houba_klic.txt";
	size_t size = 0;
	auto f = FileHandle::Open(path, "rb");
	if (!f.has_value()) {
		Debug(net, 1, "Duels for the Houba coin: no key file next to the settings, no stakes on this server");
		return *key;
	}
	fseek(*f, 0, SEEK_END);
	size = static_cast<size_t>(std::max<long>(0, ftell(*f)));
	fseek(*f, 0, SEEK_SET);
	if (size > 0 && size < 1024) {
		std::string text(size, '\0');
		if (fread(text.data(), 1, size, *f) == size) {
			while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
			while (!text.empty() && (text.front() == ' ')) text.erase(text.begin());
			*key = std::move(text);
		}
	}
	Debug(net, 1, "Duels for the Houba coin: {}", key->empty() ? "the key file empty, no stakes" : "the key read"); // never the key itself
	return *key;
}

bool HoubaDuelServerHasKey()
{
	return !HoubaDuelKey().empty();
}

static uint64_t StakeNowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/** One question to the vault, asked again until it is answered; each duel its own. */
struct VaultQuestion : HTTPCallback {
	bool busy = false;
	bool answered = false; ///< the last question answered 200 ...
	int status = 0;        ///< ... else its status (0 a network error)
	std::string reply;
	std::string answer;
	std::string asked; ///< what the last question was ("POST /souboj" ...): an answer counts only for its own question

	/** Whether the last question, answered 200, was this one. */
	bool AnsweredTo(std::string_view what) const { return this->answered && this->asked == what; }
	/** Whether the last question, refused with a status, was this one. */
	int StatusOf(std::string_view what) const { return this->asked == what ? this->status : 0; }

	void Ask(std::string_view what, const std::string &uri, std::string &&data = "")
	{
		this->asked = what;
		this->busy = true;
		this->answered = false;
		this->status = 0;
		this->reply.clear();
		NetworkHTTPSocketHandler::Connect(uri, this, std::move(data));
	}

	void OnFailureStatus(int s) override { this->status = s; }

	void OnFailure() override
	{
		this->busy = false;
		this->answered = false;
	}

	void OnReceiveData(std::unique_ptr<char[]> data, size_t length) override
	{
		if (data != nullptr) {
			if (this->reply.size() < 4096) this->reply.append(data.get(), length);
			return;
		}
		this->busy = false;
		this->answered = true;
		this->answer = std::move(this->reply);
	}

	bool IsCancelled() const override { return false; }
};

/** A duel at the vault as the server keeps it (outside the state of the game, not saved: the vault gives back after an hour). */
struct ServerStake {
	enum Phase : uint8_t { Making, Paying, Dueling, Reporting, Done };
	Phase phase = Making;
	std::string id;
	uint32_t n = 0;
	uint8_t paid = 0;
	uint16_t fee = UINT16_MAX; ///< the vault's fee of this duel (it keeps the one it began with)
	uint64_t win = 0;          ///< what the vault says the winner gets
	uint64_t made_ms = 0;     ///< when the stake was agreed
	uint64_t next_ms = 0;     ///< when to ask next
	uint64_t ended_ms = 0;    ///< when its duel ended / when the result began to be told
	uint64_t done_ms = 0;     ///< when it was done (a stake agreed anew after it: a new duel at the vault)
	int winner = 2;           ///< the result to tell: 0 a, 1 b, 2 nobody (called off, a draw)
	bool asked = false;       ///< POST /souboj sent at least once
	bool duel_seen = false;   ///< its duel seen begun in the game (the command of the lock executes a frame or more after it is sent)
	uint64_t locked_ms = 0;   ///< when the lock was sent
	std::unique_ptr<VaultQuestion> q = std::make_unique<VaultQuestion>();
};
static std::map<std::pair<ClientID, ClientID>, ServerStake> _server_stakes;
static VaultQuestion _vault_recall; ///< POST /odvolat once after each start
static bool _vault_recalled = false;

static void PostStake(ClientID a, ClientID b, const ServerStake &st, uint8_t state, uint8_t why = WALKER_STAKE_WHY_NONE)
{
	Command<Commands::WalkerStake>::Post(static_cast<uint32_t>(to_underlying(a)), static_cast<uint32_t>(to_underlying(b)), st.n, st.id, state, st.paid, why, st.fee, st.win);
}

/** Tell the vault nobody won / who won from now on (retried till it answers). */
static void ReportStake(ServerStake &st, int winner, uint64_t now)
{
	if (st.phase == ServerStake::Reporting || st.phase == ServerStake::Done) return;
	if (st.id.empty() || (st.phase == ServerStake::Making && !st.asked)) {
		/* Never asked of the vault. */
		st.phase = ServerStake::Done;
		st.done_ms = now;
		return;
	}
	/* Made at the vault, or perhaps (asked, the answer lost): nobody won, which it may not know (404, fine). */
	st.phase = ServerStake::Reporting;
	st.winner = winner;
	st.ended_ms = now;
	st.next_ms = 0;
}

void HoubaDuelServerOver(ClientID a, ClientID b, ClientID winner)
{
	if (!_network_server) return;
	auto it = _server_stakes.find({a, b});
	if (it == _server_stakes.end()) it = _server_stakes.find({b, a});
	if (it == _server_stakes.end() || it->second.phase != ServerStake::Dueling) return;
	/* The key's first is the vault's side 0 (kept so when a player came back with a new client). */
	ReportStake(it->second, winner == ClientID::Invalid ? 2 : winner == it->first.first ? 0 : 1, StakeNowMs());
	Debug(net, 1, "Duel for the Houba coin {} over: winner {}", it->second.id, it->second.winner);
}

/**
 * A player back with a new client (WalkerDuelClientBack()): its stake its again, on its side of the vault; on the
 * server the vault's duel too.
 */
void HoubaDuelClientBack(ClientID old, ClientID now)
{
	for (WalkerStake &s : _walker_stakes) {
		if (s.a == old) s.a = now;
		if (s.b == old) s.b = now;
	}
	for (auto it = _server_stakes.begin(); it != _server_stakes.end();) {
		auto [a, b] = it->first;
		if (a != old && b != old) {
			++it;
			continue;
		}
		if (a == old) a = now;
		if (b == old) b = now;
		auto node = _server_stakes.extract(it++);
		node.key() = {a, b};
		_server_stakes.insert(std::move(node));
	}
	InvalidateWindowClassesData(WindowClass::WalkerStake);
}

/** Whether a client is still in the game. */
static bool StakePlayerHere(ClientID c)
{
	return c == ClientID::Server || NetworkClientInfo::GetByClientID(c) != nullptr;
}

/**
 * The stakes, once a second (network_server.cpp): each agreed one made at the vault (POST /souboj), asked after while
 * paid (GET /souboj every 5 s), the duel begun only at "zamceno" with 20 minutes of the vault's left, called off after 5
 * minutes unpaid; the result told (POST /vysledek) as the duel ends, nobody's when it was called off. Only by commands
 * into the game, the same on every computer.
 */
void NetworkServerWatchStakes()
{
	if (!_network_server) return;
	static uint64_t last_ms = 0;
	const uint64_t now = StakeNowMs();
	if (now - last_ms < 1000) return;
	last_ms = now;
	const std::string &key = HoubaDuelKey();
	const std::string server = HoubaCoinServer();
	const bool can = !key.empty() && !server.empty();

	/* After each start: the duels of before called off (the server fell, their players are not here). */
	if (can && !_vault_recalled && !_vault_recall.busy) {
		if (_vault_recall.AnsweredTo("odvolat")) {
			_vault_recalled = true;
			Debug(net, 1, "Duels for the Houba coin: the ones of before called off");
		} else {
			static uint64_t next = 0;
			if (now >= next) {
				next = now + 10000;
				_vault_recall.Ask("odvolat", server + "/odvolat", nlohmann::json{{"klic", key}}.dump());
			}
		}
	}

	/* The stakes agreed in the game. */
	for (const WalkerStake &s : _walker_stakes) {
		if (s.state != WALKER_STAKE_ASKING && s.state != WALKER_STAKE_PAYING) continue;
		auto [it, fresh] = _server_stakes.try_emplace({s.a, s.b});
		ServerStake &st = it->second;
		/* Done, and the stake asking still a moment after: agreed anew (not the command of the end on its way). */
		if (fresh || (st.phase == ServerStake::Done && s.state == WALKER_STAKE_ASKING && now - st.done_ms > 3000)) {
			if (!st.q->busy) {
				st = ServerStake{};
				st.made_ms = now;
				st.n = s.n;
				st.id = NewHoubaCoinId();
			}
		}
		if (st.phase != ServerStake::Making && st.phase != ServerStake::Paying) continue;
		if (!can) {
			PostStake(s.a, s.b, st, WALKER_STAKE_CANCELLED, WALKER_STAKE_WHY_NO_SERVER);
			st.phase = ServerStake::Done, st.done_ms = now;
			continue;
		}
		if (!StakePlayerHere(s.a) || !StakePlayerHere(s.b)) {
			PostStake(s.a, s.b, st, WALKER_STAKE_CANCELLED, WALKER_STAKE_WHY_GONE);
			ReportStake(st, 2, now);
			continue;
		}
		if (now - st.made_ms >= HOUBA_DUEL_PAY_MS) {
			PostStake(s.a, s.b, st, WALKER_STAKE_CANCELLED, WALKER_STAKE_WHY_NOT_PAID);
			ReportStake(st, 2, now);
			continue;
		}
		if (st.q->busy || now < st.next_ms) continue;

		if (st.phase == ServerStake::Making) {
			if (st.q->AnsweredTo("souboj")) {
				st.phase = ServerStake::Paying;
				st.q->answered = false;
				st.next_ms = now + 5000;
				PostStake(s.a, s.b, st, WALKER_STAKE_PAYING);
				Debug(net, 1, "Duel for the Houba coin {} made at the vault: {} HOUBA each", st.id, st.n);
			} else if (st.q->StatusOf("souboj") == 400) {
				PostStake(s.a, s.b, st, WALKER_STAKE_CANCELLED, WALKER_STAKE_WHY_TOO_MUCH);
				st.phase = ServerStake::Done, st.done_ms = now;
			} else {
				st.next_ms = now + 5000;
				st.asked = true;
				st.q->Ask("souboj", server + "/souboj", nlohmann::json{{"klic", key}, {"id", st.id}, {"n", st.n}}.dump());
			}
			continue;
		}

		/* Paying: what the vault says of it. */
		if (st.q->AnsweredTo("stav")) {
			st.q->answered = false;
			const nlohmann::json j = nlohmann::json::parse(st.q->answer, nullptr, false);
			if (!j.is_discarded() && j.is_object()) {
				const std::string stav = j.contains("stav") && j["stav"].is_string() ? j["stav"].get<std::string>() : std::string{};
				uint8_t paid = 0;
				if (j.contains("zaplaceno") && j["zaplaceno"].is_array() && j["zaplaceno"].size() == 2) {
					if (j["zaplaceno"][0].is_boolean() && j["zaplaceno"][0].get<bool>()) paid |= 1;
					if (j["zaplaceno"][1].is_boolean() && j["zaplaceno"][1].get<bool>()) paid |= 2;
				}
				const uint16_t fee = FeeOf(j);
				const uint64_t win = j.contains("vyhra") && j["vyhra"].is_number_unsigned() ? std::min<uint64_t>(j["vyhra"].get<uint64_t>(), 2ULL * st.n) : st.win;
				if (paid != st.paid || (fee != UINT16_MAX && fee != st.fee) || win != st.win) {
					st.paid = paid;
					if (fee != UINT16_MAX) st.fee = fee;
					st.win = win;
					PostStake(s.a, s.b, st, WALKER_STAKE_PAYING);
				}
				if (stav == "zamceno") {
					const int64_t until = j.contains("zamceno_do") && j["zamceno_do"].is_number() ? j["zamceno_do"].get<int64_t>() : 0;
					if (until - static_cast<int64_t>(std::time(nullptr)) >= HOUBA_DUEL_LOCK_LEFT_S) {
						st.paid = 3;
						st.phase = ServerStake::Dueling;
						st.locked_ms = now;
						PostStake(s.a, s.b, st, WALKER_STAKE_LOCKED);
						Debug(net, 1, "Duel for the Houba coin {}: both paid, it begins", st.id);
					} else {
						PostStake(s.a, s.b, st, WALKER_STAKE_CANCELLED, WALKER_STAKE_WHY_LATE);
						ReportStake(st, 2, now);
					}
					continue;
				}
				if (stav == "zruseno" || stav == "vraceno" || stav == "vyplaceno") {
					PostStake(s.a, s.b, st, WALKER_STAKE_CANCELLED, WALKER_STAKE_WHY_VAULT);
					st.phase = ServerStake::Done, st.done_ms = now;
					continue;
				}
			}
		}
		st.next_ms = now + 5000;
		st.q->Ask("stav", fmt::format("{}/souboj?id={}", server, st.id));
	}

	for (auto &[who, st] : _server_stakes) {
		const WalkerStake *s = FindWalkerStake(who.first, who.second);
		/* Called off in the game (a player, or a cancel above): nobody won. */
		if ((st.phase == ServerStake::Making || st.phase == ServerStake::Paying) && (s == nullptr || s->state == WALKER_STAKE_CANCELLED)) ReportStake(st, 2, now);
		/* A duel gone without its referee's end (should not be): nobody won. Only once it was seen begun -- the lock's
		 * command comes into the game a frame or more after it is sent -- or when it never began within a minute. */
		if (st.phase == ServerStake::Dueling) {
			const bool dueling = WalkersInDuel(who.first, who.second);
			if (dueling) st.duel_seen = true;
			if (!dueling && (st.duel_seen || now - st.locked_ms > 60000)) ReportStake(st, 2, now);
		}
		if (st.phase != ServerStake::Reporting || st.q->busy || now < st.next_ms) continue;
		if (st.q->AnsweredTo("vysledek")) {
			st.phase = ServerStake::Done, st.done_ms = now;
			Debug(net, 1, "Duel for the Houba coin {}: the result {} told", st.id, st.winner);
		} else if (const int status = st.q->StatusOf("vysledek"); status == 409 || status == 400 || status == 404 || now - st.ended_ms > 60 * 60 * 1000) {
			/* Decided otherwise, too late, unknown, or no answer for an hour: the vault gives back by itself. */
			st.phase = ServerStake::Done, st.done_ms = now;
			Debug(net, 0, "Duel for the Houba coin {}: the result {} not taken (status {})", st.id, st.winner, st.q->StatusOf("vysledek"));
		} else {
			st.next_ms = now + 5000;
			st.q->Ask("vysledek", server + "/vysledek", nlohmann::json{{"klic", key}, {"id", st.id}, {"vitez", st.winner}}.dump());
		}
	}
	/* Forget the finished ones whose questions are in. */
	std::erase_if(_server_stakes, [now](const auto &x) {
		if (x.second.phase != ServerStake::Done || x.second.q->busy || now - x.second.done_ms < 10000) return false;
		const WalkerStake *s = FindWalkerStake(x.first.first, x.first.second);
		return s == nullptr || s->state == WALKER_STAKE_CANCELLED;
	});
}

/* ---- The window of paying: each stakes from the wallet of the game. ---- */

static constexpr NWidgetPart _nested_walker_stake_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Brown),
		NWidget(WWT_CAPTION, Colours::Brown, WID_WS_CAPTION), SetStringTip(STR_WALKER_STAKE_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown, WID_WS_PANEL), SetMinimalSize(320, 60), SetFill(1, 1), EndContainer(),
	NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
		NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_WS_PAY), SetFill(1, 0), SetStringTip(STR_WALKER_STAKE_PAY_BUTTON),
		NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_WS_BACK), SetFill(1, 0), SetStringTip(STR_WALKER_STAKE_BACK_BUTTON),
		NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_WS_CANCEL), SetFill(1, 0), SetStringTip(STR_WALKER_STAKE_CANCEL, STR_WALKER_STAKE_CANCEL_TOOLTIP),
	EndContainer(),
};

/** The window of a stake with another player; its number is that player's client. */
struct WalkerStakeWindow : Window {
	std::string shown_id;         ///< the duel shown
	WalkerStake copy;             ///< the stake as last seen (kept when the game forgets it: called off, the link to take back)

	WalkerStakeWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->InitNested(number);
		this->OnInvalidateData();
	}

	ClientID Other() const { return static_cast<ClientID>(this->window_number); }
	int Side() const { return OwnStakeSide(this->Other()); }

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_WS_CAPTION) return GetString(STR_WALKER_STAKE_CAPTION, NetworkWalkerName(this->Other()), this->copy.n);
		return this->Window::GetWidgetString(widget, stringid);
	}

	/** The room for how the stake from the wallet goes. */
	int JobPixels() const { return 2 * GetCharacterHeight(FontSize::Normal); }

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget != WID_WS_PANEL) return;
		const int width = ScaleGUITrad(340);
		const int height = this->JobPixels() + 8 * GetCharacterHeight(FontSize::Normal) + 3 * WidgetDimensions::scaled.vsep_wide;
		size.width = std::max<uint>(size.width, width + WidgetDimensions::scaled.framerect.Horizontal());
		size.height = std::max<uint>(size.height, height + WidgetDimensions::scaled.framerect.Vertical());
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_WS_PANEL) return;
		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		const WalkerStake &s = this->copy;
		int y = ir.top;
		StringID head = STR_WALKER_STAKE_ASKING;
		if (s.state == WALKER_STAKE_PAYING) head = STR_WALKER_STAKE_PAY;
		if (s.state == WALKER_STAKE_CANCELLED) head = STR_WALKER_STAKE_WHY_PLAYER + std::max<int>(0, s.why - WALKER_STAKE_WHY_PLAYER);
		y = DrawStringMultiLine(ir.left, ir.right, y, INT32_MAX, GetString(head, s.n), s.state == WALKER_STAKE_CANCELLED ? TextColour::Orange : TextColour::Yellow, AlignmentH::Centre);
		y += WidgetDimensions::scaled.vsep_wide;

		/* How the wallet's stake or taking back goes. */
		const int side = this->JobPixels();
		std::string job = HoubaWalletJobText(WalletJobKind::Stake, s.id);
		if (job.empty()) job = HoubaWalletJobText(WalletJobKind::StakeBack, s.id);
		if (!job.empty()) DrawStringMultiLine(ir.left, ir.right, y, y + side, job, TextColour::White, AlignmentH::Centre);
		y += side;
		if (s.state == WALKER_STAKE_PAYING) {
			const bool mine = (s.paid >> this->Side()) & 1, theirs = (s.paid >> (1 - this->Side())) & 1;
			if (s.win != 0 && s.fee != UINT16_MAX) y = DrawStringMultiLine(ir.left, ir.right, y, INT32_MAX, GetString(STR_WALKER_STAKE_WIN, s.win, HoubaDuelFeeText(s.fee)), TextColour::Green, AlignmentH::Centre);
			y = DrawStringMultiLine(ir.left, ir.right, y, INT32_MAX, GetString(STR_WALKER_STAKE_PAID, mine ? STR_WALKER_STAKE_YES : STR_WALKER_STAKE_NO, theirs ? STR_WALKER_STAKE_YES : STR_WALKER_STAKE_NO), TextColour::White, AlignmentH::Centre);
			DrawStringMultiLine(ir.left, ir.right, y, INT32_MAX, STR_WALKER_STAKE_WALLET, TextColour::LightBlue, AlignmentH::Centre);
		} else if (s.state == WALKER_STAKE_CANCELLED && !s.id.empty()) {
			DrawStringMultiLine(ir.left, ir.right, y, INT32_MAX, STR_WALKER_STAKE_TAKE_BACK, TextColour::White, AlignmentH::Centre);
		}
	}

	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (!gui_scope) return;
		const ClientID me = OwnClientID(), them = this->Other();
		const WalkerStake *s = FindWalkerStake(me, them);
		if (s == nullptr) {
			/* Begun (the duel) or forgotten: begun closes the window, else it keeps what it had. */
			if (WalkersInDuel(me, them) || this->copy.state != WALKER_STAKE_CANCELLED) {
				this->Close();
				return;
			}
		} else {
			this->copy = *s;
		}
		if (this->copy.id != this->shown_id) {
			this->shown_id = this->copy.id;
			/* No QR code (the player, 30. 12.: "scanování odpadlo"): staked from the wallet of the game by a button. */
			this->ReInit();
		}
		this->SetWidgetDisabledState(WID_WS_CANCEL, this->copy.state == WALKER_STAKE_CANCELLED);
		const bool mine_paid = (this->copy.paid >> this->Side()) & 1;
		this->SetWidgetDisabledState(WID_WS_PAY, this->copy.state != WALKER_STAKE_PAYING || this->copy.id.empty() || mine_paid || HoubaWalletBusy());
		this->SetWidgetDisabledState(WID_WS_BACK, this->copy.state != WALKER_STAKE_CANCELLED || this->copy.id.empty() || HoubaWalletBusy());
		this->SetDirty();
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget == WID_WS_CANCEL && !this->IsWidgetDisabled(widget)) {
			Command<Commands::WalkerStakeCancel>::Post(STR_ERROR_WALKER_MEET_CANT, static_cast<uint32_t>(to_underlying(this->Other())));
		}
		if (widget == WID_WS_PAY && !this->IsWidgetDisabled(widget)) {
			if (!HoubaWallet::Exists()) {
				ShowHoubaWalletWindow();
				return;
			}
			HoubaWalletStartStake(this->copy.id, static_cast<uint8_t>(this->Side()), this->copy.n);
			this->OnInvalidateData();
		}
		if (widget == WID_WS_BACK && !this->IsWidgetDisabled(widget)) {
			if (!HoubaWallet::Exists()) {
				ShowHoubaWalletWindow();
				return;
			}
			HoubaWalletStartStakeBack(this->copy.id);
			this->OnInvalidateData();
		}
	}

	void Close([[maybe_unused]] int data = 0) override
	{
		/* Closed by its box while it is still open: called off, for the other too. */
		const WalkerStake *s = FindWalkerStake(OwnClientID(), this->Other());
		if (s != nullptr && (s->state == WALKER_STAKE_ASKING || s->state == WALKER_STAKE_PAYING)) {
			Command<Commands::WalkerStakeCancel>::Post(STR_ERROR_WALKER_MEET_CANT, static_cast<uint32_t>(to_underlying(this->Other())));
		}
		this->Window::Close();
	}
};

static WindowDesc _walker_stake_desc(
	WindowPosition::Center, "walker_stake", 0, 0,
	WindowClass::WalkerStake, WindowClass::None,
	{},
	_nested_walker_stake_widgets
);

void ShowWalkerStakeWindow(ClientID other)
{
	AllocateWindowDescFront<WalkerStakeWindow>(_walker_stake_desc, static_cast<WindowNumber>(to_underlying(other)));
}

/** The rig: this player's stake with another as its window shows it; "nic" none. */
std::string RigWalkerStake(ClientID other)
{
	const WalkerStake *s = FindWalkerStake(OwnClientID(), other);
	const WalkerStakeWindow *w = static_cast<const WalkerStakeWindow *>(FindWindowById(WindowClass::WalkerStake, static_cast<WindowNumber>(to_underlying(other))));
	if (s == nullptr && w == nullptr) return "nic";
	const WalkerStake &x = s != nullptr ? *s : w->copy;
	return fmt::format("sazka {} stav {} zaplaceno {} duvod {} poplatek {} vyhra {} id {} okno {}", x.n, x.state, x.paid, x.why, x.fee, x.win, x.id.empty() ? std::string("-") : x.id.substr(0, 6), w != nullptr ? "ano" : "ne");
}

/** The rig: the stake's window's cancel clicked as the player would. */
bool RigWalkerStakeCancel(ClientID other)
{
	WalkerStakeWindow *w = static_cast<WalkerStakeWindow *>(FindWindowById(WindowClass::WalkerStake, static_cast<WindowNumber>(to_underlying(other))));
	if (w == nullptr) return false;
	w->OnClick({}, WID_WS_CANCEL, 1);
	return true;
}

/** The rig: this player stakes from the wallet of the game as by the window's button (or takes it back, called off). */
bool RigWalkerStakePay(ClientID other)
{
	WalkerStakeWindow *w = static_cast<WalkerStakeWindow *>(FindWindowById(WindowClass::WalkerStake, static_cast<WindowNumber>(to_underlying(other))));
	if (w == nullptr) return false;
	const WidgetID button = w->copy.state == WALKER_STAKE_CANCELLED ? WID_WS_BACK : WID_WS_PAY;
	if (w->IsWidgetDisabled(button)) return false;
	w->OnClick({}, button, 1);
	return true;
}
