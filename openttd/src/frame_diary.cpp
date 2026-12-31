/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file frame_diary.cpp The diary of the frames, snimky.log (frame_diary.h). */

#include "stdafx.h"
#include "frame_diary.h"
#include "fileio_func.h"
#include "window_func.h"
#include "window_type.h"
#include "openttd.h"
#include "settings_type.h"
#include "window_gui.h"
#include "viewport_type.h"
#include "three_d_gpu.h"
#include "viewport_func.h"
#include "network/network.h"
#include "3rdparty/fmt/format.h"
#if defined(_WIN32)
#include "os/windows/win32.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <utility>
#include <charconv>
#include <chrono>
#include <ctime>
#include <optional>
#include <string>
#include <vector>

#if defined(_WIN32)
#	include <windows.h>
#	include <psapi.h>
#	include <malloc.h>
#elif defined(__linux__)
#	include <unistd.h>
#	include <malloc.h>
#endif

#include "safeguards.h"

std::string TakeTurnedTimesForDiary(int frames); // viewport.cpp
uint32_t FirstPersonCell(); // first_person_gui.cpp
std::string TakeCellWalkersForDiary(uint32_t cell, int seconds); // network/network_walkers.cpp
extern double _object_picture_ms, _object_picture_thread_ms, _likeness_picture_ms;
extern uint64_t _object_pictures_made, _object_pictures_made_thread, _likeness_pictures_made;

/**
 * The pictures of 3D objects made since the last line (the vehicles' on the main thread and on theirs, the likenesses),
 * and what the card did: the player's log of 25. 10. had the card hold more and more (268 to 882 MB) while a few things
 * moved at 4 frames a second -- whether pictures are made again and again shows here.
 */
static std::string TakePicturesForDiary()
{
	/* What the main thread read itself (a shape, a texture of a 3D object) or waited for: a click held up by it (#329). */
	extern std::atomic<uint64_t> _three_d_main_made;
	extern std::atomic<int64_t> _three_d_main_made_us, _three_d_main_waited_us, _three_d_main_longest_us;
	extern std::string TakeThreeDMainKinds();
	std::string s = fmt::format("objektu {} ({:.0f} ms), na vlakne {} ({:.0f} ms), podoby {} ({:.0f} ms); nacteno hlavnim vlaknem {} ({:.0f} ms, cekani {:.0f} ms, nejdel {:.0f} ms: {}); {}", _object_pictures_made, _object_picture_ms,
			_object_pictures_made_thread, _object_picture_thread_ms, _likeness_pictures_made, _likeness_picture_ms,
			_three_d_main_made.exchange(0), _three_d_main_made_us.exchange(0) / 1000.0, _three_d_main_waited_us.exchange(0) / 1000.0, _three_d_main_longest_us.exchange(0) / 1000.0, TakeThreeDMainKinds(), ThreeDGpuTimes());
	_object_picture_ms = _object_picture_thread_ms = _likeness_picture_ms = 0;
	_object_pictures_made = _object_pictures_made_thread = _likeness_pictures_made = 0;
	return s;
}

/**
 * What the 3D objects hold (DescribeThreeDObjectMemory()) and their pictures (DescribeThreeDPictureMemory()), and how
 * often what was not drawn for two minutes was let go of, or had to wait (ForgetUnusedThreeDObjectsNow()): the player's
 * log of 2. 11. had the memory grow from the eyes to 3.2 GB, Android killing the game, and no word of what it was.
 */
static std::string TakeThreeDMemoryForDiary()
{
	extern std::string DescribeThreeDObjectMemory();
	extern std::string DescribeThreeDPictureMemory();
	extern uint64_t _three_d_forgets_done, _three_d_forgets_put_off;
	extern void TakeSpriteCacheChurn(uint64_t &dropped, double &dropped_mb, uint64_t &reloaded, double &reload_ms);
	extern std::string DescribeSlowestSpriteReloads();
	uint64_t dropped = 0, reloaded = 0;
	double dropped_mb = 0, reload_ms = 0;
	const std::string slowest = DescribeSlowestSpriteReloads();
	TakeSpriteCacheChurn(dropped, dropped_mb, reloaded, reload_ms);
	extern std::string TakeObjectSpritesMade();
	extern std::string TakeThreeDForgetTimes();
	extern std::string TakeSpriteFirstReads();
	std::string s = fmt::format("{}; {}, vyhozeno {} ({:.1f} MB), znovu nacteno {} ({:.0f} ms; nejpomalejsi {}), {}, {}; zapomenuti {} za {}, odlozeno {}", DescribeThreeDObjectMemory(), DescribeThreeDPictureMemory(),
			dropped, dropped_mb, reloaded, reload_ms, slowest, TakeSpriteFirstReads(), TakeObjectSpritesMade(), _three_d_forgets_done, TakeThreeDForgetTimes(), _three_d_forgets_put_off);
	_three_d_forgets_done = _three_d_forgets_put_off = 0;
	return s;
}

