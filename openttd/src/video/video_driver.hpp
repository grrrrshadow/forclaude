/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * Changed for ottd Decouple by Karel Mácha: the changes Copyright (C) 2026 Karel Mácha.
 */

/** @file video_driver.hpp Base of all video drivers. */

#ifndef VIDEO_VIDEO_DRIVER_HPP
#define VIDEO_VIDEO_DRIVER_HPP

#include "../debug.h"
#include "../driver.h"
#include "../core/geometry_type.hpp"
#include "../core/math_func.hpp"
#include "../gfx_func.h"
#include "../settings_type.h"
#include "../zoom_type.h"
#include "../network/network_func.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

extern std::string _ini_videodriver;
extern std::vector<Dimension> _resolutions;
extern Dimension _cur_resolution;
extern bool _rightclick_emulate;
extern bool _video_hw_accel;
extern bool _video_vsync;

/** The base of all video drivers. */
class VideoDriver : public Driver {
	const uint DEFAULT_WINDOW_WIDTH = 640u;  ///< Default window width.
	const uint DEFAULT_WINDOW_HEIGHT = 480u; ///< Default window height.

public:
	VideoDriver(bool uses_hardware_acceleration = false) : fast_forward_key_pressed(false), fast_forward_via_key(false), is_game_threaded(true), uses_hardware_acceleration(uses_hardware_acceleration) {}

	/**
	 * Mark a particular area dirty.
	 * @param left   The left most line of the dirty area.
	 * @param top    The top most line of the dirty area.
	 * @param width  The width of the dirty area.
	 * @param height The height of the dirty area.
	 */
	virtual void MakeDirty(int left, int top, int width, int height) = 0;

	/**
	 * Perform the actual drawing.
	 */
	virtual void MainLoop() = 0;

	/**
	 * Change the resolution of the window.
	 * @param w The new width.
	 * @param h The new height.
	 * @return True if the change succeeded.
	 */
	virtual bool ChangeResolution(int w, int h) = 0;

	/**
	 * Change the full screen setting.
	 * @param fullscreen The new setting.
	 * @return True if the change succeeded.
	 */
	virtual bool ToggleFullscreen(bool fullscreen) = 0;

	/**
	 * Change the vsync setting.
	 * @param vsync The new setting.
	 */
	virtual void ToggleVsync([[maybe_unused]] bool vsync) {}

	/**
	 * Callback invoked after the blitter was changed.
	 * @return True if no error.
	 */
	virtual bool AfterBlitterChange()
	{
		return true;
	}

	/**
	 * Claim the exclusive rights for the mouse pointer.
	 */
	virtual void ClaimMousePointer() {}

	/**
	 * Get whether the mouse cursor is drawn by the video driver.
	 * @return True if cursor drawing is done by the video driver.
	 */
	virtual bool UseSystemCursor()
	{
		return false;
	}

	/**
	 * Populate all sprites in cache.
	 */
	virtual void PopulateSystemSprites() {}

	/**
	 * Clear all cached sprites.
	 */
	virtual void ClearSystemSprites() {}

	/**
	 * Show a picture of the graphics card straight from it where a window's picture is on the screen (three_d_gpu.h:
	 * the card's OpenGL shares the driver's): where the screen's pixels there are of alpha 0; what the window draws
	 * over the picture stays.
	 * @param owner whose picture it is (one each)
	 * @param r where on the screen
	 * @param texture the card's texture, its top row first
	 * @param tint laid over it by its alpha (Colour::data), 0 none
	 * @param under shown under the others (the ground of the turned map under the picture from the eyes)
	 * @param light its colours multiplied by these, 256ths (Colour::data, the night's moon), 0 as they are
	 * @param over a picture of the card laid over it, its colours with their alpha multiplied in (what stands on the
	 *             turned map over its ground), 0 none; in the light but where over_lit is lit
	 * @param over_lit which pixels of over are lit at night (its red), 0 none
	 * @param part the part of the textures shown there: its left, top, width and height as parts of theirs (the
	 *             picture of the turned map reaches past the view, TurnedCardGround)
	 * @param z its window's place among the windows, from the back: of those not under, the ones further front are
	 *          shown after (over) the others where both have holes (one window over another)
	 * @param over_order how near each pixel of over is, its order in red, green and blue (ThreeDGpuStandingItem::order),
	 *                   0 none: a glow (SetThreeDGlows()) not over a pixel nearer than its lamp
	 * @return whether it is shown
	 */
	virtual bool ShowThreeDPicture([[maybe_unused]] const void *owner, [[maybe_unused]] const Rect &r, [[maybe_unused]] uint32_t texture, [[maybe_unused]] uint32_t tint, [[maybe_unused]] bool under = false, [[maybe_unused]] uint32_t light = 0, [[maybe_unused]] uint32_t over = 0, [[maybe_unused]] uint32_t over_lit = 0, [[maybe_unused]] const std::array<float, 4> &part = {0.0f, 0.0f, 1.0f, 1.0f}, [[maybe_unused]] int z = 0, [[maybe_unused]] uint32_t over_order = 0) { return false; }

