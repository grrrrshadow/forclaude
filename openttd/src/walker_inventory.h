/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file walker_inventory.h The inventory of the walker of the view from the first person (first_person_gui.cpp).
 *
 * The player (15. 10.), after Morrowind: "a normal inventory: armour, boots, he will have beer, and cigarettes and
 * marijuana, we carry those, and he buys goods", "the big hammer, I went through the whole of Morrowind with a big
 * hammer", "we will add more". It is the company's (CompanyProperties::walker_items), saved with the game, and paid
 * for with the company's money: beer at the pub, marijuana at the vending machine and the coffeeshop, cigarettes and
 * goods at a shop of a town (a house that takes goods). Beer heals, marijuana heals more; the rest is carried for now
 * (dressing and spells later). The hammer is there from the start, and the bow and the crossbow with fifty arrows and
 * fifty bolts (the player, 17. 10.: "put the bow, arrows, crossbow and bolts there"; WalkerStartItems()), and a torch and a
 * lantern for the left hand (18. 10.: "take the torch too"), sold at the shops too.
 */

#ifndef WALKER_INVENTORY_H
#define WALKER_INVENTORY_H

#include "cargo_type.h"
#include "economy_type.h"
#include "strings_type.h"
#include "tile_type.h"
#include "company_type.h"
#include "network/network_type.h"
#include "timer/timer_game_economy.h"

#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/** The things the walker can carry. Their numbers are saved: new ones go at the end. */
enum class WalkerItem : uint8_t {
	Hammer,     ///< the big hammer, from the start
	Armour,     ///< armour (to put on later)
	Boots,      ///< boots (to put on later)
	Beer,       ///< beer: heals
	Cigarettes, ///< cigarettes
	Marijuana,  ///< marijuana: heals more
	Goods,      ///< goods bought in a town
	Bow,        ///< the bow (the colleague's, objekty/predmety/luk.glb): drawn and shot; from the start
	Arrows,     ///< arrows for the bow, used up as they are shot; fifty from the start
	Crossbow,   ///< the crossbow: shot, then drawn again; from the start
	Bolts,      ///< bolts for the crossbow; fifty from the start
	Sword,      ///< the sword, swung as the hammer
	TwoHandedSword, ///< the two-handed sword, swung as the hammer
	Torch,      ///< a torch (the colleague's, objekty/predmety/pochoden.glb): in the left hand, it lights about the walker at night
	Lantern,    ///< a lantern (Roblox Lantern, objekty/predmety/lucerna.glb): so too
	MachineGun, ///< the machine gun (objekty/predmety/kulomet.glb): fires bursts while the button is held
	Bullets,    ///< its bullets, used up as they are shot
	RocketLauncher, ///< the rocket launcher (objekty/predmety/raketomet.glb): a rocket, then loaded again
	Rockets,    ///< its rockets, exploding where they hit
	Mushrooms,  ///< mushrooms picked about the clay towns (the colleague's objekty/houby, E by one)
	Seedling,   ///< a seedling of marijuana in a pot, Matylda's at the pub: planted in front of the walker (WalkerPlant)
	Hay,        ///< marijuana hay, a plant harvested too late: for the dragons (the player, 21. 10.: "a dragon farm")
	WarHammer,  ///< the war hammer (the colleague's objekty/predmety/kladivo_valecne.glb, par14), swung as the hammer; from iddqd
	Pitchfork,  ///< the pitchfork (the colleague's objekty/predmety/vidle.glb, par15), struck as the hammer; from iddqd
	PaperLantern, ///< the paper lantern of Morrowind (the colleague's objekty/predmety/lucerna_papirova.glb): a light, hung from the left hand
	IronLantern,  ///< the wrought candle lantern (the colleague's objekty/predmety/lucerna_kovana.glb): a light
	MushroomGoulash, ///< mushroom goulash of the pub, while mushrooms come to it (PubCooksGoulash()): heals
	MineHammer, ///< the mine hammer (the colleague's objekty/predmety/kladivo_minove.glb, par16): a mortar's bomb on a pole, its blow a blast; from iddqd
	CelticTent, ///< the Celtic tent (the colleague's objekty/doplnky/stan_kelt.glb): pitched on a tile in front of the walker (WalkerTent); from the start
	CampingTent, ///< the camping tent (objekty/doplnky/stan_kempink.glb): so too
	FishingRod, ///< the bamboo fishing rod (objekty/predmety/prut_bambus.glb): cast into the water before the walker, a fish caught on it (FirstPersonFishing); from the start
	Perch,      ///< the big green perch, caught in a river, a canal or a lake (objekty/voda/ryba_okoun.glb)
	Discus,     ///< the discus, caught in the sea (objekty/voda/ryba_tercovec.glb)
	Goldfish,   ///< the fancy goldfish, caught in the sea (objekty/voda/ryba_zavojnatka.glb)
	ShortRod,   ///< the short fishing rod (objekty/predmety/prut_ohnuty.glb straightened, objekty/nase prut_kratky), as the bamboo one; from the start (the player, test3: "we will have two rods")
	Fists,      ///< the bare fists (the player, 29. 12.: "udělej pěsti a dej je do inventaře"): a weapon swung as the hammer, nothing in the hand; every walker has them, never given away
	Robot,      ///< the robot photographer (the player, 30. 12.: "každý ma inventař, v inventaři ma robota"): taken out it follows the walker and looks at it, E by it shows its view and takes photos (walker_robot.h); every walker has one, never given away
	End,        ///< the end of the known things
};

