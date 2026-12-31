/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file network_server.cpp Server part of the network protocol. */

#include "../stdafx.h"
#include "../strings_func.h"
#include "core/network_game_info.h"
#include "network_walkers.h"
#include "network_creatures.h"
#include <chrono>
#include "network_admin.h"
#include "network_server.h"
#include "../walker_cmd.h"
#include "../walker_inventory.h"
#include "../houba_duel.h"
#include "network_udp.h"
#include "network_base.h"
#include "../console_func.h"
#include "../company_base.h"
#include "../command_func.h"
#include "../saveload/saveload.h"
#include "../saveload/saveload_filter.h"
#include "../station_base.h"
#include "../genworld.h"
#include "../company_func.h"
#include "../company_gui.h"
#include "../company_cmd.h"
#include "../roadveh.h"
#include "../order_backup.h"
#include "../core/pool_func.hpp"
#include "../core/random_func.hpp"
#include "../core/string_consumer.hpp"
#include "../company_cmd.h"
#include "../rev.h"
#include "../timer/timer.h"
#include "../timer/timer_game_calendar.h"
#include "../timer/timer_game_economy.h"
#include "../timer/timer_game_realtime.h"
#include <mutex>
#include <condition_variable>

#include "table/strings.h"

#include "../three_d_objects.h"
#include "../landscape.h"
#include "../town.h"
#include "../industry.h"

#include "../safeguards.h"

/** The walkers as the server last heard of them (network_walkers.h), to check a hit between players by (CmdHitPlayer()). */
static std::map<ClientID, NetworkWalkerState> _server_seen_walkers;

/*
 * The ring (the player, 29. 12.: "uděláme ring na souboje který bude synchronizovaný extra. bude to interier hospody"):
 * in a pub's cell (NetworkWalkerState::cell) the server keeps the walkers more strictly than outside, where they only
 * tell it: a walker moves no faster than it runs (a changed client jumping to the other, hitting and jumping back is
 * held back), a weapon hits no oftener than it can be swung or shot, and only as near as it reaches there.
 */
static constexpr double RING_FASTEST_MS = 8.5 * 1.3;  ///< the fastest a walker goes in a pub, metres a second (FIRST_PERSON_RUN_MS and some)
static constexpr double RING_SLACK_M = 0.5;           ///< and so much more each time it is heard
static constexpr double RING_SWING_REACH_M = 4.0;     ///< the farthest a swung weapon (the fists, the hammer, the swords) hits in a pub

/** How seldom a weapon may hit another player in a pub at most, milliseconds (some less than first_person_gui.cpp lets it). */
static uint64_t RingHitMs(WalkerItem weapon)
{
	switch (weapon) {
		case WalkerItem::Fists: case WalkerItem::Hammer: case WalkerItem::Sword: case WalkerItem::TwoHandedSword:
		case WalkerItem::WarHammer: case WalkerItem::Pitchfork: case WalkerItem::MineHammer: return 480; // FIRST_PERSON_SWING_S 0.6
		case WalkerItem::Bow: return 400;            // FIRST_PERSON_NOCK_S 0.5
		case WalkerItem::Crossbow: return 1200;      // FIRST_PERSON_RELOAD_S 1.5
		case WalkerItem::MachineGun: return NETWORK_HIT_MS;
		case WalkerItem::RocketLauncher: return 1600; // FIRST_PERSON_ROCKET_RELOAD_S 2.0
		default: return NETWORK_HIT_MS;
	}
}

/** Whether a weapon is swung (reaches only a few metres), not shot. */
static bool RingSwung(WalkerItem weapon)
{
	switch (weapon) {
		case WalkerItem::Fists: case WalkerItem::Hammer: case WalkerItem::Sword: case WalkerItem::TwoHandedSword:
		case WalkerItem::WarHammer: case WalkerItem::Pitchfork: case WalkerItem::MineHammer: return true;
		default: return false;
	}
}

static uint64_t ServerNowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}


/* This file handles all the server-commands */

DECLARE_INCREMENT_DECREMENT_OPERATORS(ClientID)
/** The identifier counter for new clients (is never decreased) */
static ClientID _network_client_id = ClientID::First;

/** Make very sure the preconditions given in network_type.h are actually followed */
static_assert(NetworkClientSocketPool::MAX_SIZE > MAX_CLIENTS);

/** The pool with clients. */
NetworkClientSocketPool _networkclientsocket_pool{"NetworkClientSocket"};
INSTANTIATE_POOL_METHODS(NetworkClientSocket)

/** Instantiate the listen sockets. */
template SocketList TCPListenHandler<ServerNetworkGameSocketHandler, PacketGameType, PacketGameType::ServerFull, PacketGameType::ServerBanned>::sockets;

static NetworkAuthenticationDefaultPasswordProvider _password_provider{_settings_client.network.server_password}; ///< Provides the password validation for the game's password.
static NetworkAuthenticationDefaultAuthorizedKeyHandler _authorized_key_handler{_settings_client.network.server_authorized_keys}; ///< Provides the authorized key handling for the game authentication.
static NetworkAuthenticationDefaultAuthorizedKeyHandler _rcon_authorized_key_handler{_settings_client.network.rcon_authorized_keys}; ///< Provides the authorized key validation for rcon.


/** Writing a savegame directly to a number of packets. */
struct PacketWriter : SaveFilter {
	ServerNetworkGameSocketHandler *cs; ///< Socket we are associated with.
	std::unique_ptr<Packet> current; ///< The packet we're currently writing to.
	size_t total_size;                  ///< Total size of the compressed savegame.
	std::deque<std::unique_ptr<Packet>> packets; ///< Packet queue of the savegame; send these "slowly" to the client. Cannot be a std::queue as we want to push the map size packet in front of the data packets.
	std::mutex mutex;                   ///< Mutex for making threaded saving safe.
	std::condition_variable exit_sig;   ///< Signal for threaded destruction of this packet writer.

	/**
	 * Create the packet writer.
	 * @param cs The socket handler we're making the packets for.
	 */
	PacketWriter(ServerNetworkGameSocketHandler *cs) : SaveFilter(nullptr), cs(cs), total_size(0)
	{
	}

	/** Make sure everything is cleaned up under lock. */
	~PacketWriter() override
	{
		std::unique_lock<std::mutex> lock(this->mutex);

		while (this->cs != nullptr) this->exit_sig.wait(lock);

		/* This must all wait until the Destroy function is called. */

		this->packets.clear();
		this->current = nullptr;
	}

	/**
	 * Begin the destruction of this packet writer. It can happen in two ways:
	 * in the first case the client disconnected while saving the map. In this
	 * case the saving has not finished and killed this PacketWriter. In that
	 * case we simply set cs to nullptr, triggering the appending to fail due to
	 * the connection problem and eventually triggering the destructor. In the
	 * second case the destructor is already called, and it is waiting for our
	 * signal which we will send. Only then the packets will be removed by the
	 * destructor.
	 */
	void Destroy()
	{
		std::unique_lock<std::mutex> lock(this->mutex);

		this->cs = nullptr;

		this->exit_sig.notify_all();
		lock.unlock();

		/* Make sure the saving is completely cancelled. Yes,
		 * we need to handle the save finish as well as the
		 * next connection might just be requesting a map. */
		WaitTillSaved();
	}

	/**
	 * Transfer all packets from here to the network's queue while holding
	 * the lock on our mutex.
	 * @return True iff the last packet of the map has been sent.
	 */
	bool TransferToNetworkQueue()
	{
		/* Unsafe check for the queue being empty or not. */
		if (this->packets.empty()) return false;

		std::lock_guard<std::mutex> lock(this->mutex);

		while (!this->packets.empty()) {
			bool last_packet = this->packets.front()->GetPacketType() == to_underlying(PacketGameType::ServerMapDone);
			this->cs->SendPacket(std::move(this->packets.front()));
			this->packets.pop_front();

			if (last_packet) return true;
		}

		return false;
	}

	void Write(const uint8_t *buf, size_t size) override
	{
		std::lock_guard<std::mutex> lock(this->mutex);

		/* We want to abort the saving when the socket is closed. */
		if (this->cs == nullptr) SlError(STR_NETWORK_ERROR_LOSTCONNECTION);

		if (this->current == nullptr) this->current = std::make_unique<Packet>(this->cs, PacketGameType::ServerMapData, TCP_MTU);

		std::span<const uint8_t> to_write(buf, size);
		while (!to_write.empty()) {
			to_write = this->current->Send_bytes(to_write);

			if (!this->current->CanWriteToPacket(1)) {
				this->packets.push_back(std::move(this->current));
				if (!to_write.empty()) this->current = std::make_unique<Packet>(this->cs, PacketGameType::ServerMapData, TCP_MTU);
			}
		}

		this->total_size += size;
	}

	void Finish() override
	{
		std::lock_guard<std::mutex> lock(this->mutex);

		/* We want to abort the saving when the socket is closed. */
		if (this->cs == nullptr) SlError(STR_NETWORK_ERROR_LOSTCONNECTION);

		/* Make sure the last packet is flushed. */
		if (this->current != nullptr) this->packets.push_back(std::move(this->current));

		/* Add a packet stating that this is the end to the queue. */
		this->packets.push_back(std::make_unique<Packet>(this->cs, PacketGameType::ServerMapDone));

		/* Fast-track the size to the client. */
		auto p = std::make_unique<Packet>(this->cs, PacketGameType::ServerMapSize);
		p->Send_uint32((uint32_t)this->total_size);
		this->packets.push_front(std::move(p));
	}
};


/**
 * Create a new socket for the server side of the game connection.
 * @param index The index into the client pool.
 * @param s The socket to connect with.
 */
ServerNetworkGameSocketHandler::ServerNetworkGameSocketHandler(ClientPoolID index, SOCKET s) :
	NetworkClientSocketPool::PoolItem<&_networkclientsocket_pool>(index), NetworkGameSocketHandler(s)
{
	this->client_id = _network_client_id++;
	this->receive_limit = _settings_client.network.bytes_per_frame_burst;

	Debug(net, 9, "client[{}] status = INACTIVE", this->client_id);

	/* The Socket and Info pools need to be the same in size. After all,
	 * each Socket will be associated with at most one Info object. As
	 * such if the Socket was allocated the Info object can as well. */
	static_assert(NetworkClientSocketPool::MAX_SIZE == NetworkClientInfoPool::MAX_SIZE);
}

/**
 * Clear everything related to this client.
 */
ServerNetworkGameSocketHandler::~ServerNetworkGameSocketHandler()
{
	delete this->GetInfo();

	if (_redirect_console_to_client == this->client_id) _redirect_console_to_client = ClientID::Invalid;
	OrderBackup::ResetUser(this->client_id);
	/* Its walker gone with it: not still where it last was for the hits, the duels and the guide. */
	_server_seen_walkers.erase(this->client_id);

	if (this->savegame != nullptr) {
		this->savegame->Destroy();
		this->savegame = nullptr;
	}

	InvalidateWindowData(WindowClass::NetworkClientList, 0);
}

std::unique_ptr<Packet> ServerNetworkGameSocketHandler::ReceivePacket()
{
	/* Only allow receiving when we have some buffer free; this value
	 * can go negative, but eventually it will become positive again. */
	if (this->receive_limit <= 0) return nullptr;

	/* We can receive a packet, so try that and if needed account for
	 * the amount of received data. */
	std::unique_ptr<Packet> p = this->NetworkTCPSocketHandler::ReceivePacket();
	if (p != nullptr) this->receive_limit -= p->Size();
	return p;
}

NetworkRecvStatus ServerNetworkGameSocketHandler::CloseConnection(NetworkRecvStatus status)
{
	assert(status != NetworkRecvStatus::Okay);
	/*
	 * Sending a message just before leaving the game calls cs->SendPackets.
	 * This might invoke this function, which means that when we close the
	 * connection after cs->SendPackets we will close an already closed
	 * connection. This handles that case gracefully without having to make
	 * that code any more complex or more aware of the validity of the socket.
	 */
	if (this->IsPendingDeletion() || this->sock == INVALID_SOCKET) return status;

	if (status != NetworkRecvStatus::ClientQuit && status != NetworkRecvStatus::ServerError && !this->HasClientQuit() && this->status >= ClientStatus::Authorized) {
		/* We did not receive a leave message from this client... */
		std::string client_name = this->GetClientName();

		NetworkTextMessage(NetworkAction::ClientLeave, CC_DEFAULT, false, client_name, "", STR_NETWORK_ERROR_CLIENT_CONNECTION_LOST);

		/* Inform other clients of this... strange leaving ;) */
		for (NetworkClientSocket *new_cs : NetworkClientSocket::Iterate()) {
			if (new_cs->status >= ClientStatus::Authorized && this != new_cs) {
				new_cs->SendErrorQuit(this->client_id, NetworkErrorCode::ConnectionLost);
			}
		}
	}

	/* If we were transferring a map to this client, stop the savegame creation
	 * process and queue the next client to receive the map. */
	if (this->status == ClientStatus::Map) {
		/* Ensure the saving of the game is stopped too. */
		this->savegame->Destroy();
		this->savegame = nullptr;

		this->CheckNextClientToSendMap(this);
	}

	NetworkAdminClientError(this->client_id, NetworkErrorCode::ConnectionLost);
	Debug(net, 3, "[{}] Client #{} closed connection", ServerNetworkGameSocketHandler::GetName(), this->client_id);

	/* We just lost one client :( */
	if (this->status >= ClientStatus::Authorized) _network_game_info.clients_on--;
	extern uint8_t _network_clients_connected;
	_network_clients_connected--;

	this->SendPackets(true);

	this->DeferDeletion();

	return status;
}

/**
 * Whether an connection is allowed or not at this moment.
 * @return true if the connection is allowed.
 */
/* static */ bool ServerNetworkGameSocketHandler::AllowConnection()
{
	extern uint8_t _network_clients_connected;
	bool accept = _network_clients_connected < MAX_CLIENTS;

	/* We can't go over the MAX_CLIENTS limit here. However, the
	 * pool must have place for all clients and ourself. */
	static_assert(NetworkClientSocketPool::MAX_SIZE == MAX_CLIENTS + 1);
	assert(!accept || ServerNetworkGameSocketHandler::CanAllocateItem());
	return accept;
}

/** Send the packets for the server sockets. */
/* static */ void ServerNetworkGameSocketHandler::Send()
{
	for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
		if (cs->writable) {
			if (cs->SendPackets() != SendPacketsState::Closed && cs->status == ClientStatus::Map) {
				/* This client is in the middle of a map-send, call the function for that */
				cs->SendMap();
			}
		}
	}
}

static void NetworkHandleCommandQueue(NetworkClientSocket *cs);

/***********
 * Sending functions
 ************/

