/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file houba_wallet_gui.cpp The windows of the wallet of the Houba coin (the player, 30. 12.: "první spuštění čudliky
 * importovat generovat seed, po generování okno opisu seedu čudliky opsáno přeskočit, bez kontroly"; grrrrf
 * HOUBA-PENEZENKA-VE-HRE.md, "Okna"), the way of a transaction (asked of the server, read and signed here, sent by the
 * server, its confirmation waited for), and the addresses of the players for gifts, told through the game's server.
 */

#include "stdafx.h"
#include "houba_wallet.h"
#include "houba_wallet_gui.h"
#include "houba_coin.h"
#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "company_gui.h"
#include "window_gui.h"
#include "window_func.h"
#include "gfx_func.h"
#include "zoom_func.h"
#include "strings_func.h"
#include "textbuf_gui.h"
#include "querystring_gui.h"
#include "palette_func.h"
#include "error.h"
#include "network/network.h"
#include "network/network_base.h"
#include "network/network_func.h"
#include "network/core/http.h"
#include "timer/timer.h"
#include "timer/timer_window.h"
#include "widgets/houba_wallet_widget.h"
#include "3rdparty/nlohmann/json.hpp"
#include "houba_picture.h"
#include "table/strings.h"

#include <chrono>
#include <map>

#include "safeguards.h"

bool SetClipboardContents(const std::string &contents); ///< Implemented per OS.

using namespace HoubaWallet;
using Clock = std::chrono::steady_clock;

/* ---------------------------------------------------------------- texts of amounts */

/** A number of base units as a decimal, "12,5" (the trailing zeros away). */
static std::string Decimal(uint64_t units, int places)
{
	uint64_t scale = 1;
	for (int i = 0; i < places; i++) scale *= 10;
	std::string frac = fmt::format("{:0{}}", units % scale, places);
	while (!frac.empty() && frac.back() == '0') frac.pop_back();
	std::string out = fmt::format("{}", units / scale);
	if (!frac.empty()) out += GetString(STR_WALKER_STAKE_DECIMAL_SEP) + frac;
	return out;
}