namespace {

constexpr std::chrono::seconds DIARY_EVERY{5}; ///< a line so often
constexpr int DIARY_LINES = 5000;              ///< and no more than so many (about seven hours)

/** A sum of times from another thread, and their longest, microseconds. */
struct Times {
	std::atomic<uint64_t> sum{0};
	std::atomic<uint64_t> longest{0};
	std::atomic<uint32_t> count{0};

	void Add(double ms)
	{
		const uint64_t us = static_cast<uint64_t>(std::max(0.0, ms) * 1000.0);
		this->sum += us;
		this->count++;
		uint64_t was = this->longest.load();
		while (us > was && !this->longest.compare_exchange_weak(was, us)) {}
	}

	/** Its count, average and longest since the last time, milliseconds; started again. */
	std::string Take()
	{
		const uint32_t n = this->count.exchange(0);
		const uint64_t sum = this->sum.exchange(0), longest = this->longest.exchange(0);
		if (n == 0) return "-";
		return fmt::format("{}x prumer {:.0f} ms nejdel {:.0f} ms", n, sum / 1000.0 / n, longest / 1000.0);
	}
};

Times _game_ticks;    ///< the game's ticks (its own thread)
/* The parts of "okna" (the player's #299 log: from the eyes, "okna" was ~220 ms a frame while the eyes' own work was
 * a tenth of that -- where the rest goes was not written anywhere): the windows' clocks (the walker's step in them),
 * the dirty pieces of the screen drawn, of that the map's blocks, the canvas of the view from the eyes, and in the
 * map's blocks the wait for the card laying the ground. */
Times _windows_timers; ///< the windows' clocks (TimerWindow, the realtime ticks)
Times _windows_blocks; ///< the dirty pieces of the screen drawn (DrawDirtyBlocks())
Times _map_blocks;     ///< of them, the map's blocks (ViewportDoDraw())
Times _eye_window;     ///< and the canvas of the view from the eyes (its window's DrawWidget)
Times _ground_waits;   ///< waits for the card laying the ground of the turned map (FinishTurnedGround())
Times _eye_collected; ///< the view from the eyes collected (the main thread)
static int _eye_collected_alongside = 0; ///< of them, while the card drew the frame before (EyeView() of viewport.cpp)
/* Of the collecting, its stages (CabViewCamera::stage) and the time the main thread itself worked in it
 * (FrameDiaryThreadCpuMs()): the rest of it the thread waited -- for a lock, or for a core. On the phone a collecting
 * takes 50 to 100 ms where the rig's takes 3 to 6 (the player's diary of 20. 11., #385), and nothing told which. */
static constexpr int EYE_STAGES = 7;
static double _eye_stage_ms[EYE_STAGES] = {};
static int _eye_stages_n = 0;
static double _eye_cpu_ms = 0;
static int _eye_cpu_n = 0;

/** The view from the eyes collected since the last time (_eye_collected), and how many of them alongside the card; started again. */
static std::string EyeCollectedTaken()
{
	std::string out = _eye_collected.Take();
	if (_eye_collected_alongside > 0) out += fmt::format(" (soubezne {}x)", _eye_collected_alongside);
	_eye_collected_alongside = 0;
	if (_eye_stages_n > 0) {
		const double n = _eye_stages_n;
		const double *s = _eye_stage_ms;
		out += fmt::format(" po castech ms: dlazdice {:.1f}, sber {:.1f}, textura zeme {:.1f}, zem {:.1f}, mosty a objekty {:.1f}, plakaty a postavy {:.1f}, mlha a noc {:.1f}",
				s[0] / n, s[1] / n, s[2] / n, s[3] / n, s[4] / n, s[5] / n, s[6] / n);
	}
	if (_eye_cpu_n > 0) out += fmt::format(", z toho pracoval procesor {:.0f} ms", _eye_cpu_ms / _eye_cpu_n);
	std::fill(std::begin(_eye_stage_ms), std::end(_eye_stage_ms), 0.0);
	_eye_stages_n = 0;
	_eye_cpu_ms = 0;
	_eye_cpu_n = 0;
	return out;
}
Times _eye_drawn;     ///< and drawn (its thread)
Times _eye_prepared;  ///< of that on the card: its steps and triangles made ready by the processor
Times _eye_card;      ///< and the card's own work (ThreeDGpuRenderEyeFrame(): sent, drawn, shown)
/* The dirty pieces drawn by the kind of their window (the player's log of 5. 11.: buying in a depot with twenty
 * windows of vehicles open, "okna" 100 to 600 ms a frame, the map's blocks a millisecond -- which windows it was, not
 * written): the pieces each kind painted and how long (Window::OnPaint() in DrawOverlappedWindow()). */
constexpr size_t PAINT_KINDS = 1024;
std::array<uint32_t, PAINT_KINDS> _paint_count{};
std::array<double, PAINT_KINDS> _paint_ms{};
std::atomic<uint64_t> _eye_corners{0};   ///< the triangles' corners sent to the card, all the frames together
std::atomic<uint32_t> _eye_by_cpu{0};    ///< frames the processor drew (no card, or one the card could not)

/* The frames of the drawing since the last line (the main thread only). */
int _frames = 0;
uint32_t _most_messages = 0; ///< the most system's messages a frame handled
FrameDiaryParts _sum{};
FrameDiaryParts _longest{};
std::chrono::steady_clock::time_point _since{};
std::optional<FileHandle> _diary;
int _lines = 0;

/** The name of a kind of window in the diary: the ones a slow frame was seen in by name, the others by number. */
std::string KindName(size_t kind)
{
	switch (static_cast<WindowClass>(kind)) {
		case WindowClass::MainWindow: return "mapa";
		case WindowClass::VehicleView: return "vozidlo";
		case WindowClass::VehicleDepot: return "depo";
		case WindowClass::BuildVehicle: return "nakup";
		case WindowClass::VehicleDetails: return "podrobnosti";
		case WindowClass::VehicleRefit: return "prestavba";
		case WindowClass::VehicleOrders: return "rozkazy";
		case WindowClass::VehicleTimetable: return "jizdni rad";
		case WindowClass::MainToolbar: return "lista";
		case WindowClass::Statusbar: return "stav";
		case WindowClass::News: return "zpravy";
		case WindowClass::FirstPerson: return "oci";
		default: return fmt::format("druh {}", kind);
	}
}

/** The kinds of windows that painted the longest since the last line (the five longest), started again. */
std::string TakeWindowPaints()
{
	std::vector<size_t> kinds;
	for (size_t k = 0; k < PAINT_KINDS; k++) {
		if (_paint_count[k] > 0) kinds.push_back(k);
	}
	std::ranges::sort(kinds, [](size_t a, size_t b) { return _paint_ms[a] > _paint_ms[b]; });
	std::string out;
	for (size_t i = 0; i < kinds.size() && i < 5; i++) {
		out += fmt::format("{}{} {}x {:.0f} ms", i == 0 ? "" : ", ", KindName(kinds[i]), _paint_count[kinds[i]], _paint_ms[kinds[i]]);
	}
	_paint_count.fill(0);
	_paint_ms.fill(0);
	return out.empty() ? std::string("-") : out;
}

/**
 * What the player looks at: the view from the eyes, from a cab, or the map; then whether it is night ("noc") and how
 * far out the main view is zoomed ("z0" the closest) -- the player, 16. 11.: "it got worse when I set the night, from
 * above and from the eyes too; it jerks at a big zoom out", and the diary could not tell either.
 */
std::string Looking()
{
	std::string out = FindWindowById(WindowClass::FirstPerson, 0) != nullptr ? "oci" : "mapa";
	/* In a cell from the eyes: which (a pub's industry, or a family house) and the others in it (TakeCellWalkersForDiary()). */
	const uint32_t cell = FirstPersonCell();
	if (cell != UINT32_MAX) out += (cell & 0x80000000) != 0 ? std::string(" domek") : fmt::format(" hospoda {}", cell);
	if (_networking) out += TakeCellWalkersForDiary(cell, static_cast<int>(DIARY_EVERY.count()));
	if (IsNightNow()) out += " noc";
	if (const Window *main = FindMainWindow(); main != nullptr && main->viewport != nullptr) out += fmt::format(" z{}", to_underlying(main->viewport->zoom));
	return out;
}

void WriteLine(std::chrono::steady_clock::time_point now)
{
	const double secs = std::chrono::duration<double>(now - _since).count();
	if (_lines >= DIARY_LINES || secs <= 0) return;
	if (!_diary.has_value()) {
		_diary = FileHandle::Open(FioDiaryPath("snimky.log"), "w");
		if (!_diary.has_value()) {
			_lines = DIARY_LINES;
			return;
		}
		fmt::print(*_diary, "OpenTTD Decouple: denik snimku (kazdych 5 s). snimky/s = jak casto hra kresli a cte klavesy; nejdelsi snimek a z ceho byl:"
				" za casem: oci/mapa, v bunce hospoda N (prumysl) nebo domek, hracu = ostatni ve stejne bunce, zprav = jejich polohy za sekundu, mezera nejvic = nejdelsi cas mezi dvema polohami jednoho, souboj = sam bojuje;"
				" buffer = cekani na obrazovku, zamek = cekani na tik hry, klavesy, okna = okna a jejich kresleni (i sber pohledu z oci), obraz = predani obrazu karte;"
				" zpravy = zpravy systemu (mys, klavesy) v klavesach: kolik na snimek a za kolik ms, odlozeno = snimky, ktere zbytek zprav nechaly dalsimu (jejich cas vyprsel);"
				" rozpad okna: hodiny = hodiny oken (i krok chodce z oci se sberem), bloky = spinave kusy obrazovky kreslene, mapa = bloky herni plochy,"
				" okno oci = vykresleni platna z oci do okna, zem = cekani na kartu u zeme otocene plochy; druhy oken = ktera okna kreslila nejdel (kusu a ms za 5 s, mapa i s herni plochou);"
				" tiky hry na svem vlakne; oci sber = sber pohledu z oci na hlavnim vlakne (soubezne = kolikrat behem kresleni predchoziho snimku kartou), oci kresleni = na jeho vlakne;"
				" z toho na karte: priprava = procesor chysta trojuhelniky, karta = posilani a kresleni kartou, rohu = kolik rohu trojuhelniku na snimek jde na kartu;"
				" procesorem = snimky kreslene bez karty; pamet = kolik pameti si hra vzala (haldy: kolik z ni dano hre, kolik drzi haldy, uvolneno a drzeno = co hra pustila a halda si nechala, mimo haldy = ovladac karty a velke bloky), karta = kolik drzi graficka karta;"
				" otocena = kresleni otocene mapy na snimek: sprity do textur, stopy domu, polozeni zeme, sber, plakaty, modely (domy kreslene procesorem), a kolik bloku vzalo zem z drzeneho pohledu; zmen naraz = zmeny hlavni mapy polozene kartou jednim kusem (a proc ne), po kouscich = v kolika obdelnicich z nich karta kreslila (a kolik procent plochy kusu), v malych oknech = totez v oknech vozidel a dalsich pohledech; stojici procesorem = bloky, kde co stoji kreslil procesor (bez zeme karty, nebo karta vratila; proc v obrazky: what stands on);"
				" obrazky = kolik obrazku 3D objektu se udelalo (vozidla, podoby) a co delala karta, nacteno hlavnim vlaknem = tvary a textury 3D objektu, ktere si hlavni vlakno nacetlo samo nebo na ne cekalo (to drzi klik i snimek);"
				" pamet 3d = co drzi 3D objekty (tvary, textury, domy) a obrazky; cache spritu: kolik drzi z nastavenych MB, vyhozeno = sprity vyhozene z plne cache, znovu nacteno = kolik z vyhozenych se muselo nacist znovu a jak dlouho (cache je mala, kdyz je to hodne), nejpomalejsi = ktere sprity to byly (cislo, soubor, druh, kB, ms), poprve nacteno = sprity prectene ze souboru poprve (a za kolik ms), znovu pro jemnejsi zoom = sprity prectene drive pro hrubsi zoom, ktere se kreslily jemneji (sada bez jemnych urovni se zvetsuje jen do zoomu, ve kterem se kresli), sprity 3D vozidel hlavnim vlaknem = kolik spritu vozidel z 3D modelu prevedlo hlavni vlakno a jak dlouho (drzi snimek);"
				" zapomenuti = kolikrat se pustilo, co se 2 minuty nekreslilo, za kolik ms hlavniho vlakna a z ceho bylo to nejdelsi, odlozeno = kolikrat to muselo pockat.\n");
	}
	const std::time_t t = std::time(nullptr);
	char clock[16];
	std::strftime(clock, sizeof(clock), "%H:%M:%S", std::localtime(&t));
	const int n = std::max(1, _frames);
	const uint32_t card_frames = _eye_card.count.load();
	const uint64_t corners = _eye_corners.exchange(0);
	fmt::print(*_diary, "{} {} | snimku {:.1f}/s | nejdelsi {:.0f} ms (buffer {:.0f}, zamek {:.0f}, klavesy {:.0f}, okna {:.0f}, obraz {:.0f}) | prumer {:.0f} ms (buffer {:.0f}, zamek {:.0f}, klavesy {:.0f}, okna {:.0f}, obraz {:.0f}) | zpravy {:.1f} na snimek {:.1f} ms, nejvic {}, nejdelsi snimek {} za {:.0f} ms, odlozeno {}x | hodiny {} | bloky {} | mapa {} | okno oci {} | zem {} | druhy oken {} | tiky hry {} | oci sber {} | oci kresleni {} | priprava {} | karta {} | rohu {} | procesorem {}x | pamet {} MB ({}) | karta {} MB | otocena {} | obrazky {} | pamet 3d {}\n",
			clock, Looking(), _frames / secs, _longest.total, _longest.buffer, _longest.lock, _longest.input, _longest.windows, _longest.paint,
			_sum.total / n, _sum.buffer / n, _sum.lock / n, _sum.input / n, _sum.windows / n, _sum.paint / n,
			static_cast<double>(_sum.messages) / n, _sum.messages_ms / n, _most_messages, _longest.messages, _longest.messages_ms, _sum.messages_cut,
			_windows_timers.Take(), _windows_blocks.Take(), _map_blocks.Take(), _eye_window.Take(), _ground_waits.Take(), TakeWindowPaints(),
			_game_ticks.Take(), EyeCollectedTaken(), _eye_drawn.Take(), _eye_prepared.Take(), _eye_card.Take(),
			card_frames > 0 ? corners / card_frames : 0, _eye_by_cpu.exchange(0), FrameDiaryMemoryMB(), FrameDiaryHeapText(), ThreeDGpuHeldMB(), TakeTurnedTimesForDiary(_frames), TakePicturesForDiary(), TakeThreeDMemoryForDiary());
	fflush(*_diary);
	_lines++;
}

} // namespace