	/**
	 * A window's picture shown straight from the graphics card no more (the window gone).
	 * @param owner whose picture it was
	 */
	virtual void HideThreeDPicture([[maybe_unused]] const void *owner) {}

	/**
	 * A glow of the night over a picture shown straight from the graphics card (SetThreeDGlows()): a soft spot of
	 * light added where the screen leaves the picture seen, as the processor's night adds it (AddNightLight()).
	 */
	struct ThreeDGlow {
		float x, y;      ///< its middle, pixels of the screen
		float rx, ry;    ///< half its width and its height, pixels
		float r, g, b;   ///< its colour, 0-255
		float strength;  ///< how much of it is added in its middle
		float order = 0; ///< how near its lamp is, as the order of over's pixels (over_order of ShowThreeDPicture()): not over a pixel nearer; 0 over all
		float order_down = 0; ///< how much less near a pixel lower of it is: the glow a disc standing upright at its lamp
		bool unseen = false;  ///< shown whether the picture has a lit pixel near its middle or not (the pool of headlights on the ground)
		float cone_x = 0, cone_y = 0; ///< a cone of a vehicle's headlights on the way (HeadlightConeLight()): its far end, x, y its near end
		float cone_rx = 0;            ///< and its half width at its far end, rx at its near end, its height by its width ry / rx; 0 not a cone
	};

	/**
	 * The glows over a window's picture of the graphics card (ShowThreeDPicture()), instead of those it had: each shown
	 * only where the picture over it has a lit pixel near its middle (its over_lit), so the processor does not read the
	 * lit pixels back from the card to tell (the night of the turned map, viewport.cpp TurnedCardGlows).
	 * @param owner whose picture
	 * @param glows the glows
	 */
	virtual void SetThreeDGlows([[maybe_unused]] const void *owner, [[maybe_unused]] std::vector<ThreeDGlow> &&glows) {}

	/**
	 * The pictures shown straight from the graphics card now (ShowThreeDPicture()), for a screenshot of the screen.
	 * @return where each is on the screen, and its texture
	 */
	virtual std::vector<std::pair<Rect, uint32_t>> GetThreeDPictures() { return {}; }

	/**
	 * Whether the driver has a graphical user interface with the end user.
	 * Or in other words, whether we should spawn a thread for world generation
	 * and NewGRF scanning so the graphical updates can keep coming. Otherwise
	 * progress has to be shown on the console, which uses by definition another
	 * thread/process for display purposes.
	 * @return True for all drivers except null and dedicated.
	 */
	virtual bool HasGUI() const
	{
		return true;
	}

	/**
	 * Has this video driver an efficient code path for palette animated 8-bpp sprites?
	 * @return True if the driver has an efficient code path for 8-bpp.
	 */
	virtual bool HasEfficient8Bpp() const
	{
		return false;
	}

	/**
	 * Does this video driver support a separate animation buffer in addition to the colour buffer?
	 * @return True if a separate animation buffer is supported.
	 */
	virtual bool HasAnimBuffer()
	{
		return false;
	}

	/**
	 * Get a pointer to the animation buffer of the video back-end.
	 * @return Pointer to the buffer or nullptr if no animation buffer is supported.
	 */
	virtual uint8_t *GetAnimBuffer()
	{
		return nullptr;
	}

	/**
	 * An edit box lost the input focus. Abort character compositing if necessary.
	 */
	virtual void EditBoxLostFocus() {}