/** HOUBA as base units (10^6 a coin) of a text typed, "1,5" or "1.5"; 0 when it is no such number. */
static uint64_t ParseHouba(std::string_view text)
{
	uint64_t whole = 0, frac = 0;
	int places = -1;
	bool any = false;
	for (char ch : text) {
		if (ch == ' ') continue;
		if (ch == ',' || ch == '.') {
			if (places >= 0) return 0;
			places = 0;
			continue;
		}
		if (ch < '0' || ch > '9') return 0;
		any = true;
		if (places < 0) {
			if (whole > 1'000'000'000) return 0;
			whole = whole * 10 + static_cast<uint64_t>(ch - '0');
		} else {
			if (++places > 6) return 0;
			frac = frac * 10 + static_cast<uint64_t>(ch - '0');
		}
	}
	if (!any) return 0;
	for (int i = std::max(places, 0); i < 6; i++) frac *= 10;
	return whole * 1'000'000 + frac;
}

/* ---------------------------------------------------------------- talking to the server */

/** A question to the server whose answer is read whole even with an error (the server says why in it). */
struct WalletCall : HTTPCallback {
	bool busy = false;
	int status = 200;
	std::string reply;
	std::function<void(int status, const std::string &reply)> done; ///< the answer; status 0 no answer at all

	void Ask(const std::string &uri, std::string body, std::function<void(int, const std::string &)> then)
	{
		this->busy = true;
		this->status = 200;
		this->reply.clear();
		this->done = std::move(then);
		NetworkHTTPSocketHandler::Connect(uri, this, std::move(body));
	}

	void Finish(int st)
	{
		this->busy = false;
		auto then = std::move(this->done);
		this->done = nullptr;
		const std::string r = std::move(this->reply);
		this->reply.clear();
		if (then) then(st, r);
	}

	bool WantsErrorBody() const override { return true; }
	void OnFailureStatus(int st) override { this->status = st; }
	void OnFailure() override { this->Finish(0); }
	void OnReceiveData(std::unique_ptr<char[]> data, size_t length) override
	{
		if (data != nullptr) {
			if (this->reply.size() < 16384) this->reply.append(data.get(), length);
			return;
		}
		this->Finish(this->status);
	}
	bool IsCancelled() const override { return false; }
};

/** The server's words of an error ({"message": ...}), empty none. */
static std::string ServerMessage(const std::string &reply)
{
	const nlohmann::json j = nlohmann::json::parse(reply, nullptr, false);
	if (j.is_discarded() || !j.is_object() || !j.contains("message") || !j["message"].is_string()) return {};
	std::string m = j["message"].get<std::string>();
	if (m.size() > 300) m.resize(300);
	return m;
}

static void InvalidateWalletWindows()
{
	InvalidateWindowClassesData(WindowClass::HoubaWallet);
	InvalidateWindowClassesData(WindowClass::HoubaCoin);
	InvalidateWindowClassesData(WindowClass::WalkerStake);
	InvalidateWindowClassesData(WindowClass::HoubaGift);
}

/** The balance of this wallet as the server said it last (GET /penezenka). */
struct WalletBalance {
	bool known = false;
	bool error = false;
	uint64_t sol = 0;    ///< lamports
	uint64_t houba = 0;  ///< base units
	bool low = false;    ///< "dobij": too little SOL for the fees
	Clock::time_point asked{};
};
static WalletBalance _balance;
static WalletCall _balance_call;

/** Ask the balance, at most every 5 s, only while a window shows it. */
static void AskBalance(bool now = false)
{
	if (_balance_call.busy || !Exists() || HoubaCoinServer().empty()) return;
	if (!now && _balance.asked != Clock::time_point{} && Clock::now() - _balance.asked < std::chrono::seconds(5)) return;
	_balance.asked = Clock::now();
	_balance_call.Ask(fmt::format("{}/penezenka?adresa={}", HoubaCoinServer(), Address()), {}, [](int status, const std::string &reply) {
		const nlohmann::json j = nlohmann::json::parse(reply, nullptr, false);
		if (status != 200 || j.is_discarded() || !j.is_object()) {
			_balance.error = true;
		} else {
			_balance.error = false;
			_balance.known = true;
			if (j.contains("sol") && j["sol"].is_number_unsigned()) _balance.sol = j["sol"].get<uint64_t>();
			if (j.contains("houba") && j["houba"].is_string()) {
				uint64_t h = 0;
				for (char ch : j["houba"].get<std::string>()) if (ch >= '0' && ch <= '9') h = h * 10 + static_cast<uint64_t>(ch - '0');
				_balance.houba = h;
			}
			_balance.low = j.contains("dobij") && j["dobij"].is_boolean() && j["dobij"].get<bool>();
		}
		InvalidateWalletWindows();
	});
}

/** Where the wallet's one transaction is. */
enum class JobStep : uint8_t {
	Idle,
	Asking,     ///< the server makes it
	Sending,    ///< signed, the server sends it on
	Confirming, ///< sent, the network to confirm it
	Done,
	Failed,
};

/** The wallet's transaction: one at a time. */
struct WalletJob {
	JobStep step = JobStep::Idle;
	WalletJobKind kind = WalletJobKind::None;
	std::string key;            ///< what it is of: the drawing's or the duel's ID, the other player's client
	TxExpect expect;
	std::string tx;             ///< its signature once sent
	Clock::time_point sent{};   ///< when
	Clock::time_point polled{}; ///< when its confirmation was asked last
	StringID result = STR_NULL; ///< with Done or Failed
	std::string message;        ///< the server's words of an error
};
static WalletJob _job;
static WalletCall _job_call;

static void JobFail(StringID why, std::string message = {})
{
	_job.step = JobStep::Failed;
	_job.result = why;
	_job.message = std::move(message);
	InvalidateWalletWindows();
}

/** The server's answer of the transaction it made: read, signed, sent on. */
static void JobGotTransaction(int status, const std::string &reply)
{
	if (status == 0) return JobFail(STR_HOUBA_JOB_NO_ANSWER);
	if (status != 200) return JobFail(STR_HOUBA_JOB_SERVER, ServerMessage(reply));
	const nlohmann::json j = nlohmann::json::parse(reply, nullptr, false);
	std::vector<uint8_t> tx;
	if (j.is_discarded() || !j.is_object() || !j.contains("transaction") || !j["transaction"].is_string() || !FromBase64(j["transaction"].get<std::string>(), tx)) return JobFail(STR_HOUBA_JOB_ODD);
	Bytes32 secret;
	if (!LoadSecret(secret)) return JobFail(STR_HOUBA_JOB_NO_WALLET);
	const bool signed_ok = CheckAndSign(tx, secret, _job.expect);
	Wipe(secret.data(), secret.size());
	if (!signed_ok) return JobFail(STR_HOUBA_JOB_ODD);
	_job.step = JobStep::Sending;
	InvalidateWalletWindows();
	nlohmann::json body = {{"transaction", Base64(tx)}};
	_job_call.Ask(fmt::format("{}/odesli", HoubaCoinServer()), body.dump(), [](int st, const std::string &r) {
		if (st == 0) return JobFail(STR_HOUBA_JOB_NO_ANSWER);
		if (st != 200) return JobFail(STR_HOUBA_JOB_SERVER, ServerMessage(r));
		const nlohmann::json a = nlohmann::json::parse(r, nullptr, false);
		if (a.is_discarded() || !a.is_object() || !a.contains("tx") || !a["tx"].is_string()) return JobFail(STR_HOUBA_JOB_ODD);
		_job.tx = a["tx"].get<std::string>();
		_job.step = JobStep::Confirming;
		_job.sent = _job.polled = Clock::now();
		InvalidateWalletWindows();
	});
}

/** Every 2 s: whether the network confirmed it, for at most 90 s. */
static const IntervalTimer<TimerWindow> _job_timer(std::chrono::seconds(2), [](auto) {
	if (_job.step != JobStep::Confirming || _job_call.busy) return;
	if (Clock::now() - _job.sent > std::chrono::seconds(90)) return JobFail(STR_HOUBA_JOB_SLOW);
	_job.polled = Clock::now();
	_job_call.Ask(fmt::format("{}/odeslano?tx={}", HoubaCoinServer(), _job.tx), {}, [](int st, const std::string &r) {
		if (st != 200) return; // asked again in 2 s
		const nlohmann::json a = nlohmann::json::parse(r, nullptr, false);
		if (a.is_discarded() || !a.is_object() || !a.contains("stav") || !a["stav"].is_string()) return;
		const std::string stav = a["stav"].get<std::string>();
		if (stav == "ok") {
			_job.step = JobStep::Done;
			_job.result = STR_HOUBA_JOB_DONE;
			AskBalance(true);
			InvalidateWalletWindows();
		} else if (stav == "chyba") {
			JobFail(STR_HOUBA_JOB_REFUSED);
		}
	});
});

/** Whether the wallet is sending something now. */
bool HoubaWalletBusy()
{
	return _job.step == JobStep::Asking || _job.step == JobStep::Sending || _job.step == JobStep::Confirming;
}

/** Begin a transaction: the server asked to make it. */
static bool StartJob(WalletJobKind kind, std::string key, const TxExpect &expect, const std::string &path, nlohmann::json body)
{
	if (HoubaWalletBusy() || _job_call.busy || HoubaCoinServer().empty()) return false;
	if (!Exists()) {
		ShowHoubaWalletWindow();
		return false;
	}
	_job = {};
	_job.step = JobStep::Asking;
	_job.kind = kind;
	_job.key = std::move(key);
	_job.expect = expect;
	InvalidateWalletWindows();
	_job_call.Ask(HoubaCoinServer() + path, body.dump(), JobGotTransaction);
	return true;
}

bool HoubaWalletStartClaim(const std::string &id, uint32_t mushrooms)
{
	if (!IsHoubaCoinId(id)) return false;
	TxExpect e;
	e.kind = TxKind::Claim;
	return StartJob(WalletJobKind::Claim, id, e, fmt::format("/claim?id={}&n={}&v={}", id, mushrooms, HOUBA_COIN_VERZE), {{"account", Address()}});
}

/** The 16 bytes of a duel's ID of 32 hex digits. */
static bool DuelBytes(const std::string &id, std::array<uint8_t, 16> &out)
{
	if (id.size() != 32) return false;
	for (size_t i = 0; i < 16; i++) {
		auto nib = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
		const int hi = nib(id[i * 2]), lo = nib(id[i * 2 + 1]);
		if (hi < 0 || lo < 0) return false;
		out[i] = static_cast<uint8_t>(hi * 16 + lo);
	}
	return true;
}

bool HoubaWalletStartStake(const std::string &id, uint8_t side, uint32_t n)
{
	TxExpect e;
	e.kind = TxKind::Stake;
	if (!DuelBytes(id, e.duel)) return false;
	e.side = side;
	e.amount = static_cast<uint64_t>(n) * 1'000'000;
	return StartJob(WalletJobKind::Stake, id, e, fmt::format("/vklad?id={}&s={}", id, side), {{"account", Address()}});
}

bool HoubaWalletStartStakeBack(const std::string &id)
{
	TxExpect e;
	e.kind = TxKind::StakeBack;
	std::array<uint8_t, 16> d;
	if (!DuelBytes(id, d)) return false;
	return StartJob(WalletJobKind::StakeBack, id, e, fmt::format("/zpet?id={}", id), {{"account", Address()}});
}

bool HoubaWalletStartGift(ClientID to, uint64_t base)
{
	const std::string addr = HoubaWalletAddressOf(to);
	std::vector<uint8_t> k;
	if (addr.empty() || !FromBase58(addr, k) || k.size() != 32 || base == 0) return false;
	TxExpect e;
	e.kind = TxKind::Gift;
	e.amount = base;
	std::copy(k.begin(), k.end(), e.to.begin());
	return StartJob(WalletJobKind::Gift, fmt::format("{}", to_underlying(to)), e, "/posli", {{"od", Address()}, {"komu", addr}, {"zaklad", base}});
}

/**
 * How the wallet's transaction goes, for a window of the same thing.
 * @param kind what the window is of
 * @param key its drawing, duel or player; empty any
 * @return the text, empty no such transaction
 */
std::string HoubaWalletJobText(WalletJobKind kind, std::string_view key)
{
	if (_job.kind != kind || _job.step == JobStep::Idle || (!key.empty() && _job.key != key)) return {};
	switch (_job.step) {
		case JobStep::Asking:
		case JobStep::Sending: return GetString(STR_HOUBA_JOB_SENDING);
		case JobStep::Confirming: return GetString(STR_HOUBA_JOB_CONFIRMING);
		case JobStep::Failed:
			if (_job.result == STR_HOUBA_JOB_SERVER) return GetString(STR_HOUBA_JOB_SERVER, _job.message.empty() ? GetString(STR_HOUBA_JOB_NO_ANSWER) : _job.message);
			return GetString(_job.result);
		default: return GetString(_job.result);
	}
}

/* ---------------------------------------------------------------- the addresses of the players (for gifts) */

static std::map<ClientID, std::string> _wallet_addresses; ///< the wallets of the players, as they told them; not saved
static std::string _announced;                            ///< the address this computer told last ...
static ClientID _announced_as = ClientID::Invalid;        ///< ... as which client
static bool _announce_due = false;                        ///< a new player came: told again

/**
 * A player tells the others the address of its wallet in the game (public, not a secret), so they can give it coins
 * without addresses: kept by every computer, not saved; told again on joining, for each new player and of a new wallet.
 * @param flags operation to perform
 * @param address its address in base58, empty none
 */
CommandCost CmdWalletAddress(DoCommandFlags flags, const std::string &address)
{
	if (!address.empty()) {
		std::vector<uint8_t> k;
		if (address.size() > 44 || !FromBase58(address, k) || k.size() != 32) return CMD_ERROR;
		Bytes32 b;
		std::copy(k.begin(), k.end(), b.begin());
		if (!OnCurve(b)) return CMD_ERROR;
	}
	if (flags.Test(DoCommandFlag::Execute)) {
		const ClientID client = CurrentCommandClient();
		if (address.empty()) {
			_wallet_addresses.erase(client);
		} else {
			_wallet_addresses[client] = address;
		}
		SetWindowClassesDirty(WindowClass::Company);
		InvalidateWindowClassesData(WindowClass::HoubaGift);
	}
	return CommandCost();
}

/** A new player joined: this one's address told again (CmdClaimWalker()). */
void HoubaWalletAnnounceDue()
{
	_announce_due = true;
}

/** The address of another player's wallet, empty none known. */
std::string HoubaWalletAddressOf(ClientID client)
{
	const NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(client);
	if (ci == nullptr) return {};
	auto it = _wallet_addresses.find(client);
	return it == _wallet_addresses.end() ? std::string() : it->second;
}

/** The players of a company other than this one, with a wallet or not. */
static std::vector<ClientID> GiftPlayers(CompanyID company)
{
	std::vector<ClientID> out;
	if (!_networking) return out;
	for (const NetworkClientInfo *ci : NetworkClientInfo::Iterate()) {
		if (ci->client_playas == company && ci->client_id != OwnClientID()) out.push_back(ci->client_id);
	}
	return out;
}

/** Whether coins can be given to a player of a company: one of them has a wallet in the game. */
bool HoubaWalletGiftPossible(CompanyID company)
{
	for (ClientID c : GiftPlayers(company)) if (!HoubaWalletAddressOf(c).empty()) return true;
	return false;
}

/** Every second: this computer's address told, when joined anew, of a new wallet, or for a new player. */
static const IntervalTimer<TimerWindow> _announce_timer(std::chrono::seconds(1), [](auto) {
	if (!_networking || _network_dedicated || !Exists()) return;
	const ClientID me = OwnClientID();
	/* Only a player of a company (gifts are between companies), and only once the server has it in that company:
	 * a command of another company would cut it off. */
	const NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(me);
	if (me == ClientID::Invalid || ci == nullptr || !Company::IsValidID(_local_company) || ci->client_playas != _local_company) return;
	const std::string addr = Address();
	if (!_announce_due && addr == _announced && me == _announced_as) return;
	_announce_due = false;
	_announced = addr;
	_announced_as = me;
	Command<Commands::WalletAddress>::Post(addr);
});

/* ---------------------------------------------------------------- the window of the words */

static constexpr NWidgetPart _nested_houba_seed_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Brown),
		NWidget(WWT_CAPTION, Colours::Brown), SetStringTip(STR_HOUBA_SEED_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown, WID_HS_PANEL), SetFill(1, 1), EndContainer(),
	NWidget(NWID_SELECTION, Colours::Invalid, WID_HS_SELECT),
		NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
			NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HS_COPIED), SetStringTip(STR_HOUBA_SEED_COPIED), SetFill(1, 0),
			NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HS_SKIP), SetStringTip(STR_HOUBA_SEED_SKIP), SetFill(1, 0),
		EndContainer(),
		NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HS_CLOSE), SetStringTip(STR_HOUBA_SEED_CLOSE), SetFill(1, 0),
	EndContainer(),
};