/**
 * Of the memory the game holds (FrameDiaryMemoryMB()), what its heaps hold: given out to the game, and taken of the
 * system all in all -- the rest of it freed but kept by the heaps --, and what is outside them (the graphics card's
 * driver's copies, big blocks of its own). The player's diary #404: after the view from the eyes the game held 0.8 GB
 * more for good, none of it what the diary counts (its 3D things were as before): kept by the heaps, or the driver's?
 * @return the text, "-" not known (the heaps are not told by this system: HeapSummary() needs Windows 10, not Wine)
 */
extern uint64_t _heap_given_back_mb, _heap_given_back_times;
extern double _heap_given_back_ms;
std::string FrameDiaryHeapText()
{
#if defined(_WIN32)
	using HeapSummaryFn = BOOL(WINAPI *)(HANDLE, DWORD, LPHEAP_SUMMARY);
	/* Not under Wine: its kernel32 exports HeapSummary, but as a stub, so GetProcAddress finds it and the call ends
	 * the game ("unimplemented function KERNEL32.dll.HeapSummary, aborting": the player's Winlator, 22. 12., twice in
	 * the intro, the crash log saying only "Unknown exception code" 0x80000100). */
	static const HeapSummaryFn summary = GetWineVersion().has_value() ? nullptr : reinterpret_cast<HeapSummaryFn>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "HeapSummary")));
	if (summary == nullptr) return "-";
	std::vector<HANDLE> heaps(64);
	DWORD count = GetProcessHeaps(static_cast<DWORD>(heaps.size()), heaps.data());
	if (count > heaps.size()) {
		heaps.resize(count);
		count = GetProcessHeaps(count, heaps.data());
	}
	size_t allocated = 0, committed = 0;
	DWORD told = 0;
	for (DWORD i = 0; i < count && i < heaps.size(); i++) {
		HEAP_SUMMARY h{};
		h.cb = sizeof(h);
		if (!summary(heaps[i], 0, &h)) continue;
		allocated += h.cbAllocated;
		committed += h.cbCommitted;
		told++;
	}
	if (told == 0) return "-";
	const size_t all = FrameDiaryMemoryMB();
	const size_t outside = all > (committed >> 20) ? all - (committed >> 20) : 0;
	return fmt::format("haldy {}: dano hre {} MB, drzi {} MB (uvolneno a drzeno {} MB), mimo haldy {} MB, vraceno systemu {} MB za {}x ({:.0f} ms)", told, allocated >> 20, committed >> 20, (committed - std::min(committed, allocated)) >> 20, outside, std::exchange(_heap_given_back_mb, 0), std::exchange(_heap_given_back_times, 0), std::exchange(_heap_given_back_ms, 0.0));
