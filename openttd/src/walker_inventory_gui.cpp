/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file walker_inventory_gui.cpp The window of the walker's inventory (walker_inventory.h): its health, the things it
 * carries -- a click uses the beer or the marijuana, takes a weapon in the hand or puts it away -- and the things sold
 * where it stands -- a click buys one.
 */

#include "stdafx.h"
#include "walker_cmd.h"
#include "houba_coin.h"
#include "window_gui.h"
#include "window_func.h"
#include "gfx_func.h"
#include "strings_func.h"
#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "three_d_animals.h"
#include "three_d_walkers.h"
#include "three_d_objects.h"
#include "network/network_walkers.h"
#include "network/network.h"
#include "town.h"
#include "tile_map.h"
#include "timer/timer_game_economy.h"
#include "widgets/walker_inventory_widget.h"
#include "walker_robot.h"

#include "table/strings.h"

#include "safeguards.h"

/** The tile near the walker of the view from the first person where things are sold, or INVALID_TILE (first_person_gui.cpp). */
TileIndex FirstPersonShopNearby();
/** The tile the walker of the view from the first person stands on, or INVALID_TILE (first_person_gui.cpp). */
TileIndex FirstPersonWalkerTile();
/** The weapons of the walker of the view from the first person (first_person_gui.cpp): a weapon's key, the one in the hand, one taken. */
int FirstPersonWeaponKey(WalkerItem item);
WalkerItem FirstPersonWeaponInHand();
void FirstPersonTakeWeapon(WalkerItem item);
bool FirstPersonOpen();
/** The light in the left hand of the walker (first_person_gui.cpp): the one there, one taken or put out. */
WalkerItem FirstPersonLightInHand();
void FirstPersonTakeLight(WalkerItem item);
/** A gesture made by the walker, or ended; the one it makes now (first_person_gui.cpp). */
void FirstPersonGesture(NetworkWalkerAction g);
NetworkWalkerAction FirstPersonGestureNow();
/** A quick key of the walker pressed in the view from the first person (first_person_gui.cpp). */
void FirstPersonQuickKey(int key);
/** Where the walker of the view from the first person stands, world units; false when the view is not open. */
bool FirstPersonWalkerAt(double &x, double &y);
/** The direction the walker of the view from the first person faces, radians (first_person_gui.cpp). */
double FirstPersonWalkerHeading();

/**
 * Where the walker stands, as told under its health (the player, #287: out of the view from the first person into the
 * inventory): the town it is near, its tile and the direction it faces; empty without the view.
 */
static std::string WalkerWhere()
{
	double x, y;
	if (!FirstPersonWalkerAt(x, y)) return {};
	const TileIndex tile = TileVirtXY(static_cast<int>(x), static_cast<int>(y));
	const Town *town = ClosestTownFromTile(tile, UINT_MAX);
	if (town == nullptr) return {};
	const int deg = static_cast<int>(std::lround(std::fmod(FirstPersonWalkerHeading() * 180.0 / M_PI + 360.0, 360.0)));
	return GetString(STR_FIRST_PERSON_WHERE, town->index, TileX(tile), TileY(tile), deg);
}

static constexpr NWidgetPart _nested_walker_inventory_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Brown),
		NWidget(WWT_CAPTION, Colours::Brown, WID_WI_CAPTION), SetStringTip(STR_WALKER_INVENTORY_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_STICKYBOX, Colours::Brown),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Brown, WID_WI_LIST), SetMinimalSize(320, 220), SetResize(1, 1), SetFill(1, 1), SetScrollbar(WID_WI_SCROLLBAR), EndContainer(),
		NWidget(NWID_VERTICAL),
			NWidget(NWID_VSCROLLBAR, Colours::Brown, WID_WI_SCROLLBAR),
			NWidget(WWT_RESIZEBOX, Colours::Brown),
		EndContainer(),
	EndContainer(),
};