/** The 12 words of the wallet: new ones once (written down or skipped, no check, no warning), or again on the player's wish. */
struct HoubaSeedWindow : Window {
	std::vector<std::string> words;
	bool fresh; ///< just made: "Written down" and "Skip"

	HoubaSeedWindow(WindowDesc &desc, std::vector<std::string> &&w, bool fresh) : Window(desc), words(std::move(w)), fresh(fresh)
	{
		this->CreateNestedTree();
		this->GetWidget<NWidgetStacked>(WID_HS_SELECT)->SetDisplayedPlane(fresh ? 0 : 1);
		this->FinishInitNested(0);
		/* Opened again (not new): seen is enough, the offer to write them down goes away. */
		if (!fresh && !Copied()) SetCopied();
	}

	void Close([[maybe_unused]] int data = 0) override
	{
		for (std::string &w : this->words) Wipe(w.data(), w.size());
		this->words.clear();
		InvalidateWindowClassesData(WindowClass::HoubaWallet);
		this->Window::Close();
	}

	/** A column as wide as the widest of these words with its number, so none is ever cut. */
	int Column() const
	{
		int w = 0;
		for (size_t i = 0; i < this->words.size(); i++) w = std::max<int>(w, GetStringBoundingBox(GetString(STR_HOUBA_SEED_WORD, i + 1, this->words[i]), FontSize::Large).width);
		return w + ScaleGUITrad(12);
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget != WID_HS_PANEL) return;
		const int width = std::max(3 * this->Column(), ScaleGUITrad(320));
		const int rows = static_cast<int>((this->words.size() + 2) / 3);
		const int height = rows * GetCharacterHeight(FontSize::Large) + WidgetDimensions::scaled.vsep_wide + GetStringHeight(STR_HOUBA_SEED_OTHER, width);
		size.width = std::max<uint>(size.width, width + WidgetDimensions::scaled.framerect.Horizontal());
		size.height = std::max<uint>(size.height, height + WidgetDimensions::scaled.framerect.Vertical());
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_HS_PANEL) return;
		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		const int rows = static_cast<int>((this->words.size() + 2) / 3), col = ir.Width() / 3;
		for (size_t i = 0; i < this->words.size(); i++) {
			const int c = static_cast<int>(i) / rows, row = static_cast<int>(i) % rows;
			DrawString(ir.left + c * col, ir.left + (c + 1) * col - 1, ir.top + row * GetCharacterHeight(FontSize::Large), GetString(STR_HOUBA_SEED_WORD, i + 1, this->words[i]), TextColour::White, AlignmentH::Start, false, FontSize::Large);
		}
		DrawStringMultiLine(ir.left, ir.right, ir.top + rows * GetCharacterHeight(FontSize::Large) + WidgetDimensions::scaled.vsep_wide, INT32_MAX, STR_HOUBA_SEED_OTHER, TextColour::Yellow, AlignmentH::Centre);
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_HS_COPIED: SetCopied(); this->Close(); break;
			case WID_HS_SKIP: case WID_HS_CLOSE: this->Close(); break;
		}
	}
};