	/**
	 * An edit box gained the input focus
	 */
	virtual void EditBoxGainedFocus() {}

	/**
	 * Get a list of refresh rates of each available monitor.
	 * @return A vector of the refresh rates of all available monitors.
	 */
	virtual std::vector<int> GetListOfMonitorRefreshRates()
	{
		return {};
	}

	/**
	 * Get some information about the selected driver/backend to be shown to the user.
	 * @return The information.
	 */
	virtual std::string_view GetInfoString() const
	{
		return this->GetName();
	}

	/**
	 * Queue a function to be called on the main thread with game state
	 * lock held and video buffer locked. Queued functions will be
	 * executed on the next draw tick.
	 * @param func Function to call.
	 */
	void QueueOnMainThread(std::function<void()> &&func)
	{
		std::lock_guard<std::mutex> lock(this->cmd_queue_mutex);

		this->cmd_queue.emplace_back(std::forward<std::function<void()>>(func));
	}

	/**
	 * Whether this runs on the game's own thread (the game loop away from the thread that draws): the screen's buffer
	 * is not locked for it there, and the thread that draws may be painting it meanwhile.
	 * @return On the game's thread.
	 */
	bool IsOnGameThread() const
	{
		return this->game_thread.joinable() && std::this_thread::get_id() == this->game_thread.get_id();
	}

	void GameLoopPause();

	/**
	 * Prevents the system from going to sleep.
	 *
	 * @param inhibited If true, sleep will be disabled. If false, sleep will be enabled.
	 */
	virtual void SetScreensaverInhibited([[maybe_unused]] bool inhibited) {}

	/**
	 * Get the currently active instance of the video driver.
	 * @return The instance.
	 */
	static VideoDriver *GetInstance()
	{
		return static_cast<VideoDriver *>(DriverFactoryBase::GetActiveDriver(Driver::Type::Video).get());
	}

	static std::string GetCaption();

	/**
	 * Helper struct to ensure the video buffer is locked and ready for drawing. The destructor
	 * will make sure the buffer is unlocked no matter how the scope is exited.
	 */
	struct VideoBufferLocker {
		/** Lock the video buffer. */
		VideoBufferLocker()
		{
			this->unlock = VideoDriver::GetInstance()->LockVideoBuffer();
		}

		/** Release the video buffer. */
		~VideoBufferLocker()
		{
			if (this->unlock) VideoDriver::GetInstance()->UnlockVideoBuffer();
		}

	private:
		bool unlock; ///< Stores if the lock did anything that has to be undone.
	};

protected:
	const uint ALLOWED_DRIFT = 5; ///< How many times videodriver can miss deadlines without it being overly compensated.
	static constexpr int CATCH_UP_AFTER_MS = 100; ///< A frame longer lets the game's thread catch up its ticks, at most as long, before the next.

	/**
	 * Get the resolution of the main screen.
	 * @return The dimension of the screen in pixels.
	 */
	virtual Dimension GetScreenSize() const { return { DEFAULT_WINDOW_WIDTH, DEFAULT_WINDOW_HEIGHT }; }

	/**
	 * Apply resolution auto-detection and clamp to sensible defaults.
	 */
	void UpdateAutoResolution()
	{
		if (_cur_resolution.width == 0 || _cur_resolution.height == 0) {
			/* Auto-detect a good resolution. We aim for 75% of the screen size.
			 * Limit width times height times bytes per pixel to fit a 32 bit
			 * integer, This way all internal drawing routines work correctly. */
			Dimension res = this->GetScreenSize();
			_cur_resolution.width  = ClampU(res.width  * 3 / 4, DEFAULT_WINDOW_WIDTH, UINT16_MAX / 2);
			_cur_resolution.height = ClampU(res.height * 3 / 4, DEFAULT_WINDOW_HEIGHT, UINT16_MAX / 2);
		}
	}

	/**
	 * Handle input logic, is CTRL pressed, should we fast-forward, etc.
	 */
	virtual void InputLoop() {}

	/**
	 * Make sure the video buffer is ready for drawing.
	 * @returns True if the video buffer has to be unlocked.
	 */
	virtual bool LockVideoBuffer()
	{
		return false;
	}

	/**
	 * Unlock a previously locked video buffer.
	 */
	virtual void UnlockVideoBuffer() {}