/** The window of the walker's inventory; there is one, number 0. */
struct WalkerInventoryWindow : Window {
	/** What a click on a line does. */
	enum class LineDoes : uint8_t {
		Use,  ///< use one (the beer, the marijuana)
		Buy,  ///< buy one here
		Hand, ///< a weapon into the hand, or put away
		Light, ///< a light into the left hand, or put out
		BuyDog, ///< buy a dog of the seller near
		LetDogGo, ///< let the walker's dog go
		Plant, ///< plant a seedling in front of the walker
		BuyOfMat, ///< buy one of Mat walking by
		BuyNurse, ///< buy a month of the health insurance of a nurse before a church
		Pitch, ///< pitch a tent on the tile in front of the walker
		HoubaCoin, ///< draw the Houba coin into a wallet, or show the drawing waiting (houba_coin.h)
		Gesture, ///< make a gesture, or end it (the others see it)
		Give, ///< give it to the other player near (CmdGiveWalkerItem())
		Robot, ///< take the robot photographer out, or put it away (walker_robot.h)
	};
	/** A line of the list a click acts on. */
	struct Line {
		int top, bottom; ///< from the top of the list, not scrolled (list_top the top of it in the window)
		WalkerItem item;
		LineDoes does;
		std::string dog = {}; ///< the dog a line buys
		NetworkWalkerAction gesture = NetworkWalkerAction::Stands; ///< the gesture a line makes
	};
	mutable std::vector<Line> lines; ///< where the clickable lines were drawn
	mutable int list_top = 0;        ///< where the list starts in the window, as last drawn
	Point mouse = {-1, -1};          ///< where the mouse is over the list (OnMouseOver()): the thing under it takes a quick key
	Scrollbar *vscroll = nullptr;    ///< the list scrolled, pixels (the player, 21. 10.: "to buy the last thing too")
	TileIndex shop = INVALID_TILE;   ///< where things are sold near the walker, as last seen
	WalkerItem in_hand = WalkerItem::End; ///< the weapon in the walker's hand, as last drawn
	mutable std::string where;       ///< where the walker is (WalkerWhere()), as last drawn
	mutable std::string seller;      ///< the seller of dogs near the walker, as last seen; empty none
	mutable bool mat = false;        ///< Mat near the walker, as last seen (he sells marijuana)
	mutable bool nurse = false;      ///< a nurse of a church near the walker, as last seen (she sells the health insurance)
	mutable std::vector<std::string> dogs; ///< and the dogs it sells
	mutable ClientID near_player = ClientID::Invalid; ///< another player's walker near, things to give it; as last seen

	/**
	 * The player the meeting's "give things" opened this inventory for (WALKER_MEET_GIVE): given to at any distance,
	 * while this window is open (the player, 29. 12.: "mně se to často neotevře na 3m, dej to do menu setkání, předat věci a oboum se otevře inventář").
	 */
	static inline ClientID giving_to = ClientID::Invalid;

	void Close(int data = 0) override
	{
		giving_to = ClientID::Invalid;
		this->Window::Close(data);
	}

	/** The other player's walker nearest within WALKER_GIVE_REACH_M now, or the one of the meeting's giving; whether that changed. */
	bool SeeNearPlayer() const
	{
		ClientID best = ClientID::Invalid;
		if (giving_to != ClientID::Invalid && _networking && WalkerOfClient(giving_to) != nullptr && LocalWalker() != nullptr) {
			if (giving_to == this->near_player) return false;
			this->near_player = giving_to;
			return true;
		}
		double x = 0, y = 0, best_d = WALKER_GIVE_REACH_M * OBJECT_UNITS_PER_METRE;
		if (_networking && FirstPersonWalkerAt(x, y) && LocalWalker() != nullptr) {
			for (const NetworkRemoteWalker &rw : NetworkRemoteWalkers()) {
				NetworkWalkerState st;
				if (!NetworkRemoteWalkerNow(rw, st) || WalkerOfClient(rw.client_id) == nullptr) continue;
				const double d = std::hypot(st.x - x, st.y - y);
				if (d < best_d) { best_d = d; best = rw.client_id; }
			}
		}
		if (best == this->near_player) return false;
		this->near_player = best;
		return true;
	}

	/** Whether Mat walks near the walker now; whether that changed. */
	bool SeeMat() const
	{
		double x = 0, y = 0;
		const bool near = FirstPersonWalkerAt(x, y) && ThreeDMatNear(x, y, THREE_D_SELLER_REACH_M);
		if (near == this->mat) return false;
		this->mat = near;
		return true;
	}

	/** Whether a nurse of a church stands near the walker now; whether that changed. */
	bool SeeNurse() const
	{
		double x = 0, y = 0;
		const bool near = FirstPersonWalkerAt(x, y) && ThreeDNurseNear(x, y, THREE_D_SELLER_REACH_M);
		if (near == this->nurse) return false;
		this->nurse = near;
		return true;
	}

	/** The seller of dogs near the walker now, and what it sells; whether that changed. */
	bool SeeSeller() const
	{
		double x = 0, y = 0;
		const ThreeDDogSeller *s = FirstPersonWalkerAt(x, y) ? ThreeDDogSellerNear(x, y, THREE_D_SELLER_REACH_M) : nullptr;
		std::string name = s != nullptr ? s->name : std::string();
		std::vector<std::string> dogs = s != nullptr ? s->offer : std::vector<std::string>();
		if (name == this->seller && dogs == this->dogs) return false;
		this->seller = std::move(name);
		this->dogs = std::move(dogs);
		return true;
	}

	WalkerInventoryWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->CreateNestedTree();
		this->vscroll = this->GetScrollbar(WID_WI_SCROLLBAR);
		this->vscroll->SetStepSize(GetCharacterHeight(FontSize::Normal) + 3);
		this->FinishInitNested(number);
		this->shop = FirstPersonShopNearby();
		this->SeeSeller();
	}

	/** The walker walks on: what is sold where it stands now, where it is; and the weapon in its hand. */
	void OnRealtimeTick([[maybe_unused]] uint delta_ms) override
	{
		TileIndex now = FirstPersonShopNearby();
		const WalkerItem hand = FirstPersonWeaponInHand();
		std::string where = WalkerWhere();
		if (this->SeeSeller() || this->SeeMat() || this->SeeNurse() || this->SeeNearPlayer() || now != this->shop || hand != this->in_hand || where != this->where) {
			this->shop = now;
			this->in_hand = hand;
			this->where = std::move(where);
			this->SetWidgetDirty(WID_WI_LIST);
		}
	}

	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		this->SetWidgetDirty(WID_WI_LIST);
	}

	void OnResize() override
	{
		this->vscroll->SetCapacityFromWidget(this, WID_WI_LIST, WidgetDimensions::scaled.framerect.Vertical());
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_WI_LIST) return;
		this->lines.clear();
		/* The list scrolled: drawn in the panel only (a line half out of it cut off, not over the window's edge). */
		const Rect fr = r.Shrink(WidgetDimensions::scaled.framerect);
		this->list_top = fr.top;
		DrawPixelInfo tmp_dpi;
		if (!FillDrawPixelInfo(&tmp_dpi, fr)) return;
		AutoRestoreBackup dpi_backup(_cur_dpi, &tmp_dpi);
		const int scroll = this->vscroll->GetPosition();
		const Rect ir{0, -scroll, fr.Width() - 1, fr.Height() - 1};
		int y = ir.top;
		this->DrawList(ir, y);
		for (Line &l : this->lines) {
			l.top += scroll;
			l.bottom += scroll;
		}
		/* How long the list is: the scrollbar's length (after the list, so drawn as it is now). */
		const int height = y + scroll;
		if (this->vscroll->GetCount() != height) {
			this->vscroll->SetCount(height);
			this->SetWidgetDirty(WID_WI_SCROLLBAR);
			if (this->vscroll->GetPosition() != scroll) this->SetWidgetDirty(WID_WI_LIST);
		}
	}

	/**
	 * The list: the health, where the walker is, what it carries, what is sold near.
	 * @param ir where, its top scrolled
	 * @param[in,out] y the top of the next line
	 */
	void DrawList(const Rect &ir, int &y) const
	{
		const int lh = GetCharacterHeight(FontSize::Normal) + 3;
		const Company *c = Company::GetIfValid(_local_company);
		const PlayerWalker *pw = LocalWalker();
		if (c == nullptr || pw == nullptr) {
			DrawString(ir.left, ir.right, y, STR_WALKER_NO_COMPANY, TextColour::White);
			y += lh;
			/* A spectator walking about (the Zevl) waves too (the player, 31. 12.: "pozorovatel muže mit gesta"). */
			this->DrawGestures(ir, y);
			return;
		}

		/* The health, and a bar of it. */
		DrawString(ir.left, ir.right, y, GetString(STR_WALKER_HEALTH, pw->walker_health, WALKER_HEALTH_MAX), TextColour::White);
		const int bar_left = ir.left + ir.Width() / 2, bar_top = y + 3, bar_bottom = y + lh - 4;
		GfxFillRect(bar_left, bar_top, ir.right, bar_bottom, GetColourGradient(Colours::Grey, Shade::Darkest));
		GfxFillRect(bar_left, bar_top, bar_left + (ir.right - bar_left) * pw->walker_health / WALKER_HEALTH_MAX, bar_bottom, GetColourGradient(Colours::Red, Shade::Light));
		y += lh;
		/* Where the walker is. */
		this->where = WalkerWhere();
		if (!this->where.empty()) {
			DrawString(ir.left, ir.right, y, this->where, TextColour::White);
			y += lh;
		}
		y += 4;

		/* What it carries; the beer and the marijuana used with a click, a weapon taken in the hand (as its key 1 to 5
		 * does in the view from the first person, Morrowind's quick keys) or put away. */
		DrawString(ir.left, ir.right, y, STR_WALKER_CARRIED, TextColour::Yellow);
		y += lh;
		if (FirstPersonOpen()) {
			DrawString(ir.left + 8, ir.right, y, STR_WALKER_QUICK_KEYS_HINT, TextColour::Silver);
			y += lh;
		}
		const WalkerItem hand = FirstPersonWeaponInHand();
		for (uint8_t i = 0; i < to_underlying(WalkerItem::End); i++) {
			const WalkerItem item = static_cast<WalkerItem>(i);
			const uint count = pw->walker_items[i];
			if (count == 0) continue;
			const WalkerItemSpec &spec = GetWalkerItemSpec(item);
			/* Its quick key before it, when the player put it under one. */
			const auto quick = std::ranges::find(pw->walker_quick, i);
			const std::string name = quick != pw->walker_quick.end() ? GetString(STR_WALKER_ITEM_COUNT_KEY, quick - pw->walker_quick.begin() + 1, spec.name, count) : GetString(STR_WALKER_ITEM_COUNT, spec.name, count);
			DrawString(ir.left + 8, ir.right, y, name, item == hand ? TextColour::Yellow : TextColour::White);
			const int key = FirstPersonWeaponKey(item);
			if (spec.heal != 0) {
				DrawString(ir.left, ir.right, y, GetString(STR_WALKER_USE, spec.heal), TextColour::Orange, AlignmentH::End);
				this->lines.push_back({y, y + lh, item, LineDoes::Use});
			} else if (item == WalkerItem::Seedling && FirstPersonOpen()) {
				DrawString(ir.left, ir.right, y, STR_WALKER_PLANT, TextColour::Orange, AlignmentH::End);
				this->lines.push_back({y, y + lh, item, LineDoes::Plant});
			} else if (IsWalkerTentItem(item) && FirstPersonOpen()) {
				DrawString(ir.left, ir.right, y, STR_WALKER_PITCH, TextColour::Orange, AlignmentH::End);
				this->lines.push_back({y, y + lh, item, LineDoes::Pitch});
			} else if (item == WalkerItem::Robot && FirstPersonOpen()) {
				/* The robot photographer taken out beside the walker, or put away (walker_robot.h). */
				const bool out = WalkerRobotOut();
				DrawString(ir.left, ir.right, y, out ? STR_WALKER_ROBOT_PUT_AWAY : STR_WALKER_ROBOT_TAKE_OUT, out ? TextColour::Green : TextColour::Orange, AlignmentH::End);
				this->lines.push_back({y, y + lh, item, LineDoes::Robot});
			} else if (key != 0 && FirstPersonOpen()) {
				DrawString(ir.left, ir.right, y, item == hand ? STR_WALKER_IN_HAND : STR_WALKER_TAKE, item == hand ? TextColour::Green : TextColour::Orange, AlignmentH::End);
				this->lines.push_back({y, y + lh, item, LineDoes::Hand});
			} else if (spec.kind == WalkerItemKind::Light && FirstPersonOpen()) {
				const bool lit = FirstPersonLightInHand() == item;
				DrawString(ir.left, ir.right, y, lit ? STR_WALKER_LIGHT_IN_HAND : STR_WALKER_TAKE_LIGHT, lit ? TextColour::Green : TextColour::Orange, AlignmentH::End);
				this->lines.push_back({y, y + lh, item, LineDoes::Light});
			}
			y += lh;
		}
		/* The walker's dog, let go with a click. */
		if (const ThreeDAnimal *dog = pw->walker_pet.empty() ? nullptr : GetThreeDAnimal(pw->walker_pet); dog != nullptr) {
			DrawString(ir.left + 8, ir.right, y, GetString(STR_WALKER_YOUR_DOG, dog->Title()), TextColour::White);
			DrawString(ir.left, ir.right, y, STR_WALKER_LET_DOG_GO, TextColour::Orange, AlignmentH::End);
			this->lines.push_back({y, y + lh, WalkerItem::End, LineDoes::LetDogGo});
			y += lh;
		}
		/* The walker's health insurance, so many days of it left (CmdBuyWalkerNurse()). */
		if (WalkerInsured(*pw)) {
			DrawString(ir.left + 8, ir.right, y, GetString(STR_WALKER_INSURED, (pw->walker_nurse_until - TimerGameEconomy::date).base()), TextColour::White);
			y += lh;
		}
		/* The Houba coin: one for each mushroom picked, drawn into a wallet by a QR code (houba_coin.h). The button
		 * works with a server set and ten mushrooms at least, or for the drawing waiting already (shown again). */
		if (c->houba_coin_k_vyberu != 0 || !c->houba_coin_vyber_id.empty()) {
			DrawString(ir.left + 8, ir.right, y, GetString(STR_WALKER_HOUBA_COIN, c->houba_coin_k_vyberu), TextColour::White);
			const bool waiting = !c->houba_coin_vyber_id.empty();
			if (HoubaCoinServer().empty()) {
				DrawString(ir.left, ir.right, y, STR_WALKER_HOUBA_COIN_OFF, TextColour::Grey, AlignmentH::End);
			} else if (waiting || c->houba_coin_k_vyberu >= HOUBA_COIN_DRAW_MIN) {
				DrawString(ir.left, ir.right, y, waiting ? STR_WALKER_HOUBA_COIN_SHOW : STR_WALKER_HOUBA_COIN_DRAW, TextColour::Orange, AlignmentH::End);
				this->lines.push_back({y, y + lh, WalkerItem::End, LineDoes::HoubaCoin});
			} else {
				DrawString(ir.left, ir.right, y, GetString(STR_WALKER_HOUBA_COIN_TOO_FEW, HOUBA_COIN_DRAW_MIN), TextColour::Grey, AlignmentH::End);
			}
			y += lh;
			if (waiting) {
				DrawString(ir.left + 8, ir.right, y, GetString(STR_WALKER_HOUBA_COIN_WAITING, c->houba_coin_vyber_n), TextColour::Silver);
				y += lh;
			}
		}
		y += 4;

		/* The dogs of a seller near; bought with a click (the walker's dog then, instead of the one it had). */
		this->SeeSeller();
		const ThreeDAnimal *seller = this->seller.empty() ? nullptr : GetThreeDAnimal(this->seller);
		if (seller != nullptr) {
			DrawString(ir.left, ir.right, y, GetString(STR_WALKER_DOGS_FOR_SALE, seller->Title()), TextColour::Yellow);
			y += lh;
			for (const std::string &name : this->dogs) {
				const ThreeDAnimal *dog = GetThreeDAnimal(name);
				if (dog == nullptr) continue;
				DrawString(ir.left + 8, ir.right, y, GetString(STR_WALKER_DOG, dog->Title()), name == pw->walker_pet ? TextColour::Yellow : TextColour::White);
				DrawString(ir.left, ir.right, y, GetString(STR_WALKER_BUY, WalkerPetPrice(name)), TextColour::Green, AlignmentH::End);
				this->lines.push_back({y, y + lh, WalkerItem::End, LineDoes::BuyDog, name});
				y += lh;
			}
			y += 4;
		}

		/* Mat walking by: his marijuana, a piece at a time (the player, 21. 10.). */
		this->SeeMat();
		if (this->mat) {
			DrawString(ir.left, ir.right, y, STR_WALKER_MAT_SELLS, TextColour::Yellow);
			y += lh;
			DrawString(ir.left + 8, ir.right, y, GetWalkerItemSpec(WalkerItem::Marijuana).name, TextColour::White);
			DrawString(ir.left, ir.right, y, GetString(STR_WALKER_BUY, WalkerItemPrice(WalkerItem::Marijuana)), TextColour::Green, AlignmentH::End);
			this->lines.push_back({y, y + lh, WalkerItem::Marijuana, LineDoes::BuyOfMat});
			y += lh + 4;
		}

		/* A nurse before a church: the health insurance, a month of it with a click (the player, 28. 10.). */
		this->SeeNurse();
		if (this->nurse) {
			DrawString(ir.left, ir.right, y, STR_WALKER_NURSE_SELLS, TextColour::Yellow);
			y += lh;
			DrawString(ir.left + 8, ir.right, y, GetString(STR_WALKER_NURSE_INSURANCE, WALKER_NURSE_DAYS), TextColour::White);
			DrawString(ir.left, ir.right, y, GetString(STR_WALKER_BUY, WalkerNursePrice()), TextColour::Green, AlignmentH::End);
			this->lines.push_back({y, y + lh, WalkerItem::End, LineDoes::BuyNurse});
			y += lh + 4;
		}

		/* What is sold here; bought with a click. Matylda's seedlings at the pub under her name. */
		const StringID place = WalkerShopName(this->shop);
		if (place == INVALID_STRING_ID) {
			if (seller == nullptr && !this->mat && !this->nurse) y = DrawStringMultiLine(ir.left, ir.right, y, INT32_MAX, STR_WALKER_NOTHING_FOR_SALE, TextColour::Silver);
			this->DrawGestures(ir, y);
			return;
		}
		auto sale = [&](WalkerItem item) {
			const uint16_t pack = WalkerItemPack(item);
			DrawString(ir.left + 8, ir.right, y, pack > 1 ? fmt::format("{} ×{}", GetString(GetWalkerItemSpec(item).name), pack) : GetString(GetWalkerItemSpec(item).name), TextColour::White);
			DrawString(ir.left, ir.right, y, GetString(STR_WALKER_BUY, WalkerItemPrice(item)), TextColour::Green, AlignmentH::End);
			this->lines.push_back({y, y + lh, item, LineDoes::Buy});
			y += lh;
		};
		DrawString(ir.left, ir.right, y, GetString(STR_WALKER_FOR_SALE, place), TextColour::Yellow);
		y += lh;
		for (uint8_t i = 0; i < to_underlying(WalkerItem::End); i++) {
			const WalkerItem item = static_cast<WalkerItem>(i);
			if (item != WalkerItem::Seedling && IsWalkerItemSoldAt(item, this->shop)) sale(item);
		}
		if (IsWalkerItemSoldAt(WalkerItem::Seedling, this->shop)) {
			y += 4;
			DrawString(ir.left, ir.right, y, STR_WALKER_MATYLDA_SELLS, TextColour::Yellow);
			y += lh;
			sale(WalkerItem::Seedling);
		}
		this->DrawGestures(ir, y);
	}

	/**
	 * The gestures, at the end of the list (the player: "gesta na konci inventáře: kouření, mávání, podání ruky"): with
	 * the view from the first person open; the others see them (network_walkers.h).
	 */
	void DrawGestures(const Rect &ir, int &y) const
	{
		if (!FirstPersonOpen()) return;
		const int lh = GetCharacterHeight(FontSize::Normal) + 3;
		/* Things to give another player near (the player, 27. 12.: "dát věc"): a pack of ammunition, else one. */
		this->SeeNearPlayer();
		const PlayerWalker *pw = LocalWalker();
		if (this->near_player != ClientID::Invalid && pw != nullptr) {
			y += 4;
			DrawString(ir.left, ir.right, y, GetString(STR_WALKER_GIVE_TO, NetworkWalkerName(this->near_player)), TextColour::Yellow);
			y += lh;
			for (uint8_t i = 0; i < to_underlying(WalkerItem::End); i++) {
				const WalkerItem item = static_cast<WalkerItem>(i);
				const uint count = pw->walker_items[i];
				/* Not what every walker has and cannot give (CmdGiveWalkerItem()): the fists, the robot. */
				if (count == 0 || item == WalkerItem::Fists || item == WalkerItem::Robot) continue;
				const uint n = std::min<uint>(count, GetWalkerItemSpec(item).kind == WalkerItemKind::Ammunition ? WalkerItemPack(item) : 1);
				DrawString(ir.left + 8, ir.right, y, GetString(STR_WALKER_ITEM_COUNT, GetWalkerItemSpec(item).name, count), TextColour::White);
				DrawString(ir.left, ir.right, y, GetString(STR_WALKER_GIVE, n), TextColour::Orange, AlignmentH::End);
				this->lines.push_back({y, y + lh, item, LineDoes::Give});
				y += lh;
			}
		}
		y += 4;
		DrawString(ir.left, ir.right, y, STR_WALKER_GESTURES, TextColour::Yellow);
		y += lh;
		const NetworkWalkerAction now = FirstPersonGestureNow();
		const std::pair<NetworkWalkerAction, StringID> gestures[] = {
			{NetworkWalkerAction::Smokes, STR_WALKER_GESTURE_SMOKE},
			{NetworkWalkerAction::Waves, STR_WALKER_GESTURE_WAVE},
			{NetworkWalkerAction::Handshake, STR_WALKER_GESTURE_HANDSHAKE},
		};
		for (const auto &[g, name] : gestures) {
			DrawString(ir.left + 8, ir.right, y, name, g == now ? TextColour::Yellow : TextColour::White);
			DrawString(ir.left, ir.right, y, g == now ? STR_WALKER_GESTURE_ON : STR_WALKER_GESTURE_DO, g == now ? TextColour::Green : TextColour::Orange, AlignmentH::End);
			this->lines.push_back({y, y + lh, WalkerItem::End, LineDoes::Gesture, {}, g});
			y += lh;
		}
	}

	void OnMouseOver(Point pt, WidgetID widget) override
	{
		this->mouse = widget == WID_WI_LIST ? pt : Point{-1, -1};
	}

	/** The line drawn at a point of the window, nullptr none. */
	const Line *LineAt(Point pt) const
	{
		const Rect fr = this->GetWidget<NWidgetBase>(WID_WI_LIST)->GetCurrentRect().Shrink(WidgetDimensions::scaled.framerect);
		if (pt.x < fr.left || pt.x > fr.right || pt.y < fr.top || pt.y > fr.bottom) return nullptr;
		const int at = pt.y - this->list_top + this->vscroll->GetPosition();
		for (const Line &l : this->lines) {
			if (at >= l.top && at < l.bottom) return &l;
		}
		return nullptr;
	}

	/**
	 * 1 to 9 (Morrowind's quick keys; the player, 23. 10.: "the player assigns them, what is under 1 and under 2"): the
	 * thing carried under the mouse put under the key; with the mouse over no such thing, the key does what it does in
	 * the view from the first person.
	 */
	EventState OnKeyPress(char32_t key, [[maybe_unused]] uint16_t keycode) override
	{
		if (key < '1' || key > '9') return EventState::NotHandled;
		const int k = static_cast<int>(key - '1');
		const Line *l = this->LineAt(this->mouse);
		if (l != nullptr && (l->does == LineDoes::Use || l->does == LineDoes::Hand || l->does == LineDoes::Light)) {
			Command<Commands::SetWalkerQuickKey>::Post(static_cast<uint8_t>(k), l->item);
		} else {
			FirstPersonQuickKey(k);
		}
		return EventState::Handled;
	}

	void OnClick(Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget != WID_WI_LIST) return;
		const Rect fr = this->GetWidget<NWidgetBase>(WID_WI_LIST)->GetCurrentRect().Shrink(WidgetDimensions::scaled.framerect);
		if (pt.y < fr.top || pt.y > fr.bottom) return;
		const int at = pt.y - this->list_top + this->vscroll->GetPosition();
		for (const Line &l : this->lines) {
			if (at < l.top || at >= l.bottom) continue;
			switch (l.does) {
				case LineDoes::Buy:
					Command<Commands::BuyWalkerItem>::Post(STR_ERROR_WALKER_CAN_T_BUY, this->shop, l.item);
					break;
				case LineDoes::Use: {
					const TileIndex here = FirstPersonWalkerTile();
					Command<Commands::UseWalkerItem>::Post(STR_ERROR_WALKER_CAN_T_USE, IsValidTile(here) ? here : TileIndex{}, l.item);
					break;
				}
				case LineDoes::Hand:
					FirstPersonTakeWeapon(l.item);
					this->in_hand = FirstPersonWeaponInHand();
					this->SetWidgetDirty(WID_WI_LIST);
					break;
				case LineDoes::Light:
					FirstPersonTakeLight(l.item);
					this->SetWidgetDirty(WID_WI_LIST);
					break;
				case LineDoes::BuyDog:
					Command<Commands::BuyWalkerPet>::Post(STR_ERROR_WALKER_CAN_T_BUY, l.dog);
					break;
				case LineDoes::LetDogGo:
					Command<Commands::BuyWalkerPet>::Post(std::string());
					break;
				case LineDoes::Plant: {
					/* In front of the walker, a step away. */
					double x = 0, y = 0;
					if (!FirstPersonWalkerAt(x, y)) break;
					const double h = FirstPersonWalkerHeading();
					const double ahead = WALKER_PLANT_AHEAD_M * OBJECT_UNITS_PER_METRE;
					Command<Commands::PlantWalkerSeedling>::Post(STR_ERROR_WALKER_CAN_T_PLANT, static_cast<int32_t>(std::lround(x + std::cos(h) * ahead)), static_cast<int32_t>(std::lround(y + std::sin(h) * ahead)));
					break;
				}
				case LineDoes::BuyOfMat:
					Command<Commands::BuyWalkerItem>::Post(STR_ERROR_WALKER_CAN_T_BUY, WALKER_SOLD_BY_MAT, l.item);
					break;
				case LineDoes::BuyNurse:
					Command<Commands::BuyWalkerNurse>::Post(STR_ERROR_WALKER_CAN_T_BUY, 1);
					break;
				case LineDoes::Pitch: {
					/* On the tile beside the walker's the way it looks (of the eight), in its middle, its entrance to the
					 * walker; its cloth a colour of its palette by chance (the player: "the colour by chance"). */
					double x = 0, y = 0;
					if (!FirstPersonWalkerAt(x, y)) break;
					const auto [tile, facing] = WalkerTentPlace(x, y, FirstPersonWalkerHeading());
					Command<Commands::PitchWalkerTent>::Post(STR_ERROR_WALKER_CAN_T_PITCH, tile, l.item, facing, static_cast<uint8_t>(InteractiveRandomRange(256)));
					break;
				}
				case LineDoes::Give: {
					const PlayerWalker *pw = LocalWalker();
					if (pw == nullptr || this->near_player == ClientID::Invalid) break;
					const uint count = pw->walker_items[to_underlying(l.item)];
					const uint n = std::min<uint>(count, GetWalkerItemSpec(l.item).kind == WalkerItemKind::Ammunition ? WalkerItemPack(l.item) : 1);
					if (n > 0) Command<Commands::GiveWalkerItem>::Post(STR_ERROR_WALKER_CAN_T_GIVE, static_cast<uint32_t>(to_underlying(this->near_player)), l.item, static_cast<uint16_t>(n));
					break;
				}
				case LineDoes::Robot:
					WalkerRobotTakeOut(!WalkerRobotOut());
					this->SetWidgetDirty(WID_WI_LIST);
					break;
				case LineDoes::Gesture:
					FirstPersonGesture(l.gesture);
					this->SetWidgetDirty(WID_WI_LIST);
					break;
				case LineDoes::HoubaCoin: {
					/* A drawing waiting is shown again, the same code: no new one, nothing given back. */
					const Company *c = Company::GetIfValid(_local_company);
					if (c != nullptr && c->houba_coin_vyber_id.empty() && !Command<Commands::HoubaCoinStartDrawing>::Post(STR_ERROR_CAN_T_DRAW_HOUBA_COIN, NewHoubaCoinId())) break;
					ShowHoubaCoinWindow();
					break;
				}
			}
			return;
		}
	}
};