/** What kind of thing it is, for the cheat (CmdWalkerCheat()): a weapon is given once, ammunition filled up. */
enum class WalkerItemKind : uint8_t {
	Thing,      ///< carried, bought, used
	Weapon,     ///< a weapon: one is enough
	Ammunition, ///< shot by a weapon, used up
	Light,      ///< a light in the left hand (the torch, the lantern): one is enough
};

/** The tile a thing is bought "at" from Mat walking about the town (CmdBuyWalkerItem()): the map's corner, no shop ever, and a tile the commands take. */
static constexpr TileIndex WALKER_SOLD_BY_MAT{0};

/**
 * The places of the inventory kept and saved: one for every number a thing can have (a WalkerItem is a byte), so that the
 * things to come never outgrow it (the player, 7. 11.: "64 will soon be too few").
 */
static constexpr size_t WALKER_ITEM_SLOTS = 256;
static_assert(static_cast<size_t>(WalkerItem::End) <= WALKER_ITEM_SLOTS);
/**
 * The quick keys, 1 to 9 (the player, 23. 10.: "the numbers of the weapons are not needed, the player assigns them as in
 * Morrowind, what is under 1 and under 2"): each the thing the player put under it in the inventory, End none.
 */
static constexpr size_t WALKER_QUICK_KEYS = 9;

/** The quick keys as they start: none under any (the player puts things under them). */
constexpr std::array<uint8_t, WALKER_QUICK_KEYS> WalkerNoQuickKeys()
{
	std::array<uint8_t, WALKER_QUICK_KEYS> keys{};
	keys.fill(static_cast<uint8_t>(WalkerItem::End));
	return keys;
}

/** The most of one thing carried. */
static constexpr uint16_t WALKER_ITEM_MAX = 999;
/** The arrows and the bolts the cheat fills up to. */
static constexpr uint16_t WALKER_AMMUNITION_FULL = 50;
/** The bullets of the machine gun the cheat fills up to: ten bursts of a second's. */
static constexpr uint16_t WALKER_BULLETS_FULL = 300;
/** The rockets the cheat fills up to. */
static constexpr uint16_t WALKER_ROCKETS_FULL = 10;
/** The walker's full health. */
static constexpr uint8_t WALKER_HEALTH_MAX = 100;