static WindowDesc _houba_seed_desc(
	WindowPosition::Center, {}, 0, 0,
	WindowClass::HoubaSeed, WindowClass::None,
	{},
	_nested_houba_seed_widgets
);

static void ShowSeedWindow(std::vector<std::string> &&words, bool fresh)
{
	CloseWindowByClass(WindowClass::HoubaSeed);
	new HoubaSeedWindow(_houba_seed_desc, std::move(words), fresh);
}

/* ---------------------------------------------------------------- the window to type a seed in */

static constexpr NWidgetPart _nested_houba_seed_entry_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Brown),
		NWidget(WWT_CAPTION, Colours::Brown), SetStringTip(STR_HOUBA_ENTRY_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown),
		NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0), SetPadding(WidgetDimensions::unscaled.framerect),
			NWidget(WWT_EMPTY, Colours::Invalid, WID_HE_HINT), SetFill(1, 0),
			NWidget(WWT_EDITBOX, Colours::Brown, WID_HE_EDIT), SetMinimalSize(360, 0), SetFill(1, 0),
			NWidget(WWT_EMPTY, Colours::Invalid, WID_HE_WORDS), SetFill(1, 0),
			NWidget(WWT_EMPTY, Colours::Invalid, WID_HE_PROBLEM), SetFill(1, 0),
		EndContainer(),
	EndContainer(),
	NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
		NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HE_PASTE), SetStringTip(STR_HOUBA_ENTRY_PASTE), SetFill(1, 0),
		NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HE_USE), SetStringTip(STR_HOUBA_ENTRY_USE), SetFill(1, 0),
	EndContainer(),
};

/** Typing a seed in: 12 (or 24) words in one field, words offered by their first letters, the mistakes told. */
struct HoubaSeedEntryWindow : Window {
	QueryString editbox;
	std::string problem;                 ///< what is wrong, empty nothing (yet)
	std::vector<std::string> offered;    ///< words beginning as the last one typed
	std::vector<Rect> offered_at;        ///< where they are drawn, relative to the widget
	size_t offered_caret = SIZE_MAX;     ///< where the caret was when they were offered (moved by the arrows or a click: offered again)

	HoubaSeedEntryWindow(WindowDesc &desc) : Window(desc), editbox(24 * 9 + 24)
	{
		this->querystrings[WID_HE_EDIT] = &this->editbox;
		this->editbox.ok_button = WID_HE_USE;
		/* The keyboard on the screen stays open beside it till the seed is used or it is closed (QueryString::osk_stays). */
		this->editbox.osk_stays = true;
		this->InitNested(0);
		this->SetFocusedWidget(WID_HE_EDIT);
	}

	void Close([[maybe_unused]] int data = 0) override
	{
		/* The words typed overwritten in the field's memory before it goes. */
		const size_t n = this->editbox.text.GetText().size();
		this->editbox.text.Assign(std::string(n, ' '));
		this->editbox.text.DeleteAll();
		this->Window::Close();
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		const int width = std::max<int>(size.width, ScaleGUITrad(360));
		switch (widget) {
			case WID_HE_HINT: size.height = GetStringHeight(STR_HOUBA_ENTRY_HINT, width); break;
			case WID_HE_WORDS: size.height = GetCharacterHeight(FontSize::Normal) * 2 + WidgetDimensions::scaled.vsep_normal; break;
			case WID_HE_PROBLEM: size.height = GetCharacterHeight(FontSize::Normal) * 2; break;
		}
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		switch (widget) {
			case WID_HE_HINT:
				DrawStringMultiLine(r, STR_HOUBA_ENTRY_HINT, TextColour::White);
				break;
			case WID_HE_WORDS:
				for (size_t i = 0; i < this->offered.size(); i++) {
					const Rect &b = this->offered_at[i];
					const Rect at{r.left + b.left, r.top + b.top, r.left + b.right, r.top + b.bottom};
					DrawFrameRect(at, Colours::Brown, {});
					DrawString(at.left, at.right, at.top + 1, this->offered[i], TextColour::Black, AlignmentH::Centre);
				}
				break;
			case WID_HE_PROBLEM:
				if (!this->problem.empty()) {
					DrawStringMultiLine(r, this->problem, TextColour::Red);
				} else {
					std::vector<std::string> w;
					std::string bad;
					ParseWords(this->editbox.text.GetText(), w, bad);
					DrawString(r, GetString(STR_HOUBA_ENTRY_COUNT, w.size()), TextColour::Grey);
					for (std::string &x : w) Wipe(x.data(), x.size());
				}
				break;
		}
	}

	/**
	 * The word the caret is in: where it starts and ends in the text (the player, 1. 1. 2027: "nevyskakuje nabidka slov
	 * když tam je cely seed" -- with all the words typed, one put right in the middle is offered for too, not only the
	 * last one).
	 */
	std::pair<size_t, size_t> CaretWord() const
	{
		const std::string_view text = this->editbox.text.GetText();
		const size_t caret = std::min<size_t>(this->editbox.text.caretpos, text.size());
		const size_t before = caret == 0 ? std::string_view::npos : text.find_last_of(" \t,;", caret - 1);
		const size_t start = before == std::string_view::npos ? 0 : before + 1;
		const size_t after = text.find_first_of(" \t,;", caret);
		return {start, after == std::string_view::npos ? text.size() : after};
	}