static WindowDesc _walker_inventory_desc(
	WindowPosition::Automatic, "walker_inventory", 0, 0,
	WindowClass::WalkerInventory, WindowClass::None,
	{},
	_nested_walker_inventory_widgets
);

/** Open the walker's inventory to give things to another player at any distance (the meeting's WALKER_MEET_GIVE). */
void ShowWalkerInventoryGiving(ClientID other)
{
	ClaimLocalWalker();
	WalkerInventoryWindow::giving_to = other;
	WalkerInventoryWindow *w = AllocateWindowDescFront<WalkerInventoryWindow>(_walker_inventory_desc, 0);
	if (w == nullptr) w = static_cast<WalkerInventoryWindow *>(FindWindowById(WindowClass::WalkerInventory, 0));
	if (w != nullptr) {
		w->SeeNearPlayer();
		w->InvalidateData();
	}
}

/** Open the walker's inventory, or bring it to the front. */
void ShowWalkerInventoryWindow()
{
	ClaimLocalWalker();
	AllocateWindowDescFront<WalkerInventoryWindow>(_walker_inventory_desc, 0);
}

/**
 * The rig: a click on the line of a thing in the inventory open, as drawn last (its window focused, as a click does).
 * @return what the line said a click does: "pouzit", "koupit", "ruka", or "" for no such line
 */