/**
 * Send the client information about a client.
 * @param ci The client to send information about.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendClientInfo(NetworkClientInfo *ci)
{
	Debug(net, 9, "client[{}] SendClientInfo(): client_id={}", this->client_id, ci->client_id);

	if (ci->client_id != ClientID::Invalid) {
		auto p = std::make_unique<Packet>(this, PacketGameType::ServerClientInfo);
		p->Send_uint32(to_underlying(ci->client_id));
		p->Send_uint8 (ci->client_playas);
		p->Send_string(ci->client_name);
		p->Send_string(ci->public_key);

		this->SendPacket(std::move(p));
	}
	return NetworkRecvStatus::Okay;
}

/**
 * Send the client information about the server.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendGameInfo()
{
	Debug(net, 9, "client[{}] SendGameInfo()", this->client_id);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerGameInfo, TCP_MTU);
	SerializeNetworkGameInfo(*p, GetCurrentNetworkServerGameInfo());

	this->SendPacket(std::move(p));

	return NetworkRecvStatus::Okay;
}

/**
 * Send an error to the client, and close its connection.
 * @param error The error to disconnect for.
 * @param reason In case of kicking a client, specifies the reason for kicking the client.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendError(NetworkErrorCode error, std::string_view reason)
{
	Debug(net, 9, "client[{}] SendError(): error={}", this->client_id, error);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerError);

	p->Send_uint8(to_underlying(error));
	if (!reason.empty()) p->Send_string(reason);
	this->SendPacket(std::move(p));

	StringID strid = GetNetworkErrorMsg(error);

	/* Only send when the current client was in game */
	if (this->status >= ClientStatus::Authorized) {
		std::string client_name = this->GetClientName();

		Debug(net, 1, "'{}' made an error and has been disconnected: {}", client_name, GetString(strid));

		if (error == NetworkErrorCode::Kicked && !reason.empty()) {
			NetworkTextMessage(NetworkAction::ClientKicked, CC_DEFAULT, false, client_name, reason, strid);
		} else {
			NetworkTextMessage(NetworkAction::ClientLeave, CC_DEFAULT, false, client_name, "", strid);
		}

		for (NetworkClientSocket *new_cs : NetworkClientSocket::Iterate()) {
			if (new_cs->status >= ClientStatus::Authorized && new_cs != this) {
				/* Some errors we filter to a more general error. Clients don't have to know the real
				 *  reason a joining failed. */
				if (error == NetworkErrorCode::NotAuthorized || error == NetworkErrorCode::NotExpected || error == NetworkErrorCode::WrongRevision) {
					error = NetworkErrorCode::IllegalPacket;
				}
				new_cs->SendErrorQuit(this->client_id, error);
			}
		}

		NetworkAdminClientError(this->client_id, error);
	} else {
		Debug(net, 1, "Client {} made an error and has been disconnected: {}", this->client_id, GetString(strid));
	}

	/* The client made a mistake, so drop the connection now! */
	return this->CloseConnection(NetworkRecvStatus::ServerError);
}

/**
 * Send the check for the NewGRFs.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendNewGRFCheck()
{
	Debug(net, 9, "client[{}] SendNewGRFCheck()", this->client_id);

	/* Invalid packet when status is anything but ClientStatus::Identify. */
	if (this->status != ClientStatus::Identify) return this->CloseConnection(NetworkRecvStatus::MalformedPacket);

	Debug(net, 9, "client[{}] status = NEWGRFS_CHECK", this->client_id);
	this->status = ClientStatus::NewGRFsCheck;

	if (_grfconfig.empty()) {
		/* There are no NewGRFs, so they're welcome. */
		return this->SendWelcome();
	}

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerCheckNewGRFs, TCP_MTU);

	uint grf_count = std::ranges::count_if(_grfconfig, [](const auto &c){ return !c->flags.Test(GRFConfigFlag::Static); });
	p->Send_uint8 (grf_count);

	for (const auto &c : _grfconfig) {
		if (!c->flags.Test(GRFConfigFlag::Static)) SerializeGRFIdentifier(*p, c->ident);
	}

	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Request the game password.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendAuthRequest()
{
	Debug(net, 9, "client[{}] SendAuthRequest()", this->client_id);

	/* Invalid packet when status is anything but ClientStatus::Inactive or ClientStatus::AuthGame. */
	if (this->status != ClientStatus::Inactive && status != ClientStatus::AuthGame) return this->CloseConnection(NetworkRecvStatus::MalformedPacket);

	Debug(net, 9, "client[{}] status = AUTH_GAME", this->client_id);
	this->status = ClientStatus::AuthGame;

	/* Reset 'lag' counters */
	this->last_frame = this->last_frame_server = _frame_counter;

	if (this->authentication_handler == nullptr) {
		this->authentication_handler = NetworkAuthenticationServerHandler::Create(&_password_provider, &_authorized_key_handler);
	}

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerAuthenticationRequest);
	this->authentication_handler->SendRequest(*p);

	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Notify the client that the authentication has completed and tell that for the remainder of this socket encryption is enabled.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendEnableEncryption()
{
	Debug(net, 9, "client[{}] SendEnableEncryption()", this->client_id);

	/* Invalid packet when status is anything but ClientStatus::AuthGame. */
	if (this->status != ClientStatus::AuthGame) return this->CloseConnection(NetworkRecvStatus::MalformedPacket);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerEnableEncryption);
	this->authentication_handler->SendEnableEncryption(*p);
	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Send the client a welcome message with some basic information.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendWelcome()
{
	Debug(net, 9, "client[{}] SendWelcome()", this->client_id);

	/* Invalid packet when status is anything but ClientStatus::NewGRFsCheck. */
	if (this->status != ClientStatus::NewGRFsCheck) return this->CloseConnection(NetworkRecvStatus::MalformedPacket);

	Debug(net, 9, "client[{}] status = AUTHORIZED", this->client_id);
	this->status = ClientStatus::Authorized;

	/* Reset 'lag' counters */
	this->last_frame = this->last_frame_server = _frame_counter;

	_network_game_info.clients_on++;

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerWelcome);
	p->Send_uint32(to_underlying(this->client_id));
	this->SendPacket(std::move(p));

	/* Transmit info about all the active clients */
	for (NetworkClientSocket *new_cs : NetworkClientSocket::Iterate()) {
		if (new_cs != this && new_cs->status >= ClientStatus::Authorized) {
			this->SendClientInfo(new_cs->GetInfo());
		}
	}
	/* Also send the info of the server */
	return this->SendClientInfo(NetworkClientInfo::GetByClientID(ClientID::Server));
}

/**
 * Tell the client that its put in a waiting queue.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendWait()
{
	Debug(net, 9, "client[{}] SendWait()", this->client_id);

	int waiting = 1; // current player getting the map counts as 1

	/* Count how many clients are waiting in the queue, in front of you! */
	for (NetworkClientSocket *new_cs : NetworkClientSocket::Iterate()) {
		if (new_cs->status != ClientStatus::MapWait) continue;
		if (new_cs->GetInfo()->join_date < this->GetInfo()->join_date || (new_cs->GetInfo()->join_date == this->GetInfo()->join_date && new_cs->client_id < this->client_id)) waiting++;
	}

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerWaitForMap);
	p->Send_uint8(waiting);
	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Find the next candidate for joining, and start the joining process for that client.
 * @param ignore_cs A client to ignore while searching.
 */
void ServerNetworkGameSocketHandler::CheckNextClientToSendMap(NetworkClientSocket *ignore_cs)
{
	Debug(net, 9, "client[{}] CheckNextClientToSendMap()", this->client_id);

	/* Find the best candidate for joining, i.e. the first joiner. */
	NetworkClientSocket *best = nullptr;
	for (NetworkClientSocket *new_cs : NetworkClientSocket::Iterate()) {
		if (ignore_cs == new_cs) continue;

		if (new_cs->status == ClientStatus::MapWait) {
			if (best == nullptr || best->GetInfo()->join_date > new_cs->GetInfo()->join_date || (best->GetInfo()->join_date == new_cs->GetInfo()->join_date && best->client_id > new_cs->client_id)) {
				best = new_cs;
			}
		}
	}

	/* Is there someone else to join? */
	if (best != nullptr) {
		/* Let the first start joining. */
		best->status = ClientStatus::Authorized;
		best->SendMap();

		/* And update the rest. */
		for (NetworkClientSocket *new_cs : NetworkClientSocket::Iterate()) {
			if (new_cs->status == ClientStatus::MapWait) new_cs->SendWait();
		}
	}
}

/**
 * This sends the map to the client.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendMap()
{
	if (this->status < ClientStatus::Authorized) {
		/* Illegal call, return error and ignore the packet */
		return this->SendError(NetworkErrorCode::IllegalPacket);
	}

	if (this->status == ClientStatus::Authorized) {
		Debug(net, 9, "client[{}] SendMap(): first_packet", this->client_id);

		WaitTillSaved();
		this->savegame = std::make_shared<PacketWriter>(this);

		/* Now send the _frame_counter and how many packets are coming */
		auto p = std::make_unique<Packet>(this, PacketGameType::ServerMapBegin);
		p->Send_uint32(_frame_counter);
		this->SendPacket(std::move(p));

		NetworkSyncCommandQueue(this);
		Debug(net, 9, "client[{}] status = MAP", this->client_id);
		this->status = ClientStatus::Map;
		/* Mark the start of download */
		this->last_frame = _frame_counter;
		this->last_frame_server = _frame_counter;

		/* Make a dump of the current game */
		if (SaveWithFilter(this->savegame, true) != SaveLoadResult::Ok) UserError("network savedump failed");
	}

	if (this->status == ClientStatus::Map) {
		bool last_packet = this->savegame->TransferToNetworkQueue();
		if (last_packet) {
			Debug(net, 9, "client[{}] SendMap(): last_packet", this->client_id);

			/* Done reading, make sure saving is done as well */
			this->savegame->Destroy();
			this->savegame = nullptr;

			/* Set the status to DONE_MAP, no we will wait for the client
			 *  to send it is ready (maybe that happens like never ;)) */
			Debug(net, 9, "client[{}] status = DONE_MAP", this->client_id);
			this->status = ClientStatus::DoneMap;

			this->CheckNextClientToSendMap();
		}
	}
	return NetworkRecvStatus::Okay;
}

/**
 * Tell that a client joined.
 * @param client_id The client that joined.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendJoin(ClientID client_id)
{
	Debug(net, 9, "client[{}] SendJoin(): client_id={}", this->client_id, client_id);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerClientJoined);

	p->Send_uint32(to_underlying(client_id));

	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Tell the client that they may run to a particular frame.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendFrame()
{
	auto p = std::make_unique<Packet>(this, PacketGameType::ServerFrame);
	p->Send_uint32(_frame_counter);
	p->Send_uint32(_frame_counter_max);
#ifdef ENABLE_NETWORK_SYNC_EVERY_FRAME
	p->Send_uint32(_sync_seed_1);
#ifdef NETWORK_SEND_DOUBLE_SEED
	p->Send_uint32(_sync_seed_2);
#endif
#endif

	/* If token equals 0, we need to make a new token and send that. */
	if (this->last_token == 0) {
		this->last_token = InteractiveRandomRange(UINT8_MAX - 1) + 1;
		p->Send_uint8(this->last_token);
	}

	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Request the client to sync.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendSync()
{
	Debug(net, 9, "client[{}] SendSync(), frame_counter={}, sync_seed_1={}", this->client_id, _frame_counter, _sync_seed_1);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerSync);
	p->Send_uint32(_frame_counter);
	p->Send_uint32(_sync_seed_1);

#ifdef NETWORK_SEND_DOUBLE_SEED
	p->Send_uint32(_sync_seed_2);
