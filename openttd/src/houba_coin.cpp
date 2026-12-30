/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file houba_coin.cpp The Houba coin's drawings, their link and its QR code (houba_coin.h). */

#include "stdafx.h"
#include "houba_coin.h"
#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "window_func.h"
#include "settings_type.h"
#include "screenshot_type.h"
#include "provider_manager.h"
#include "core/random_func.hpp"
#include "3rdparty/qrcodegen/qrcodegen.hpp"
#include "3rdparty/fmt/format.h"
#include "3rdparty/nlohmann/json.hpp"
#include "network/core/http.h"
#include "table/strings.h"

#include "safeguards.h"

/**
 * Whether a text is a drawing's ID: 32 hex digits, small letters.
 * @param id the text
 */
bool IsHoubaCoinId(std::string_view id)
{
	if (id.size() != HOUBA_COIN_ID_LENGTH) return false;
	for (char ch : id) {
		if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
	}
	return true;
}

/**
 * A new drawing's ID: 16 random bytes of the system's, not the game's Random(), which would take the players of a
 * game in the network out of step. Drawn by the GUI and handed to the command, so it is the same for everybody.
 */
std::string NewHoubaCoinId()
{
	std::array<uint8_t, HOUBA_COIN_ID_LENGTH / 2> bytes{};
	RandomBytesWithFallback(bytes);
	std::string id;
	for (uint8_t b : bytes) id += fmt::format("{:02x}", b);
	return id;
}

/** The server that pays the drawings out (gui.houba_coin_server), without a slash at its end; empty none. */
std::string HoubaCoinServer()
{
	std::string server = _settings_client.gui.houba_coin_server;
	while (!server.empty() && server.back() == '/') server.pop_back();
	return server;
}

/**
 * The link of a drawing for a QR code: a plain web address of the server's page, "<server>/v?id=&n=&v=" (grrrrf
 * HOUBA-COIN-PRO-HRU.md, 3 and 7). A phone's camera offers to open it, the page sends the player into Phantom or
 * other wallets; the "solana:" link of before needed the wallet's own scanner. Made when shown, of the version of the game
 * running (HOUBA_COIN_VERZE), not saved: a drawing begun in an old version gets the new "v".
 * @param server the server, without a slash at its end
 * @param id the drawing's ID
 * @param mushrooms how many mushrooms it is for
 */
std::string HoubaCoinLink(std::string_view server, std::string_view id, uint32_t mushrooms)
{
	return fmt::format("{}/v?id={}&n={}&v={}", server, id, mushrooms, HOUBA_COIN_VERZE);
}

/**
 * The QR code of a text: error correction M, its modules row by row.
 * @param text the text
 * @param[out] modules true for a black one
 * @param[out] size the modules along a side, without the quiet zone
 * @return whether it could be made
 */