#elif defined(__linux__) && defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
	const struct mallinfo2 m = mallinfo2();
	const size_t allocated = m.uordblks + m.hblkhd, held = m.arena + m.hblkhd;
	const size_t all = FrameDiaryMemoryMB();
	return fmt::format("halda: dano hre {} MB, drzi {} MB (uvolneno a drzeno {} MB), mimo haldu {} MB, vraceno systemu {} MB za {}x ({:.0f} ms)", allocated >> 20, held >> 20, (held - std::min(held, allocated)) >> 20, all > (held >> 20) ? all - (held >> 20) : 0, std::exchange(_heap_given_back_mb, 0), std::exchange(_heap_given_back_times, 0), std::exchange(_heap_given_back_ms, 0.0));
#else
	return "-";
#endif
}

uint64_t _heap_given_back_mb = 0; ///< the diary: how much the last giving back of the heaps let go of (GiveFreedMemoryBack())
uint64_t _heap_given_back_times = 0;
double _heap_given_back_ms = 0; ///< and how long it took the main thread

/**
 * What the game freed and its heaps kept, given back to the system (after the 3D things not drawn a while were
 * forgotten, ForgetUnusedThreeDObjectsNow()): the rig held 0.5 GB so (FrameDiaryHeapText()), the player's diary #404
 * 0.8 GB more for good after the view from the eyes.
 */