	/** The words offered for the word the caret is in (as far as typed before it), laid out in rows. */
	void Offer()
	{
		this->offered.clear();
		this->offered_at.clear();
		const std::string_view text = this->editbox.text.GetText();
		const size_t start = this->CaretWord().first;
		const size_t caret = std::min<size_t>(this->editbox.text.caretpos, text.size());
		this->offered_caret = this->editbox.text.caretpos;
		std::string last;
		for (char ch : text.substr(start, caret - start)) last += (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
		if (!last.empty()) {
			const auto words = WordsStartingWith(last, 12);
			if (!(words.size() == 1 && words[0] == last)) for (auto w : words) this->offered.emplace_back(w);
		}
		const NWidgetBase *nw = this->GetWidget<NWidgetBase>(WID_HE_WORDS);
		const int width = nw != nullptr ? static_cast<int>(nw->current_x) : ScaleGUITrad(360);
		int x = 0, y = 0;
		const int h = GetCharacterHeight(FontSize::Normal) + 2;
		size_t keep = 0;
		for (const std::string &w : this->offered) {
			const int bw = GetStringBoundingBox(w).width + ScaleGUITrad(10);
			if (x + bw > width) {
				x = 0;
				y += h + WidgetDimensions::scaled.vsep_normal;
				if (y + h > 2 * h + WidgetDimensions::scaled.vsep_normal) break;
			}
			this->offered_at.push_back({x, y, x + bw - 1, y + h - 1});
			x += bw + ScaleGUITrad(4);
			keep++;
		}
		this->offered.resize(keep);
	}

	void OnMouseLoop() override
	{
		/* The caret moved without the text changing (the arrows, a click in the field): the words for where it is now. */
		if (this->editbox.text.caretpos != this->offered_caret) {
			this->Offer();
			this->SetWidgetDirty(WID_HE_WORDS);
		}
	}

	void OnEditboxChanged(WidgetID widget) override
	{
		if (widget != WID_HE_EDIT) return;
		this->problem.clear();
		this->Offer();
		this->SetDirty();
	}

	void OnClick(Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_HE_WORDS: {
				const NWidgetBase *nw = this->GetWidget<NWidgetBase>(WID_HE_WORDS);
				const int x = pt.x - nw->pos_x, y = pt.y - nw->pos_y;
				for (size_t i = 0; i < this->offered.size(); i++) {
					const Rect &b = this->offered_at[i];
					if (x < b.left || x > b.right || y < b.top || y > b.bottom) continue;
					/* The word the caret is in made whole, the caret after it (and a space there when it was the last). */
					const auto [start, end] = this->CaretWord();
					std::string text(this->editbox.text.GetText());
					std::string tail = text.substr(end);
					if (tail.empty()) tail = " ";
					const size_t back = tail.starts_with(' ') ? tail.size() - 1 : tail.size();
					text = text.substr(0, start) + this->offered[i] + tail;
					this->editbox.text.Assign(text);
					for (size_t k = 0; k < back; k++) this->editbox.text.MovePos(WKC_LEFT);
					Wipe(text.data(), text.size());
					Wipe(tail.data(), tail.size());
					this->OnEditboxChanged(WID_HE_EDIT);
					/* The keyboard on the screen shows it too. */
					InvalidateWindowData(WindowClass::OnScreenKeyboard, 0);
					break;
				}
				break;
			}
			case WID_HE_PASTE:
				this->editbox.text.InsertClipboard();
				this->OnEditboxChanged(WID_HE_EDIT);
				break;
			case WID_HE_USE: {
				std::vector<std::string> words;
				std::string bad;
				switch (ParseWords(this->editbox.text.GetText(), words, bad)) {
					case SeedProblem::Word: this->problem = GetString(STR_HOUBA_ENTRY_BAD_WORD, bad); break;
					case SeedProblem::Count: this->problem = GetString(STR_HOUBA_ENTRY_BAD_COUNT); break;
					case SeedProblem::Checksum: this->problem = GetString(STR_HOUBA_ENTRY_BAD_SUM); break;
					case SeedProblem::None:
						if (!Import(words)) {
							this->problem = GetString(STR_HOUBA_WALLET_CANT_SAVE);
							break;
						}
						for (std::string &w : words) Wipe(w.data(), w.size());
						AskBalance(true);
						InvalidateWalletWindows();
						this->Close();
						return;
				}
				Wipe(bad.data(), bad.size());
				for (std::string &w : words) Wipe(w.data(), w.size());
				this->SetDirty();
				break;
			}
		}
	}
};

static WindowDesc _houba_seed_entry_desc(
	WindowPosition::Center, {}, 0, 0,
	WindowClass::HoubaSeed, WindowClass::None,
	{},
	_nested_houba_seed_entry_widgets
);

/* ---------------------------------------------------------------- the window to top up SOL */

static constexpr NWidgetPart _nested_houba_top_up_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Brown),
		NWidget(WWT_CAPTION, Colours::Brown), SetStringTip(STR_HOUBA_TOPUP_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown, WID_HT_PANEL), SetFill(1, 1), EndContainer(),
	NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HT_COPY), SetStringTip(STR_HOUBA_TOPUP_COPY), SetFill(1, 0),
};

/** Top up SOL: the plain address of the wallet as a QR code and in letters (the one QR code left). */
struct HoubaTopUpWindow : Window {
	std::string address;
	std::vector<bool> modules;
	int size = 0;
	bool copied = false;

	HoubaTopUpWindow(WindowDesc &desc) : Window(desc), address(Address())
	{
		if (!HoubaCoinQR(this->address, this->modules, this->size)) this->size = 0;
		this->InitNested(0);
	}

	static int ModulePixels() { return std::max(4, ScaleGUITrad(4)); }
	int CodePixels() const { return ((this->size != 0 ? this->size : 33) + 8) * ModulePixels(); }

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget != WID_HT_PANEL) return;
		const int width = std::max<int>({this->CodePixels(), ScaleGUITrad(320), static_cast<int>(GetStringBoundingBox(this->address).width)});
		const int height = this->CodePixels() + 2 * WidgetDimensions::scaled.vsep_wide + 2 * GetCharacterHeight(FontSize::Normal) + GetStringHeight(STR_HOUBA_TOPUP_TEXT, width);
		size.width = std::max<uint>(size.width, width + WidgetDimensions::scaled.framerect.Horizontal());
		size.height = std::max<uint>(size.height, height + WidgetDimensions::scaled.framerect.Vertical());
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_HT_PANEL) return;
		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		int y = DrawStringMultiLine(ir.left, ir.right, ir.top, INT32_MAX, STR_HOUBA_TOPUP_TEXT, TextColour::Yellow, AlignmentH::Centre);
		y += WidgetDimensions::scaled.vsep_wide;
		const int px = ModulePixels(), side = this->CodePixels();
		const int left = ir.left + (ir.Width() - side) / 2;
		GfxFillRect(left, y, left + side - 1, y + side - 1, PC_WHITE);
		for (int my = 0; my < this->size; my++) {
			for (int mx = 0; mx < this->size; mx++) {
				if (!this->modules[static_cast<size_t>(my) * this->size + mx]) continue;
				const int x0 = left + (mx + 4) * px, y0 = y + (my + 4) * px;
				GfxFillRect(x0, y0, x0 + px - 1, y0 + px - 1, PC_BLACK);
			}
		}
		y += side + WidgetDimensions::scaled.vsep_wide;
		DrawString(ir.left, ir.right, y, this->address, TextColour::White, AlignmentH::Centre);
		y += GetCharacterHeight(FontSize::Normal);
		if (this->copied) DrawString(ir.left, ir.right, y, STR_HOUBA_TOPUP_COPIED, TextColour::Green, AlignmentH::Centre);
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget != WID_HT_COPY) return;
		this->copied = SetClipboardContents(this->address);
		if (!this->copied) ShowErrorMessage(GetEncodedString(STR_BLUEPRINT_ERROR_CLIPBOARD_EXPORT), {}, WarningLevel::Info);
		this->SetDirty();
	}
};