bool HoubaCoinQR(std::string_view text, std::vector<bool> &modules, int &size)
{
	try {
		const qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(std::string(text).c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
		size = qr.getSize();
		modules.assign(static_cast<size_t>(size) * size, false);
		for (int y = 0; y < size; y++) {
			for (int x = 0; x < size; x++) modules[static_cast<size_t>(y) * size + x] = qr.getModule(x, y);
		}
		return true;
	} catch (...) {
		return false;
	}
}

/**
 * The QR code of a text saved as a PNG: black on white, a quiet zone of 4 modules, 8 pixels a module (the console's
 * 'houbacoin qr', to test the code with a reader).
 * @param text the text
 * @param file where
 */
bool SaveHoubaCoinQR(std::string_view text, const std::string &file)
{
	std::vector<bool> modules;
	int size = 0;
	if (!HoubaCoinQR(text, modules, size)) return false;
	const ScreenshotProvider *png = nullptr;
	for (const ScreenshotProvider *p : ProviderManager<ScreenshotProvider>::GetProviders()) {
		if (p->GetName() == "png") png = p;
	}
	if (png == nullptr) return false;
	static constexpr int QUIET = 4, PX = 8;
	const uint side = static_cast<uint>((size + 2 * QUIET) * PX);
	auto fill = [&](void *buf, uint y, uint pitch, uint n) {
		Colour *row = static_cast<Colour *>(buf);
		for (uint i = 0; i < n; i++, row += pitch) {
			const int my = static_cast<int>((y + i) / PX) - QUIET;
			for (uint x = 0; x < side; x++) {
				const int mx = static_cast<int>(x / PX) - QUIET;
				const bool black = mx >= 0 && my >= 0 && mx < size && my < size && modules[static_cast<size_t>(my) * size + mx];
				row[x] = black ? Colour(0, 0, 0) : Colour(255, 255, 255);
			}
		}
	};
	return png->MakeImage(file, fill, side, side, 32, nullptr);
}

/**
 * Begin a drawing of the company's Houba coin: what it has to be drawn goes into the drawing, at most
 * HOUBA_COIN_DRAW_MAX; the rest waits for the next one. A drawing begun stays till it is collected (CmdHoubaCoinDone()):
 * no second one meanwhile and nothing given back, or it could be drawn twice.
 * @param flags operation to perform
 * @param id the drawing's ID, drawn by the GUI (NewHoubaCoinId())
 */
CommandCost CmdHoubaCoinStartDrawing(DoCommandFlags flags, const std::string &id)
{
	if (!IsHoubaCoinId(id)) return CMD_ERROR;
	Company *c = Company::GetIfValid(_current_company);
	if (c == nullptr) return CMD_ERROR;
	if (!c->houba_coin_vyber_id.empty()) return CommandCost(STR_ERROR_HOUBA_COIN_PENDING);
	if (c->houba_coin_k_vyberu < HOUBA_COIN_DRAW_MIN) return CommandCost(STR_ERROR_HOUBA_COIN_TOO_FEW);
	if (flags.Test(DoCommandFlag::Execute)) {
		const uint32_t n = std::min(c->houba_coin_k_vyberu, HOUBA_COIN_DRAW_MAX);
		c->houba_coin_k_vyberu -= n;
		c->houba_coin_vyber_n = n;
		c->houba_coin_vyber_id = id;
		InvalidateWindowData(WindowClass::WalkerInventory, 0);
		InvalidateWindowClassesData(WindowClass::HoubaCoin);
	}
	return CommandCost();
}

/**
 * The drawing collected: it is let go, if it is the one named.
 * @param flags operation to perform
 * @param id the drawing's ID
 */
CommandCost CmdHoubaCoinDone(DoCommandFlags flags, const std::string &id)
{
	Company *c = Company::GetIfValid(_current_company);
	if (c == nullptr || !IsHoubaCoinId(id)) return CMD_ERROR;
	if (c->houba_coin_vyber_id != id) return CMD_ERROR;
	if (flags.Test(DoCommandFlag::Execute)) {
		c->houba_coin_vyber_id.clear();
		c->houba_coin_vyber_n = 0;
		InvalidateWindowData(WindowClass::WalkerInventory, 0);
		InvalidateWindowClassesData(WindowClass::HoubaCoin);
	}
	return CommandCost();
}

/**
 * A question to the server (step 4): one at a time of each kind. They live as long as the game, as the thread of
 * HTTP may answer after the window closed, and the answers come on the main thread (NetworkBackgroundLoop()).
 */
struct HoubaCoinQuestion : HTTPCallback {
	bool busy = false;     ///< asked, the answer not in yet
	std::string asked;     ///< what was asked: the address
	std::string reply;     ///< the answer as it comes
	std::string answered;  ///< the address of the last answer come whole ...
	std::string answer;    ///< ... and it; empty with an error

	/**
	 * Ask, unless a question of the kind is still out.
	 * @param uri the address
	 */
	void Ask(const std::string &uri)
	{
		if (this->busy) return;
		this->busy = true;
		this->asked = uri;
		this->reply.clear();
		NetworkHTTPSocketHandler::Connect(uri, this);
	}

	void OnFailure() override
	{
		this->busy = false;
		this->answered = this->asked;
		this->answer.clear();
		InvalidateWindowClassesData(WindowClass::HoubaCoin, 1);
		InvalidateWindowClassesData(WindowClass::WalkerMeet);
	}

	void OnReceiveData(std::unique_ptr<char[]> data, size_t length) override
	{
		if (data != nullptr) {
			if (this->reply.size() < 4096) this->reply.append(data.get(), length); // a short JSON; more is no answer of it
			return;
		}
		this->busy = false;
		this->answered = this->asked;
		this->answer = std::move(this->reply);
		this->reply.clear();
		InvalidateWindowClassesData(WindowClass::HoubaCoin, 1);
		InvalidateWindowClassesData(WindowClass::WalkerMeet);
	}

	bool IsCancelled() const override
	{
		return false;
	}
};

static HoubaCoinQuestion _houba_coin_version_question; ///< GET /verze
static HoubaCoinQuestion _houba_coin_status_question;  ///< GET /status?id=

/**
 * The server's answer of GET /verze: {"min_verze":1,"vyplaci":true}.
 * @param reply the answer, empty with an error
 */
HoubaCoinVersion ParseHoubaCoinVersion(std::string_view reply)
{
	const nlohmann::json j = nlohmann::json::parse(reply, nullptr, false);
	if (j.is_discarded() || !j.is_object()) return HoubaCoinVersion::Unknown;
	if (j.contains("vyplaci") && j["vyplaci"].is_boolean() && !j["vyplaci"].get<bool>()) return HoubaCoinVersion::Stopped;
	if (j.contains("min_verze") && j["min_verze"].is_number_integer() && j["min_verze"].get<int64_t>() > static_cast<int64_t>(HOUBA_COIN_VERZE)) return HoubaCoinVersion::TooOld;
	if (j.contains("min_verze") && j["min_verze"].is_number_integer()) return HoubaCoinVersion::Pays;
	return HoubaCoinVersion::Unknown;
}

/**
 * Whether the server's answer of GET /status says the drawing is paid out: {"stav":"vyplaceno","tx":"..."}.
 * {"stav":"ceka"}, {"stav":"neznamy"}, anything else and an error: not.
 * @param reply the answer
 */
bool ParseHoubaCoinPaid(std::string_view reply)
{
	const nlohmann::json j = nlohmann::json::parse(reply, nullptr, false);
	return !j.is_discarded() && j.is_object() && j.contains("stav") && j["stav"].is_string() && j["stav"].get<std::string>() == "vyplaceno";
}

/** The address of GET /verze of a server. */
static std::string HoubaCoinVersionUri(std::string_view server)
{
	return fmt::format("{}/verze", server);
}

/** The address of GET /status of a drawing. */
static std::string HoubaCoinStatusUri(std::string_view server, std::string_view id)
{
	return fmt::format("{}/status?id={}", server, id);
}

static std::string _houba_coin_version_server; ///< the server last asked of the version

/**
 * Ask the server of this version of the game, once when the window opens, before the QR code is shown.
 * @param server the server
 */
void AskHoubaCoinVersion(std::string_view server)
{
	if (server.empty()) return;
	_houba_coin_version_server = server;
	_houba_coin_version_question.answered.clear();
	_houba_coin_version_question.Ask(HoubaCoinVersionUri(server));
}

/** What the server said of this version of the game, the last time it was asked. */
/** The server's whole answer of GET /verze, empty none yet (the duels for the Houba coin read it, houba_duel.h). */
std::string HoubaCoinVersionReply()
{
	if (_houba_coin_version_question.answered != HoubaCoinVersionUri(_houba_coin_version_server)) return {};
	return _houba_coin_version_question.answer;
}

HoubaCoinVersion HoubaCoinVersionAnswer()
{
	if (_houba_coin_version_question.answered != HoubaCoinVersionUri(_houba_coin_version_server)) return HoubaCoinVersion::Asking;
	return ParseHoubaCoinVersion(_houba_coin_version_question.answer);
}

/**
 * Ask the server whether a drawing is paid out (the window, every 5 s).
 * @param server the server
 * @param id the drawing
 */
void AskHoubaCoinStatus(std::string_view server, std::string_view id)
{
	if (server.empty() || !IsHoubaCoinId(id)) return;
	_houba_coin_status_question.Ask(HoubaCoinStatusUri(server, id));
}

/**
 * What the server said of a drawing the last time: whether it is paid out.
 * @param id the drawing
 */
HoubaCoinStatus HoubaCoinStatusAnswer(std::string_view id)
{
	const HoubaCoinQuestion &q = _houba_coin_status_question;
	if (!IsHoubaCoinId(id) || q.answered.empty() || !q.answered.ends_with(fmt::format("/status?id={}", id))) return HoubaCoinStatus::None;
	if (q.answer.empty()) return HoubaCoinStatus::Error;
	return ParseHoubaCoinPaid(q.answer) ? HoubaCoinStatus::Paid : HoubaCoinStatus::Waiting;
}