void GiveFreedMemoryBack()
{
	const auto t0 = std::chrono::steady_clock::now();
	const size_t before = FrameDiaryMemoryMB();
#if defined(_WIN32)
	_heapmin();
	std::vector<HANDLE> heaps(64);
	const DWORD count = GetProcessHeaps(static_cast<DWORD>(heaps.size()), heaps.data());
	for (DWORD i = 0; i < count && i < heaps.size(); i++) HeapCompact(heaps[i], 0);
#elif defined(__linux__) && defined(__GLIBC__)
	malloc_trim(0);
#endif
	const size_t after = FrameDiaryMemoryMB();
	_heap_given_back_mb += before > after ? before - after : 0;
	_heap_given_back_times++;
	_heap_given_back_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

/**
 * How much memory the game holds now, megabytes: what it took of the system for itself (on Windows its private bytes,
 * elsewhere its resident pages); 0 not known. On the player's phone the card shares it (the player, 24. 10.: Winlator
 * gone without a crash log of the game, in the middle of reading pictures back from the card).
 */
size_t FrameDiaryMemoryMB()
{
#if defined(_WIN32)
	PROCESS_MEMORY_COUNTERS_EX m{};
	m.cb = sizeof(m);
	if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&m), sizeof(m))) return 0;
	/* Wine gives no private bytes (the player's phone, 26. 10.: always 0): its committed ones, else its working set. */
	if (m.PrivateUsage != 0) return m.PrivateUsage >> 20;
	if (m.PagefileUsage != 0) return m.PagefileUsage >> 20;
	return m.WorkingSetSize >> 20;