/** What a new company's walker carries (CompanyProperties::walker_items): the hammer, the bow and the crossbow, a quiver of each. */
constexpr std::array<uint16_t, WALKER_ITEM_SLOTS> WalkerStartItems()
{
	std::array<uint16_t, WALKER_ITEM_SLOTS> items{};
	items[static_cast<size_t>(WalkerItem::Hammer)] = 1;
	items[static_cast<size_t>(WalkerItem::Bow)] = 1;
	items[static_cast<size_t>(WalkerItem::Arrows)] = WALKER_AMMUNITION_FULL;
	items[static_cast<size_t>(WalkerItem::Crossbow)] = 1;
	items[static_cast<size_t>(WalkerItem::Bolts)] = WALKER_AMMUNITION_FULL;
	items[static_cast<size_t>(WalkerItem::Torch)] = 1;
	items[static_cast<size_t>(WalkerItem::Lantern)] = 1;
	items[static_cast<size_t>(WalkerItem::PaperLantern)] = 1;
	items[static_cast<size_t>(WalkerItem::IronLantern)] = 1;
	items[static_cast<size_t>(WalkerItem::MachineGun)] = 1;
	items[static_cast<size_t>(WalkerItem::Bullets)] = WALKER_BULLETS_FULL;
	items[static_cast<size_t>(WalkerItem::RocketLauncher)] = 1;
	items[static_cast<size_t>(WalkerItem::Rockets)] = WALKER_ROCKETS_FULL;
	items[static_cast<size_t>(WalkerItem::CelticTent)] = 1;
	items[static_cast<size_t>(WalkerItem::CampingTent)] = 1;
	items[static_cast<size_t>(WalkerItem::FishingRod)] = 1;
	items[static_cast<size_t>(WalkerItem::ShortRod)] = 1;
	items[static_cast<size_t>(WalkerItem::Fists)] = 1;
	items[static_cast<size_t>(WalkerItem::Robot)] = 1;
	return items;
}

/** Whether a thing of the inventory is a tent (WalkerTent). */
constexpr bool IsWalkerTentItem(WalkerItem item)
{
	return item == WalkerItem::CelticTent || item == WalkerItem::CampingTent;
}

/** Whether a thing of the inventory is a fish caught on the rod (the player, 7. 11.: "only the three fish meant for it"). */
constexpr bool IsWalkerFishItem(WalkerItem item)
{
	return item == WalkerItem::Perch || item == WalkerItem::Discus || item == WalkerItem::Goldfish;
}

/** What a thing of the inventory is. */
struct WalkerItemSpec {
	StringID name;    ///< its name
	int64_t price;    ///< what it costs (a pack of WalkerItemPack()), base currency before inflation; 0 not sold
	uint8_t heal;     ///< the health it gives used, 0 not usable
	WalkerItemKind kind; ///< a weapon, ammunition or a thing
	CargoLabel cargo{};  ///< the cargo of the game it is too (the player, 21. 10.: "use the cargo codes in the inventory if it is a cargo"; not shown), none 0
};

const WalkerItemSpec &GetWalkerItemSpec(WalkerItem item);
bool IsWalkerItemSoldAt(WalkerItem item, TileIndex tile);
Money WalkerItemPrice(WalkerItem item);
uint16_t WalkerItemPack(WalkerItem item);
StringID WalkerShopName(TileIndex tile);
uint16_t WalkerCheatCount(WalkerItem item, uint16_t carried, uint16_t quiver);

/**
 * A marijuana plant the walker planted (the player, 21. 10.: "Matylda sells the whole plant in a pot ... he buys one
 * and in the inventory he has a seedling to plant, he clicks it and it stands on the ground in front of him in the pot,
 * after a while it is planted without the pot and grows, in half a year E harvests it and he gets marijuana into the
 * inventory, and in a year there will be marijuana hay"). The game's: saved, the same on every computer.
 */
struct WalkerPlant {
	int32_t x = 0, y = 0;     ///< where it grows, world units
	int32_t planted = 0;      ///< the economy's day it was planted (TimerGameEconomy::date)
	uint64_t planted_tick = 0; ///< the game's tick it was planted (TimerGameTick::counter): its first seconds in the pot
	uint8_t owner = 0;        ///< the company whose walker planted it
};

/** How a planted plant is now. */
enum class WalkerPlantStage : uint8_t {
	InPot,   ///< just put down, still in its pot
	Growing, ///< growing in the ground
	Ripe,    ///< half a year old: E harvests the marijuana
	Hay,     ///< a year old, not harvested: dried to hay, E harvests that
};