static WindowDesc _houba_top_up_desc(
	WindowPosition::Center, {}, 0, 0,
	WindowClass::HoubaTopUp, WindowClass::None,
	{},
	_nested_houba_top_up_widgets
);

/* ---------------------------------------------------------------- the main window */

static constexpr NWidgetPart _nested_houba_wallet_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Brown),
		NWidget(WWT_CAPTION, Colours::Brown), SetStringTip(STR_HOUBA_WALLET_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown),
		NWidget(WWT_EMPTY, Colours::Invalid, WID_HW_BANNER), SetFill(1, 0),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown, WID_HW_PANEL), SetFill(1, 1), EndContainer(),
	NWidget(NWID_SELECTION, Colours::Invalid, WID_HW_SELECT),
		NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
			NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HW_CREATE), SetStringTip(STR_HOUBA_WALLET_CREATE), SetFill(1, 0),
			NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HW_IMPORT), SetStringTip(STR_HOUBA_WALLET_IMPORT), SetFill(1, 0),
		EndContainer(),
		NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
			NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HW_TOP_UP), SetStringTip(STR_HOUBA_WALLET_TOP_UP), SetFill(1, 0),
			NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HW_COPY_SEED), SetStringTip(STR_HOUBA_WALLET_COPY_SEED), SetFill(1, 0),
			NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_HW_SEED), SetStringTip(STR_HOUBA_WALLET_SEED), SetFill(1, 0),
		EndContainer(),
	EndContainer(),
};

/** The wallet: on a first opening "Make a new one" and "Type a seed in"; then HOUBA, SOL, "Top up SOL" and "Seed". */
struct HoubaWalletWindow : Window {
	bool had = false; ///< the wallet there when last laid out

	HoubaWalletWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->had = Exists();
		this->CreateNestedTree();
		this->GetWidget<NWidgetStacked>(WID_HW_SELECT)->SetDisplayedPlane(this->had ? 1 : 0);
		this->FinishInitNested(number);
		AskBalance(true);
	}

	const IntervalTimer<TimerWindow> balance_interval = {std::chrono::seconds(5), [](auto) {
		AskBalance();
	}};

	int Width() const { return ScaleGUITrad(340); }

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget == WID_HW_BANNER) {
			/* The banner as wide as the text under it, of its height by its proportions (none without its file). */
			size.width = std::max<uint>(size.width, this->Width() + WidgetDimensions::scaled.framerect.Horizontal());
			size.height = HoubaBannerHeight(size.width);
			return;
		}
		if (widget != WID_HW_PANEL) return;
		const int width = this->Width();
		int height;
		if (!this->had) {
			height = GetStringHeight(STR_HOUBA_WALLET_FIRST, width) + GetStringHeight(STR_HOUBA_WALLET_WARN, width) + GetStringHeight(STR_HOUBA_COIN_DISCLAIMER, width) + 2 * WidgetDimensions::scaled.vsep_wide;
		} else {
			height = 6 * GetCharacterHeight(FontSize::Normal) + GetCharacterHeight(FontSize::Large) * 2 + 2 * WidgetDimensions::scaled.vsep_wide + GetStringHeight(STR_HOUBA_COIN_DISCLAIMER, width);
		}
		size.width = std::max<uint>(size.width, width + WidgetDimensions::scaled.framerect.Horizontal());
		size.height = std::max<uint>(size.height, height + WidgetDimensions::scaled.framerect.Vertical());
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget == WID_HW_BANNER) {
			DrawHoubaBanner(r);
			return;
		}
		if (widget != WID_HW_PANEL) return;
		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		int y = ir.top;
		if (!this->had) {
			y = DrawStringMultiLine(ir.left, ir.right, y, INT32_MAX, STR_HOUBA_WALLET_FIRST, TextColour::White, AlignmentH::Centre);
			y += WidgetDimensions::scaled.vsep_wide;
			y = DrawStringMultiLine(ir.left, ir.right, y, INT32_MAX, STR_HOUBA_WALLET_WARN, TextColour::Yellow, AlignmentH::Centre);
			DrawStringMultiLine(ir.left, ir.right, y + WidgetDimensions::scaled.vsep_wide, INT32_MAX, STR_HOUBA_COIN_DISCLAIMER, TextColour::Black, AlignmentH::Centre);
			return;
		}
		const int lh = GetCharacterHeight(FontSize::Large);
		if (_balance.known) {
			DrawString(ir.left, ir.right, y, GetString(STR_HOUBA_WALLET_HOUBA, Decimal(_balance.houba, 6)), TextColour::Yellow, AlignmentH::Centre, false, FontSize::Large);
			DrawString(ir.left, ir.right, y + lh, GetString(STR_HOUBA_WALLET_SOL, Decimal(_balance.sol / 100000, 4)), TextColour::White, AlignmentH::Centre, false, FontSize::Large);
		} else {
			DrawString(ir.left, ir.right, y + lh / 2, _balance.error ? STR_HOUBA_WALLET_NO_ANSWER : STR_HOUBA_WALLET_ASKING, TextColour::Grey, AlignmentH::Centre);
		}
		y += 2 * lh;
		if (_balance.known && _balance.error) DrawString(ir.left, ir.right, y, STR_HOUBA_WALLET_NO_ANSWER, TextColour::Grey, AlignmentH::Centre);
		y += GetCharacterHeight(FontSize::Normal);
		if (_balance.known && _balance.low) DrawString(ir.left, ir.right, y, STR_HOUBA_WALLET_LOW_SOL, TextColour::Orange, AlignmentH::Centre);
		y += GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_wide;
		/* The address, small: who wants to look it up in the explorer. */
		DrawString(ir.left, ir.right, y, Address(), TextColour::Grey, AlignmentH::Centre);
		y += GetCharacterHeight(FontSize::Normal);
		/* What the wallet sends now, whatever it is. */
		for (WalletJobKind k : {WalletJobKind::Claim, WalletJobKind::Gift, WalletJobKind::Stake, WalletJobKind::StakeBack}) {
			const std::string t = HoubaWalletJobText(k, {});
			if (!t.empty()) DrawStringMultiLine(ir.left, ir.right, y, y + 2 * GetCharacterHeight(FontSize::Normal), t, TextColour::White, AlignmentH::Centre);
		}
		y += 3 * GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_wide;
		DrawStringMultiLine(ir.left, ir.right, y, INT32_MAX, STR_HOUBA_COIN_DISCLAIMER, TextColour::Black, AlignmentH::Centre);
	}

	void OnPaint() override
	{
		if (this->had) {
			/* Top up highlighted when the server says SOL is short. */
			this->GetWidget<NWidgetCore>(WID_HW_TOP_UP)->colour = (_balance.known && _balance.low) ? Colours::Orange : Colours::Brown;
			this->SetWidgetDisabledState(WID_HW_COPY_SEED, Copied());
		}
		this->DrawWidgets();
	}

	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (!gui_scope) return;
		if (Exists() != this->had) {
			this->had = Exists();
			this->GetWidget<NWidgetStacked>(WID_HW_SELECT)->SetDisplayedPlane(this->had ? 1 : 0);
			this->ReInit();
			return;
		}
		this->SetDirty();
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_HW_CREATE: {
				std::vector<std::string> words;
				if (Exists() || !Create(words)) {
					if (!Exists()) ShowErrorMessage(GetEncodedString(STR_HOUBA_WALLET_CANT_CREATE), GetEncodedString(STR_HOUBA_WALLET_CANT_SAVE), WarningLevel::Error);
					break;
				}
				AskBalance(true);
				this->OnInvalidateData();
				ShowSeedWindow(std::move(words), true);
				break;
			}
			case WID_HW_IMPORT:
				if (Exists()) break;
				CloseWindowByClass(WindowClass::HoubaSeed);
				new HoubaSeedEntryWindow(_houba_seed_entry_desc);
				break;
			case WID_HW_TOP_UP:
				CloseWindowByClass(WindowClass::HoubaTopUp);
				new HoubaTopUpWindow(_houba_top_up_desc);
				break;
			case WID_HW_SEED:
			case WID_HW_COPY_SEED: {
				std::vector<std::string> words;
				if (LoadWords(words)) ShowSeedWindow(std::move(words), false);
				this->SetDirty();
				break;
			}
		}
	}
};