#elif defined(__linux__)
	auto f = FileHandle::Open(std::string{"/proc/self/statm"}, "r");
	if (!f.has_value()) return 0;
	char text[128];
	const size_t n = fread(text, 1, sizeof(text) - 1, *f);
	/* Its size, then its resident pages. */
	const char *at = std::find(text, text + n, ' ');
	size_t pages = 0;
	if (at == text + n || std::from_chars(at + 1, text + n, pages).ec != std::errc{}) return 0;
	return pages * static_cast<size_t>(sysconf(_SC_PAGESIZE)) >> 20;
#else
	return 0;
#endif
}

/** A frame of the view from the eyes drawn (its thread): on the card, what the processor made ready and what the card did, and how many corners went; else by the processor. */
void FrameDiaryEyeCard(bool on_card, double prepare_ms, double card_ms, size_t corners)
{
	if (!on_card) {
		_eye_by_cpu++;
		return;
	}
	_eye_prepared.Add(prepare_ms);
	_eye_card.Add(card_ms);
	_eye_corners += corners;
}

/* The step the main thread is at (FrameDiaryMainStep()): the watch of a freeze writes it (the player, 20. 12.: frames
 * of 18 to 98 s, "okna" long, the windows' clocks and their drawing short, and the watch of the freeze saying only
 * "na kartu neceka" and the game's marks of the start). Texts that last, kept as they are. */
static std::atomic<const char *> _main_step{nullptr};
static std::atomic<int> _main_step_window{-1};
static std::atomic<int64_t> _main_step_at{0};
/* How far the step is, for a step of many alike (the tiles of the turned view): done of all, 0 of 0 none. */
static std::atomic<uint32_t> _main_done{0}, _main_all{0};


