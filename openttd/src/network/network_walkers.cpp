/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file network_walkers.cpp The walkers of the other players in a network game (network_walkers.h). */

#include "../stdafx.h"
#include "network_walkers.h"
#include "core/packet.h"
#include "network.h"
#include "network_client.h"
#include "network_server.h"
#include "network_internal.h"
#include "network_base.h"
#include "../walker_inventory.h"
#include "../company_base.h"
#include "../strings_func.h"
#include "table/strings.h"

#include <chrono>
#include <cmath>

#include "../safeguards.h"

static std::vector<NetworkRemoteWalker> _remote_walkers; ///< the other players' walkers heard of

static uint64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/*
 * On the wire: the place in sixteenths of a world unit and of a unit of height (a world unit is 1/16 of a tile), the
 * look in 65536ths of a turn and ten-thousandths of a radian, the swing in tenths of a degree.
 */
void NetworkWalkerState::Send(Packet &p) const
{
	p.Send_uint32(static_cast<uint32_t>(std::clamp(this->x * 16.0, 0.0, 4294967295.0)));
	p.Send_uint32(static_cast<uint32_t>(std::clamp(this->y * 16.0, 0.0, 4294967295.0)));
	p.Send_uint32(static_cast<uint32_t>(std::clamp(this->z * 16.0, 0.0, 4294967295.0)));
	double turn = std::remainder(this->heading, 2 * M_PI); if (turn < 0) turn += 2 * M_PI;
	p.Send_uint16(static_cast<uint16_t>(std::lround(turn / (2 * M_PI) * 65536.0) & 0xFFFF));
	p.Send_uint16(static_cast<uint16_t>(static_cast<int16_t>(std::clamp(this->pitch * 10000.0, -32000.0, 32000.0))));
	p.Send_uint8(to_underlying(this->action));
	p.Send_string(this->held.substr(0, NETWORK_WALKER_HELD_LENGTH));
	p.Send_uint16(static_cast<uint16_t>(static_cast<int16_t>(std::clamp(this->swing * 10.0f, -32000.0f, 32000.0f))));
	p.Send_uint8(this->shot_seq);
	p.Send_string(this->shot_thing.substr(0, NETWORK_WALKER_HELD_LENGTH));
	p.Send_uint32(static_cast<uint32_t>(std::clamp(this->shot_x * 16.0, 0.0, 4294967295.0)));
	p.Send_uint32(static_cast<uint32_t>(std::clamp(this->shot_y * 16.0, 0.0, 4294967295.0)));
	p.Send_uint32(static_cast<uint32_t>(std::clamp(this->shot_z * 16.0, 0.0, 4294967295.0)));
	for (double v : {this->shot_vx, this->shot_vy, this->shot_vz}) p.Send_uint16(static_cast<uint16_t>(static_cast<int16_t>(std::clamp(v * 50.0, -32000.0, 32000.0))));
	p.Send_bool(this->shot_rocket);
	p.Send_uint32(this->riding);
	p.Send_uint32(this->cell);
	const size_t n = std::min(this->companions.size(), NETWORK_WALKER_COMPANIONS);
	p.Send_uint8(static_cast<uint8_t>(n));
	for (size_t i = 0; i < n; i++) {
		const NetworkWalkerCompanion &c = this->companions[i];
		p.Send_string(c.figure.substr(0, NETWORK_WALKER_HELD_LENGTH));
		p.Send_uint16(static_cast<uint16_t>(std::clamp(c.scale * 1000.0f, 0.0f, 65535.0f)));
		p.Send_uint32(static_cast<uint32_t>(std::clamp(c.x * 16.0, 0.0, 4294967295.0)));
		p.Send_uint32(static_cast<uint32_t>(std::clamp(c.y * 16.0, 0.0, 4294967295.0)));
		p.Send_uint32(static_cast<uint32_t>(std::clamp(c.z * 16.0, 0.0, 4294967295.0)));
		float turn = std::remainder(c.facing, 360.0f); if (turn < 0) turn += 360.0f;
		p.Send_uint16(static_cast<uint16_t>(std::lround(turn * 100.0f) % 36000));
		p.Send_uint16(c.frame);
	}
	p.Send_bool(this->robot);
	if (this->robot) {
		p.Send_uint32(static_cast<uint32_t>(std::clamp(this->robot_x * 16.0, 0.0, 4294967295.0)));
		p.Send_uint32(static_cast<uint32_t>(std::clamp(this->robot_y * 16.0, 0.0, 4294967295.0)));
		p.Send_uint32(static_cast<uint32_t>(std::clamp(this->robot_z * 16.0, 0.0, 4294967295.0)));
		for (float deg : {this->robot_body, this->robot_head}) {
			float turn = std::remainder(deg, 360.0f); if (turn < 0) turn += 360.0f;
			p.Send_uint16(static_cast<uint16_t>(std::lround(turn * 100.0f) % 36000));
		}
		p.Send_uint16(static_cast<uint16_t>(static_cast<int16_t>(std::clamp(this->robot_tip * 10000.0f, -32000.0f, 32000.0f))));
	}
	p.Send_uint32(static_cast<uint32_t>(this->robot_login));
	p.Send_uint8(this->photo_seq);
	p.Send_uint32(static_cast<uint32_t>(this->photo_robot));
}

