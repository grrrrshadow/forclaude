/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file video_driver.cpp Common code between video driver implementations. */

#include "../stdafx.h"
#include "../agent_api.h"
#include "../core/random_func.hpp"
#include "../network/network.h"
#include "../blitter/factory.hpp"
#include "../debug.h"
#include "../driver.h"
#include "../fontcache.h"
#include "../gfx_func.h"
#include "../gfxinit.h"
#include "../progress.h"
#include "../rev.h"
#include "../thread.h"
#include "../window_func.h"
#include "video_driver.hpp"
#include "../frame_diary.h"

#include "../safeguards.h"

bool _video_hw_accel; ///< Whether to consider hardware accelerated video drivers on startup.
bool _video_vsync; ///< Whether we should use vsync (only if active video driver supports HW acceleration).

void VideoDriver::GameLoop()
{
	this->next_game_tick += this->GetGameInterval();

	/* Avoid next_game_tick getting behind more and more if it cannot keep up. */
	auto now = std::chrono::steady_clock::now();
	if (this->next_game_tick < now - ALLOWED_DRIFT * this->GetGameInterval()) this->next_game_tick = now;

	{
		std::lock_guard<std::mutex> lock(this->game_state_mutex);

		const auto started = std::chrono::steady_clock::now();
		::GameLoop();
		FrameDiaryGameTick(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
	}
	this->game_behind = this->next_game_tick < std::chrono::steady_clock::now();
}

void VideoDriver::GameThread()
{
	while (!_exit_game) {
		this->GameLoop();

		auto now = std::chrono::steady_clock::now();
		if (this->next_game_tick > now) {
			std::this_thread::sleep_for(this->next_game_tick - now);
		} else {
			/* Ensure we yield this thread if drawings wants to take a lock on
			 * the game state. This is mainly because most OSes have an
			 * optimization that if you unlock/lock a mutex in the same thread
			 * quickly, it will never context switch even if there is another
			 * thread waiting to take the lock on the same mutex. */
			std::lock_guard<std::mutex> lock(this->game_thread_wait_mutex);
		}
	}
}

/**
 * Pause the game-loop for a bit, releasing the game-state lock. This allows,
 * if the draw-tick requested this, the drawing to happen.
 */
void VideoDriver::GameLoopPause()
{
	/* If we are not called from the game-thread, ignore this request. */
	if (std::this_thread::get_id() != this->game_thread.get_id()) return;

	this->game_state_mutex.unlock();

	{
		/* See GameThread() for more details on this lock. */
		std::lock_guard<std::mutex> lock(this->game_thread_wait_mutex);
	}

	this->game_state_mutex.lock();
}

/* static */ void VideoDriver::GameThreadThunk(VideoDriver *drv)
{
	drv->GameThread();
}

void VideoDriver::StartGameThread()
{
	if (this->is_game_threaded) {
		this->is_game_threaded = StartNewThread(&this->game_thread, "ottd:game", &VideoDriver::GameThreadThunk, this);
	}

	Debug(driver, 1, "using {}thread for game-loop", this->is_game_threaded ? "" : "no ");
	CrashTrace(fmt::format("game loop {}", this->is_game_threaded ? "in its own thread" : "in the video thread"));
}

void VideoDriver::StopGameThread()
{
	ExitDiary("smycka videa skoncila");
	if (!this->is_game_threaded) return;

	ExitDiary("cekam na vlakno hry", 60);
	this->game_thread.join();
	ExitDiary("vlakno hry skoncilo");
}

void VideoDriver::Tick()
{
	if (!this->is_game_threaded && std::chrono::steady_clock::now() >= this->next_game_tick) {
		this->GameLoop();

		/* For things like dedicated server, don't run a separate draw-tick. */
		if (!this->HasGUI()) {
			::InputLoop();
			::UpdateWindows();
			this->next_draw_tick = this->next_game_tick;
		}
	}

	auto now = std::chrono::steady_clock::now();
	if (this->HasGUI() && now >= this->next_draw_tick) {
		this->next_draw_tick += this->GetDrawInterval();
		/* Avoid next_draw_tick getting behind more and more if it cannot keep up. */
		if (this->next_draw_tick < now - ALLOWED_DRIFT * this->GetDrawInterval()) this->next_draw_tick = now;

		/* Where the time of the frame goes (frame_diary.h). */
		FrameDiaryParts parts;
		auto mark = std::chrono::steady_clock::now();
		const auto started = mark;
		auto lap = [&mark](double &part) {
			const auto t = std::chrono::steady_clock::now();
			part += std::chrono::duration<double, std::milli>(t - mark).count();
			mark = t;
		};

		/* Locking video buffer can block (especially with vsync enabled), do it before taking game state lock. */
		FrameDiaryMainStep("buffer obrazovky");
		this->LockVideoBuffer();
		lap(parts.buffer);

		{
			/* Tell the game-thread to stop so we can have a go. */
			FrameDiaryMainStep("zamek hry");
			std::lock_guard<std::mutex> lock_wait(this->game_thread_wait_mutex);
			std::lock_guard<std::mutex> lock_state(this->game_state_mutex);
			lap(parts.lock);

			/* Keep the interactive randomizer a bit more random by requesting
			 * new values when-ever we can. */
			InteractiveRandom();

			FrameDiaryMainStep("prikazy");
			this->DrainCommandQueue();

			/* What the agent's interface was asked (agent_api.h): here, on the thread that draws, the screen's
			 * buffer locked -- as a command typed into the console is done. On the game's thread a command that
			 * draws at once (the rig's "test3d stred") wrote into a buffer not there: the game went down. */
			AgentApiPump();

			/* The system's messages, until none are left or a frame's worth of time has gone on them. Under Wine
			 * a held pointer the game puts back (SetCursorPos, the pin of the map's drag) brings a message of its
			 * own for each one handled, so a hand that kept moving kept the frame here for as long as it moved:
			 * nothing drawn meanwhile, then the map a long way further (the player's snimky.log of 31. 10.:
			 * "klavesy" 2 to 10 s a frame while dragging the map). What is left waits for the next frame; the
			 * moves wait merged into one, as the system keeps them. */
			{
				FrameDiaryMainStep("zpravy systemu");
				const auto messages_started = std::chrono::steady_clock::now();
				const auto messages_until = messages_started + this->GetDrawInterval();
				while (this->PollEvent()) {
					parts.messages++;
					if (std::chrono::steady_clock::now() >= messages_until) {
						parts.messages_cut = 1;
						break;
					}
				}
				parts.messages_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - messages_started).count();
			}
			FrameDiaryMainStep("vstup ovladace");
			this->InputLoop();

			/* Check if the fast-forward button is still pressed. */
			if (fast_forward_key_pressed && !_networking && _game_mode != GameMode::Menu) {
				ChangeGameSpeed(true);
				this->fast_forward_via_key = true;
			} else if (this->fast_forward_via_key) {
				ChangeGameSpeed(false);
				this->fast_forward_via_key = false;
			}

			FrameDiaryMainStep("vstup hry");
			::InputLoop();
			lap(parts.input);

			/* Prevent drawing when switching mode, as windows can be removed when they should still appear. */
			if (_game_mode == GameMode::Bootstrap || _switch_mode == SwitchMode::None || HasModalProgress()) {
				::UpdateWindows();
			}

			FrameDiaryMainStep("systemove sprity");
			this->PopulateSystemSprites();
			lap(parts.windows);
		}

		FrameDiaryMainStep("obraz na obrazovku");
		this->CheckPaletteAnim();
		this->Paint();

		this->UnlockVideoBuffer();
		lap(parts.paint);
		parts.total = std::chrono::duration<double, std::milli>(mark - started).count();
		FrameDiaryDraw(parts);
		FrameDiaryMainStep("mezi snimky");
		/* A long frame held the game's lock, the game's thread could not tick meanwhile: it may catch up before the next
		 * frame takes the lock again (cota PRO-HRU.md section 7: on the phone the ticks fell from 37 a second to 4-13). */
		if (this->is_game_threaded && parts.total > CATCH_UP_AFTER_MS) this->catch_up_till = mark + std::chrono::milliseconds(CATCH_UP_AFTER_MS);

		/* Wait till the first successful drawing tick before marking the driver as operational. */
		static bool first_draw_tick = true;
		if (first_draw_tick) {
			first_draw_tick = false;
			DriverFactoryBase::MarkVideoDriverOperational();
		}
	}
}

void VideoDriver::SleepTillNextTick()
{
	auto next_tick = this->next_draw_tick;
	auto now = std::chrono::steady_clock::now();

	if (!this->is_game_threaded) {
		next_tick = min(next_tick, this->next_game_tick);
	} else {
		/* The ticks the game's thread missed during a long frame (Tick()), but not longer than the frame's lock could wait. */
		while (this->game_behind && now < this->catch_up_till) {
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
			now = std::chrono::steady_clock::now();
		}
	}

	if (next_tick > now) {
		std::this_thread::sleep_for(next_tick - now);
	}
}

/**
 * Get the caption to use for the game's title bar.
 * @return The caption.
 */
/* static */ std::string VideoDriver::GetCaption()
{
	return fmt::format("OpenTTD {}", _openttd_revision);
}