	/**
	 * Paint the window.
	 */
	virtual void Paint() {}

	/**
	 * Process any pending palette animation.
	 */
	virtual void CheckPaletteAnim() {}

	/**
	 * Process a single system event.
	 * @returns False if there are no more events to process.
	 */
	virtual bool PollEvent() { return false; };

	/**
	 * Start the loop for game-tick.
	 */
	void StartGameThread();

	/**
	 * Stop the loop for the game-tick. This can still tick at most one time before truly shutting down.
	 */
	void StopGameThread();

	/**
	 * Give the video-driver a tick.
	 * It will process any potential game-tick and/or draw-tick, and/or any
	 * other video-driver related event.
	 */
	void Tick();

	/**
	 * Sleep till the next tick is about to happen.
	 */
	void SleepTillNextTick();

	std::chrono::steady_clock::duration GetGameInterval()
	{
#ifdef DEBUG_DUMP_COMMANDS
		/* When replaying, run as fast as we can. */
		extern bool _ddc_fastforward;
		if (_ddc_fastforward) return std::chrono::microseconds(0);
#endif /* DEBUG_DUMP_COMMANDS */

		TicToc::Tick("GameTick");

		/* If we are paused, run on normal speed. */
		if (_pause_mode.Any()) return std::chrono::milliseconds(MILLISECONDS_PER_TICK);
		/* Infinite speed, as quickly as you can. */
		if (_game_speed == 0) return std::chrono::microseconds(0);

		return std::chrono::microseconds(MILLISECONDS_PER_TICK * 1000 * 100 / _game_speed);
	}

	std::chrono::steady_clock::duration GetDrawInterval()
	{
		TicToc::Tick("DrawTick");

		/* If vsync, draw interval is decided by the display driver */
		if (_video_vsync && this->uses_hardware_acceleration) return std::chrono::microseconds(0);
		return std::chrono::microseconds(1000000 / this->GetDrawRate());
	}

public:
	/**
	 * How many pictures a second are drawn at most: the setting (gui.fps_limit), or with 0 the fastest monitor's
	 * rate -- a game for a PC and VR glasses, not capped at 60 (the player, 21. 12.). Asked of the monitors once.
	 */
	uint GetDrawRate()
	{
		if (_settings_client.gui.fps_limit != 0) return _settings_client.gui.fps_limit;
		if (this->monitor_draw_rate == 0) {
			int best = 0;
			for (int r : this->GetListOfMonitorRefreshRates()) best = std::max(best, r);
			this->monitor_draw_rate = best >= 30 ? best : 240;
		}
		return this->monitor_draw_rate;
	}

protected:
	uint monitor_draw_rate = 0; ///< The fastest monitor's rate, asked once (GetDrawRate()).

	/** Execute all queued commands. */
	void DrainCommandQueue()
	{
		std::vector<std::function<void()>> cmds{};

		{
			/* Exchange queue with an empty one to limit the time we
			 * hold the mutex. This also ensures that queued functions can
			 * add new functions to the queue without everything blocking. */
			std::lock_guard<std::mutex> lock(this->cmd_queue_mutex);
			cmds.swap(this->cmd_queue);
		}

		for (auto &f : cmds) {
			f();
		}
	}

	std::chrono::steady_clock::time_point next_game_tick;
	std::chrono::steady_clock::time_point next_draw_tick;
	std::atomic<bool> game_behind = false; ///< The game's thread has a tick due already after the one it just ran (GameLoop()).
	std::chrono::steady_clock::time_point catch_up_till; ///< After a long frame the next waits till then for the game's thread to catch up (SleepTillNextTick()).

	bool fast_forward_key_pressed; ///< The fast-forward key is being pressed.
	bool fast_forward_via_key; ///< The fast-forward was enabled by key press.

	bool is_game_threaded;
	std::thread game_thread;
	std::mutex game_state_mutex;
	std::mutex game_thread_wait_mutex;

	bool uses_hardware_acceleration;

	static void GameThreadThunk(VideoDriver *drv);

private:
	std::mutex cmd_queue_mutex;
	std::vector<std::function<void()>> cmd_queue;

	void GameLoop();
	void GameThread();
};

#endif /* VIDEO_VIDEO_DRIVER_HPP */