void NetworkWalkerState::Recv(Packet &p)
{
	this->x = p.Recv_uint32() / 16.0;
	this->y = p.Recv_uint32() / 16.0;
	this->z = p.Recv_uint32() / 16.0;
	this->heading = p.Recv_uint16() / 65536.0 * 2 * M_PI;
	this->pitch = static_cast<int16_t>(p.Recv_uint16()) / 10000.0;
	uint8_t a = p.Recv_uint8();
	this->action = a < to_underlying(NetworkWalkerAction::End) ? static_cast<NetworkWalkerAction>(a) : NetworkWalkerAction::Stands;
	this->held = p.Recv_string(NETWORK_WALKER_HELD_LENGTH);
	this->swing = static_cast<int16_t>(p.Recv_uint16()) / 10.0f;
	this->shot_seq = p.Recv_uint8();
	this->shot_thing = p.Recv_string(NETWORK_WALKER_HELD_LENGTH);
	this->shot_x = p.Recv_uint32() / 16.0;
	this->shot_y = p.Recv_uint32() / 16.0;
	this->shot_z = p.Recv_uint32() / 16.0;
	this->shot_vx = static_cast<int16_t>(p.Recv_uint16()) / 50.0;
	this->shot_vy = static_cast<int16_t>(p.Recv_uint16()) / 50.0;
	this->shot_vz = static_cast<int16_t>(p.Recv_uint16()) / 50.0;
	this->shot_rocket = p.Recv_bool();
	this->riding = p.Recv_uint32();
	this->cell = p.Recv_uint32();
	this->companions.clear();
	const size_t n = std::min<size_t>(p.Recv_uint8(), NETWORK_WALKER_COMPANIONS);
	for (size_t i = 0; i < n; i++) {
		NetworkWalkerCompanion &c = this->companions.emplace_back();
		c.figure = p.Recv_string(NETWORK_WALKER_HELD_LENGTH);
		c.scale = std::max(0.01f, p.Recv_uint16() / 1000.0f);
		c.x = p.Recv_uint32() / 16.0;
		c.y = p.Recv_uint32() / 16.0;
		c.z = p.Recv_uint32() / 16.0;
		c.facing = p.Recv_uint16() / 100.0f;
		c.frame = p.Recv_uint16();
	}
	this->robot = p.Recv_bool();
	if (this->robot) {
		this->robot_x = p.Recv_uint32() / 16.0;
		this->robot_y = p.Recv_uint32() / 16.0;
		this->robot_z = p.Recv_uint32() / 16.0;
		this->robot_body = p.Recv_uint16() / 100.0f;
		this->robot_head = p.Recv_uint16() / 100.0f;
		this->robot_tip = static_cast<int16_t>(p.Recv_uint16()) / 10000.0f;
	}
	this->robot_login = static_cast<ClientID>(p.Recv_uint32());
	this->photo_seq = p.Recv_uint8();
	this->photo_robot = static_cast<ClientID>(p.Recv_uint32());
}

/**
 * This player's walker as it is now (the view from the first person, every step): out to the others at most every
 * NETWORK_WALKER_SEND_MS, sooner when what it does changes (a swing begun is seen at once).
 */
void NetworkSendOwnWalker(const NetworkWalkerState &state)
{
	if (!_networking) return;
	static uint64_t last_ms = 0;
	static NetworkWalkerAction last_action = NetworkWalkerAction::End;
	static std::string last_held;
	static uint8_t last_shot = 0;
	uint64_t now = NowMs();
	bool changed = state.action != last_action || state.held != last_held || state.shot_seq != last_shot;
	if (!changed && now - last_ms < NETWORK_WALKER_SEND_MS) return;
	last_ms = now; last_action = state.action; last_held = state.held; last_shot = state.shot_seq;
	if (_network_server) {
		NetworkServerSendWalker(ClientID::Server, &state);
	} else {
		MyClient::SendWalker(&state);
	}
}