static WindowDesc _houba_wallet_desc(
	WindowPosition::Center, "houba_wallet", 0, 0,
	WindowClass::HoubaWallet, WindowClass::None,
	{},
	_nested_houba_wallet_widgets
);

/** Open the wallet (never on a dedicated server: it has none). */
void ShowHoubaWalletWindow()
{
	if (_network_dedicated) return;
	AllocateWindowDescFront<HoubaWalletWindow>(_houba_wallet_desc, 0);
}

/** Whether the words of a seed are on the screen now (typed or shown): no screenshot of the windows then. */
bool HoubaWalletSeedShown()
{
	return FindWindowByClass(WindowClass::HoubaSeed) != nullptr;
}

/* ---------------------------------------------------------------- the window to give coins */

static constexpr NWidgetPart _nested_houba_gift_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Brown),
		NWidget(WWT_CAPTION, Colours::Brown, WID_HG_CAPTION), SetStringTip(STR_HOUBA_GIFT_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown, WID_HG_LIST), SetFill(1, 1), SetResize(0, 0), EndContainer(),
	NWidget(WWT_PANEL, Colours::Brown, WID_HG_STATE), SetFill(1, 0), EndContainer(),
};

/** Give coins of the wallet to a player of a company (the player, 30. 12.: "v okně firmy přibude vedle darovat peníze bude darovat houby"). */
struct HoubaGiftWindow : Window {
	std::vector<ClientID> players;
	ClientID chosen = ClientID::Invalid;

	HoubaGiftWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->players = GiftPlayers(static_cast<CompanyID>(number));
		this->InitNested(number);
		AskBalance(true);
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_HG_CAPTION) return GetString(STR_HOUBA_GIFT_CAPTION, static_cast<CompanyID>(this->window_number));
		return this->Window::GetWidgetString(widget, stringid);
	}

	int Row() const { return GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.framerect.Vertical() + WidgetDimensions::scaled.vsep_normal; }

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		const int width = ScaleGUITrad(300);
		if (widget == WID_HG_LIST) {
			size.height = std::max<int>(1, static_cast<int>(this->players.size())) * this->Row() + WidgetDimensions::scaled.framerect.Vertical();
		} else if (widget == WID_HG_STATE) {
			size.height = 3 * GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.framerect.Vertical();
		}
		size.width = std::max<uint>(size.width, width);
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		if (widget == WID_HG_LIST) {
			if (this->players.empty()) {
				DrawString(ir, STR_HOUBA_GIFT_NOBODY, TextColour::Grey, AlignmentH::Centre);
				return;
			}
			int y = ir.top;
			for (ClientID c : this->players) {
				const NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(c);
				const bool has = !HoubaWalletAddressOf(c).empty() && Exists();
				const Rect b{ir.left, y, ir.right, y + this->Row() - WidgetDimensions::scaled.vsep_normal - 1};
				DrawFrameRect(b, has ? Colours::Brown : Colours::Grey, {});
				DrawString(b.left, b.right, b.top + WidgetDimensions::scaled.framerect.top, GetString(has ? STR_HOUBA_GIFT_TO : STR_HOUBA_GIFT_TO_NO_WALLET, ci != nullptr ? ci->client_name : std::string("?")), has ? TextColour::Black : TextColour::Grey, AlignmentH::Centre);
				y += this->Row();
			}
		} else if (widget == WID_HG_STATE) {
			std::string t = HoubaWalletJobText(WalletJobKind::Gift, {});
			if (t.empty() && !Exists()) t = GetString(STR_HOUBA_JOB_NO_WALLET);
			if (t.empty() && _balance.known) t = GetString(STR_HOUBA_WALLET_HOUBA, Decimal(_balance.houba, 6));
			DrawStringMultiLine(ir, t, TextColour::White, AlignmentH::Centre);
		}
	}

	void OnClick(Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget != WID_HG_LIST) return;
		if (!Exists()) {
			ShowHoubaWalletWindow();
			return;
		}
		const NWidgetBase *nw = this->GetWidget<NWidgetBase>(WID_HG_LIST);
		const int row = (pt.y - nw->pos_y - WidgetDimensions::scaled.framerect.top) / this->Row();
		if (row < 0 || row >= static_cast<int>(this->players.size())) return;
		const ClientID c = this->players[row];
		if (HoubaWalletAddressOf(c).empty() || HoubaWalletBusy()) return;
		this->chosen = c;
		ShowQueryString({}, STR_HOUBA_GIFT_QUERY, 20, this, CS_ALPHANUMERAL, {});
	}

	void OnQueryTextFinished(std::optional<std::string> str) override
	{
		if (!str.has_value() || str->empty() || this->chosen == ClientID::Invalid) return;
		const uint64_t base = ParseHouba(*str);
		if (base == 0) {
			ShowErrorMessage(GetEncodedString(STR_HOUBA_GIFT_CANT), GetEncodedString(STR_HOUBA_GIFT_BAD_AMOUNT), WarningLevel::Error);
			return;
		}
		HoubaWalletStartGift(this->chosen, base);
		this->SetDirty();
	}

	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (!gui_scope) return;
		const auto now = GiftPlayers(static_cast<CompanyID>(this->window_number));
		if (now != this->players) {
			this->players = now;
			this->ReInit();
			return;
		}
		this->SetDirty();
	}
};

static WindowDesc _houba_gift_desc(
	WindowPosition::Center, {}, 0, 0,
	WindowClass::HoubaGift, WindowClass::None,
	{},
	_nested_houba_gift_widgets
);

/** Give coins to a player of another company. */
void ShowHoubaGiftWindow(CompanyID company)
{
	if (!_networking || _network_dedicated) return;
	AllocateWindowDescFront<HoubaGiftWindow>(_houba_gift_desc, company.base());
}