std::string RigWalkerInventoryClick(WalkerItem item)
{
	WalkerInventoryWindow *w = static_cast<WalkerInventoryWindow *>(FindWindowById(WindowClass::WalkerInventory, 0));
	if (w == nullptr) return {};
	for (const WalkerInventoryWindow::Line &l : w->lines) {
		if (l.item != item) continue;
		SetFocusedWindow(w);
		/* Scrolled to it first, as the player would. */
		w->vscroll->ScrollTowards(l.bottom - 1);
		w->vscroll->ScrollTowards(l.top);
		w->SetDirty();
		w->OnClick({w->width / 2, w->list_top + l.top - w->vscroll->GetPosition() + 1}, WID_WI_LIST, 1);
		return l.does == WalkerInventoryWindow::LineDoes::Buy ? "koupit" : l.does == WalkerInventoryWindow::LineDoes::Use ? "pouzit" : "ruka";
	}
	return {};
}

/**
 * The rig: the mouse over the line of a thing in the inventory open and a key pressed, as the player puts it under a
 * quick key (OnKeyPress()); what is under the keys after.
 */
std::string RigWalkerInventoryQuickKey(WalkerItem item, int key)
{
	WalkerInventoryWindow *w = static_cast<WalkerInventoryWindow *>(FindWindowById(WindowClass::WalkerInventory, 0));
	if (w == nullptr) return "zadne okno";
	for (const WalkerInventoryWindow::Line &l : w->lines) {
		if (l.item != item) continue;
		w->vscroll->ScrollTowards(l.bottom - 1);
		w->vscroll->ScrollTowards(l.top);
		w->OnMouseOver({w->width / 2, w->list_top + l.top - w->vscroll->GetPosition() + 1}, WID_WI_LIST);
		w->OnKeyPress(static_cast<char32_t>('0' + key), 0);
		const PlayerWalker *c = LocalWalker();
		std::string s;
		if (c != nullptr) {
			for (uint8_t k : c->walker_quick) s += fmt::format(" {}", k);
		}
		return "klavesy" + s;
	}
	return "zadny radek";
}

/** The rig: the list in the inventory open scrolled so far, pixels; its length, how much of it is seen, where it is. */
std::string RigWalkerInventoryScroll(int pos)
{
	WalkerInventoryWindow *w = static_cast<WalkerInventoryWindow *>(FindWindowById(WindowClass::WalkerInventory, 0));
	if (w == nullptr) return "zadne okno";
	w->vscroll->SetPosition(pos);
	w->SetDirty();
	return fmt::format("delka {} videt {} pozice {}", w->vscroll->GetCount(), w->vscroll->GetCapacity(), w->vscroll->GetPosition());
}