/** This player's walker gone (the view from the first person closed): the others take it out of their pictures. */
void NetworkSendOwnWalkerGone()
{
	if (!_networking) return;
	if (_network_server) {
		NetworkServerSendWalker(ClientID::Server, nullptr);
	} else {
		MyClient::SendWalker(nullptr);
	}
}

void UpdatePlayerSign(ClientID client, double x, double y, double z, CompanyID company, std::string_view name);
void ClearPlayerSigns();


static uint64_t _cell_heard = 0;       ///< states heard of others in this player's cell since the diary's last line
static uint64_t _cell_gap_longest = 0; ///< the longest time between two of them, ms

/**
 * For the diary of the frames (snimky.log; the player, 31. 12., of the pub: "až budeš koukat na logy z hospody tak
 * uvidime"): in a cell, how many others are in it, how often they were heard and the longest gap, whether this
 * player fights; empty in the world.
 */
std::string TakeCellWalkersForDiary(uint32_t cell, int seconds)
{
	std::string out;
	if (cell != UINT32_MAX) {
		int others = 0;
		for (const NetworkRemoteWalker &w : _remote_walkers) if (w.cur.cell == cell && NowMs() - w.cur_ms < NETWORK_WALKER_GONE_MS) others++;
		bool fights = false;
		for (const WalkerMeeting &m : _walker_meetings) if (m.duel && (m.a == _network_own_client_id || m.b == _network_own_client_id)) fights = true;
		out = fmt::format(" hracu {} zprav {:.1f}/s mezera nejvic {} ms{}", others, seconds > 0 ? static_cast<double>(_cell_heard) / seconds : 0.0, _cell_gap_longest, fights ? " souboj" : "");
	}
	_cell_heard = 0;
	_cell_gap_longest = 0;
	return out;
}
void NetworkRemoteWalkerHeard(ClientID client_id, const NetworkWalkerState &state)
{
	if (client_id == _network_own_client_id) return;
	/* Its name over it in the view from above (viewport.cpp), its walker's company's colour. */
	if (const PlayerWalker *pw = WalkerOfClient(client_id); pw != nullptr) {
		/* In a cell (the pub's club): none, its place is the cell's own. */
		UpdatePlayerSign(client_id, state.x, state.y, state.z, pw->company, state.cell == UINT32_MAX ? NetworkWalkerName(client_id) : std::string{});
	}
	uint64_t now = NowMs();
	for (NetworkRemoteWalker &w : _remote_walkers) {
		if (w.client_id != client_id) continue;
		/* For the diary of the frames: how the others in this player's cell (the pub, the ring) are heard. */
		extern uint32_t FirstPersonCell();
		if (state.cell != UINT32_MAX && state.cell == w.cur.cell && state.cell == FirstPersonCell()) {
			_cell_heard++;
			_cell_gap_longest = std::max(_cell_gap_longest, now - w.cur_ms);
		}
		if (w.cur.swing == 0 && state.swing != 0) w.swing_seen_ms = now;
		if (w.cur.shot_seq != state.shot_seq) w.shot_seen_ms = now;
		w.prev = w.cur; w.prev_ms = w.cur_ms;
		w.cur = state; w.cur_ms = now;
		return;
	}
	NetworkRemoteWalker &w = _remote_walkers.emplace_back();
	w.client_id = client_id;
	w.prev = w.cur = state;
	w.prev_ms = w.cur_ms = now;
}

void NetworkRemoteWalkerGone(ClientID client_id)
{
	UpdatePlayerSign(client_id, 0, 0, 0, CompanyID::Invalid(), {});
	std::erase_if(_remote_walkers, [client_id](const NetworkRemoteWalker &w) { return w.client_id == client_id; });
}

void NetworkClearRemoteWalkers()
{
	ClearPlayerSigns();
	_remote_walkers.clear();
}

/**
 * Where a walker of another player is to be drawn now: a step behind what was last heard, going from the state
 * before it to it in the time they came apart (so a figure walks on smoothly between the messages instead of jumping
 * 8 times a second). False when it has not been heard of for NETWORK_WALKER_GONE_MS.
 */