/** The pot's seconds after planting, ticks of the game. */
static constexpr uint64_t WALKER_PLANT_POT_TICKS = 110;
/** Days from planting to the harvest (half a year), and to hay (a year). */
static constexpr int32_t WALKER_PLANT_RIPE_DAYS = 182;
static constexpr int32_t WALKER_PLANT_HAY_DAYS = 365;
/** The marijuana a ripe plant gives. */
static constexpr uint16_t WALKER_PLANT_HARVEST = 3;
/** The pot of a seedling (our objekty/nase/kvetinac): across its rim and high, metres; the soil in it this high; the plant in it this high. */
static constexpr float WALKER_POT_M = 0.5f;
static constexpr float WALKER_POT_HEIGHT_M = 0.4f;
static constexpr float WALKER_POT_SOIL_M = 0.37f;
static constexpr float WALKER_POT_PLANT_M = 0.9f;
/** How far in front of the walker a seedling is planted, metres. */
static constexpr double WALKER_PLANT_AHEAD_M = 1.2;
/** How near the walker reaches a plant to harvest it, metres. */
static constexpr double WALKER_PLANT_REACH_M = 1.8;

extern std::vector<WalkerPlant> _walker_plants;
WalkerPlantStage GetWalkerPlantStage(const WalkerPlant &p);
int32_t WalkerPlantAgeDays(const WalkerPlant &p);
const WalkerPlant *WalkerPlantNear(double x, double y, double reach_m);

/**
 * A tent the walker pitched (the player, 7. 11.: "when I click the tent in the inventory it stands; the tile must be
 * free, no road, no building; a tree may be there; outside beside the tent our fireplace with E to grill; a barrel of
 * beer into the tent"; "not on a slope", "the fireplace farther from the entrance", "no mattress, no lying"): in the
 * middle of a tile, its entrance to where the walker stood, its fireplace out before the entrance, the shared barrel
 * in it. The game's: saved, the same on every computer. Folded back into the inventory by E at its entrance; gone with
 * the news when something is built over it (CheckWalkerTents()).
 */
struct WalkerTent {
	uint32_t tile = 0;     ///< the tile it stands in the middle of (TileIndex::base())
	uint16_t facing = 0;   ///< degrees in the world its entrance looks to, 0 along +x, 90 along +y
	uint8_t item = 0;      ///< the thing of the inventory it is (WalkerItem::CelticTent, CampingTent)
	uint8_t colour = 0;    ///< the colour of its cloth, of its palette ("barvy" of its record)
	uint8_t owner = 0;     ///< the company whose walker pitched it
};

/** A part of a pitched tent as the 3D views draw it (ForWalkerTentParts()): a figure of the indices where it stands. */
struct WalkerTentPart {
	std::string_view figure; ///< the figure of the indices
	double x, y;             ///< where its origin stands, world units
	float up_m;              ///< metres over the ground
	float facing;            ///< degrees in the world its +x looks to
	float scale;             ///< its size against its true metres
	int frame;               ///< its frame (the spit's animal), 0 none, -1 by the game's tick (the fire)
	int state;               ///< its state (the cloth's colour), 0 as it is
	bool inside;             ///< in the tent (the barrel): from the eyes only; on the map the figures are laid one over another, it showed through the cloth (the player, test3)
};

extern std::vector<WalkerTent> _walker_tents;

/*
 * The lights of a pub's club switched at its DJ's desk (the player, 31. 12.: "už mužu na podium dj , dáme tam E zapnout
 * světla"): by the night as they were, on by day too, or off at night; the same for all in it, in the state of the game.
 */
/* The player, 31. 12.: "E zapina noc a den teďka. to ma jen ovladat světla" -- E at the DJ's desk goes through them in turn;
 * they shine when it is night in the club (the night the player's own). */