/* ---------------------------------------------------------------- the rig */

/**
 * The rig: 'penezenka okno|zadat <words>|stav|adresy|daruj <client> <houba>' as a player would. The words typed in only
 * known test words of the contract, never a player's; nothing of a seed is ever printed.
 */
std::string RigHoubaWallet(std::string_view what, std::string_view arg)
{
	if (what == "okno") {
		ShowHoubaWalletWindow();
		return "okno otevreno";
	}
	if (what == "zadat") {
		std::vector<std::string> words;
		std::string bad;
		if (Exists()) return "penezenka uz je";
		if (ParseWords(arg, words, bad) != SeedProblem::None) return "slova nesedi";
		const bool ok = Import(words);
		for (std::string &w : words) Wipe(w.data(), w.size());
		InvalidateWalletWindows();
		AskBalance(true);
		return ok ? fmt::format("zalozena {}", Address()) : "nejde zapsat";
	}
	if (what == "stav") {
		std::string jobs;
		for (WalletJobKind k : {WalletJobKind::Claim, WalletJobKind::Gift, WalletJobKind::Stake, WalletJobKind::StakeBack}) {
			const std::string t = HoubaWalletJobText(k, {});
			if (!t.empty()) jobs = fmt::format("{} {}", static_cast<int>(k), t);
		}
		return fmt::format("adresa {} houba {} sol {} dobij {} znamy {} chyba {} prace [{}]", Exists() ? Address() : std::string("-"), Decimal(_balance.houba, 6), Decimal(_balance.sol, 9), _balance.low, _balance.known, _balance.error, jobs);
	}
	if (what == "seed" || what == "zadavani" || what == "slovo" || what == "dobit") {
		/* The windows as their buttons open them (to look at them; only the test words of the contract in the rig). */
		if (what == "zadavani") {
			CloseWindowByClass(WindowClass::HoubaSeed);
			HoubaSeedEntryWindow *w = new HoubaSeedEntryWindow(_houba_seed_entry_desc);
			if (arg.starts_with("klavesnice")) {
				/* The words typed but not used, the keyboard on the screen opened as a click in the field opens it. */
				w->editbox.text.Assign(arg.size() > 11 ? arg.substr(11) : std::string());
				w->OnEditboxChanged(WID_HE_EDIT);
				ShowOnScreenKeyboard(w, WID_HE_EDIT);
				const Window *osk = FindWindowById(WindowClass::OnScreenKeyboard, 0);
				return fmt::format("zadavani otevreno, klavesnice {} okno {},{} {}x{}, nabidka {}", osk != nullptr ? fmt::format("{},{} {}x{}", osk->left, osk->top, osk->width, osk->height) : "ZADNA", w->left, w->top, w->width, w->height, w->offered.size());
			}
			if (!arg.empty()) {
				w->editbox.text.Assign(arg);
				w->OnEditboxChanged(WID_HE_EDIT);
				w->OnClick({}, WID_HE_USE, 1);
			}
			return "zadavani otevreno";
		}
		if (what == "slovo") {
			/* A click on a word offered (its number), the window focused by it as a click does: the keyboard stays. */
			HoubaSeedEntryWindow *w = dynamic_cast<HoubaSeedEntryWindow *>(FindWindowByClass(WindowClass::HoubaSeed));
			size_t i = 0;
			for (char c : arg) if (c >= '0' && c <= '9') i = i * 10 + (c - '0');
			if (w == nullptr || i >= w->offered.size()) return "slovo neni";
			SetFocusedWindow(w);
			const NWidgetBase *nw = w->GetWidget<NWidgetBase>(WID_HE_WORDS);
			const Rect &b = w->offered_at[i];
			w->OnClick({nw->pos_x + b.left + 1, nw->pos_y + b.top + 1}, WID_HE_WORDS, 1);
			const Window *osk = FindWindowById(WindowClass::OnScreenKeyboard, 0);
			std::vector<std::string> words;
			std::string bad;
			ParseWords(w->editbox.text.GetText(), words, bad);
			const size_t n = words.size();
			for (std::string &x : words) Wipe(x.data(), x.size());
			return fmt::format("slov {}, klavesnice {}, nabidka {}", n, osk != nullptr ? "otevrena" : "ZAVRENA", w->offered.size());
		}
		if (what == "dobit") {
			CloseWindowByClass(WindowClass::HoubaTopUp);
			new HoubaTopUpWindow(_houba_top_up_desc);
			return "dobit otevreno";
		}
		std::vector<std::string> words;
		if (!LoadWords(words)) return "zadna penezenka";
		ShowSeedWindow(std::move(words), arg == "novy");
		return "seed otevren";
	}
	if (what == "zavri") {
		CloseWindowByClass(WindowClass::HoubaSeed);
		CloseWindowByClass(WindowClass::HoubaTopUp);
		return "zavreno";
	}
	if (what == "vyber") {
		/* As the window of the coin's button: the drawing waiting into the wallet. */
		const Company *c = Company::GetIfValid(_local_company);
		if (c == nullptr || c->houba_coin_vyber_id.empty()) return "zadny vyber neceka";
		return HoubaWalletStartClaim(c->houba_coin_vyber_id, c->houba_coin_vyber_n) ? fmt::format("vybiram {} hub", c->houba_coin_vyber_n) : "nejde";
	}
	if (what == "snimek") {
		/* The rig's own picture with the windows; refused while the words of a seed are shown. */
		return HoubaWalletSeedShown() ? "seed na obrazovce: snimek odmitnut" : "seed neni na obrazovce";
	}
	if (what == "adresy") {
		std::string out;
		for (const auto &[c, a] : _wallet_addresses) out += fmt::format("{}={} ", to_underlying(c), a);
		return out.empty() ? std::string("zadne") : out;
	}
	if (what == "firma") {
		/* "firma <n> [darovat]": the window of another company with its button, and the window of giving to it. */
		uint32_t n = 0;
		for (char ch : arg) if (ch >= '0' && ch <= '9') n = n * 10 + static_cast<uint32_t>(ch - '0');
		if (!Company::IsValidID(n)) return "neni firma";
		ShowCompany(static_cast<CompanyID>(n));
		if (arg.find("darovat") != std::string_view::npos) ShowHoubaGiftWindow(static_cast<CompanyID>(n));
		return fmt::format("firma {} darovat {}", n, HoubaWalletGiftPossible(static_cast<CompanyID>(n)) ? "jde" : "nejde");
	}
	if (what == "daruj") {
		const size_t sp = arg.find(' ');
		if (sp == std::string_view::npos) return "daruj <klient> <houba>";
		uint32_t cn = 0;
		for (char ch : arg.substr(0, sp)) if (ch >= '0' && ch <= '9') cn = cn * 10 + static_cast<uint32_t>(ch - '0');
		const ClientID c = static_cast<ClientID>(cn);
		const uint64_t base = ParseHouba(arg.substr(sp + 1));
		return HoubaWalletStartGift(c, base) ? "posilam" : "nejde";
	}
	return "penezenka okno|zadat|stav|adresy|daruj";
}