#endif
	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Send a command to the client to execute.
 * @param cp The command to send.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendCommand(const CommandPacket &cp)
{
	Debug(net, 9, "client[{}] SendCommand(): cmd={}", this->client_id, cp.cmd);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerCommand);

	this->NetworkGameSocketHandler::SendCommand(*p, cp);
	p->Send_uint32(cp.frame);
	p->Send_bool  (cp.my_cmd);
	p->Send_uint32(to_underlying(cp.client));

	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Send a chat message.
 * @param action The action associated with the message.
 * @param client_id The origin of the chat message.
 * @param self_send Whether we did send the message.
 * @param msg The actual message.
 * @param data Arbitrary extra data.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendChat(NetworkAction action, ClientID client_id, bool self_send, std::string_view msg, int64_t data)
{
	Debug(net, 9, "client[{}] SendChat(): action={}, client_id={}, self_send={}", this->client_id, action, client_id, self_send);

	if (this->status < ClientStatus::PreActive) return NetworkRecvStatus::Okay;

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerChat);

	p->Send_uint8(to_underlying(action));
	p->Send_uint32(to_underlying(client_id));
	p->Send_bool  (self_send);
	p->Send_string(msg);
	p->Send_uint64(data);

	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Send a chat message from external source.
 * @param source Name of the source this message came from.
 * @param colour TextColour to use for the message.
 * @param user Name of the user who sent the message.
 * @param msg The actual message.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendExternalChat(std::string_view source, ExtendedTextColour colour, std::string_view user, std::string_view msg)
{
	Debug(net, 9, "client[{}] SendExternalChat(): source={}", this->client_id, source);

	if (this->status < ClientStatus::PreActive) return NetworkRecvStatus::Okay;

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerExternalChat);

	p->Send_string(source);
	p->Send_uint16(colour.ToNetwork());
	p->Send_string(user);
	p->Send_string(msg);

	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Tell the client another client quit with an error.
 * @param client_id The client that quit.
 * @param errorno The reason the client quit.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendErrorQuit(ClientID client_id, NetworkErrorCode errorno)
{
	Debug(net, 9, "client[{}] SendErrorQuit(): client_id={}, errorno={}", this->client_id, client_id, errorno);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerErrorQuit);

	p->Send_uint32(to_underlying(client_id));
	p->Send_uint8(to_underlying(errorno));

	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Tell the client another client quit.
 * @param client_id The client that quit.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendQuit(ClientID client_id)
{
	Debug(net, 9, "client[{}] SendQuit(): client_id={}", this->client_id, client_id);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerQuit);

	p->Send_uint32(to_underlying(client_id));

	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Tell the client we're shutting down.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendShutdown()
{
	Debug(net, 9, "client[{}] SendShutdown()", this->client_id);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerShutdown);
	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Tell the client we're starting a new game.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendNewGame()
{
	Debug(net, 9, "client[{}] SendNewGame()", this->client_id);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerNewGame);
	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Send the result of a console action.
 * @param colour The colour of the result.
 * @param command The command that was executed.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendRConResult(uint16_t colour, std::string_view command)
{
	Debug(net, 9, "client[{}] SendRConResult()", this->client_id);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerRemoteConsoleCommand);

	p->Send_uint16(colour);
	p->Send_string(command);
	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Tell that a client moved to another company.
 * @param client_id The client that moved.
 * @param company_id The company the client moved to.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendMove(ClientID client_id, CompanyID company_id)
{
	Debug(net, 9, "client[{}] SendMove(): client_id={}", this->client_id, client_id);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerMove);

	p->Send_uint32(to_underlying(client_id));
	p->Send_uint8(company_id);
	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * Send an update about the max company/spectator counts.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendConfigUpdate()
{
	Debug(net, 9, "client[{}] SendConfigUpdate()", this->client_id);

	auto p = std::make_unique<Packet>(this, PacketGameType::ServerConfigurationUpdate);

	p->Send_uint8(_settings_client.network.max_companies);
	p->Send_string(_settings_client.network.server_name);
	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/***********
 * Receiving functions
 ************/

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientGameInfo(Packet &)
{
	Debug(net, 9, "client[{}] ReceiveClientGameInfo()", this->client_id);

	return this->SendGameInfo();
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientNewGRFsChecked(Packet &)
{
	if (this->status != ClientStatus::NewGRFsCheck) {
		/* Illegal call, return error and ignore the packet */
		return this->SendError(NetworkErrorCode::NotExpected);
	}

	Debug(net, 9, "client[{}] ReceiveClientNewGRFsChecked()", this->client_id);

	return this->SendWelcome();
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientJoin(Packet &p)
{
	if (this->status != ClientStatus::Inactive) {
		/* Illegal call, return error and ignore the packet */
		return this->SendError(NetworkErrorCode::NotExpected);
	}

	if (_network_game_info.clients_on >= _settings_client.network.max_clients) {
		/* Turns out we are full. Inform the user about this. */
		return this->SendError(NetworkErrorCode::ServerFull);
	}

	std::string client_revision = p.Recv_string(NETWORK_REVISION_LENGTH);
	uint32_t newgrf_version = p.Recv_uint32();

	Debug(net, 9, "client[{}] ReceiveClientJoin(): client_revision={}, newgrf_version={}", this->client_id, client_revision, newgrf_version);

	/* Check if the client has revision control enabled */
	if (!IsNetworkCompatibleVersion(client_revision) || _openttd_newgrf_version != newgrf_version) {
		/* Different revisions!! */
		return this->SendError(NetworkErrorCode::WrongRevision);
	}

	return this->SendAuthRequest();
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientIdentify(Packet &p)
{
	if (this->status != ClientStatus::Identify) return this->SendError(NetworkErrorCode::NotExpected);

	Debug(net, 9, "client[{}] ReceiveClientIdentify()", this->client_id);

	std::string client_name = p.Recv_string(NETWORK_CLIENT_NAME_LENGTH);
	CompanyID playas = (Owner)p.Recv_uint8();

	if (this->HasClientQuit()) return NetworkRecvStatus::ClientQuit;

	/* join another company does not affect these values */
	switch (playas.base()) {
		case COMPANY_NEW_COMPANY.base(): // New company
			if (Company::GetNumItems() >= _settings_client.network.max_companies) {
				return this->SendError(NetworkErrorCode::ServerFull);
			}
			break;
		case COMPANY_SPECTATOR.base(): // Spectator
			break;
		default: // Join another company (companies 1..MAX_COMPANIES (index 0..(MAX_COMPANIES-1)))
			if (!Company::IsValidHumanID(playas)) {
				return this->SendError(NetworkErrorCode::CompanyMismatch);
			}

			const Company *c = Company::Get(playas);
			if (!c->allow_any && !c->allow_list.Contains(this->peer_public_key)) {
				/* When we're not authorized, just bump us to a spectator. */
				playas = COMPANY_SPECTATOR;
			}
			break;
	}

	if (!NetworkIsValidClientName(client_name)) {
		/* An invalid client name was given. However, the client ensures the name
		 * is valid before it is sent over the network, so something went horribly
		 * wrong. This is probably someone trying to troll us. */
		return this->SendError(NetworkErrorCode::InvalidClientName);
	}

	if (!NetworkMakeClientNameUnique(client_name)) { // Change name if duplicate
		/* We could not create a name for this client */
		return this->SendError(NetworkErrorCode::NameInUse);
	}

	assert(NetworkClientInfo::CanAllocateItem());
	NetworkClientInfo *ci = NetworkClientInfo::Create(this->client_id);
	this->SetInfo(ci);
	ci->join_date = TimerGameEconomy::date;
	ci->client_name = std::move(client_name);
	ci->client_playas = playas;
	ci->public_key = this->peer_public_key;
	Debug(desync, 1, "client: {:08x}; {:02x}; {:02x}; {:02x}", TimerGameEconomy::date, TimerGameEconomy::date_fract, ci->client_playas, ci->index);

	/* Make sure companies to which people try to join are not autocleaned */
	Company *c = Company::GetIfValid(playas);
	if (c != nullptr) c->months_empty = 0;

	return this->SendNewGRFCheck();
}

/**
 * Determine the #NetworkErrorCode for a failure of a given authentication method.
 * @param method The method for which authentication failed.
 * @return The appropriate #NetworkErrorCode.
 */
static NetworkErrorCode GetErrorForAuthenticationMethod(NetworkAuthenticationMethod method)
{
	switch (method) {
		case NetworkAuthenticationMethod::X25519_PAKE:
			return NetworkErrorCode::WrongPassword;
		case NetworkAuthenticationMethod::X25519_AuthorizedKey:
			return NetworkErrorCode::NotOnAllowList;

		default:
			NOT_REACHED();
	}
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientAuthenticationResponse(Packet &p)
{
	if (this->status != ClientStatus::AuthGame) {
		return this->SendError(NetworkErrorCode::NotExpected);
	}

	Debug(net, 9, "client[{}] ReceiveClientAuthenticationResponse()", this->client_id);

	auto authentication_method = this->authentication_handler->GetAuthenticationMethod();
	switch (this->authentication_handler->ReceiveResponse(p)) {
		case NetworkAuthenticationServerHandler::ResponseResult::Authenticated:
			break;

		case NetworkAuthenticationServerHandler::ResponseResult::RetryNextMethod:
			return this->SendAuthRequest();

		case NetworkAuthenticationServerHandler::ResponseResult::NotAuthenticated:
		default:
			return this->SendError(GetErrorForAuthenticationMethod(authentication_method));
	}

	NetworkRecvStatus status = this->SendEnableEncryption();
	if (status != NetworkRecvStatus::Okay) return status;

	this->peer_public_key = this->authentication_handler->GetPeerPublicKey();
	this->receive_encryption_handler = this->authentication_handler->CreateClientToServerEncryptionHandler();
	this->send_encryption_handler = this->authentication_handler->CreateServerToClientEncryptionHandler();
	this->authentication_handler = nullptr;

	Debug(net, 9, "client[{}] status = IDENTIFY", this->client_id);
	this->status = ClientStatus::Identify;

	/* Reset 'lag' counters */
	this->last_frame = this->last_frame_server = _frame_counter;

	return NetworkRecvStatus::Okay;
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientGetMap(Packet &)
{
	/* The client was never joined.. so this is impossible, right?
	 *  Ignore the packet, give the client a warning, and close the connection */
	if (this->status < ClientStatus::Authorized || this->HasClientQuit()) {
		return this->SendError(NetworkErrorCode::NotAuthorized);
	}

	Debug(net, 9, "client[{}] ReceiveClientGetMap()", this->client_id);

	/* Check if someone else is receiving the map */
	for (NetworkClientSocket *new_cs : NetworkClientSocket::Iterate()) {
		if (new_cs->status == ClientStatus::Map) {
			/* Tell the new client to wait */
			Debug(net, 9, "client[{}] status = MAP_WAIT", this->client_id);
			this->status = ClientStatus::MapWait;
			return this->SendWait();
		}
	}

	/* We receive a request to upload the map.. give it to the client! */
	return this->SendMap();
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientMapOk(Packet &p)
{
	/* Client has the map, now start syncing */
	if (this->status == ClientStatus::DoneMap && !this->HasClientQuit()) {
		Debug(net, 9, "client[{}] ReceiveClientMapOk()", this->client_id);

		/* Decouple: the 3D data is read alike on both computers, or the client is not let in (the player, 25. 12.:
		 * "nemůže a nesmí se připojit s jiným balíčkem grf"): the lengths of the vehicles come from it, and a changed
		 * package would make the games part, or cheat. */
		const std::string theirs = p.Recv_string(64);
		const std::string ours = ThreeDDataFingerprint();
		if (theirs != ours) {
			Debug(net, 0, "[{}] Client #{} ({}) refused: its 3D data {} is not the server's {}", ServerNetworkGameSocketHandler::GetName(), this->client_id, this->GetClientIP(), theirs.empty() ? std::string("(none)") : theirs, ours);
			return this->SendError(NetworkErrorCode::NewGRFMismatch);
		}

		std::string client_name = this->GetClientName();

		NetworkTextMessage(NetworkAction::ClientJoin, CC_DEFAULT, false, client_name, "", this->client_id);
		InvalidateWindowData(WindowClass::NetworkClientList, 0);

		Debug(net, 3, "[{}] Client #{} ({}) joined as {}", ServerNetworkGameSocketHandler::GetName(), this->client_id, this->GetClientIP(), client_name);

		/* Mark the client as pre-active, and wait for an ACK
		 *  so we know it is done loading and in sync with us */
		Debug(net, 9, "client[{}] status = PRE_ACTIVE", this->client_id);
		this->status = ClientStatus::PreActive;
		NetworkHandleCommandQueue(this);
		this->SendFrame();
		this->SendSync();

		/* This is the frame the client receives
		 *  we need it later on to make sure the client is not too slow */
		this->last_frame = _frame_counter;
		this->last_frame_server = _frame_counter;

		for (NetworkClientSocket *new_cs : NetworkClientSocket::Iterate()) {
			if (new_cs->status >= ClientStatus::Authorized) {
				new_cs->SendClientInfo(this->GetInfo());
				new_cs->SendJoin(this->client_id);
			}
		}

		NetworkAdminClientInfo(this, true);

		/* also update the new client with our max values */
		return this->SendConfigUpdate();
	}

	/* Wrong status for this packet, give a warning to client, and close connection */
	return this->SendError(NetworkErrorCode::NotExpected);
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientCommand(Packet &p)
{
	/* The client was never joined.. so this is impossible, right?
	 *  Ignore the packet, give the client a warning, and close the connection */
	if (this->status < ClientStatus::DoneMap || this->HasClientQuit()) {
		return this->SendError(NetworkErrorCode::NotExpected);
	}

	if (this->incoming_queue.size() >= _settings_client.network.max_commands_in_queue) {
		return this->SendError(NetworkErrorCode::TooManyCommands);
	}

	Debug(net, 9, "client[{}] ReceiveClientCommand()", this->client_id);

	CommandPacket cp;
	auto err = this->ReceiveCommand(p, cp);

	if (this->HasClientQuit()) return NetworkRecvStatus::ClientQuit;

	NetworkClientInfo *ci = this->GetInfo();

	if (err.has_value()) {
		IConsolePrint(CC_WARNING, "Dropping client #{} (IP: {}) due to {}.", ci->client_id, this->GetClientIP(), *err);
		return this->SendError(NetworkErrorCode::NotExpected);
	}

	if (GetCommandFlags(cp.cmd).Test(CommandFlag::Server) && ci->client_id != ClientID::Server) {
		IConsolePrint(CC_WARNING, "Kicking client #{} (IP: {}) due to calling a server only command {}.", ci->client_id, this->GetClientIP(), cp.cmd);
		return this->SendError(NetworkErrorCode::Kicked);
	}

	if (!GetCommandFlags(cp.cmd).Test(CommandFlag::Spectator) && !Company::IsValidID(cp.company) && ci->client_id != ClientID::Server) {
		IConsolePrint(CC_WARNING, "Kicking client #{} (IP: {}) due to calling a non-spectator command {}.", ci->client_id, this->GetClientIP(), cp.cmd);
		return this->SendError(NetworkErrorCode::Kicked);
	}

	/**
	 * Only Commands::CompanyControl is always allowed, for the rest, playas needs
	 * to match the company in the packet. If it doesn't, the client has done
	 * something pretty naughty (or a bug), and will be kicked
	 */
	CompanyCtrlAction cca = cp.cmd == Commands::CompanyControl ? std::get<0>(EndianBufferReader::ToValue<CommandTraits<Commands::CompanyControl>::Args>(cp.data)) : CompanyCtrlAction::New;
	if (!(cp.cmd == Commands::CompanyControl && cca == CompanyCtrlAction::New && ci->client_playas == COMPANY_NEW_COMPANY) && ci->client_playas != cp.company) {
		IConsolePrint(CC_WARNING, "Kicking client #{} (IP: {}) due to calling a command as another company {}.",
		               ci->client_playas + 1, this->GetClientIP(), cp.company + 1);
		return this->SendError(NetworkErrorCode::CompanyMismatch);
	}

	if (cp.cmd == Commands::CompanyControl) {
		if (cca != CompanyCtrlAction::New || cp.company != COMPANY_SPECTATOR) {
			return this->SendError(NetworkErrorCode::Cheater);
		}

		/* Check if we are full - else it's possible for spectators to send a Commands::CompanyControl and the company is created regardless of max_companies! */
		if (Company::GetNumItems() >= _settings_client.network.max_companies) {
			NetworkServerSendChat(NetworkAction::ServerMessage, NetworkChatDestinationType::Client, to_underlying(ci->client_id), "cannot create new company, server full", ClientID::Server);
			return NetworkRecvStatus::Okay;
		}
	}

	/* A hit of another player (CmdHitPlayer()): only as near as the weapon reaches, as the server last heard of both
	 * walkers, and not faster than NETWORK_HIT_MS -- a changed client hitting from afar or a hundred times is dropped. */
	if (cp.cmd == Commands::HitPlayer) {
		const auto [target, weapon, share] = EndianBufferReader::ToValue<CommandTraits<Commands::HitPlayer>::Args>(cp.data);
		const auto from = _server_seen_walkers.find(ci->client_id), to = _server_seen_walkers.find(static_cast<ClientID>(target));
		const uint64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
		if (from == _server_seen_walkers.end() || to == _server_seen_walkers.end() || now_ms - this->walker_hit_ms < NETWORK_HIT_MS ||
				from->second.cell != to->second.cell ||
				std::hypot(from->second.x - to->second.x, from->second.y - to->second.y) > PlayerHitReachM(weapon) * OBJECT_UNITS_PER_METRE) {
			Debug(net, 1, "Dropping a hit of client #{} on #{}: {}", ci->client_id, target, from == _server_seen_walkers.end() ? "the hitter not seen" : to == _server_seen_walkers.end() ? "the hit one not seen" : now_ms - this->walker_hit_ms < NETWORK_HIT_MS ? "too fast" : from->second.cell != to->second.cell ? "not in the same place" : "too far");
			return NetworkRecvStatus::Okay;
		}
		/* In the ring (a pub's cell or the arena, not a family house's): as often as the weapon goes, as near as a swung one reaches. */
		if (IsWalkerPubRulesCell(from->second.cell) && weapon < WalkerItem::End) {
			uint64_t &last = this->ring_hit_ms[to_underlying(weapon)];
			const bool too_soon = now_ms - last < RingHitMs(weapon);
			const bool too_far = RingSwung(weapon) && std::hypot(from->second.x - to->second.x, from->second.y - to->second.y) > RING_SWING_REACH_M * OBJECT_UNITS_PER_METRE;
			if (too_soon || too_far) {
				Debug(net, 1, "Dropping a hit in the ring of client #{} on #{}: {}", ci->client_id, target, too_soon ? "faster than the weapon" : "too far");
				return NetworkRecvStatus::Okay;
			}
			last = now_ms;
		}
		this->walker_hit_ms = now_ms;
		/* For the diary of the fights: how old the server's knowing of both is as it takes the blow (the clients' souboj.log has the rest). */
		uint64_t target_heard_ms = 0;
		for (const NetworkClientSocket *cs : NetworkClientSocket::Iterate()) if (cs->client_id == static_cast<ClientID>(target)) target_heard_ms = cs->walker_heard_ms;
		Debug(net, 1, "Hit of client #{} on #{} taken: weapon {}, distance {:.1f} m, the hitter heard {} ms ago, the hit one {} ms ago", ci->client_id, target, to_underlying(weapon),
				std::hypot(from->second.x - to->second.x, from->second.y - to->second.y) / OBJECT_UNITS_PER_METRE, now_ms - this->walker_heard_ms, target_heard_ms != 0 ? static_cast<int64_t>(now_ms - target_heard_ms) : -1);
	}

	/* A fight without a stake chosen in a pub (its ring): there only a duel for the Houba coin (the player, 31. 12.: "v
	 * chraněnych oblastich synchronizace hospoda a budoucí ring budou souboje pouze o houby"); the offer greys it, a
	 * changed client's is dropped. A duel begun outside may be brought in (their risk). */
	if (cp.cmd == Commands::WalkerMeet && _networking) {
		const auto [other, choice, stake] = EndianBufferReader::ToValue<CommandTraits<Commands::WalkerMeet>::Args>(cp.data);
		const auto from = _server_seen_walkers.find(ci->client_id);
		if (choice == WALKER_MEET_DUEL && from != _server_seen_walkers.end() && IsWalkerPubRulesCell(from->second.cell)) {
			Debug(net, 1, "Dropping a fight without a stake of client #{} in a pub", ci->client_id);
			return NetworkRecvStatus::Okay;
		}
	}

	/* A thing given to another player (CmdGiveWalkerItem()): only as near as WALKER_GIVE_REACH_M, as the server last heard of both. */
	if (cp.cmd == Commands::GiveWalkerItem) {
		const auto [target, item, count] = EndianBufferReader::ToValue<CommandTraits<Commands::GiveWalkerItem>::Args>(cp.data);
		const auto from = _server_seen_walkers.find(ci->client_id), to = _server_seen_walkers.find(static_cast<ClientID>(target));
		if (from == _server_seen_walkers.end() || to == _server_seen_walkers.end() ||
				std::hypot(from->second.x - to->second.x, from->second.y - to->second.y) > (WALKER_GIVE_REACH_M + 1.0) * OBJECT_UNITS_PER_METRE) {
			Debug(net, 1, "Dropping a thing given by client #{} to #{}: too far or not seen", ci->client_id, target);
			return NetworkRecvStatus::Okay;
		}
	}

	/* A player plays only its own walker, by its own name (PlayerWalker): another's is dropped. */
	if (cp.cmd == Commands::ClaimWalker && std::get<0>(EndianBufferReader::ToValue<CommandTraits<Commands::ClaimWalker>::Args>(cp.data)) != ci->client_name) {
		IConsolePrint(CC_WARNING, "Dropping walker of another name of client #{}.", ci->client_id);
		return NetworkRecvStatus::Okay;
	}

	if (cp.cmd == Commands::CompanyAllowListControl) {
		/* Maybe the client just got moved before allowing? */
		if (ci->client_id != ClientID::Server && ci->client_playas != cp.company) return NetworkRecvStatus::Okay;

		/* Only allow clients to add/remove currently joined clients. The server owner does not go via this method, so is allowed to do more. */
		std::string public_key = std::get<1>(EndianBufferReader::ToValue<CommandTraits<Commands::CompanyAllowListControl>::Args>(cp.data));
		if (!public_key.empty()) {
			bool found = false;
			for (const NetworkClientInfo *info : NetworkClientInfo::Iterate()) {
				if (info->public_key == public_key) {
					found = true;
					break;
				}
			}

			/* Maybe the client just left? */
			if (!found) return NetworkRecvStatus::Okay;
		}
	}

	if (GetCommandFlags(cp.cmd).Test(CommandFlag::ClientID)) NetworkReplaceCommandClientId(cp, this->client_id);

	this->incoming_queue.push_back(std::move(cp));
	return NetworkRecvStatus::Okay;
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientError(Packet &p)
{
	/* This packets means a client noticed an error and is reporting this
	 *  to us. Display the error and report it to the other clients */
	NetworkErrorCode errorno = static_cast<NetworkErrorCode>(p.Recv_uint8());

	Debug(net, 9, "client[{}] ReceiveClientError(): errorno={}", this->client_id, errorno);

	/* The client was never joined.. thank the client for the packet, but ignore it */
	if (this->status < ClientStatus::DoneMap || this->HasClientQuit()) {
		return this->CloseConnection(NetworkRecvStatus::ClientQuit);
	}

	std::string client_name = this->GetClientName();
	StringID strid = GetNetworkErrorMsg(errorno);

	Debug(net, 1, "'{}' reported an error and is closing its connection: {}", client_name, GetString(strid));

	NetworkTextMessage(NetworkAction::ClientLeave, CC_DEFAULT, false, client_name, "", strid);

	for (NetworkClientSocket *new_cs : NetworkClientSocket::Iterate()) {
		if (new_cs->status >= ClientStatus::Authorized) {
			new_cs->SendErrorQuit(this->client_id, errorno);
		}
	}

	NetworkAdminClientError(this->client_id, errorno);

	return this->CloseConnection(NetworkRecvStatus::ClientQuit);
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientQuit(Packet &)
{
	/* The client was never joined.. thank the client for the packet, but ignore it */
	if (this->status < ClientStatus::DoneMap || this->HasClientQuit()) {
		return this->CloseConnection(NetworkRecvStatus::ClientQuit);
	}

	Debug(net, 9, "client[{}] ReceiveClientQuit()", this->client_id);

	/* The client wants to leave. Display this and report it to the other clients. */
	std::string client_name = this->GetClientName();
	NetworkTextMessage(NetworkAction::ClientLeave, CC_DEFAULT, false, client_name, "", STR_NETWORK_MESSAGE_CLIENT_LEAVING);

	for (NetworkClientSocket *new_cs : NetworkClientSocket::Iterate()) {
		if (new_cs->status >= ClientStatus::Authorized && new_cs != this) {
			new_cs->SendQuit(this->client_id);
		}
	}

	NetworkAdminClientQuit(this->client_id);

	return this->CloseConnection(NetworkRecvStatus::ClientQuit);
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientAck(Packet &p)
{
	if (this->status < ClientStatus::Authorized) {
		/* Illegal call, return error and ignore the packet */
		return this->SendError(NetworkErrorCode::NotAuthorized);
	}

	uint32_t frame = p.Recv_uint32();

	Debug(net, 9, "client[{}] ReceiveClientAck(): frame={}", this->client_id, frame);

	/* The client is trying to catch up with the server */
	if (this->status == ClientStatus::PreActive) {
		/* The client is not yet caught up? */
		if (frame + Ticks::DAY_TICKS < _frame_counter) return NetworkRecvStatus::Okay;

		/* Now it is! Unpause the game */
		Debug(net, 9, "client[{}] status = ACTIVE", this->client_id);
		this->status = ClientStatus::Active;
		this->last_token_frame = _frame_counter;

		/* Execute script for, e.g. MOTD */
		IConsoleCmdExec("exec scripts/on_server_connect.scr 0");
	}

	/* Get, and validate the token. */
	uint8_t token = p.Recv_uint8();
	if (token == this->last_token) {
		/* We differentiate between last_token_frame and last_frame so the lag
		 * test uses the actual lag of the client instead of the lag for getting
		 * the token back and forth; after all, the token is only sent every
		 * time we receive a PacketGameType::ClientAck, after which we will send a new
		 * token to the client. If the lag would be one day, then we would not
		 * be sending the new token soon enough for the new daily scheduled
		 * PacketGameType::ClientAck. This would then register the lag of the client as
		 * two days, even when it's only a single day. */
		this->last_token_frame = _frame_counter;
		/* Request a new token. */
		this->last_token = 0;
	}

	/* The client received the frame, make note of it */
	this->last_frame = frame;
	/* With those 2 values we can calculate the lag realtime */
	this->last_frame_server = _frame_counter;
	return NetworkRecvStatus::Okay;
}


/**
 * Send an actual chat message.
 * @param action The action that's performed.
 * @param desttype The type of destination.
 * @param dest The actual destination index.
 * @param msg The actual message.
 * @param from_id The origin of the message.
 * @param data Arbitrary data.
 * @param from_admin Whether the origin is an admin or not.
 */
void NetworkServerSendChat(NetworkAction action, NetworkChatDestinationType desttype, int dest, std::string_view msg, ClientID from_id, int64_t data, bool from_admin)
{
	const NetworkClientInfo *ci, *ci_own, *ci_to;

	switch (desttype) {
		case NetworkChatDestinationType::Client:
			/* Are we sending to the server? */
			if ((ClientID)dest == ClientID::Server) {
				ci = NetworkClientInfo::GetByClientID(from_id);
				/* Display the text locally, and that is it */
				if (ci != nullptr) {
					NetworkTextMessage(action, GetDrawStringCompanyColour(ci->client_playas), false, ci->client_name, msg, data);

					if (_settings_client.network.server_admin_chat) {
						NetworkAdminChat(action, desttype, from_id, msg, data, from_admin);
					}
				}
			} else {
				/* Else find the client to send the message to */
				for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
					if (cs->client_id == (ClientID)dest && cs->status >= ServerNetworkGameSocketHandler::ClientStatus::Authorized) {
						cs->SendChat(action, from_id, false, msg, data);
						break;
					}
				}
			}

			/* Display the message locally (so you know you have sent it) */
			if (from_id != (ClientID)dest) {
				if (from_id == ClientID::Server) {
					ci = NetworkClientInfo::GetByClientID(from_id);
					ci_to = NetworkClientInfo::GetByClientID((ClientID)dest);
					if (ci != nullptr && ci_to != nullptr) {
						NetworkTextMessage(action, GetDrawStringCompanyColour(ci->client_playas), true, ci_to->client_name, msg, data);
					}
				} else {
					for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
						if (cs->client_id == from_id && cs->status >= ServerNetworkGameSocketHandler::ClientStatus::Authorized) {
							cs->SendChat(action, (ClientID)dest, true, msg, data);
							break;
						}
					}
				}
			}
			break;
		case NetworkChatDestinationType::Team: {
			/* If this is false, the message is already displayed on the client who sent it. */
			bool show_local = true;
			/* Find all clients that belong to this company */
			ci_to = nullptr;
			for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
				ci = cs->GetInfo();
				if (ci != nullptr && ci->client_playas == (CompanyID)dest && cs->status >= ServerNetworkGameSocketHandler::ClientStatus::Authorized) {
					cs->SendChat(action, from_id, false, msg, data);
					if (cs->client_id == from_id) show_local = false;
					ci_to = ci; // Remember a client that is in the company for company-name
				}
			}

			/* if the server can read it, let the admin network read it, too. */
			if (_local_company == (CompanyID)dest && _settings_client.network.server_admin_chat) {
				NetworkAdminChat(action, desttype, from_id, msg, data, from_admin);
			}

			ci = NetworkClientInfo::GetByClientID(from_id);
			ci_own = NetworkClientInfo::GetByClientID(ClientID::Server);
			if (ci != nullptr && ci_own != nullptr && ci_own->client_playas == dest) {
				NetworkTextMessage(action, GetDrawStringCompanyColour(ci->client_playas), false, ci->client_name, msg, data);
				if (from_id == ClientID::Server) show_local = false;
				ci_to = ci_own;
			}

			/* There is no such client */
			if (ci_to == nullptr) break;

			/* Display the message locally (so you know you have sent it) */
			if (ci != nullptr && show_local) {
				if (from_id == ClientID::Server) {
					StringID str = Company::IsValidID(ci_to->client_playas) ? STR_COMPANY_NAME : STR_NETWORK_SPECTATORS;
					std::string name = GetString(str, ci_to->client_playas);
					NetworkTextMessage(action, GetDrawStringCompanyColour(ci_own->client_playas), true, name, msg, data);
				} else {
					for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
						if (cs->client_id == from_id && cs->status >= ServerNetworkGameSocketHandler::ClientStatus::Authorized) {
							cs->SendChat(action, ci_to->client_id, true, msg, data);
						}
					}
				}
			}
			break;
		}
		default:
			Debug(net, 1, "Received unknown chat destination type {}; doing broadcast instead", desttype);
			[[fallthrough]];

		case NetworkChatDestinationType::Broadcast:
			for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
				if (cs->status >= ServerNetworkGameSocketHandler::ClientStatus::Authorized) cs->SendChat(action, from_id, false, msg, data);
			}

			NetworkAdminChat(action, desttype, from_id, msg, data, from_admin);

			ci = NetworkClientInfo::GetByClientID(from_id);
			if (ci != nullptr) {
				NetworkTextMessage(action, GetDrawStringCompanyColour(ci->client_playas), false, ci->client_name, msg, data);
			}
			break;
	}
}

/**
 * Send a chat message from external source.
 * @param source Name of the source this message came from.
 * @param colour TextColour to use for the message.
 * @param user Name of the user who sent the message.
 * @param msg The actual message.
 */
void NetworkServerSendExternalChat(std::string_view source, ExtendedTextColour colour, std::string_view user, std::string_view msg)
{
	for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
		if (cs->status >= ServerNetworkGameSocketHandler::ClientStatus::Authorized) cs->SendExternalChat(source, colour, user, msg);
	}
	NetworkTextMessage(NetworkAction::ChatExternal, colour, false, user, msg, source);
}

/**
 * A client's walker to this client (network_walkers.h).
 * @param client_id Whose walker.
 * @param state Where it is; nullptr it is gone.
 * @return The new state the network.
 */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendWalker(ClientID client_id, const NetworkWalkerState *state)
{
	if (this->status != ClientStatus::Active) return NetworkRecvStatus::Okay;
	auto p = std::make_unique<Packet>(this, PacketGameType::ServerWalker);
	p->Send_uint32(to_underlying(client_id));
	p->Send_bool(state != nullptr);
	if (state != nullptr) state->Send(*p);
	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * A walker to every active client but its own, and to this computer's picture when it plays too.
 * @param from_id Whose walker.
 * @param state Where it is; nullptr it is gone.
 */
void NetworkServerSendWalker(ClientID from_id, const NetworkWalkerState *state)
{
	if (state != nullptr) {
		_server_seen_walkers[from_id] = *state;
	} else {
		_server_seen_walkers.erase(from_id);
	}
	for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
		if (cs->client_id != from_id) cs->SendWalker(from_id, state);
	}
	if (!_network_dedicated && from_id != ClientID::Server) {
		if (state != nullptr) {
			NetworkRemoteWalkerHeard(from_id, *state);
		} else {
			NetworkRemoteWalkerGone(from_id);
		}
	}
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientWalker(Packet &p)
{
	/* Before it plays (joining, the map on the way) it has no walker to tell of: not an error, it is dropped. */
	if (this->status != ClientStatus::Active) return NetworkRecvStatus::Okay;
	if (!p.Recv_bool()) {
		NetworkServerSendWalker(this->client_id, nullptr);
		return NetworkRecvStatus::Okay;
	}
	NetworkWalkerState state;
	state.Recv(p);
	/* Faster than a walker is sent (a changed client flooding the others) or off the map: dropped. */
	uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	const auto seen = _server_seen_walkers.find(this->client_id);
	const bool shot = seen == _server_seen_walkers.end() || seen->second.shot_seq != state.shot_seq;
	if (now - this->walker_heard_ms < NETWORK_WALKER_SEND_MS / 4 || (!shot && now - this->walker_heard_ms < NETWORK_WALKER_SEND_MS / 2)) return NetworkRecvStatus::Okay;
	if (state.x < 0 || state.y < 0 || state.x >= Map::SizeX() * TILE_SIZE || state.y >= Map::SizeY() * TILE_SIZE) return NetworkRecvStatus::Okay;
	/* In the ring (the same pub's cell or arena as when last heard, not a family house's): no farther than it runs since -- held back on the way. */
	if (seen != _server_seen_walkers.end() && IsWalkerPubRulesCell(state.cell) && seen->second.cell == state.cell && this->walker_heard_ms != 0) {
		const double most = (RING_FASTEST_MS * static_cast<double>(now - this->walker_heard_ms) / 1000.0 + RING_SLACK_M) * OBJECT_UNITS_PER_METRE;
		const double dx = state.x - seen->second.x, dy = state.y - seen->second.y, d = std::hypot(dx, dy);
		if (d > most) {
			Debug(net, 2, "Holding back client #{} in the ring: {:.1f} m where {:.1f} m at most", this->client_id, d / OBJECT_UNITS_PER_METRE, most / OBJECT_UNITS_PER_METRE);
			state.x = seen->second.x + dx * most / d;
			state.y = seen->second.y + dy * most / d;
		}
	}
	this->walker_heard_ms = now;
	NetworkServerSendWalker(this->client_id, &state);
	return NetworkRecvStatus::Okay;
}

/** A message of the creatures to this client (network_creatures.h). */
NetworkRecvStatus ServerNetworkGameSocketHandler::SendCreatures(ClientID from, uint8_t topic, std::span<const uint8_t> data)
{
	if (this->status != ClientStatus::Active) return NetworkRecvStatus::Okay;
	auto p = std::make_unique<Packet>(this, PacketGameType::ServerCreatures);
	p->Send_uint32(to_underlying(from));
	p->Send_uint8(topic);
	p->Send_buffer(std::vector<uint8_t>(data.begin(), data.end()));
	this->SendPacket(std::move(p));
	return NetworkRecvStatus::Okay;
}

/**
 * A message of the creatures from a client (or this server's own player, ClientID::Server) to one client or to
 * everyone else, and to this computer's player when it plays too.
 */
void NetworkServerSendCreatures(ClientID from, ClientID to, NetworkCreatureTopic topic, std::span<const uint8_t> data)
{
	for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
		if (cs->client_id == from) continue;
		if (to == ClientID::Invalid || to == cs->client_id) cs->SendCreatures(from, to_underlying(topic), data);
	}
	if (!_network_dedicated && from != ClientID::Server && (to == ClientID::Invalid || to == ClientID::Server)) NetworkCreaturesHeard(from, topic, data);
}

/** Messages of the creatures a client may send a second at most (the host some 18 of each kind and the hits). */
static constexpr uint NETWORK_CREATURES_PER_SECOND = 120;

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientCreatures(Packet &p)
{
	if (this->status != ClientStatus::Active) return NetworkRecvStatus::Okay;
	const ClientID to = static_cast<ClientID>(p.Recv_uint32());
	const uint8_t topic = p.Recv_uint8();
	const std::vector<uint8_t> data = p.Recv_buffer();
	if (topic >= to_underlying(NetworkCreatureTopic::End) || data.size() > NETWORK_CREATURES_MAX_BYTES) return NetworkRecvStatus::Okay;
	/* A changed client flooding the others: dropped past so many a second. */
	const uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	if (now - this->creatures_second_ms >= 1000) {
		this->creatures_second_ms = now;
		this->creatures_in_second = 0;
	}
	if (++this->creatures_in_second > NETWORK_CREATURES_PER_SECOND) return NetworkRecvStatus::Okay;
	NetworkServerSendCreatures(this->client_id, to, static_cast<NetworkCreatureTopic>(topic), data);
	return NetworkRecvStatus::Okay;
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientChat(Packet &p)
{
	if (this->status < ClientStatus::PreActive) {
		/* Illegal call, return error and ignore the packet */
		return this->SendError(NetworkErrorCode::NotAuthorized);
	}

	NetworkAction action = static_cast<NetworkAction>(p.Recv_uint8());
	NetworkChatDestinationType desttype = static_cast<NetworkChatDestinationType>(p.Recv_uint8());
	int dest = p.Recv_uint32();

	Debug(net, 9, "client[{}] ReceiveClientChat(): action={}, desttype={}, dest={}", this->client_id, action, desttype, dest);

	std::string msg = p.Recv_string(NETWORK_CHAT_LENGTH);
	int64_t data = p.Recv_uint64();

	NetworkClientInfo *ci = this->GetInfo();
	/* An invite key asked for or given (NetworkServerHandleInvite()): to the server only, never passed on. */
	if (desttype == NetworkChatDestinationType::Client && static_cast<ClientID>(dest) == ClientID::Server && msg.starts_with(NETWORK_INVITE_PREFIX)) {
		NetworkServerHandleInvite(this->client_id, msg);
		return NetworkRecvStatus::Okay;
	}
	switch (action) {
		case NetworkAction::ChatBroadcast:
		case NetworkAction::ChatClient:
		case NetworkAction::ChatTeam:
			NetworkServerSendChat(action, desttype, dest, msg, this->client_id, data);
			break;
		default:
			IConsolePrint(CC_WARNING, "Kicking client #{} (IP: {}) due to unknown chact action.", ci->client_id, this->GetClientIP());
			return this->SendError(NetworkErrorCode::NotExpected);
	}
	return NetworkRecvStatus::Okay;
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientSetName(Packet &p)
{
	if (this->status != ClientStatus::Active) {
		/* Illegal call, return error and ignore the packet */
		return this->SendError(NetworkErrorCode::NotExpected);
	}

	Debug(net, 9, "client[{}] ReceiveClientSetName()", this->client_id);

	NetworkClientInfo *ci;

	std::string client_name = p.Recv_string(NETWORK_CLIENT_NAME_LENGTH);
	ci = this->GetInfo();

	if (this->HasClientQuit()) return NetworkRecvStatus::ClientQuit;

	if (ci != nullptr) {
		if (!NetworkIsValidClientName(client_name)) {
			/* An invalid client name was given. However, the client ensures the name
			 * is valid before it is sent over the network, so something went horribly
			 * wrong. This is probably someone trying to troll us. */
			return this->SendError(NetworkErrorCode::InvalidClientName);
		}

		/* Display change */
		if (NetworkMakeClientNameUnique(client_name)) {
			NetworkTextMessage(NetworkAction::ClientNameChange, CC_DEFAULT, false, ci->client_name, client_name);
			ci->client_name = std::move(client_name);
			NetworkUpdateClientInfo(ci->client_id);
			InvalidateWindowData(WindowClass::NetworkClientList, 0);
		}
	}
	return NetworkRecvStatus::Okay;
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientRemoteConsoleCommand(Packet &p)
{
	if (this->status != ClientStatus::Active) return this->SendError(NetworkErrorCode::NotExpected);

	Debug(net, 9, "client[{}] ReceiveClientRemoteConsoleCommand()", this->client_id);

	std::string password = p.Recv_string(NETWORK_PASSWORD_LENGTH);
	std::string command = p.Recv_string(NETWORK_RCONCOMMAND_LENGTH);

	if (_rcon_authorized_key_handler.IsAllowed(this->peer_public_key)) {
		/* We are allowed, nothing more to validate. */
	} else if (_settings_client.network.rcon_password.empty()) {
		return NetworkRecvStatus::Okay;
	} else if (_settings_client.network.rcon_password != password) {
		Debug(net, 1, "[rcon] Wrong password from client-id {}", this->client_id);
		return NetworkRecvStatus::Okay;
	}

	Debug(net, 3, "[rcon] Client-id {} executed: {}", this->client_id, command);

	_redirect_console_to_client = this->client_id;
	IConsoleCmdExec(command);
	_redirect_console_to_client = ClientID::Invalid;
	return NetworkRecvStatus::Okay;
}

NetworkRecvStatus ServerNetworkGameSocketHandler::ReceiveClientMove(Packet &p)
{
	if (this->status != ClientStatus::Active) return this->SendError(NetworkErrorCode::NotExpected);

	CompanyID company_id = (Owner)p.Recv_uint8();

	Debug(net, 9, "client[{}] ReceiveClientMove(): company_id={}", this->client_id, company_id);

	/* Check if the company is valid, we don't allow moving to AI companies */
	if (company_id != COMPANY_SPECTATOR) {
		if (!Company::IsValidHumanID(company_id)) return NetworkRecvStatus::Okay;

		const Company *c = Company::Get(company_id);
		if (!c->allow_any && !c->allow_list.Contains(this->peer_public_key)) {
			Debug(net, 2, "Wrong public key from client-id #{} for company #{}", this->client_id, company_id + 1);
			return NetworkRecvStatus::Okay;
		}
	}

	/* if we get here we can move the client */
	NetworkServerDoMove(this->client_id, company_id);
	return NetworkRecvStatus::Okay;
}

/**
 * Get the company stats.
 * @return Array with the statistics.
 */
NetworkCompanyStatsArray NetworkGetCompanyStats()
{
	NetworkCompanyStatsArray stats = {};

	/* Go through all vehicles and count the type of vehicles */
	for (const Vehicle *v : Vehicle::Iterate()) {
		if (!Company::IsValidID(v->owner) || !v->IsPrimaryVehicle()) continue;
		NetworkVehicleType type;
		switch (v->type) {
			case VehicleType::Train: type = NetworkVehicleType::Train; break;
			case VehicleType::Road: type = RoadVehicle::From(v)->IsBus() ? NetworkVehicleType::Bus : NetworkVehicleType::Truck; break;
			case VehicleType::Aircraft: type = NetworkVehicleType::Aircraft; break;
			case VehicleType::Ship: type = NetworkVehicleType::Ship; break;
			default: continue;
		}
		stats[v->owner].num_vehicle[type]++;
	}

	/* Go through all stations and count the types of stations */
	for (const Station *s : Station::Iterate()) {
		if (Company::IsValidID(s->owner)) {
			NetworkCompanyStats *npi = &stats[s->owner];

			if (s->facilities.Test(StationFacility::Train)) npi->num_station[NetworkVehicleType::Train]++;
			if (s->facilities.Test(StationFacility::TruckStop)) npi->num_station[NetworkVehicleType::Truck]++;
			if (s->facilities.Test(StationFacility::BusStop)) npi->num_station[NetworkVehicleType::Bus]++;
			if (s->facilities.Test(StationFacility::Airport)) npi->num_station[NetworkVehicleType::Aircraft]++;
			if (s->facilities.Test(StationFacility::Dock)) npi->num_station[NetworkVehicleType::Ship]++;
		}
	}

	return stats;
}

/**
 * Send updated client info of a particular client.
 * @param client_id The client to send it for.
 */
void NetworkUpdateClientInfo(ClientID client_id)
{
	NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(client_id);

	if (ci == nullptr) return;

	Debug(desync, 1, "client: {:08x}; {:02x}; {:02x}; {:04x}", TimerGameEconomy::date, TimerGameEconomy::date_fract, ci->client_playas, client_id);

	for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
		if (cs->status >= ServerNetworkGameSocketHandler::ClientStatus::Authorized) {
			cs->SendClientInfo(ci);
		}
	}

	NetworkAdminClientUpdate(ci);
}

/**
 * Remove companies that have not been used depending on the \c autoclean_companies setting
 * and values for \c autoclean_protected, which removes any company, and
 * \c autoclean_novehicles, which removes companies without vehicles.
 */
static void NetworkAutoCleanCompanies()
{
	CompanyMask has_clients{};
	CompanyMask has_vehicles{};

	if (!_settings_client.network.autoclean_companies) return;

	/* Detect the active companies */
	for (const NetworkClientInfo *ci : NetworkClientInfo::Iterate()) {
		if (Company::IsValidID(ci->client_playas)) has_clients.Set(ci->client_playas);
	}

	if (!_network_dedicated) {
		const NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(ClientID::Server);
		assert(ci != nullptr);
		if (Company::IsValidID(ci->client_playas)) has_clients.Set(ci->client_playas);
	}

	if (_settings_client.network.autoclean_novehicles != 0) {
		for (const Company *c : Company::Iterate()) {
			if (std::any_of(std::begin(c->group_all), std::end(c->group_all), [](const GroupStatistics &gs) { return gs.num_vehicle != 0; })) has_vehicles.Set(c->index);
		}
	}

	/* Go through all the companies */
	for (Company *c : Company::Iterate()) {
		/* Skip the non-active once */
		if (c->is_ai) continue;

		if (!has_clients.Test(c->index)) {
			/* The company is empty for one month more */
			if (c->months_empty != std::numeric_limits<decltype(c->months_empty)>::max()) c->months_empty++;

			/* Is the company empty for autoclean_protected-months? */
			if (_settings_client.network.autoclean_protected != 0 && c->months_empty > _settings_client.network.autoclean_protected) {
				/* Shut the company down */
				Command<Commands::CompanyControl>::Post(CompanyCtrlAction::Delete, c->index, CompanyRemoveReason::Autoclean, ClientID::Invalid);
				IConsolePrint(CC_INFO, "Auto-cleaned company #{}.", c->index + 1);
			}
			/* Is the company empty for autoclean_novehicles-months, and has no vehicles? */
			if (_settings_client.network.autoclean_novehicles != 0 && c->months_empty > _settings_client.network.autoclean_novehicles && !has_vehicles.Test(c->index)) {
				/* Shut the company down */
				Command<Commands::CompanyControl>::Post(CompanyCtrlAction::Delete, c->index, CompanyRemoveReason::Autoclean, ClientID::Invalid);
				IConsolePrint(CC_INFO, "Auto-cleaned company #{} with no vehicles.", c->index + 1);
			}
		} else {
			/* It is not empty, reset the date */
			c->months_empty = 0;
		}
	}
}

/**
 * Check whether a name is unique, and otherwise try to make it unique.
 * @param name The name to check/modify.
 * @return True if an unique name was achieved.
 */
bool NetworkMakeClientNameUnique(std::string &name)
{
	bool is_name_unique = false;
	std::string original_name = name;

	for (uint number = 1; !is_name_unique && number <= MAX_CLIENTS; number++) {  // Something's really wrong when there're more names than clients
		is_name_unique = true;
		for (const NetworkClientInfo *ci : NetworkClientInfo::Iterate()) {
			if (ci->client_name == name) {
				/* Name already in use */
				is_name_unique = false;
				break;
			}
		}
		/* Check if it is the same as the server-name */
		const NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(ClientID::Server);
		if (ci != nullptr) {
			if (ci->client_name == name) is_name_unique = false; // name already in use
		}

		if (!is_name_unique) {
			/* Try a new name (<name> #1, <name> #2, and so on) */
			name = fmt::format("{} #{}", original_name, number);

			/* The constructed client name is larger than the limit,
			 * so... bail out as no valid name can be created. */
			if (name.size() >= NETWORK_CLIENT_NAME_LENGTH) return false;
		}
	}

	return is_name_unique;
}

/**
 * Change the client name of the given client
 * @param client_id the client to change the name of
 * @param new_name the new name for the client
 * @return true iff the name was changed
 */
bool NetworkServerChangeClientName(ClientID client_id, const std::string &new_name)
{
	/* Check if the name's already in use */
	for (NetworkClientInfo *ci : NetworkClientInfo::Iterate()) {
		if (ci->client_name == new_name) return false;
	}

	NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(client_id);
	if (ci == nullptr) return false;

	NetworkTextMessage(NetworkAction::ClientNameChange, CC_DEFAULT, true, ci->client_name, new_name);

	ci->client_name = new_name;

	NetworkUpdateClientInfo(client_id);
	return true;
}

/**
 * Handle the command-queue of a socket.
 * @param cs The socket to handle the queue for.
 */
static void NetworkHandleCommandQueue(NetworkClientSocket *cs)
{
	for (auto &cp : cs->outgoing_queue) cs->SendCommand(cp);
	cs->outgoing_queue.clear();
}

/**
 * This is called every tick if this is a _network_server
 * @param send_frame Whether to send the frame to the clients.
 */
/** A duel as the server keeps it (outside the state of the game): since when, where it began, whose connection is cut since when. */
struct ServerDuelWatch {
	uint64_t start_ms = 0;
	uint64_t stopped_ms = 0;        ///< its time stopped so long, while a connection was cut (not counted to WALKER_DUEL_LONGEST_MS)
	uint64_t last_ms = 0;           ///< when it was watched last
	uint32_t cell = UINT32_MAX;     ///< the pub's cell both were in as it began (its ring), UINT32_MAX in the world
	uint64_t cut_ms[2] = {0, 0};    ///< since when the connection of a / b is cut, till it is back (in the pub of the duel); 0 here
	int cuts[2] = {0, 0};           ///< how many times the connection of a / b was cut in this duel
	bool ended = false;             ///< CmdEndWalkerDuel() sent
	uint64_t clock_ms = 0;          ///< when its time was told last (CmdWalkerDuelClock()), 0 never
};
static std::map<std::pair<ClientID, ClientID>, ServerDuelWatch> _server_duels;

/**
 * A player of a duel back with a new client (WalkerDuelClientBack()): its watch kept, of the new client -- the cut
 * counted, the time it is gone still running till it is back where the duel is.
 */
void NetworkServerDuelClientBack(ClientID old, ClientID now)
{
	for (auto it = _server_duels.begin(); it != _server_duels.end();) {
		auto [a, b] = it->first;
		if (a != old && b != old) {
			++it;
			continue;
		}
		if (a == old) a = now;
		if (b == old) b = now;
		auto node = _server_duels.extract(it++);
		node.key() = {a, b};
		_server_duels.insert(std::move(node));
	}
}

/** Whether a player of a duel is connected (in the game). */
static bool DuelPlayerConnected(ClientID client)
{
	return client == ClientID::Server || NetworkClientInfo::GetByClientID(client) != nullptr;
}

/** Whether a connected player of a duel is where the duel is: anywhere for one begun out in the world, else in its pub. */
static bool DuelPlayerInRing(ClientID client, uint32_t cell)
{
	if (cell == UINT32_MAX) return true;
	const auto seen = _server_seen_walkers.find(client);
	return seen != _server_seen_walkers.end() && seen->second.cell == cell;
}

/**
 * The rules of the duels the server keeps (WALKER_DUEL_AWAY_MS, WALKER_DUEL_MOST_CUTS, WALKER_DUEL_LONGEST_MS): once a
 * second, every duel of _walker_meetings. Begun in a pub (the ring), who goes out of it loses at once; begun out in the
 * world, it goes on anywhere. Whose connection is cut has 60 s to be back (in the pub of the duel, if one), the duel's
 * time stopped meanwhile; past them, or cut the fifth time, it loses. At the time up the one of more health wins. Ended
 * by its command (CmdEndWalkerDuel()), the same on every computer.
 */
static void NetworkServerWatchDuels()
{
	static uint64_t last_ms = 0;
	const uint64_t now = ServerNowMs();
	if (now - last_ms < 1000) return;
	last_ms = now;
	std::erase_if(_server_duels, [](const auto &d) { return !WalkersInDuel(d.first.first, d.first.second); });
	for (const WalkerMeeting &m : _walker_meetings) {
		if (!m.duel) continue;
		auto [it, fresh] = _server_duels.try_emplace({m.a, m.b});
		ServerDuelWatch &dw = it->second;
		if (fresh) {
			dw.start_ms = now;
			dw.last_ms = now;
			const auto sa = _server_seen_walkers.find(m.a), sb = _server_seen_walkers.find(m.b);
			if (sa != _server_seen_walkers.end() && sb != _server_seen_walkers.end() && sa->second.cell == sb->second.cell && IsWalkerPubRulesCell(sa->second.cell)) dw.cell = sa->second.cell;
			Debug(net, 1, "Duel of clients #{} and #{} begun{}", m.a, m.b, dw.cell != UINT32_MAX ? " in a pub (the ring)" : "");
		}
		if (dw.ended) continue;
		/* Its time stopped while a connection is cut (since the last watch). */
		if (dw.cut_ms[0] != 0 || dw.cut_ms[1] != 0) dw.stopped_ms += now - dw.last_ms;
		dw.last_ms = now;
		const ClientID who[2] = {m.a, m.b};
		const bool was_cut[2] = {dw.cut_ms[0] != 0, dw.cut_ms[1] != 0};
		std::optional<uint8_t> end;
		bool too_long[2] = {false, false};
		bool left[2] = {false, false};
		bool cut_out[2] = {false, false};
		for (int i = 0; i < 2; i++) {
			if (!DuelPlayerConnected(who[i])) {
				/* The connection cut: counted once, its 60 s from now. */
				if (dw.cut_ms[i] == 0) {
					dw.cut_ms[i] = now;
					dw.cuts[i]++;
					Debug(net, 1, "Duel of clients #{} and #{}: the connection of #{} cut ({}.)", m.a, m.b, who[i], dw.cuts[i]);
					if (dw.cuts[i] >= WALKER_DUEL_MOST_CUTS) cut_out[i] = true;
				}
			} else if (dw.cut_ms[i] != 0) {
				/* Connected again: back once it is where the duel is (its walker heard of in the pub). */
				if (DuelPlayerInRing(who[i], dw.cell)) dw.cut_ms[i] = 0;
			} else if (!DuelPlayerInRing(who[i], dw.cell)) {
				/* Went out of the pub (E, or the view closed): it knows what it does. */
				left[i] = true;
			}
			if (dw.cut_ms[i] != 0 && now - dw.cut_ms[i] >= WALKER_DUEL_AWAY_MS) too_long[i] = true;
		}
		if (cut_out[0] || cut_out[1]) {
			end = cut_out[0] && cut_out[1] ? WALKER_DUEL_END_BOTH_AWAY : cut_out[0] ? WALKER_DUEL_END_A_CUTS : WALKER_DUEL_END_B_CUTS;
		} else if (left[0] || left[1]) {
			end = left[0] && left[1] ? WALKER_DUEL_END_BOTH_AWAY : left[0] ? WALKER_DUEL_END_A_LEFT : WALKER_DUEL_END_B_LEFT;
		} else if (too_long[0] && too_long[1]) {
			/* Both cut too long -- both gone, the same moment -- nobody wins. */
			end = WALKER_DUEL_END_BOTH_AWAY;
		} else if (too_long[0] || too_long[1]) {
			/* The other cut too, not yet so long: wait the moment it would be, a draw if it comes. */
			const int i = too_long[0] ? 0 : 1;
			if (dw.cut_ms[1 - i] == 0) end = i == 0 ? WALKER_DUEL_END_A_AWAY : WALKER_DUEL_END_B_AWAY;
		}
		if (!end.has_value() && now - dw.start_ms - dw.stopped_ms >= WALKER_DUEL_LONGEST_MS) end = WALKER_DUEL_END_TIME;
		/* Its time to the players (the panel of the duel): as it begins, at a cut or a return, every half a minute. */
		const bool changed = was_cut[0] != (dw.cut_ms[0] != 0) || was_cut[1] != (dw.cut_ms[1] != 0);
		if (!end.has_value() && (dw.clock_ms == 0 || changed || now - dw.clock_ms >= 30000)) {
			dw.clock_ms = now;
			const bool running = dw.cut_ms[0] == 0 && dw.cut_ms[1] == 0;
			Command<Commands::WalkerDuelClock>::Post(static_cast<uint32_t>(to_underlying(m.a)), static_cast<uint32_t>(to_underlying(m.b)),
					static_cast<uint32_t>(now - dw.start_ms - dw.stopped_ms), running, static_cast<uint8_t>(std::min(dw.cuts[0], 255)), static_cast<uint8_t>(std::min(dw.cuts[1], 255)));
		}
		if (end.has_value()) {
			dw.ended = true;
			Command<Commands::EndWalkerDuel>::Post(static_cast<uint32_t>(to_underlying(m.a)), static_cast<uint32_t>(to_underlying(m.b)), *end);
		}
	}
}

/*
 * Claude's guide (the player, 31. 12.: "jo udělej si pruvodce"): a walker of this server's own (ClientID::Server, a
 * spectator: the Zevl) moved from its console ('pruvodce'), to show a visitor about. Only the others' pictures have it,
 * as any player's walker; nothing of it is in the state of the game.
 */
struct ServerGuide {
	bool on = false;
	NetworkWalkerState st;
	ClientID follow = ClientID::Invalid; ///< walks after this one's walker
	ClientID look = ClientID::Invalid;   ///< standing, looks at this one
	bool going = false;                  ///< walks to (tx, ty)
	double tx = 0, ty = 0;
	NetworkWalkerAction gesture = NetworkWalkerAction::Stands;
	uint64_t gesture_until = 0;
	uint64_t sent_ms = 0;
};
static ServerGuide _guide;
static constexpr double GUIDE_WALK_MPS = 1.6;   ///< walking
static constexpr double GUIDE_RUN_MPS = 5.0;    ///< catching up with the one it follows
static constexpr double GUIDE_BEHIND_M = 1.8;   ///< follows this far behind
static constexpr double GUIDE_JUMP_M = 60.0;    ///< farther than this from the followed: put next to it

static uint64_t GuideNowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/** The guide put next to a walker heard, a little before it, looking at it. */
static void GuidePutBy(const NetworkWalkerState &o)
{
	_guide.st.x = o.x + std::cos(o.heading) * GUIDE_BEHIND_M * OBJECT_UNITS_PER_METRE;
	_guide.st.y = o.y + std::sin(o.heading) * GUIDE_BEHIND_M * OBJECT_UNITS_PER_METRE;
	_guide.st.x = std::clamp(_guide.st.x, 0.0, Map::SizeX() * TILE_SIZE - 1.0);
	_guide.st.y = std::clamp(_guide.st.y, 0.0, Map::SizeY() * TILE_SIZE - 1.0);
	_guide.st.z = o.z;
	_guide.st.cell = o.cell;
	_guide.st.heading = std::atan2(o.y - _guide.st.y, o.x - _guide.st.x);
}

/** The guide's walk, 8 times a second to everyone (NetworkServer_Tick()). */
static void NetworkServerWalkGuide()
{
	if (!_guide.on) return;
	const uint64_t now = GuideNowMs();
	if (now - _guide.sent_ms < NETWORK_WALKER_SEND_MS) return;
	const double dt = _guide.sent_ms == 0 ? 0 : std::min<double>(now - _guide.sent_ms, 1000) / 1000.0;
	_guide.sent_ms = now;
	const double ox = _guide.st.x, oy = _guide.st.y;
	double speed = GUIDE_WALK_MPS;
	if (_guide.follow != ClientID::Invalid) {
		const auto it = _server_seen_walkers.find(_guide.follow);
		if (it == _server_seen_walkers.end() || it->second.riding != UINT32_MAX) {
			_guide.going = false; // gone or in a vehicle: it waits
		} else {
			const NetworkWalkerState &o = it->second;
			const double d = std::hypot(o.x - _guide.st.x, o.y - _guide.st.y) / OBJECT_UNITS_PER_METRE;
			if (o.cell != _guide.st.cell || d > GUIDE_JUMP_M) {
				GuidePutBy(o); // into the pub with it, or far: beside it at once
				_guide.going = false;
			} else if (d > GUIDE_BEHIND_M) {
				_guide.tx = o.x + (_guide.st.x - o.x) * GUIDE_BEHIND_M / d;
				_guide.ty = o.y + (_guide.st.y - o.y) * GUIDE_BEHIND_M / d;
				_guide.going = d > GUIDE_BEHIND_M + 0.3;
				speed = d > 6 ? GUIDE_RUN_MPS : GUIDE_WALK_MPS;
				_guide.st.z = o.z;
			} else {
				_guide.going = false;
			}
			if (!_guide.going) _guide.st.heading = std::atan2(o.y - _guide.st.y, o.x - _guide.st.x);
		}
	}
	if (_guide.going) {
		const double dx = _guide.tx - _guide.st.x, dy = _guide.ty - _guide.st.y, d = std::hypot(dx, dy);
		const double step = speed * dt * OBJECT_UNITS_PER_METRE;
		if (d <= step || d < 1e-6) {
			_guide.st.x = _guide.tx; _guide.st.y = _guide.ty;
			if (_guide.follow == ClientID::Invalid) _guide.going = false;
		} else {
			_guide.st.x += dx / d * step; _guide.st.y += dy / d * step;
			_guide.st.heading = std::atan2(dy, dx);
		}
		if (_guide.st.cell == UINT32_MAX && _guide.follow == ClientID::Invalid) {
			_guide.st.z = GetSlopePixelZ(static_cast<int>(_guide.st.x), static_cast<int>(_guide.st.y));
		}
	} else if (_guide.follow == ClientID::Invalid && _guide.look != ClientID::Invalid) {
		const auto it = _server_seen_walkers.find(_guide.look);
		if (it != _server_seen_walkers.end()) _guide.st.heading = std::atan2(it->second.y - _guide.st.y, it->second.x - _guide.st.x);
	}
	const bool moved = std::hypot(_guide.st.x - ox, _guide.st.y - oy) > 0.02;
	const bool gesturing = _guide.gesture != NetworkWalkerAction::Stands && now < _guide.gesture_until;
	if (moved) {
		_guide.st.action = gesturing && _guide.gesture == NetworkWalkerAction::Smokes ? NetworkWalkerAction::WalksSmoking : NetworkWalkerAction::Walks;
	} else {
		_guide.st.action = gesturing ? _guide.gesture : NetworkWalkerAction::Stands;
	}
	NetworkServerSendWalker(ClientID::Server, &_guide.st);
}

/**
 * What a walker looks at (the player, 31. 12.: "koukni na co koukam a uvidiš o čem mluvime a nemusim dělat
 * screenshoty"): where it looks, the town nearest, the industries before its eyes (within 35 degrees, 40 tiles), the
 * nearest first.
 */
static std::string GuideLooksAt(const NetworkWalkerState &s)
{
	static const char *const sides[] = {"vychod", "jihovychod", "jih", "jihozapad", "zapad", "severozapad", "sever", "severovychod"};
	/* The world's x goes to the south-west of the map's picture, y to the south-east: as the game's compass shows it. */
	const double deg = std::fmod(s.heading * 180.0 / M_PI + 360.0, 360.0);
	std::string out = fmt::format("\n   diva se {:.0f} st. ({} na mape), dolu/nahoru {:.0f} st.", deg, sides[static_cast<int>((deg + 22.5) / 45.0) % 8], s.pitch * 180.0 / M_PI);
	if (s.cell != UINT32_MAX && IsWalkerIndustryCell(s.cell)) {
		if (const Industry *i = Industry::GetIfValid(s.cell); i != nullptr) out += fmt::format("\n   uvnitr: {}", GetString(STR_INDUSTRY_NAME, i->index));
		return out;
	}
	const TileIndex here = TileVirtXY(static_cast<int>(s.x), static_cast<int>(s.y));
	if (const Town *t = ClosestTownFromTile(here, UINT_MAX); t != nullptr) out += fmt::format("\n   mesto {} ({} poli)", GetString(STR_TOWN_NAME, t->index), DistanceManhattan(here, t->xy));
	std::vector<std::pair<double, std::string>> seen;
	for (const Industry *i : Industry::Iterate()) {
		const double cx = (TileX(i->location.tile) + i->location.w / 2.0) * TILE_SIZE, cy = (TileY(i->location.tile) + i->location.h / 2.0) * TILE_SIZE;
		const double d = std::hypot(cx - s.x, cy - s.y) / TILE_SIZE;
		if (d > 40) continue;
		const double off = std::abs(std::remainder(std::atan2(cy - s.y, cx - s.x) - s.heading, 2 * M_PI)) * 180.0 / M_PI;
		if (d > 2 && off > 35) continue;
		seen.emplace_back(d, fmt::format("{} ({:.0f} poli{})", GetString(STR_INDUSTRY_NAME, i->index), d, d > 2 ? fmt::format(", {:.0f} st. {}", off, std::remainder(std::atan2(cy - s.y, cx - s.x) - s.heading, 2 * M_PI) > 0 ? "vpravo" : "vlevo") : std::string(", tady")));
	}
	std::ranges::sort(seen);
	for (size_t k = 0; k < seen.size() && k < 4; k++) out += "\n   pred nim: " + seen[k].second;
	if (seen.empty()) out += "\n   pred nim zadny prumysl do 40 poli";
	return out;
}

/** A client named by its number ("10", "#10") or its name, nullptr none such. */
static const NetworkClientInfo *GuideClient(std::string_view who)
{
	std::string_view n = who;
	if (!n.empty() && n[0] == '#') n.remove_prefix(1);
	if (auto id = ParseInteger<uint32_t>(n); id.has_value()) {
		if (const NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(static_cast<ClientID>(*id)); ci != nullptr) return ci;
	}
	for (const NetworkClientInfo *ci : NetworkClientInfo::Iterate()) {
		if (ci->client_name == who) return ci;
	}
	return nullptr;
}

/**
 * The console's 'pruvodce' (console_cmds.cpp): what the guide does next, and where it and the players' walkers are.
 * @param argv the words after 'pruvodce'
 * @return what to print
 */
std::string NetworkServerGuide(std::span<const std::string_view> argv)
{
	const std::string_view what = argv.empty() ? std::string_view{} : argv[0];
	std::string out;
	auto where = [](const NetworkWalkerState &s) {
		std::string cell = s.cell == UINT32_MAX ? std::string{} : IsWalkerIndustryCell(s.cell) ? fmt::format(" v hospode/budove {}", s.cell) : std::string(" v domku");
		return fmt::format("pole {} {}{}{}", static_cast<int>(s.x) / TILE_SIZE, static_cast<int>(s.y) / TILE_SIZE, cell, s.riding != UINT32_MAX ? " ve vozidle" : "");
	};
	if (what == "k" || what == "za") {
		if (argv.size() < 2) return "pruvodce k|za <klient>";
		const NetworkClientInfo *ci = GuideClient(argv[1]);
		if (ci == nullptr) return "takovy klient tu neni";
		const auto it = _server_seen_walkers.find(ci->client_id);
		if (it == _server_seen_walkers.end()) return fmt::format("{} nema chodce (nechodi z oci)", ci->client_name);
		if (!_guide.on || _guide.st.cell != it->second.cell || std::hypot(it->second.x - _guide.st.x, it->second.y - _guide.st.y) > GUIDE_JUMP_M * OBJECT_UNITS_PER_METRE || what == "k") GuidePutBy(it->second);
		_guide.on = true;
		_guide.going = false;
		_guide.follow = what == "za" ? ci->client_id : ClientID::Invalid;
		_guide.look = ci->client_id;
		out = fmt::format("pruvodce {} {}", what == "za" ? "jde za" : "stoji u", ci->client_name);
	} else if (what == "jdi") {
		if (argv.size() < 3) return "pruvodce jdi <x> <y> (pole)";
		auto x = ParseInteger<uint32_t>(argv[1]), y = ParseInteger<uint32_t>(argv[2]);
		if (!x.has_value() || !y.has_value() || *x >= Map::SizeX() || *y >= Map::SizeY()) return "spatne pole";
		_guide.tx = (*x + 0.5) * TILE_SIZE; _guide.ty = (*y + 0.5) * TILE_SIZE;
		if (!_guide.on || _guide.st.cell != UINT32_MAX) {
			_guide.st = {};
			_guide.st.x = _guide.tx; _guide.st.y = _guide.ty;
			_guide.st.z = GetSlopePixelZ(static_cast<int>(_guide.tx), static_cast<int>(_guide.ty));
		}
		_guide.on = true;
		_guide.follow = ClientID::Invalid;
		_guide.going = true;
		out = fmt::format("pruvodce jde na pole {} {}", *x, *y);
	} else if (what == "stuj") {
		_guide.follow = ClientID::Invalid;
		_guide.going = false;
		out = "pruvodce stoji";
	} else if (what == "gesto") {
		const std::string_view g = argv.size() < 2 ? std::string_view{} : argv[1];
		if (g == "mava") { _guide.gesture = NetworkWalkerAction::Waves; _guide.gesture_until = GuideNowMs() + 20000; }
		else if (g == "ruka") { _guide.gesture = NetworkWalkerAction::Handshake; _guide.gesture_until = GuideNowMs() + 10000; }
		else if (g == "kouri") { _guide.gesture = NetworkWalkerAction::Smokes; _guide.gesture_until = UINT64_MAX; }
		else if (g == "nic") { _guide.gesture = NetworkWalkerAction::Stands; }
		else return "pruvodce gesto mava|ruka|kouri|nic";
		out = fmt::format("gesto {}", g);
	} else if (what == "pryc") {
		if (_guide.on) NetworkServerSendWalker(ClientID::Server, nullptr);
		_guide = {};
		out = "pruvodce odesel";
	} else if (!what.empty()) {
		return "pruvodce [k|za <klient>] [jdi <x> <y>] [stuj] [gesto mava|ruka|kouri|nic] [pryc]";
	}
	if (!out.empty()) out += "\n";
	out += _guide.on ? fmt::format("pruvodce: {}{}", where(_guide.st), _guide.follow != ClientID::Invalid ? " (jde za hracem)" : _guide.going ? " (jde)" : "") : std::string("pruvodce: neni venku");
	for (const auto &[id, s] : _server_seen_walkers) {
		if (id == ClientID::Server) continue;
		const NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(id);
		out += fmt::format("\n#{} {}: {}", to_underlying(id), ci != nullptr ? ci->client_name : std::string("?"), where(s));
		if (_guide.on && s.cell == _guide.st.cell) out += fmt::format(", od pruvodce {:.0f} m", std::hypot(s.x - _guide.st.x, s.y - _guide.st.y) / OBJECT_UNITS_PER_METRE);
		out += GuideLooksAt(s);
	}
	return out;
}

void NetworkServer_Tick(bool send_frame)
{
	NetworkServerWatchDuels();
	NetworkServerWatchStakes();
	NetworkServerWalkGuide();

#ifndef ENABLE_NETWORK_SYNC_EVERY_FRAME
	bool send_sync = false;
#endif

#ifndef ENABLE_NETWORK_SYNC_EVERY_FRAME
	if (_frame_counter >= _last_sync_frame + _settings_client.network.sync_freq) {
		_last_sync_frame = _frame_counter;
		send_sync = true;
	}
#endif

	/* Now we are done with the frame, inform the clients that they can
	 *  do their frame! */
	for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
		/* We allow a number of bytes per frame, but only to the burst amount
		 * to be available for packet receiving at any particular time. */
		cs->receive_limit = std::min<size_t>(cs->receive_limit + _settings_client.network.bytes_per_frame,
				_settings_client.network.bytes_per_frame_burst);

		/* Check if the speed of the client is what we can expect from a client */
		uint lag = NetworkCalculateLag(cs);
		switch (cs->status) {
			case NetworkClientSocket::ClientStatus::Active:
				if (lag > _settings_client.network.max_lag_time) {
					/* Client did still not report in within the specified limit. */

					if (cs->last_packet + std::chrono::milliseconds(lag * MILLISECONDS_PER_TICK) > std::chrono::steady_clock::now()) {
						/* A packet was received in the last three game days, so the client is likely lagging behind. */
						IConsolePrint(CC_WARNING, "Client #{} (IP: {}) is dropped because the client's game state is more than {} ticks behind.", cs->client_id, cs->GetClientIP(), lag);
					} else {
						/* No packet was received in the last three game days; sounds like a lost connection. */
						IConsolePrint(CC_WARNING, "Client #{} (IP: {}) is dropped because the client did not respond for more than {} ticks.", cs->client_id, cs->GetClientIP(), lag);
					}
					cs->SendError(NetworkErrorCode::TimeoutComputer);
					continue;
				}

				/* Report once per time we detect the lag, and only when we
				 * received a packet in the last 2 seconds. If we
				 * did not receive a packet, then the client is not just
				 * slow, but the connection is likely severed. Mentioning
				 * frame_freq is not useful in this case. */
				if (lag > (uint)Ticks::DAY_TICKS && cs->lag_test == 0 && cs->last_packet + std::chrono::seconds(2) > std::chrono::steady_clock::now()) {
					IConsolePrint(CC_WARNING, "[{}] Client #{} is slow, try increasing [network.]frame_freq to a higher value!", _frame_counter, cs->client_id);
					cs->lag_test = 1;
				}

				if (cs->last_frame_server - cs->last_token_frame >= _settings_client.network.max_lag_time) {
					/* This is a bad client! It didn't send the right token back within time. */
					IConsolePrint(CC_WARNING, "Client #{} (IP: {}) is dropped because it fails to send valid acks.", cs->client_id, cs->GetClientIP());
					cs->SendError(NetworkErrorCode::TimeoutComputer);
					continue;
				}
				break;

			case NetworkClientSocket::ClientStatus::Inactive:
			case NetworkClientSocket::ClientStatus::Identify:
			case NetworkClientSocket::ClientStatus::NewGRFsCheck:
			case NetworkClientSocket::ClientStatus::Authorized:
				/* NewGRF check and authorized states should be handled almost instantly.
				 * So give them some lee-way, likewise for the query with inactive. */
				if (lag > _settings_client.network.max_init_time) {
					IConsolePrint(CC_WARNING, "Client #{} (IP: {}) is dropped because it took longer than {} ticks to start the joining process.", cs->client_id, cs->GetClientIP(), _settings_client.network.max_init_time);
					cs->SendError(NetworkErrorCode::TimeoutComputer);
					continue;
				}
				break;

			case NetworkClientSocket::ClientStatus::MapWait:
				/* Send every two seconds a packet to the client, to make sure
				 * it knows the server is still there; just someone else is
				 * still receiving the map. */
				if (std::chrono::steady_clock::now() > cs->last_packet + std::chrono::seconds(2)) {
					cs->SendWait();
					/* We need to reset the timer, as otherwise we will be
					 * spamming the client. Strictly speaking this variable
					 * tracks when we last received a packet from the client,
					 * but as it is waiting, it will not send us any till we
					 * start sending them data. */
					cs->last_packet = std::chrono::steady_clock::now();
				}
				break;

			case NetworkClientSocket::ClientStatus::Map:
				/* Downloading the map... this is the amount of time since starting the saving. */
				if (lag > _settings_client.network.max_download_time) {
					IConsolePrint(CC_WARNING, "Client #{} (IP: {}) is dropped because it took longer than {} ticks to download the map.", cs->client_id, cs->GetClientIP(), _settings_client.network.max_download_time);
					cs->SendError(NetworkErrorCode::TimeoutMap);
					continue;
				}
				break;

			case NetworkClientSocket::ClientStatus::DoneMap:
			case NetworkClientSocket::ClientStatus::PreActive:
				/* The map has been sent, so this is for loading the map and syncing up. */
				if (lag > _settings_client.network.max_join_time) {
					IConsolePrint(CC_WARNING, "Client #{} (IP: {}) is dropped because it took longer than {} ticks to join.", cs->client_id, cs->GetClientIP(), _settings_client.network.max_join_time);
					cs->SendError(NetworkErrorCode::TimeoutJoin);
					continue;
				}
				break;

			case NetworkClientSocket::ClientStatus::AuthGame:
				/* These don't block? */
				if (lag > _settings_client.network.max_password_time) {
					IConsolePrint(CC_WARNING, "Client #{} (IP: {}) is dropped because it took longer than {} ticks to enter the password.", cs->client_id, cs->GetClientIP(), _settings_client.network.max_password_time);
					cs->SendError(NetworkErrorCode::TimeoutPassword);
					continue;
				}
				break;

			case NetworkClientSocket::ClientStatus::End:
				/* Bad server/code. */
				NOT_REACHED();
		}

		if (cs->status >= NetworkClientSocket::ClientStatus::PreActive) {
			/* Check if we can send command, and if we have anything in the queue */
			NetworkHandleCommandQueue(cs);

			/* Send an updated _frame_counter_max to the client */
			if (send_frame) cs->SendFrame();

#ifndef ENABLE_NETWORK_SYNC_EVERY_FRAME
			/* Send a sync-check packet */
			if (send_sync) cs->SendSync();
#endif
		}
	}
}

/** Helper function to restart the map. */
static void NetworkRestartMap()
{
	_settings_newgame.game_creation.generation_seed = GENERATE_NEW_SEED;
	switch (_file_to_saveload.ftype.abstract) {
		case AbstractFileType::Savegame:
		case AbstractFileType::Scenario:
			_switch_mode = SwitchMode::LoadGame;
			break;

		case AbstractFileType::Heightmap:
			_switch_mode = SwitchMode::StartHeightmap;
			break;

		default:
			_switch_mode = SwitchMode::NewGame;
	}
}

/** Timer to restart a network server automatically based on real-time hours played. Initialized at zero to disable until settings are loaded. */
static IntervalTimer<TimerGameRealtime> _network_restart_map_timer({std::chrono::hours::zero(), TimerGameRealtime::Trigger::Unpaused}, [](auto)
{
	if (!_network_server) return;

	/* If setting is 0, this feature is disabled. */
	if (_settings_client.network.restart_hours == 0) return;

	Debug(net, 3, "Auto-restarting map: {} hours played", _settings_client.network.restart_hours);
	NetworkRestartMap();
});

/**
 * Reset the automatic network restart time interval.
 * @param reset Whether to reset the timer to zero.
 */
void ChangeNetworkRestartTime(bool reset)
{
	if (!_network_server) return;

	_network_restart_map_timer.SetInterval({ std::chrono::hours(_settings_client.network.restart_hours), TimerGameRealtime::Trigger::Unpaused }, reset);
}

/** Check if we want to restart the map based on the year. */
static void NetworkCheckRestartMapYear()
{
	/* If setting is 0, this feature is disabled. */
	if (_settings_client.network.restart_game_year == 0) return;

	if (TimerGameCalendar::year >= _settings_client.network.restart_game_year) {
		Debug(net, 3, "Auto-restarting map: year {} reached", TimerGameCalendar::year);
		NetworkRestartMap();
	}
}

/** Calendar yearly "callback". Called whenever the calendar year changes. */
static const IntervalTimer<TimerGameCalendar> _calendar_network_yearly({ TimerGameCalendar::Trigger::Year, TimerGameCalendar::Priority::None }, [](auto) {
	if (!_network_server) return;

	NetworkCheckRestartMapYear();
});

/** Economy yearly "callback". Called whenever the economy year changes. */
static const IntervalTimer<TimerGameEconomy> _economy_network_yearly({TimerGameEconomy::Trigger::Year, TimerGameEconomy::Priority::None}, [](auto)
{
	if (!_network_server) return;

	NetworkAdminUpdate(AdminUpdateFrequency::Annually);
});

/** Quarterly "callback". Called whenever the economy quarter changes. */
static const IntervalTimer<TimerGameEconomy> _network_quarterly({TimerGameEconomy::Trigger::Quarter, TimerGameEconomy::Priority::None}, [](auto)
{
	if (!_network_server) return;

	NetworkAutoCleanCompanies();
	NetworkAdminUpdate(AdminUpdateFrequency::Quarterly);
});

/** Economy monthly "callback". Called whenever the economy month changes. */
static const IntervalTimer<TimerGameEconomy> _network_monthly({TimerGameEconomy::Trigger::Month, TimerGameEconomy::Priority::None}, [](auto)
{
	if (!_network_server) return;

	NetworkAutoCleanCompanies();
	NetworkAdminUpdate(AdminUpdateFrequency::Monthly);
});

/** Economy weekly "callback". Called whenever the economy week changes. */
static const IntervalTimer<TimerGameEconomy> _network_weekly({TimerGameEconomy::Trigger::Week, TimerGameEconomy::Priority::None}, [](auto)
{
	if (!_network_server) return;

	NetworkAdminUpdate(AdminUpdateFrequency::Weekly);
});

/** Daily "callback". Called whenever the economy date changes. */
static const IntervalTimer<TimerGameEconomy> _economy_network_daily({TimerGameEconomy::Trigger::Day, TimerGameEconomy::Priority::None}, [](auto)
{
	if (!_network_server) return;

	NetworkAdminUpdate(AdminUpdateFrequency::Daily);
});

/**
 * Get the IP address/hostname of the connected client.
 * @return The IP address.
 */
std::string_view ServerNetworkGameSocketHandler::GetClientIP()
{
	return this->client_address.GetHostname();
}

/** Show the status message of all clients on the console. */
void NetworkServerShowStatusToConsole()
{
	static const EnumIndexArray<std::string_view, NetworkClientSocket::ClientStatus, NetworkClientSocket::ClientStatus::End> stat_str = {
		"inactive",
		"authorizing",
		"identifying client",
		"checking NewGRFs",
		"authorized",
		"waiting",
		"loading map",
		"map done",
		"ready",
		"active"
	};

	for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
		NetworkClientInfo *ci = cs->GetInfo();
		if (ci == nullptr) continue;
		uint lag = NetworkCalculateLag(cs);

		std::string_view status = (to_underlying(cs->status) < std::size(stat_str) ? stat_str[cs->status] : "unknown");
		IConsolePrint(CC_INFO, "Client #{}  name: '{}'  status: '{}'  frame-lag: {}  company: {}  IP: {}",
			cs->client_id, ci->client_name, status, lag,
			ci->client_playas + (Company::IsValidID(ci->client_playas) ? 1 : 0),
			cs->GetClientIP());
	}
}

/**
 * Send Config Update
 */
void NetworkServerSendConfigUpdate()
{
	for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
		if (cs->status >= NetworkClientSocket::ClientStatus::PreActive) cs->SendConfigUpdate();
	}
}

/** Update the server's NetworkServerGameInfo due to changes in settings. */
void NetworkServerUpdateGameInfo()
{
	if (_network_server) FillStaticNetworkServerGameInfo();
}

/*
 * Invite keys (the player, 26. 12.: "pozvankovy klic to jo. dame ho do okna firmy jak je barva firmy a jmeno firmy",
 * "znaky normalni, zadny zvlastni znaky, to radsi delsi kod 8 znaku", "zada ho do okna te firmy, tam kde jeden generuje
 * tak v tom okne druhy zadava"). Kept by the server alone, out of the game state: no command, so nothing to desync, and
 * no other client ever sees a key.
 */
/** The letters of a key: no I, L, O, 0 or 1, that are easily mistaken for each other. */
static constexpr std::string_view INVITE_ALPHABET = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
static constexpr size_t INVITE_LENGTH = 8;
/** Wrong keys a client may give before it is refused for the rest of its connection. */
static constexpr int INVITE_WRONG_MAX = 10;
static std::map<CompanyID, std::string> _company_invite_keys;
static std::map<ClientID, int> _company_invite_wrong;

/** Tell the client of the invite, to it alone (not through NetworkServerSendChat(): the server would write it in its log). */
static void InviteReply(ClientID to, std::string_view text)
{
	if (to == ClientID::Server) {
		NetworkShowInviteMessage(text);
		return;
	}
	for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
		if (cs->client_id == to && cs->status >= ServerNetworkGameSocketHandler::ClientStatus::Authorized) {
			cs->SendChat(NetworkAction::ServerMessage, ClientID::Server, false, fmt::format("{} {}", NETWORK_INVITE_PREFIX, text), 0);
			break;
		}
	}
}

/** The key as typed, its letters only, upper case. */
static std::string NormaliseInviteKey(std::string_view typed)
{
	std::string key;
	for (char ch : typed) {
		if (ch >= 'a' && ch <= 'z') ch = ch - 'a' + 'A';
		if (INVITE_ALPHABET.find(ch) != std::string_view::npos) key += ch;
	}
	return key;
}

/**
 * A client's chat line to the server about an invite: "#pozvanka nova" makes a key to the company it plays (a new key
 * replaces the old one), "#pozvanka <company number> <key>" gives it: right, the client goes on the company's list and
 * into the company, and the key is used up.
 */
void NetworkServerHandleInvite(ClientID from, std::string_view msg)
{
	NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(from);
	if (ci == nullptr) return;
	std::string_view rest = msg.substr(NETWORK_INVITE_PREFIX.size());
	while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);

	if (rest == "nova") {
		const Company *c = Company::GetIfValid(ci->client_playas);
		if (c == nullptr) {
			InviteReply(from, "Pozvanku muze dat jen hrac firmy.");
			return;
		}
		std::array<uint8_t, INVITE_LENGTH> bytes;
		RandomBytesWithFallback(bytes);
		std::string key;
		for (uint8_t b : bytes) key += INVITE_ALPHABET[b % INVITE_ALPHABET.size()];
		_company_invite_keys[c->index] = key;
		InviteReply(from, fmt::format("Pozvanka do firmy {}: {} {} (plati jednou, dalsi pozvanka ji zrusi)", GetString(STR_COMPANY_NAME, c->index), key.substr(0, 4), key.substr(4)));
		return;
	}

	auto space = rest.find(' ');
	auto number = ParseInteger<uint32_t>(rest.substr(0, space));
	if (space == std::string_view::npos || !number.has_value() || *number == 0) return;
	const CompanyID company = static_cast<CompanyID>(*number - 1);
	const Company *c = Company::GetIfValid(company);
	if (c == nullptr || c->is_ai) return;

	int &wrong = _company_invite_wrong[from];
	if (wrong >= INVITE_WRONG_MAX) {
		InviteReply(from, "Prilis mnoho spatnych pozvanek, zkus to po novem pripojeni.");
		return;
	}
	auto it = _company_invite_keys.find(company);
	if (it == _company_invite_keys.end() || it->second != NormaliseInviteKey(rest.substr(space + 1))) {
		wrong++;
		InviteReply(from, "Pozvanka neplati. Zkontroluj ji, nebo si rekni o novou.");
		return;
	}
	_company_invite_keys.erase(it);
	_company_invite_wrong.erase(from);
	if (!ci->public_key.empty()) Command<Commands::CompanyAllowListControl>::SendNet(STR_NULL, company, CompanyAllowListCtrlAction::AddKey, ci->public_key);
	InviteReply(from, fmt::format("Pozvanka plati, vitej ve firme {}.", GetString(STR_COMPANY_NAME, company)));
	NetworkServerDoMove(from, company);
}

/**
 * Handle the tid-bits of moving a client from one company to another.
 * @param client_id id of the client we want to move.
 * @param company_id id of the company we want to move the client to.
 */
void NetworkServerDoMove(ClientID client_id, CompanyID company_id)
{
	/* Only allow non-dedicated servers and normal clients to be moved */
	if (client_id == ClientID::Server && _network_dedicated) return;

	NetworkClientInfo *ci = NetworkClientInfo::GetByClientID(client_id);
	assert(ci != nullptr);

	/* No need to waste network resources if the client is in the company already! */
	if (ci->client_playas == company_id) return;

	ci->client_playas = company_id;

	if (client_id == ClientID::Server) {
		SetLocalCompany(company_id);
	} else {
		NetworkClientSocket *cs = NetworkClientSocket::GetByClientID(client_id);
		/* When the company isn't authorized we can't move them yet. */
		if (cs->status < NetworkClientSocket::ClientStatus::Authorized) return;
		cs->SendMove(client_id, company_id);
	}

	/* Announce the client's move. */
	NetworkUpdateClientInfo(client_id);

	if (company_id == COMPANY_SPECTATOR) {
		/* The client has joined spectators. */
		NetworkServerSendChat(NetworkAction::CompanySpectator, NetworkChatDestinationType::Broadcast, 0, "", client_id);
	} else {
		/* The client has joined another company. */
		std::string company_name = GetString(STR_COMPANY_NAME, company_id);
		NetworkServerSendChat(NetworkAction::CompanyJoin, NetworkChatDestinationType::Broadcast, 0, company_name, client_id);
	}

	InvalidateWindowData(WindowClass::NetworkClientList, 0);
}

/**
 * Send an rcon reply to the client.
 * @param client_id The identifier of the client.
 * @param colour_code The colour of the text.
 * @param string The actual reply.
 */
void NetworkServerSendRcon(ClientID client_id, ExtendedTextColour colour_code, std::string_view string)
{
	NetworkClientSocket::GetByClientID(client_id)->SendRConResult(colour_code.ToNetwork(), string);
}

/**
 * Kick a single client.
 * @param client_id The client to kick.
 * @param reason In case of kicking a client, specifies the reason for kicking the client.
 */
void NetworkServerKickClient(ClientID client_id, std::string_view reason)
{
	if (client_id == ClientID::Server) return;
	NetworkClientSocket::GetByClientID(client_id)->SendError(NetworkErrorCode::Kicked, reason);
}

/**
 * Ban, or kick, everyone joined from the given client's IP.
 * @param client_id The client to check for.
 * @param ban Whether to ban or kick.
 * @param reason In case of kicking a client, specifies the reason for kicking the client.
 * @return The number of clients that were kicked.
 */
uint NetworkServerKickOrBanIP(ClientID client_id, bool ban, std::string_view reason)
{
	return NetworkServerKickOrBanIP(NetworkClientSocket::GetByClientID(client_id)->GetClientIP(), ban, reason);
}

/**
 * Kick or ban someone based on an IP address.
 * @param ip The IP address/range to ban/kick.
 * @param ban Whether to ban or just kick.
 * @param reason In case of kicking a client, specifies the reason for kicking the client.
 * @return The number of clients that were kicked.
 */
uint NetworkServerKickOrBanIP(std::string_view ip, bool ban, std::string_view reason)
{
	/* Add address to ban-list */
	if (ban) {
		bool contains = false;
		for (const auto &iter : _network_ban_list) {
			if (iter == ip) {
				contains = true;
				break;
			}
		}
		if (!contains) _network_ban_list.emplace_back(ip);
	}

	uint n = 0;

	/* There can be multiple clients with the same IP, kick them all but don't kill the server,
	 * or the client doing the rcon. The latter can't be kicked because kicking frees closes
	 * and subsequently free the connection related instances, which we would be reading from
	 * and writing to after returning. So we would read or write data from freed memory up till
	 * the segfault triggers. */
	for (NetworkClientSocket *cs : NetworkClientSocket::Iterate()) {
		if (cs->client_id == ClientID::Server) continue;
		if (cs->client_id == _redirect_console_to_client) continue;
		if (cs->client_address.IsInNetmask(ip)) {
			NetworkServerKickClient(cs->client_id, reason);
			n++;
		}
	}

	return n;
}

/**
 * Check whether a particular company has clients.
 * @param company The company to check.
 * @return True if at least one client is joined to the company.
 */
bool NetworkCompanyHasClients(CompanyID company)
{
	for (const NetworkClientInfo *ci : NetworkClientInfo::Iterate()) {
		if (ci->client_playas == company) return true;
	}
	return false;
}


/**
 * Get the name of the client, if the user did not send it yet, Client ID is used.
 * @return The name of a the client.
 */
std::string ServerNetworkGameSocketHandler::GetClientName() const
{
	const NetworkClientInfo *ci = this->GetInfo();
	if (ci != nullptr && !ci->client_name.empty()) return ci->client_name;

	return fmt::format("Client #{}", this->client_id);
}

/**
 * Print all the clients to the console
 */
void NetworkPrintClients()
{
	for (NetworkClientInfo *ci : NetworkClientInfo::Iterate()) {
		if (_network_server) {
			IConsolePrint(CC_INFO, "Client #{}  name: '{}'  company: {}  IP: {}",
					ci->client_id,
					ci->client_name,
					ci->client_playas + (Company::IsValidID(ci->client_playas) ? 1 : 0),
					ci->client_id == ClientID::Server ? "server" : NetworkClientSocket::GetByClientID(ci->client_id)->GetClientIP());
		} else {
			IConsolePrint(CC_INFO, "Client #{}  name: '{}'  company: {}",
					ci->client_id,
					ci->client_name,
					ci->client_playas + (Company::IsValidID(ci->client_playas) ? 1 : 0));
		}
	}
}

/**
 * Get the public key of the client with the given id.
 * @param client_id The id of the client.
 * @return View of the public key, which is empty when the client does not exist.
 */
std::string_view NetworkGetPublicKeyOfClient(ClientID client_id)
{
	auto socket = NetworkClientSocket::GetByClientID(client_id);
	return socket == nullptr ? "" : socket->GetPeerPublicKey();
}


/**
 * Perform all the server specific administration of a new company.
 * @param c  The newly created company; can't be nullptr.
 * @param ci The client information of the client that made the company; can be nullptr.
 */
void NetworkServerNewCompany(const Company *c, NetworkClientInfo *ci)
{
	assert(c != nullptr);

	if (!_network_server) return;

	if (ci != nullptr) {
		/* ci is nullptr when replaying, or for AIs. In neither case there is a client. */
		ci->client_playas = c->index;
		NetworkUpdateClientInfo(ci->client_id);

		/*
		 * This function is called from a command, but is only called for the server.
		 * The client information is managed out-of-band from the commands, so to not have a
		 * different state/president/company name in the different clients, we need to
		 * circumvent the normal ::Post logic and go directly to sending the command.
		 */
		Command<Commands::CompanyAllowListControl>::SendNet(STR_NULL, c->index, CompanyAllowListCtrlAction::AddKey, ci->public_key);
		Command<Commands::RenamePresident>::SendNet(STR_NULL, c->index, ci->client_name);

		NetworkServerSendChat(NetworkAction::CompanyNew, NetworkChatDestinationType::Broadcast, 0, "", ci->client_id, c->index + 1);
	}
}