enum ClubLightsMode : uint8_t {
	CLUB_LIGHTS_DISCO = 0,  ///< the disco: the ball's spots turning, the spotlights flashing in colours (as before)
	CLUB_LIGHTS_COMEDY = 1, ///< the comedian: the stage lit
	CLUB_LIGHTS_PUB = 2,    ///< the pub: a soft calm light, as in a cinema
	CLUB_LIGHTS_END,
};
struct ClubLights {
	uint32_t cell = UINT32_MAX; ///< the pub's cell (its IndustryID, FirstPersonEye::cell)
	uint8_t mode = CLUB_LIGHTS_DISCO;
};
extern std::vector<ClubLights> _club_lights;
ClubLightsMode ClubLightsOf(uint32_t cell);
const WalkerTent *WalkerTentAt(TileIndex tile);
const WalkerTent *WalkerTentEntranceNear(double x, double y, double reach_m);
void ForWalkerTentParts(const WalkerTent &t, const std::function<void(const WalkerTentPart &)> &f);
bool WalkerTentBlocks(double x, double y);
bool WalkerTentHides(TileIndex tile, double x, double y);
TileIndex WalkerTentFireNear(double x, double y, double reach);
bool WalkerTentFireAt(TileIndex tile, double &x, double &y);
StringID WalkerTentGroundError(TileIndex tile);
std::pair<TileIndex, uint16_t> WalkerTentPlace(double x, double y, double heading);

/**
 * A player's own walker of the view from the first person (the player, 27. 12.: "každy hrač vlastni zdravi a vlastni
 * inventař"): its health, what it carries, its dog, its nurse and its quick keys -- the player's, not its company's,
 * so that two players of one company each have their own, and may fight each other. Known by its player's name, saved
 * with the game ('WPLR'); the client playing it now is only of this game (none after it is loaded anew). The first
 * walker of a company gets what its company's walker had before (CompanyProperties::walker_items and so on).
 */
struct PlayerWalker {
	std::string name; ///< its player's name (the client's name; in a game of one player that of the settings)
	CompanyID company = CompanyID::Invalid(); ///< the company it was made in
	ClientID client = ClientID::Invalid; ///< the client playing it now (CmdClaimWalker()); invalid none
	std::array<uint16_t, WALKER_ITEM_SLOTS> walker_items = WalkerStartItems(); ///< how many of each WalkerItem it carries
	uint8_t walker_health = WALKER_HEALTH_MAX; ///< its health, 0 to WALKER_HEALTH_MAX
	std::string walker_pet; ///< its dog (a ThreeDAnimal "prodej"); empty none
	TimerGameEconomy::Date walker_nurse_until{}; ///< its health insurance runs till this day (CmdBuyWalkerNurse())
	std::array<uint8_t, WALKER_QUICK_KEYS> walker_quick = WalkerNoQuickKeys(); ///< the WalkerItem under each quick key, WalkerItem::End none
	uint8_t walker_figure = 0; ///< the figure the others see it as, an index of PLAYER_FIGURES (CmdSetWalkerFigure())
};

/**
 * The figures a player's walker may be (the player, 28. 12.: "jsou to 2 nové hráčské postavy, je potřeba v okně firmy dát
 * hráči výběr jakou postavu chce"): College Girl first (every walker made before), the Wanderer and the Zevl (grrrrf
 * postavy/hraci_sada.py, "role" "hrac": no girl of the towns). A spectator, of no company, is the Zevl ("také budou ho
 * dostávat pozorovatelé, ti nemaj možnost voby").
 */
/* Pajda, the second Zevl in blue (the player, 29. 12.: "budou dva zevlove. tenhle a nový", "druhý zevl se bude jmenovat pajda a bude mít modrý oblečení"). */
/* Names swapped, models kept (the player, 29. 12.: "přejmenuj zevla na paydu a paydu na zevla"): the model "zevl" (the headphones,
 * the spectators' one) is shown as Pajda (STR_PLAYER_FIGURE_ZEVL), the blue "pajda" as Zevl; the saves keep their numbers. */
static constexpr std::string_view PLAYER_FIGURES[] = {"college_girl", "poutnik", "zevl", "pajda"};
static constexpr uint8_t PLAYER_FIGURE_SPECTATOR = 2;
std::string_view PlayerFigureName(uint8_t figure);
std::string PlayerFigureTitle(uint8_t figure);