/* The steps taken before it (the player's zamrznuti.log, 25. 12.: frames of 9 s in "otoceny pohled: dlazdice" begun
 * 2 s before -- where the other 7 s went was not seen): the last ones, each with when it began, a ring. */
static constexpr size_t MAIN_TRAIL = 24;
static std::array<std::atomic<const char *>, MAIN_TRAIL> _main_trail_step{};
static std::array<std::atomic<int64_t>, MAIN_TRAIL> _main_trail_at{};
static std::atomic<size_t> _main_trail_next{0};

/** The main thread about to take a step (a text that lasts: a literal). */
void FrameDiaryMainStep(const char *what)
{
	const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	_main_step = what;
	_main_step_at = now;
	_main_all = 0;
	const size_t at = _main_trail_next.fetch_add(1) % MAIN_TRAIL;
	_main_trail_step[at] = what;
	_main_trail_at[at] = now;
}

/** The step the main thread is at has done so many of so many (FrameDiaryMainStep() sets it to none). */
void FrameDiaryMainProgress(uint32_t done, uint32_t all)
{
	_main_done = done;
	_main_all = all;
}

/** For the watch of a freeze: the steps before the one it is at, oldest first, each with how long it took. */
static std::string FrameDiaryMainTrailText(int64_t now)
{
	const size_t next = _main_trail_next.load();
	const size_t count = std::min(next, MAIN_TRAIL);
	std::string out;
	for (size_t k = next - count; k < next; k++) {
		const size_t at = k % MAIN_TRAIL;
		const char *step = _main_trail_step[at].load();
		const int64_t from = _main_trail_at[at].load();
		const int64_t to = k + 1 < next ? _main_trail_at[(k + 1) % MAIN_TRAIL].load() : now;
		/* Only what took long enough to matter, and the last few whatever they took. */
		if (to - from < 50 && k + 4 < next) continue;
		fmt::format_to(std::back_inserter(out), "{}\"{}\" {:.2f} s", out.empty() ? "" : ", ", step != nullptr ? step : "-", (to - from) / 1000.0);
	}
	return out;
}

/** The kind of window the main thread works on now (WindowClass), -1 none. */
void FrameDiaryMainWindow(int window_class)
{
	_main_step_window = window_class;
}

/** For the watch of a freeze: the step the main thread is at, in which window, since when. */
std::string FrameDiaryMainStepText()
{
	const char *step = _main_step.load();
	const int window = _main_step_window.load();
	const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	const uint32_t all = _main_all.load();
	return fmt::format("hlavni vlakno: krok \"{}\"{}{} pred {:.1f} s; kroky pred tim (nad 0,05 s): {}", step != nullptr ? step : "-",
			window >= 0 ? fmt::format(" v okne {}", KindName(window)) : std::string(), all != 0 ? fmt::format(" (hotovo {} z {})", _main_done.load(), all) : std::string(),
			(now - _main_step_at.load()) / 1000.0, FrameDiaryMainTrailText(now));
}

/** A frame of the drawing done (the main thread): its parts. */
void FrameDiaryDraw(const FrameDiaryParts &parts)
{
	ThreeDGpuWatchFrame(); // (a frame drawn: the watch of a freeze, zamrznuti.log)
	const auto now = std::chrono::steady_clock::now();
	if (_since == std::chrono::steady_clock::time_point{}) _since = now;
	_frames++;
	_sum.buffer += parts.buffer;
	_sum.lock += parts.lock;
	_sum.input += parts.input;
	_sum.windows += parts.windows;
	_sum.paint += parts.paint;
	_sum.total += parts.total;
	_sum.messages_ms += parts.messages_ms;
	_sum.messages += parts.messages;
	_sum.messages_cut += parts.messages_cut;
	_most_messages = std::max(_most_messages, parts.messages);
	if (parts.total > _longest.total) _longest = parts;
	if (now - _since < DIARY_EVERY) return;
	WriteLine(now);
	_frames = 0;
	_sum = {};
	_longest = {};
	_most_messages = 0;
	_since = now;
}

/** A tick of the game done (its own thread), milliseconds. */
void FrameDiaryGameTick(double ms)
{
	_game_ticks.Add(ms);
}

/** The windows' clocks run (TimerWindow and the realtime ticks; the main thread), milliseconds. */
void FrameDiaryWindowsTimers(double ms)
{
	_windows_timers.Add(ms);
}