bool NetworkRemoteWalkerNow(const NetworkRemoteWalker &w, NetworkWalkerState &out, bool any_cell)
{
	uint64_t now = NowMs();
	if (now - w.cur_ms > NETWORK_WALKER_GONE_MS) return false;
	if (w.cur.riding != UINT32_MAX) return false; // in a vehicle: no walker to see (NetworkRemoteWalkerRiding())
	/* In another cell than this player's walker, or in one while it is in the world, or the other way: not there for it. */
	extern uint32_t FirstPersonCell();
	if (!any_cell && w.cur.cell != FirstPersonCell()) return false;
	out = w.cur;
	uint64_t span = w.cur_ms - w.prev_ms;
	if (span == 0 || span > 1000) return true;
	double t = std::clamp(static_cast<double>(now - w.cur_ms) / span, 0.0, 1.0);
	out.x = w.prev.x + (w.cur.x - w.prev.x) * t;
	out.y = w.prev.y + (w.cur.y - w.prev.y) * t;
	out.z = w.prev.z + (w.cur.z - w.prev.z) * t;
	out.heading = w.prev.heading + std::remainder(w.cur.heading - w.prev.heading, 2 * M_PI) * t;
	out.pitch = w.prev.pitch + (w.cur.pitch - w.prev.pitch) * t;
	/* Its dog and nurse too, each that was there the time before (in the same place of the list). */
	for (size_t i = 0; i < out.companions.size() && i < w.prev.companions.size(); i++) {
		NetworkWalkerCompanion &c = out.companions[i];
		const NetworkWalkerCompanion &p = w.prev.companions[i];
		if (std::hypot(c.x - p.x, c.y - p.y) > 16 * 8) continue; // jumped (put by the walker anew)
		c.x = p.x + (c.x - p.x) * t;
		c.y = p.y + (c.y - p.y) * t;
		c.z = p.z + (c.z - p.z) * t;
	}
	/* Its robot too, where it was there the time before and did not jump (put beside the walker anew). */
	if (out.robot && w.prev.robot && std::hypot(w.cur.robot_x - w.prev.robot_x, w.cur.robot_y - w.prev.robot_y) < 16 * 8) {
		out.robot_x = w.prev.robot_x + (w.cur.robot_x - w.prev.robot_x) * t;
		out.robot_y = w.prev.robot_y + (w.cur.robot_y - w.prev.robot_y) * t;
		out.robot_z = w.prev.robot_z + (w.cur.robot_z - w.prev.robot_z) * t;
		out.robot_body = w.prev.robot_body + std::remainder(w.cur.robot_body - w.prev.robot_body, 360.0f) * static_cast<float>(t);
		out.robot_head = w.prev.robot_head + std::remainder(w.cur.robot_head - w.prev.robot_head, 360.0f) * static_cast<float>(t);
		out.robot_tip = w.prev.robot_tip + (w.cur.robot_tip - w.prev.robot_tip) * static_cast<float>(t);
	}
	return true;
}

/** Whether another player is in a vehicle now, and which (its front). */
bool NetworkRemoteWalkerRiding(const NetworkRemoteWalker &w, uint32_t &vehicle)
{
	if (NowMs() - w.cur_ms > NETWORK_WALKER_GONE_MS || w.cur.riding == UINT32_MAX) return false;
	vehicle = w.cur.riding;
	return true;
}

/** Whether another player of a company is in this vehicle now (its front): getting out, this one leaves its steering to them. */
bool NetworkVehicleRiddenByOthers(uint32_t vehicle, CompanyID company)
{
	for (const NetworkRemoteWalker &w : _remote_walkers) {
		uint32_t v;
		const PlayerWalker *pw = WalkerOfClient(w.client_id);
		if (NetworkRemoteWalkerRiding(w, v) && v == vehicle && pw != nullptr && pw->company == company) return true;
	}
	return false;
}

/** The name of a player whose walker it is (over its head), empty when the client is not known. */
std::string NetworkWalkerName(ClientID client_id)
{
	const NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(client_id);
	/* The dedicated server's walker is Claude's guide (NetworkServerGuide()), its client info not sent to the clients; a server playing is in a company. */
	if (client_id == ClientID::Server && (ci == nullptr || !Company::IsValidID(ci->client_playas))) return GetString(STR_WALKER_GUIDE_NAME);
	return ci == nullptr ? std::string{} : ci->client_name;
}

const std::vector<NetworkRemoteWalker> &NetworkRemoteWalkers()
{
	return _remote_walkers;
}