extern std::vector<PlayerWalker> _player_walkers;

/**
 * The grave of a player's walker that died in a network game (the player, 26. 12.: "ubitý: hrobeček se jménem, hráč
 * vyhozen do pohledu shora"): where it fell, its name written over it (the model hrob_hrac, grrrrf predmety/hroby_kolegu.py).
 * Game state: made by a command (CmdLeaveGrave()), saved (the WGRV chunk).
 */
struct PlayerGrave {
	std::string name; ///< the walker's player's name
	CompanyID company = CompanyID::Invalid(); ///< its company
	int32_t x = 0; ///< where, world units
	int32_t y = 0; ///< where, world units
	int32_t date = 0; ///< the day it died (TimerGameEconomy::Date)
};
extern std::vector<PlayerGrave> _player_graves;
/** The graves kept: the oldest goes for a new one past so many. */
static constexpr size_t PLAYER_GRAVES_KEPT = 64;

/**
 * KOTS: how many players' walkers of one company those of another killed (the player: "počítání KOTS, za čtverečky
 * v okně sdílení"; those of its own company not counted). [killer][killed]; game state, saved (the WKOT chunk).
 */
struct WalkerKots {
	std::array<uint16_t, MAX_COMPANIES> killed{}; ///< of each company
};
extern std::array<WalkerKots, MAX_COMPANIES> _walker_kots;

/**
 * What a player chose when two walkers met (the player, 27. 12.: "vyzva k souboji je když hrač do druheho vrazí ... vyskoči
 * nabidka podat ruku, souboj, cancel").
 */
enum WalkerMeetChoice : uint8_t {
	WALKER_MEET_OPEN = 0,      ///< bumped into the other: the offer opens (nothing chosen yet)
	WALKER_MEET_HANDSHAKE = 1, ///< shake hands: both, and their companies share their tracks
	WALKER_MEET_DUEL = 2,      ///< fight: both, and they may hit each other (combat on a challenge)
	WALKER_MEET_CANCEL = 3,    ///< nothing: the offer closes for both; they must bump again
	WALKER_MEET_GIVE = 4,      ///< give things: one of them is enough, the offer closes and both inventories open, each giving to the other at any distance (the player, 29. 12.: "mně se to často neotevře na 3m, dej to do menu setkání, předat věci a oboum se otevře inventář")
	WALKER_MEET_DUEL_STAKE = 5, ///< fight for the Houba coin: both, the same stake (stake_a, stake_b); then each pays its QR code (houba_duel.h)
	WALKER_MEET_END,
};

/**
 * Two players' walkers that bumped into each other, or that agreed to fight (duel): game state, made and ended by the
 * command WalkerMeet (CmdWalkerMeet()), saved (the WMET chunk) for a client joining.
 */
struct WalkerMeeting {
	ClientID a = ClientID::Invalid; ///< the one player (the lower number)
	ClientID b = ClientID::Invalid; ///< the other
	uint8_t choice_a = WALKER_MEET_OPEN; ///< what a chose (WalkerMeetChoice)
	uint8_t choice_b = WALKER_MEET_OPEN; ///< what b chose
	bool duel = false; ///< not an offer: they agreed to fight, till one of them falls
	uint32_t stake_a = 0; ///< with WALKER_MEET_DUEL_STAKE: HOUBA a would fight for (both the same: agreed); of a duel, its stake
	uint32_t stake_b = 0; ///< the same of b
};
extern std::vector<WalkerMeeting> _walker_meetings;
const WalkerMeeting *FindWalkerMeeting(ClientID x, ClientID y, bool duel);
bool WalkersInDuel(ClientID x, ClientID y);
void WalkerKotsCompanyGone(CompanyID company);
PlayerWalker *WalkerOfClient(ClientID client);
PlayerWalker *CommandWalker();
PlayerWalker *LocalWalker();
std::string LocalWalkerName();
void ClaimLocalWalker();
void ForgetWalkerClients();

/** How far the walker reaches the entrance of a tent to fold it (E), metres. */
static constexpr double WALKER_TENT_REACH_M = 1.8;

#endif /* WALKER_INVENTORY_H */