/** The dirty pieces of the screen drawn (DrawDirtyBlocks(); the main thread), milliseconds. */
void FrameDiaryWindowsBlocks(double ms)
{
	_windows_blocks.Add(ms);
}

/** A dirty piece of a window painted (DrawOverlappedWindow(); the main thread), milliseconds. */
void FrameDiaryWindowPaint(uint16_t window_class, double ms)
{
	if (window_class >= PAINT_KINDS) return;
	_paint_count[window_class]++;
	_paint_ms[window_class] += ms;
}

/** The kinds of windows that painted the longest since it was last asked (the rig's 'smycka'), started again. */
std::string FrameDiaryTakeWindowPaints()
{
	return TakeWindowPaints();
}

/** A block of the map drawn (ViewportDoDraw(); the main thread), milliseconds. */
void FrameDiaryMapBlock(double ms)
{
	_map_blocks.Add(ms);
}

/** The canvas of the view from the eyes drawn into its window (the main thread), milliseconds. */
void FrameDiaryEyeWindow(double ms)
{
	_eye_window.Add(ms);
}

/** A wait for the card laying the ground of a block of the turned map (the main thread), milliseconds. */
void FrameDiaryGroundWait(double ms)
{
	_ground_waits.Add(ms);
}

/** Rig ('test3d denik'): the view from the eyes since the last time, as the diary writes it; started again. */
std::string FrameDiaryEyeTaken()
{
	return fmt::format("sber {} | kresleni {} | priprava {} | karta {}", EyeCollectedTaken(), _eye_drawn.Take(), _eye_prepared.Take(), _eye_card.Take());
}

/**
 * The view from the eyes collected (the main thread), milliseconds.
 * @param alongside while the card drew the frame before
 */
void FrameDiaryEyeCollected(double ms, bool alongside, const double *stages, double cpu_ms)
{
	_eye_collected.Add(ms);
	if (alongside) _eye_collected_alongside++;
	if (stages != nullptr) {
		for (int i = 0; i < EYE_STAGES; i++) _eye_stage_ms[i] += stages[i];
		_eye_stages_n++;
	}
	if (cpu_ms >= 0) {
		_eye_cpu_ms += cpu_ms;
		_eye_cpu_n++;
	}
}

/** How long the calling thread itself has run so far (not waited), milliseconds; coarse, for sums of many. */
double FrameDiaryThreadCpuMs()
{
#if defined(_WIN32)
	FILETIME created, exited, kernel, user;
	if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0;
	const uint64_t k = (static_cast<uint64_t>(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime;
	const uint64_t u = (static_cast<uint64_t>(user.dwHighDateTime) << 32) | user.dwLowDateTime;
	return static_cast<double>(k + u) / 10000.0;
#else
	timespec ts;
	if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return 0;
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
#endif
}

/** And drawn (its thread), milliseconds. */
void FrameDiaryEyeDrawn(double ms)
{
	_eye_drawn.Add(ms);
}

/* ---- The diary of the fights (souboj.log). ---- */

static std::optional<FileHandle> _duel_diary;
static int _duel_lines = 0;

/** The time for the diary of the fights: steady, milliseconds. */
uint64_t DuelDiaryNowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/**
 * A line of the diary of the fights, its clock to the millisecond: so the lines of the two players' computers and of the
 * server can be laid side by side (their clocks set by the network). At most DIARY_LINES.
 */
void DuelDiary(const std::string &line)
{
	if (_duel_lines >= DIARY_LINES) return;
	if (!_duel_diary.has_value()) {
		_duel_diary = FileHandle::Open(FioDiaryPath("souboj.log"), "w");
		if (!_duel_diary.has_value()) {
			_duel_lines = DIARY_LINES;
			return;
		}
		fmt::print(*_duel_diary, "OpenTTD Decouple: denik souboju. uder = tento hrac praštil (stisk = od stisku do odeslani ms), potvrzen = uder se vratil od serveru a provedl (za ms od odeslani);"
				" rana = tento hrac dostal ranu (naprah videt = jak davno tu byl videt naprah nebo vystrel utocnika, poloha = jak stara je tu poloha utocnika); cas hodin s ms\n");
	}
	const auto now = std::chrono::system_clock::now();
	const std::time_t t = std::chrono::system_clock::to_time_t(now);
	const int ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
	char clock[16];
	std::strftime(clock, sizeof(clock), "%H:%M:%S", std::localtime(&t));
	fmt::print(*_duel_diary, "{}.{:03} {}\n", clock, ms, line);
	std::fflush(*_duel_diary);
	_duel_lines++;
}
