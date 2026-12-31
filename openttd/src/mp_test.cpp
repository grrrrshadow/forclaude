/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file mp_test.cpp The test of a network game (the player, 25. 12.: "Připojí se dva klienti a běží hra aspoň hodinu bez
 * rozsynchronizování? Zkus i 3D chození, posun, auta na vlacích, houby a výběr Houba coinu"): the console command
 * 'mptest', allowed in a network game because it changes the game only by the commands of the network, as the
 * player's clicks do -- the walker's, the vehicles'. And the fingerprint of the game's state at the same ticks on every
 * computer ('mptest otisk'), to be compared between the logs of the server and of the clients.
 */

#include "stdafx.h"
#include "console_func.h"
#include "console_internal.h"
#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "map_func.h"
#include "vehicle_base.h"
#include "train.h"
#include "vehicle_cmd.h"
#include "train_cmd.h"
#include "road_cmd.h"
#include "road_map.h"

bool FirstPersonWalkerAt(double &x, double &y);
enum class NetworkWalkerAction : uint8_t;
void FirstPersonGesture(NetworkWalkerAction g);
std::string RigWalkerMeetClick(ClientID other, std::string_view what);
void ShowWalkerInventoryWindow();
std::string RigRide(const Vehicle *v);
std::string RigRideOut();
const Vehicle *RigRiding();
std::string RigWalkerInventoryScroll(int pos);
#include "depot_map.h"
#include "engine_base.h"
#include "engine_func.h"
#include "tile_map.h"
#include "slope_func.h"
#include "core/string_consumer.hpp"
#include "walker_cmd.h"
#include "walker_inventory.h"
#include "three_d_animals.h"
#include "houba_coin.h"
#include "network/network.h"
#include "core/random_func.hpp"
#include "timer/timer.h"
#include "timer/timer_game_tick.h"
#include "timer/timer_window.h"
#include "3rdparty/md5/md5.h"
#include "string_func.h"
#include "strings_func.h"
#include "debug.h"
#include "fileio_func.h"
#include "network/network_func.h"

#include "table/strings.h"

#include "network/network_walkers.h"
#include "screenshot.h"
#include "window_func.h"
#include "gfx_func.h"
#include "rail_sharing_gui.h"
#include "company_gui.h"
#include "three_d.h"
#include "walker_robot.h"
#include "walker_duel.h"
#include "viewport_func.h"
#include "settings_type.h"
#include <filesystem>
#include "safeguards.h"

std::string RigWalkerDuelLog(); // walker_duel_gui.cpp

std::string DescribeChurchNurses();
void RigFirstPersonFace(double degrees);
void RigFirstPersonPut(double x, double y);
std::string RigFirstPersonWeapon(int key, int draw_ms, int steps);
std::string RigFirstPersonAttack();
std::string DescribeThreeDDragons();
bool NetworkCreaturesHere();
std::string DescribeThreeDAnimalIds();
std::string DescribeThreeDWitches();
bool SendThreeDDragon(std::string_view kind, double x, double y);
void RigFirstPersonWalk(int steps, int ahead, int aside, int turn, double pitch);

extern std::string RigFirstPersonToMushroom(bool pick);
extern bool FirstPersonWalkerAt(double &x, double &y);
extern double FirstPersonWalkerHeading();
extern void ShowFirstPersonWindowAt(TileIndex tile, std::optional<Point> fract);
void RigFirstPersonRobotWalk(int steps, int ahead);
void RigFirstPersonE();
void ToggleNight();
std::string RigWalkerStake(ClientID other);
bool RigWalkerStakeCancel(ClientID other);
bool RigWalkerStakePay(ClientID other);

std::string RigFirstPersonCell(std::string_view what, double a, double b, double c);

namespace {

/**
 * A console command of 'mptest za' / 'mptest opakuj': in so many ticks of the game, every so often again (0 once).
 * Counted down by the ticks the game runs, not by its counter: a client plans its own on connecting (on_client.scr),
 * before it has the server's map and the server's count.
 */
struct Planned {
	uint64_t left;
	uint64_t every;
	std::string cmd;
};
std::vector<Planned> _planned;
std::vector<std::string> _due; ///< the commands due, to be run out of the game's loop (_mptest_run_timer)
uint64_t _fingerprint_every = 0; ///< 'mptest otisk': every so many ticks, 0 never

/** The fingerprint of the game's state: the map, the vehicles, the companies and their walkers, the mushrooms picked. */
std::string StateFingerprint()
{
	Md5 md5;
	auto add = [&md5](const auto &v) { md5.Append(&v, sizeof(v)); };
	for (uint i = 0; i < Map::Size(); i++) {
		Tile t(TileIndex{i});
		add(t.type()); add(t.height()); add(t.m1()); add(t.m2()); add(t.m3()); add(t.m4()); add(t.m5()); add(t.m6()); add(t.m7()); add(t.m8());
	}
	size_t vehicles = 0;
	for (const Vehicle *v : Vehicle::Iterate()) {
		vehicles++;
		add(v->index); add(v->type); add(v->tile); add(v->x_pos); add(v->y_pos); add(v->z_pos); add(v->direction);
		add(v->cur_speed); add(v->progress); add(v->breakdown_ctr); add(v->vehstatus); add(v->cargo_type);
		const uint cargo = v->cargo.StoredCount();
		add(cargo);
		if (v->type == VehicleType::Train) {
			const Train *t = Train::From(v);
			add(t->track); add(t->gcache.cached_veh_length);
		}
	}
	for (const Company *c : Company::Iterate()) {
		add(c->index); add(c->money); add(c->houba_coin_k_vyberu);
	}
	/* The players' own walkers (PlayerWalker), who plays which too. */
	for (const PlayerWalker &w : _player_walkers) {
		md5.Append(w.name.data(), w.name.size());
		add(w.walker_health); add(to_underlying(w.client));
		md5.Append(w.walker_items.data(), sizeof(w.walker_items));
	}

	for (const auto &[key, tick] : ThreeDMushroomsPicked()) { add(key); add(tick); }
	for (const WalkerPlant &p : _walker_plants) { add(p.x); add(p.y); add(p.planted_tick); }
	for (const WalkerTent &t : _walker_tents) { add(t.tile); add(t.facing); add(t.item); }
	add(_random.state);
	MD5Hash digest;
	md5.Finish(digest);
	return fmt::format("{} (vozidel {})", FormatArrayAsHex(digest).substr(0, 16), vehicles);
}

const IntervalTimer<TimerGameTick> _mptest_timer({TimerGameTick::Priority::None, 1}, [](auto) {
	const uint64_t now = TimerGameTick::counter;
	if (_fingerprint_every != 0 && now % _fingerprint_every == 0) {
		Debug(net, 0, "MPOTISK tik {} {}", now, StateFingerprint());
	}
	for (auto it = _planned.begin(); it != _planned.end();) {
		if (--it->left > 0) {
			++it;
			continue;
		}
		_due.push_back(it->cmd);
		if (it->every == 0) {
			it = _planned.erase(it);
		} else {
			it->left = it->every;
			++it;
		}
	}
});

/* Run where the player's clicks run, out of the game's loop: in it the current company is not the player's (the tile
 * loop's), and a command posted there is the wrong company's -- refused. */
const IntervalTimer<TimerWindow> _mptest_run_timer(std::chrono::milliseconds(30), [](auto) {
	std::vector<std::string> due = std::move(_due);
	_due.clear();
	for (const std::string &cmd : due) IConsoleCmdExec(cmd);
});

std::string Rest(std::span<std::string_view> argv, size_t from)
{
	std::string cmd;
	for (size_t i = from; i < argv.size(); i++) {
		if (!cmd.empty()) cmd += ' ';
		cmd += argv[i];
	}
	return cmd;
}

/** A primary vehicle of the local company, picked by the interface's random numbers; nullptr none. */
const Vehicle *SomeOwnVehicle()
{
	std::vector<const Vehicle *> own;
	for (const Vehicle *v : Vehicle::Iterate()) {
		if (v->IsPrimaryVehicle() && v->owner == _local_company && !v->vehstatus.Test(VehState::Crashed)) own.push_back(v);
	}
	return own.empty() ? nullptr : own[InteractiveRandomRange(static_cast<uint32_t>(own.size()))];
}

/** Said on the console and into the log (the test's logs of the server and the clients compared). */
template <typename... Args>
void Say(fmt::format_string<Args...> f, Args &&... args)
{
	const std::string text = fmt::format(f, std::forward<Args>(args)...);
	IConsolePrint(CC_DEFAULT, "{}", text);
	Debug(net, 0, "MPTEST tik {} {}", TimerGameTick::counter, text);
}

/** The id of the Houba coin drawing this computer began, to collect it. */
std::string _coin_id;

bool ConMpTest(std::span<std::string_view> argv)
{
	if (argv.size() < 2) {
		IConsolePrint(CC_HELP, "The test of a network game, by the commands of the network only. Usage: 'mptest <what>':");
		IConsolePrint(CC_HELP, "  za <ticks> <command> | opakuj <ticks> <command> | otisk <every ticks> | stav");
		IConsolePrint(CC_HELP, "  chodec <x> <y> | houba | stan | coin | coinhotovo | vlak | depo | otoc | spoj");
		return true;
	}
	const std::string_view what = argv[1];
	auto number = [&](size_t i) -> std::optional<uint64_t> { return i < argv.size() ? ParseInteger<uint64_t>(argv[i]) : std::nullopt; };
	if ((what == "za" || what == "opakuj") && argv.size() >= 4) {
		const auto ticks = number(2);
		if (!ticks.has_value() || *ticks == 0) return false;
		_planned.push_back({*ticks, what == "opakuj" ? *ticks : 0, Rest(argv, 3)});
		return true;
	}
	if (what == "otisk") {
		_fingerprint_every = number(2).value_or(0);
		Say("mptest: otisk stavu kazdych {} tiku", _fingerprint_every);
		return true;
	}
	if (what == "stav") {
		const Company *c = Company::GetIfValid(_local_company);
		const size_t tents = c == nullptr ? 0 : std::ranges::count_if(_walker_tents, [&](const WalkerTent &t) { return t.owner == c->index.base(); });
		Say("mptest: otisk {}; firma {}: hub {}, k vyberu {}, vyber '{}', stanu {}, utrzenych hub ve hre {}", StateFingerprint(),
				c == nullptr ? -1 : static_cast<int>(c->index.base()), LocalWalker() == nullptr ? 0 : LocalWalker()->walker_items[to_underlying(WalkerItem::Mushrooms)],
				c == nullptr ? 0 : c->houba_coin_k_vyberu, c == nullptr ? std::string() : c->houba_coin_vyber_id, tents, ThreeDMushroomsPicked().size());
		return true;
	}
	if (what == "chodec") {
		const auto x = number(2), y = number(3);
		if (!x.has_value() || !y.has_value() || *x >= Map::SizeX() || *y >= Map::SizeY()) return false;
		ShowFirstPersonWindowAt(TileXY(static_cast<uint>(*x), static_cast<uint>(*y)), std::nullopt);
		Say("mptest: chodec na {},{}", *x, *y);
		return true;
	}
	if (what == "bunka") {
		/* "mptest bunka": before the door of the first pub's cell; "mptest bunka e": E (in, or out at its door out);
		 * "mptest bunka <x m> <y m> <degrees>": in the cell there (as 'test3d chodec bunka', forbidden in a network game). */
		auto real = [&](size_t i) { return i < argv.size() ? std::strtod(std::string(argv[i]).c_str(), nullptr) : 0.0; };
		const std::string_view w = argv.size() > 2 ? std::string_view(argv[2]) : std::string_view("dvere");
		const bool place = argv.size() > 4;
		/* "mptest bunka vyska <m>": the floor the next place takes, within a step of it (the DJ's stage over the comedians'). */
		/* "mptest bunka krok <m>": that far ahead as it walks (why it stops, where); "podlahy <x> <y>": the floors there. */
		if (w == "vyska" || w == "krok" || w == "podlahy") {
			Say("mptest: bunka {}", RigFirstPersonCell(w, real(3), real(4), 0.0));
			return true;
		}
		Say("mptest: bunka {}", RigFirstPersonCell(place ? "misto" : w, place ? real(2) : 0.0, place ? real(3) : 0.0, place ? real(4) : 0.0));
		return true;
	}
	if (what == "zavri") {
		/* "mptest zavri": the view from the first person closed (as Esc). */
		CloseWindowById(WindowClass::FirstPerson, 0);
		Say("mptest: chodec zavren");
		return true;
	}
	if (what == "pohled") {
		/* "mptest pohled <degrees>": the walker looking that way (from the map's x towards its y). */
		const auto d = number(2);
		if (!d.has_value()) return false;
		RigFirstPersonFace(static_cast<double>(*d));
		Say("mptest: pohled {}", *d);
		return true;
	}
	if (what == "krok") {
		/* "mptest krok <steps> [ahead]": the walker walks so many steps (40 ms each) ahead, or back with ahead -1. */
		const auto n = number(2);
		if (!n.has_value()) return false;
		RigFirstPersonWalk(static_cast<int>(*n), argv.size() > 3 && argv[3] == "-1" ? -1 : 1, 0, 0, 0.0);
		Say("mptest: krok {}", *n);
		return true;
	}
	if (what == "silnice") {
		/* "mptest silnice": the walker on the nearest straight road of five tiles along x or y, at its start looking
		 * along it, on its verge (a road's edge seen far off, the player's flicker, 27. 12.). */
		double wx, wy;
		if (!FirstPersonWalkerAt(wx, wy)) return false;
		const int cx = static_cast<int>(wx / TILE_SIZE), cy = static_cast<int>(wy / TILE_SIZE);
		auto straight = [](int x, int y, bool along_x) {
			if (x < 1 || y < 1 || x >= static_cast<int>(Map::MaxX()) || y >= static_cast<int>(Map::MaxY())) return false;
			const TileIndex t = TileXY(x, y);
			if (!IsTileType(t, TileType::Road) || !IsNormalRoad(t) || GetTileSlope(t) != SLOPE_FLAT) return false;
			const RoadBits bits = GetAllRoadBits(t);
			return along_x ? bits.All({RoadBit::NE, RoadBit::SW}) : bits.All({RoadBit::NW, RoadBit::SE});
		};
		for (int r = 0; r < 60; r++) {
			for (int y = cy - r; y <= cy + r; y++) {
				for (int x = cx - r; x <= cx + r; x++) {
					if (std::max(std::abs(x - cx), std::abs(y - cy)) != r) continue;
					for (bool ax : {true, false}) {
						int n = 0;
						while (n < 5 && straight(ax ? x + n : x, ax ? y : y + n, ax)) n++;
						if (n < 5) continue;
						ShowFirstPersonWindowAt(TileXY(x, y), std::nullopt);
						RigFirstPersonPut((x + (ax ? 0.3 : 0.2)) * TILE_SIZE, (y + (ax ? 0.2 : 0.3)) * TILE_SIZE);
						RigFirstPersonFace(ax ? 0.0 : 90.0);
						Say("mptest: silnice {},{} podel {}", x, y, ax ? "x" : "y");
						return true;
					}
				}
			}
		}
		Say("mptest: silnice zadna");
		return true;
	}
	if (what == "misto") {
		/* "mptest misto <x> <y>": the walker put there, world units. */
		const auto x = number(2), y = number(3);
		if (!x.has_value() || !y.has_value()) return false;
		RigFirstPersonPut(static_cast<double>(*x), static_cast<double>(*y));
		Say("mptest: misto {},{}", *x, *y);
		return true;
	}
	if (what == "drak" && argv.size() > 4) {
		/* "mptest drak <druh> <x> <y>": a dragon of that kind comes down at that tile (on the host it lives). */
		const auto x = number(3), y = number(4);
		if (!x.has_value() || !y.has_value()) return false;
		Say("mptest: drak {}", SendThreeDDragon(argv[2], (*x + 0.5) * TILE_SIZE, (*y + 0.5) * TILE_SIZE) ? "poslan" : "neposlan");
		return true;
	}
	if (what == "sdileni") {
		/* "mptest sdileni": the window of the shared tracks of the own company, for a screenshot. */
		ShowRailSharingWindow(_local_company);
		IConsolePrint(CC_DEFAULT, "mptest: sdileni okno, zapnute {}", _settings_game.economy.rail_sharing ? "ano" : "ne");
		return true;
	}
	if (what == "hroby") {
		/* "mptest hroby": the graves of the players' walkers (PlayerGrave) and KOTS of the companies that killed. */
		std::string list;
		for (const PlayerGrave &g : _player_graves) list += fmt::format(" [{} firma {} {:.2f},{:.2f} den {}]", g.name, g.company.base(), g.x / 16.0, g.y / 16.0, g.date);
		for (uint i = 0; i < MAX_COMPANIES; i++) {
			for (uint j = 0; j < MAX_COMPANIES; j++) {
				if (_walker_kots[i].killed[j] != 0) list += fmt::format(" kots {}>{} {}", i, j, _walker_kots[i].killed[j]);
			}
		}
		Say("mptest: hroby {}{}", _player_graves.size(), list);
		return true;
	}
	if (what == "zvirata") {
		Say("mptest: zvirata {} {}", NetworkCreaturesHere() ? "hostitel" : "jen kresli", DescribeThreeDAnimalIds());
		return true;
	}
	if (what == "strasidla") {
		/* "mptest strasidla": the witches as this computer has them. */
		std::string d = DescribeThreeDWitches();
		std::replace(d.begin(), d.end(), '\n', '|');
		Say("mptest: strasidla {} {}", NetworkCreaturesHere() ? "hostitel" : "jen kresli", d);
		return true;
	}
	if (what == "draci") {
		/* "mptest draci": the dragons as this computer has them, and whether it runs them (network_creatures.h). */
		std::string d = DescribeThreeDDragons();
		std::replace(d.begin(), d.end(), '\n', '|');
		double wx = 0, wy = 0;
		const bool walker = FirstPersonWalkerAt(wx, wy);
		Say("mptest: draci {} chodec {} {:.2f},{:.2f} {}", NetworkCreaturesHere() ? "hostitel" : "jen kresli", walker ? "ano" : "ne", wx / TILE_SIZE, wy / TILE_SIZE, d);
		return true;
	}
	if (what == "mach") {
		/* "mptest mach": the walker swings or shoots what it holds out, as at a click, and the swing goes on by the time. */
		Say("mptest: mach {}", RigFirstPersonAttack());
		return true;
	}
	if (what == "zbran") {
		/* "mptest zbran <key> [ms]": the walker takes the weapon under that quick key out (and draws a bow so long). */
		const auto k = number(2);
		if (!k.has_value()) return false;
		Say("mptest: zbran {}", RigFirstPersonWeapon(static_cast<int>(*k), static_cast<int>(number(3).value_or(0)), 10));
		return true;
	}
	if (what == "sazka") {
		/* "mptest sazka [zrus]": this player's stake of a duel for the Houba coin with the first other player, as its
		 * window shows it (houba_duel.h); with the word its cancel clicked first. And the duels of the game. */
		for (const NetworkRemoteWalker &rw : NetworkRemoteWalkers()) {
			if (argv.size() >= 3 && argv[2] == "zrus") RigWalkerStakeCancel(rw.client_id);
			if (argv.size() >= 3 && argv[2] == "zaplat") Say("mptest: sazka zaplat {}", RigWalkerStakePay(rw.client_id) ? "z penezenky" : "neni co");
			std::string duels;
			for (const WalkerMeeting &m : _walker_meetings) {
				if (m.duel) duels += fmt::format(" [souboj {} {} sazka {}]", to_underlying(m.a), to_underlying(m.b), m.stake_a);
			}
			const WalkerDuelLog *log = LastWalkerDuelLog();
			Say("mptest: sazka s {}: {}{}; posledni rozhodci {}", to_underlying(rw.client_id), RigWalkerStake(rw.client_id), duels,
					log == nullptr ? std::string("-") : fmt::format("vitez {} sazka {} zasahu {}", log->winner, log->stake, log->hits.size()));
			return true;
		}
		Say("mptest: sazka: nikdo dalsi");
		return true;
	}
	if (what == "noc") {
		/* "mptest noc [prepni]": the night this player sees (IsNightNow()), the server's and the player's own setting;
		 * with the word the help menu's night toggle pressed first, as the player does (only an administrator may). */
		if (argv.size() >= 3) ToggleNight();
		Say("mptest: noc vidim {} server {} (svetlo {}) moje gui.night {}", IsNightNow() ? "noc" : "den", _settings_game.economy.server_night ? "noc" : "den", _settings_game.economy.server_night_light, _settings_client.gui.night ? "noc" : "den");
		return true;
	}
	if (what == "robot" && argv.size() >= 3) {
		/* The robot photographer (walker_robot.h), all outside the game's state: 'robot ven', 'robot krok <n> [1|-1|0]',
		 * 'robot e' (E as the player presses it), 'robot klik' (the photo button of the view open), 'robot foto' (this
		 * player's robot's view saved now), 'robot stav'; each then where the robot is and the files saved so far. */
		std::string said;
		if (argv[2] == "ven") {
			WalkerRobotTakeOut(true);
			RigFirstPersonRobotWalk(1, 0);
		} else if (argv[2] == "krok") {
			const auto n = number(3);
			RigFirstPersonRobotWalk(static_cast<int>(n.value_or(1)), argv.size() > 4 ? static_cast<int>(number(4).value_or(0)) : 0);
		} else if (argv[2] == "e") {
			RigFirstPersonE();
			said = WalkerRobotViewOpen() ? " okno pohledu otevrene" : " zadne okno";
		} else if (argv[2] == "klik") {
			said = WalkerRobotRigClickPhoto();
			said = said.empty() ? std::string(" klik: zadne okno") : " klik: " + said;
		} else if (argv[2] == "foto") {
			std::string path;
			said = WalkerRobotRigPhoto(path) ? " foto " + path : std::string(" foto neulozena");
		}
		int saved = 0;
		std::error_code ec;
		for (const auto &e : std::filesystem::directory_iterator(OTTD2FS(FioFindDirectory(Subdirectory::Save)), ec)) {
			if (e.path().filename().string().starts_with("decouplebykm_")) saved++;
		}
		Say("mptest: robot {}{}; {}; fotek v saves {}", argv[2], said, DescribeWalkerRobot(), saved);
		return true;
	}
	if (what == "chodci") {
		/* The players' own walkers (PlayerWalker): whose, of which company, who plays it, its health, its mushrooms. */
		std::string list;
		for (const PlayerWalker &w : _player_walkers) {
			list += fmt::format(" [{} firma {} klient {} zdravi {} houby {} rakety {} pes {}]", w.name, w.company.base(), to_underlying(w.client), w.walker_health, w.walker_items[to_underlying(WalkerItem::Mushrooms)], w.walker_items[to_underlying(WalkerItem::Rockets)], w.walker_pet.empty() ? std::string("-") : w.walker_pet);
		}
		const PlayerWalker *own = LocalWalker();
		Say("mptest: chodci {} muj {} firma {}{}", _player_walkers.size(), own == nullptr ? std::string("-") : own->name, _local_company.base(), list);
		return true;
	}
	if (what == "zran") {
		/* "mptest zran <health>": this player's walker hurt so much (as a dragon's blow). */
		const auto d = number(2);
		if (!d.has_value()) return false;
		Command<Commands::HurtWalker>::Post(TileIndex{}, static_cast<uint8_t>(*d), VehicleID::Invalid());
		Say("mptest: zran {}", *d);
		return true;
	}
	if (what == "sestricky") {
		/* The nurses at the churches (three_d_animals.cpp), where each stands and how far from the next. */
		Say("mptest: sestricky{}", DescribeChurchNurses());
		return true;
	}
	if (what == "pes" && argv.size() >= 3) {
		/* "mptest pes <jmeno>": buys the walker's dog (BuyWalkerPet), says whether it would go and why not. */
		const CommandCost test = Command<Commands::BuyWalkerPet>::Do({}, std::string(argv[2]));
		const bool sent = Command<Commands::BuyWalkerPet>::Post(std::string(argv[2]));
		Say("mptest: pes {} zkouska {} chyba {} poslano {}", argv[2], test.Succeeded() ? "ano" : "ne", test.Succeeded() ? 0 : static_cast<int>(test.GetErrorMessage()), sent ? "ano" : "ne");
		return true;
	}
	if (what == "postava" && argv.size() >= 3) {
		/* "mptest postava <0|1|2>": chooses the figure the walker is seen as (SetWalkerFigure), as the company window does. */
		const uint8_t f = static_cast<uint8_t>(number(2).value_or(0));
		const bool sent = Command<Commands::SetWalkerFigure>::Post(f);
		Say("mptest: postava {} poslano {}", PlayerFigureName(f), sent ? "ano" : "ne");
		return true;
	}
	if (what == "nahledy") {
		/* "mptest nahledy": the 3D previews beside the windows, where they are and what they show. */
		ThreeDPreviewsTick();
		Say("mptest: nahledy {}", DescribeThreeDPreviews());
		return true;
	}
	if (what == "firma") {
		/* "mptest firma [shora]": opens the window of the own company (its figure turning beside it); with the word the view
		 * from the eyes closed first (the preview is drawn over the map, under the windows). */
		if (argv.size() >= 3 && argv[2] == "shora") {
			CloseWindowByClass(WindowClass::FirstPerson);
			CloseWindowByClass(WindowClass::NetworkClientList);
		}
		ShowCompany(_local_company);
		Say("mptest: firma {}", _local_company.base());
		return true;
	}
	if (what == "gesto" && argv.size() >= 3) {
		/* "mptest gesto <kouri|mava|ruka>": the walker makes a gesture of the inventory (FirstPersonGesture()). */
		const NetworkWalkerAction g = argv[2] == "kouri" ? NetworkWalkerAction::Smokes : argv[2] == "mava" ? NetworkWalkerAction::Waves : NetworkWalkerAction::Handshake;
		FirstPersonGesture(g);
		Say("mptest: gesto {}", argv[2]);
		return true;
	}
	if (what == "setkani") {
		/* "mptest setkani [ruka|souboj|nic|prave]": the offers and duels of the game, the sharing of the own company;
		 * with a word that click in the offer with the first other player (RigWalkerMeetClick()). */
		std::string done;
		if (argv.size() >= 3) {
			for (const NetworkRemoteWalker &rw : NetworkRemoteWalkers()) {
				done = RigWalkerMeetClick(rw.client_id, argv[2]);
				break;
			}
		}
		std::string list;
		for (const WalkerMeeting &m : _walker_meetings) list += fmt::format(" [{} {} volby {} {}{}]", to_underlying(m.a), to_underlying(m.b), m.choice_a, m.choice_b, m.duel ? " souboj" : "");
		std::string share;
		if (const Company *c = Company::GetIfValid(_local_company); c != nullptr) {
			for (const Company *o : Company::Iterate()) {
				if (o != c) share += fmt::format(" firma{}:{}{}", o->index.base(), c->rail_sharing_allowed.Test(o->index) ? "pusti" : "ne", o->rail_sharing_allowed.Test(c->index) ? "/pusten" : "/nepusten");
			}
		}
		Say("mptest: setkani {} okno {} {}{} sdileni{} (nastaveni {} boj {}) zprava {}", argv.size() >= 3 ? std::string(argv[2]) : std::string("-"), FindWindowByClass(WindowClass::WalkerMeet) != nullptr ? "ano" : "ne", done, list, share, _settings_game.economy.rail_sharing, _settings_game.economy.walker_combat, FindWindowByClass(WindowClass::ErrorMessage) != nullptr ? "ano" : "ne");
		return true;
	}
	if (what == "dej" && argv.size() >= 4) {
		/* "mptest dej <cislo veci> <kolik>": gives so many of a thing to the first other player (GiveWalkerItem). */
		const auto item = number(2), n = number(3);
		if (!item.has_value() || !n.has_value() || NetworkRemoteWalkers().empty()) return false;
		const ClientID to = NetworkRemoteWalkers().front().client_id;
		const CommandCost test = Command<Commands::GiveWalkerItem>::Do({}, static_cast<uint32_t>(to_underlying(to)), static_cast<WalkerItem>(*item), static_cast<uint16_t>(*n));
		const bool sent = Command<Commands::GiveWalkerItem>::Post(static_cast<uint32_t>(to_underlying(to)), static_cast<WalkerItem>(*item), static_cast<uint16_t>(*n));
		Say("mptest: dej {} {} klientovi {} zkouska {} poslano {}", *item, *n, to_underlying(to), test.Succeeded() ? "ano" : "ne", sent ? "ano" : "ne");
		return true;
	}
	if (what == "jed") {
		/* "mptest jed": into the first road vehicle of company 1 (else any), the same on every client; "mptest jed ven": out. */
		if (argv.size() >= 3 && argv[2] == "ven") {
			Say("mptest: jed ven {}", RigRideOut());
			return true;
		}
		const Vehicle *pick = nullptr;
		for (const Vehicle *v : Vehicle::Iterate()) {
			if ((v->type != VehicleType::Road && v->type != VehicleType::Train && v->type != VehicleType::Ship) || !v->IsPrimaryVehicle() || v->vehstatus.Test(VehState::Crashed)) continue;
			const auto rank = [](const Vehicle *u) { return (u->owner == CompanyID{1} ? 2 : 0) + (u->vehstatus.Test(VehState::Hidden) ? 0 : 1); };
			if (pick == nullptr || rank(v) > rank(pick)) pick = v;
		}
		Say("mptest: jed {} vozidlo {} firmy {}", RigRide(pick), pick != nullptr ? pick->index.base() : 0, pick != nullptr ? pick->owner.base() : 0);
		return true;
	}
	if (what == "jezdci") {
		/* "mptest jezdci": the other players, in which vehicle, seen walking or not. */
		std::string list;
		for (const NetworkRemoteWalker &rw : NetworkRemoteWalkers()) {
			uint32_t v = UINT32_MAX;
			NetworkWalkerState st;
			const bool riding = NetworkRemoteWalkerRiding(rw, v);
			list += fmt::format(" [{} vozidlo {} viditelny {}]", to_underlying(rw.client_id), riding ? fmt::format("{}", v) : std::string("-"), NetworkRemoteWalkerNow(rw, st) ? "ano" : "ne");
		}
		const Vehicle *mine = RigRiding();
		Say("mptest: jezdci ja {}{}", mine != nullptr ? fmt::format("{}", mine->index.base()) : std::string("-"), list);
		return true;
	}
	if (what == "rozhodci") {
		/* "mptest rozhodci": the referee's window of the last duel, as it shows (walker_duel_gui.cpp), "|" for its lines. */
		std::string log = RigWalkerDuelLog();
		std::replace(log.begin(), log.end(), '\n', '|');
		Say("mptest: rozhodci {}", log.empty() ? std::string("zadne okno") : log);
		return true;
	}
	if (what == "jez") {
		/* "mptest jez <cislo veci>": uses (eats, drinks) a thing of the inventory (UseWalkerItem), says whether it would go. */
		const auto item = number(2);
		if (!item.has_value()) return false;
		const CommandCost test = Command<Commands::UseWalkerItem>::Do({}, static_cast<WalkerItem>(*item));
		Say("mptest: jez {} zkouska {} chyba {}", *item, test.Succeeded() ? "ano" : "ne", test.Succeeded() ? std::string() : GetString(test.GetErrorMessage()));
		return true;
	}
	if (what == "inventar") {
		/* "mptest inventar [rolovat]": the walker's inventory opened, scrolled to its end with the word. */
		ShowWalkerInventoryWindow();
		if (argv.size() >= 3) RigWalkerInventoryScroll(9999);
		Say("mptest: inventar");
		return true;
	}
	if (what == "pojisteni") {
		/* "mptest pojisteni": a month of the walker's health insurance (BuyWalkerNurse), its nurse walks with it. */
		const CommandCost test = Command<Commands::BuyWalkerNurse>::Do({}, 1);
		const bool sent = Command<Commands::BuyWalkerNurse>::Post(1);
		Say("mptest: pojisteni zkouska {} chyba {} poslano {}", test.Succeeded() ? "ano" : "ne", test.Succeeded() ? 0 : static_cast<int>(test.GetErrorMessage()), sent ? "ano" : "ne");
		return true;
	}
	if (what == "hraci") {
		/* The other players' walkers heard of (network_walkers.h). */
		std::string list;
		for (const NetworkRemoteWalker &w : NetworkRemoteWalkers()) {
			NetworkWalkerState st;
			const bool seen = NetworkRemoteWalkerNow(w, st);
			const PlayerWalker *pw = WalkerOfClient(w.client_id);
			list += fmt::format(" [klient {} {} x {:.1f} y {:.1f} z {:.1f} smer {:.0f} deje {} drzi '{}' postava {}]", to_underlying(w.client_id), seen ? "videt" : "pryc",
					st.x, st.y, st.z, st.heading * 180 / M_PI, to_underlying(st.action), st.held, pw != nullptr ? PlayerFigureName(pw->walker_figure) : std::string_view("-"));
			for (const NetworkWalkerCompanion &c : st.companions) list += fmt::format(" (s nim {} x {:.1f} y {:.1f} snimek {})", c.figure, c.x, c.y, c.frame);
		}
		Say("mptest: hraci {}{}", NetworkRemoteWalkers().size(), list);
		return true;
	}
	if (what == "snimek" && argv.size() >= 3) {
		/* "mptest snimek <name>": the whole screen with its windows (as 'test3d snimek <name> okna'); the messages
		 * closed first (the last screenshot's, a slow frame's "connection lost" over the middle). */
		CloseWindowByClass(WindowClass::ErrorMessage);
		UndrawMouseCursor();
		MarkWholeScreenDirty();
		DrawDirtyBlocks();
		Say("mptest: snimek {} {}", argv[2], MakeScreenshot(SC_CRASHLOG, std::string(argv[2])) ? "zapsan" : "nezapsan");
		return true;
	}
	if (what == "houba") {
		Say("mptest: houba {}", RigFirstPersonToMushroom(true));
		return true;
	}
	if (what == "pozvanka") {
		/* An invite key to the own company asked for; the answer comes as the server's message (NetworkShowInviteMessage()). */
		NetworkRequestInvite();
		Say("mptest: pozvanka vyzadana");
		return true;
	}
	if (what == "pozvankazadej" && argv.size() >= 4) {
		/* "mptest pozvankazadej <company number> <key or file>": the key given to that company, read from the file if it is one. */
		const auto company = number(2);
		if (!company.has_value() || *company == 0) return false;
		std::string key{argv[3]};
		if (auto f = FileHandle::Open(key, "rb"); f.has_value()) {
			char buf[64] = {};
			key = std::string(buf, fread(buf, 1, sizeof(buf) - 1, *f));
		}
		NetworkUseInvite(static_cast<CompanyID>(*company - 1), key);
		Say("mptest: pozvanka zadana do firmy {}", *company);
		return true;
	}
	if (what == "silnicnidepo") {
		/* A road depot of the company by a town's road, facing it: the first place it can be built. */
		for (TileIndex t{0}; t < Map::Size(); ++t) {
			if (!IsTileType(t, TileType::Road) || !IsNormalRoad(t) || !HasTileRoadType(t, RoadTramType::Road)) continue;
			for (DiagDirection d : EnumRange(DiagDirection::End)) {
				const TileIndex next = TileAddByDiagDir(t, d);
				if (!IsValidTile(next) || !IsTileType(next, TileType::Clear) || GetTileSlope(next) != SLOPE_FLAT) continue;
				const RoadType rt = GetRoadTypeRoad(t);
				const DiagDirection face = ReverseDiagDir(d);
				if (Command<Commands::BuildRoadDepot>::Do(DoCommandFlags{}, next, rt, face).Failed()) continue;
				if (!GetAnyRoadBits(t, RoadTramType::Road).Any(DiagDirToRoadBits(d))) continue;
				const bool ok = Command<Commands::BuildRoadDepot>::Post(next, rt, face);
				Say("mptest: silnicni depo na {},{} {}", TileX(next), TileY(next), ok ? "poslano" : "NE");
				return true;
			}
		}
		Say("mptest: silnicni depo nenalezeno misto");
		return true;
	}
	if (what == "kup") {
		/* Every road vehicle the company may buy, one each, in its first road depot: 'kup [n]' the first n. */
		const uint most = static_cast<uint>(number(2).value_or(1000));
		TileIndex depot = INVALID_TILE;
		for (TileIndex t{0}; t < Map::Size() && depot == INVALID_TILE; ++t) {
			if (IsRoadDepotTile(t) && GetTileOwner(t) == _local_company) depot = t;
		}
		if (depot == INVALID_TILE) {
			Say("mptest: kup: zadne depo");
			return true;
		}
		/* The next ones each time it is asked (the server sends off a client giving too many commands at once). */
		static size_t cursor = 0;
		size_t at = 0;
		uint sent = 0;
		for (const Engine *e : Engine::IterateType(VehicleType::Road)) {
			if (sent >= most) break;
			if (!IsEngineBuildable(e->index, VehicleType::Road, _local_company)) continue;
			if (at++ < cursor) continue;
			cursor++;
			const bool ok = Command<Commands::BuildVehicle>::Post(depot, e->index, true, INVALID_CARGO, ClientID::Invalid);
			Say("mptest: kup motor {} ({}) {}", e->index.base(), GetString(STR_ENGINE_NAME, e->index), ok ? "poslano" : "NE");
			sent++;
		}
		return true;
	}
	double wx = 0, wy = 0;
	const bool walker = FirstPersonWalkerAt(wx, wy);
	if (what == "stan") {
		if (!walker) return true;
		const auto [tile, facing] = WalkerTentPlace(wx, wy, FirstPersonWalkerHeading());
		const Company *c = Company::GetIfValid(_local_company);
		const bool pitched = c != nullptr && std::ranges::any_of(_walker_tents, [&](const WalkerTent &t) { return t.owner == c->index.base(); });
		/* Pitched, struck: by turns. */
		bool ok;
		if (pitched) {
			const auto it = std::ranges::find_if(_walker_tents, [&](const WalkerTent &t) { return t.owner == c->index.base(); });
			ok = Command<Commands::StrikeWalkerTent>::Post(TileIndex{it->tile});
		} else {
			const uint8_t colour = static_cast<uint8_t>(InteractiveRandomRange(8));
			const CommandCost test = Command<Commands::PitchWalkerTent>::Do(DoCommandFlags{}, tile, WalkerItem::CampingTent, facing, colour);
			if (test.Failed()) {
				Say("mptest: stan na {},{} ne: {}", TileX(tile), TileY(tile), GetString(test.GetErrorMessage()));
				return true;
			}
			ok = Command<Commands::PitchWalkerTent>::Post(tile, WalkerItem::CampingTent, facing, colour);
		}
		Say("mptest: stan {} {}", pitched ? "slozit" : "postavit", ok ? "poslano" : "NE");
		return true;
	}
	if (what == "coin") {
		_coin_id = NewHoubaCoinId();
		const bool ok = Command<Commands::HoubaCoinStartDrawing>::Post(_coin_id);
		Say("mptest: coin vyber {}", ok ? "poslan" : "NE");
		return true;
	}
	if (what == "coinhotovo") {
		const Company *c = Company::GetIfValid(_local_company);
		if (c == nullptr || c->houba_coin_vyber_id.empty()) return true;
		const bool ok = Command<Commands::HoubaCoinDone>::Post(c->houba_coin_vyber_id);
		Say("mptest: coin hotovo {}", ok ? "poslano" : "NE");
		return true;
	}
	if (what == "vlak" || what == "depo" || what == "otoc" || what == "spoj") {
		const Vehicle *v = SomeOwnVehicle();
		if (v == nullptr) return true;
		bool ok = false;
		if (what == "vlak") ok = Command<Commands::StartStopVehicle>::Post(v->tile, v->index, false);
		if (what == "depo") ok = Command<Commands::SendVehicleToDepot>::Post(v->index, DepotCommandFlags{}, {});
		if (what == "otoc" && v->type == VehicleType::Train) ok = Command<Commands::ReverseTrainDirection>::Post(v->tile, v->index, false);
		if (what == "spoj" && v->type == VehicleType::Train) ok = Command<Commands::CoupleTrains>::Post(v->tile, v->index);
		Say("mptest: {} vozidlo {} {}", what, v->unitnumber, ok ? "poslano" : "NE");
		return true;
	}
	return false;
}

} // namespace

/** The console command 'mptest' registered (console_cmds.cpp). */
void RegisterMpTestConsoleCommand()
{
	IConsole::CmdRegister("mptest", ConMpTest);
}
