// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Dynamic resolution: the controller is fed the timing of a made up
 *        app and has to lower the scale only for a GPU bound one, only after
 *        the frame rate was low for long enough, raise it only with room for
 *        long enough, and take back what did no good.
 */

#include "catch_amalgamated.hpp"

#include "../src/xrt/ipc/server/ipc_server_dynamic_resolution.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace {

constexpr int64_t MS = 1000 * 1000;
constexpr int64_t S = 1000 * MS;
constexpr int64_t TICK = 500 * MS;

/*!
 * An app on a 90 Hz display: a frame takes the CPU @p cpu_ms and the GPU a
 * part that follows the pixel count and a part that does not, and it renders
 * as fast as the slower of the two lets it. The GPU is busy for the share of
 * the time that its frames take, and all the time if it is what limits.
 */
struct World
{
	// The app.
	bool app_present = true;
	uint32_t app_id = 1;
	double cpu_ms = 4.0;
	double gpu_ms_per_100 = 8.0;
	double gpu_fixed_ms = 0.0;
	//! Something else that keeps the GPU busy, as a share of the time.
	double other_gpu_load = 0.0;
	//! False for a system that can not tell how busy its GPU is.
	bool gpu_load_known = true;

	// The service.
	double display_fps = 90.0;
	float scale = 100.0f;
	float start_percent = 100.0f;
	//! A change is carried out this long after it was asked for.
	int64_t change_delay_ns = 500 * MS;
	//! The GPU memory guard: no scale above this is carried out.
	float memory_limit_percent = 1000.0f;

	// The controller.
	struct ipc_dynres dynres = {};
	struct ipc_dynres_settings settings = {};
	bool suspended = false;

	int64_t now_ns = 1000 * S;
	bool change_pending = false;
	int64_t change_at_ns = 0;
	float change_to = 0.0f;

	struct Change
	{
		int64_t at_ns;
		float from;
		float to;
		std::string text;
	};
	std::vector<Change> changes;
	std::vector<std::string> notes;

	World()
	{
		ipc_dynres_default_settings(&settings);
		settings.enabled = true;
	}

	double
	gpu_ms() const
	{
		return gpu_fixed_ms + gpu_ms_per_100 * scale / 100.0;
	}

	double
	fps() const
	{
		const double period_ms = 1000.0 / display_fps;
		// What the other program takes of the GPU is not there for the app.
		const double gpu_frame_ms = gpu_ms() / (1.0 - other_gpu_load);
		return 1000.0 / std::max({cpu_ms, gpu_frame_ms, period_ms});
	}

	double
	gpu_load() const
	{
		return std::min(1.0, other_gpu_load + gpu_ms() * fps() / 1000.0);
	}

	void
	tick()
	{
		now_ns += TICK;

		if (change_pending && now_ns >= change_at_ns) {
			change_pending = false;
			scale = std::min(change_to, std::max(memory_limit_percent, scale));
		}

		struct ipc_dynres_sample sample = {};
		sample.now_ns = now_ns;
		sample.app_present = app_present;
		sample.app_id = app_id;
		sample.display_fps = (float)display_fps;
		sample.scale_percent = scale;
		sample.start_percent = start_percent;
		sample.gpu_load = gpu_load_known ? (float)(app_present ? gpu_load() : other_gpu_load) : -1.0f;
		if (app_present) {
			sample.frames = (uint32_t)std::lround(fps() * (double)TICK / (double)S);
		}

		struct ipc_dynres_decision decision = {};
		ipc_dynres_tick(&dynres, &settings, suspended, &sample, &decision);

		if (decision.change) {
			REQUIRE(decision.text[0] != '\0');
			changes.push_back({now_ns, scale, decision.percent, decision.text});
			change_pending = true;
			change_at_ns = now_ns + change_delay_ns;
			change_to = decision.percent;
		} else if (decision.text[0] != '\0') {
			notes.push_back(decision.text);
		}
	}

	void
	run(double seconds)
	{
		const int64_t end_ns = now_ns + (int64_t)(seconds * (double)S);
		while (now_ns < end_ns) {
			tick();
		}
	}

	//! By hand, as the slider does it.
	void
	set_by_hand(float percent)
	{
		scale = percent;
		start_percent = percent;
	}
};

double
seconds_between(int64_t a_ns, int64_t b_ns)
{
	return (double)(b_ns - a_ns) / (double)S;
}

} // namespace

TEST_CASE("dynres_off_and_suspended_do_nothing")
{
	World w;
	w.gpu_ms_per_100 = 20.0; // 50 fps, GPU bound.

	w.settings.enabled = false;
	w.run(60.0);
	CHECK(w.changes.empty());
	CHECK(w.dynres.state == IPC_DYNRES_STATE_OFF);

	w.settings.enabled = true;
	w.suspended = true;
	w.run(60.0);
	CHECK(w.changes.empty());
	CHECK(w.dynres.state == IPC_DYNRES_STATE_SUSPENDED);

	// Let go of: it does its work.
	w.suspended = false;
	w.run(60.0);
	CHECK(!w.changes.empty());
	CHECK(w.scale < 100.0f);
}

TEST_CASE("dynres_steady_low_fps_lowers_once_it_lasted")
{
	World w;
	w.gpu_ms_per_100 = 16.0; // 62 fps at 100%, 90 needs 11.1 ms.
	w.settings.lower_after_s = 5.0f;

	const int64_t start_ns = w.now_ns;
	w.run(120.0);

	REQUIRE(!w.changes.empty());
	// Not before the frame rate was low for as long as asked for.
	CHECK(seconds_between(start_ns, w.changes[0].at_ns) >= 5.0);
	CHECK(seconds_between(start_ns, w.changes[0].at_ns) <= 8.0);
	CHECK(w.changes[0].to < 100.0f);
	CHECK(w.changes[0].text.find("GPU bound") != std::string::npos);

	// It got there, in few steps, and stays.
	CHECK(w.fps() >= 89.0);
	CHECK(w.scale >= w.settings.min_percent);
	CHECK(w.scale >= 55.0f); // 69% would do, not much lower than needed.
	CHECK(w.changes.size() <= 2);
	const size_t count = w.changes.size();
	w.run(300.0);
	CHECK(w.changes.size() == count);
	CHECK(w.dynres.state == IPC_DYNRES_STATE_STEADY);
}

TEST_CASE("dynres_without_a_gpu_load_reading_does_nothing")
{
	World w;
	w.gpu_ms_per_100 = 20.0;
	w.gpu_load_known = false;

	w.run(120.0);

	CHECK(w.changes.empty());
	CHECK(w.dynres.state == IPC_DYNRES_STATE_NO_GPU_LOAD);
}

TEST_CASE("dynres_stops_at_the_minimum")
{
	World w;
	w.gpu_ms_per_100 = 60.0;
	w.settings.min_percent = 70.0f;

	w.run(300.0);

	CHECK(w.scale == 70.0f);
	CHECK(w.dynres.state == IPC_DYNRES_STATE_GPU_BOUND);
	for (const World::Change &c : w.changes) {
		CHECK(c.to >= 70.0f);
	}
}

TEST_CASE("dynres_short_dip_changes_nothing")
{
	World w;
	w.gpu_ms_per_100 = 8.0;
	w.settings.lower_after_s = 5.0f;
	w.settings.max_percent = 100.0f;
	w.run(30.0);

	// Two seconds of a heavy scene, again and again.
	for (int i = 0; i < 10; i++) {
		w.gpu_ms_per_100 = 20.0;
		w.run(2.0);
		w.gpu_ms_per_100 = 8.0;
		w.run(20.0);
	}

	CHECK(w.changes.empty());
	CHECK(w.scale == 100.0f);
}

TEST_CASE("dynres_long_headroom_raises_once_it_lasted")
{
	World w;
	w.gpu_ms_per_100 = 4.0;
	w.set_by_hand(50.0f);
	w.settings.max_percent = 150.0f;
	w.settings.raise_after_s = 10.0f;

	const int64_t start_ns = w.now_ns;
	w.run(200.0);

	REQUIRE(!w.changes.empty());
	CHECK(seconds_between(start_ns, w.changes[0].at_ns) >= 10.0);
	CHECK(seconds_between(start_ns, w.changes[0].at_ns) <= 13.0);
	CHECK(w.changes[0].text.find("room") != std::string::npos);

	// Up to the highest scale, never dropping a frame on the way.
	CHECK(w.scale == 150.0f);
	CHECK(w.fps() >= 89.0);
	for (size_t i = 1; i < w.changes.size(); i++) {
		CHECK(w.changes[i].to > w.changes[i - 1].to);
		CHECK(seconds_between(w.changes[i - 1].at_ns, w.changes[i].at_ns) >= 10.0);
	}
}

TEST_CASE("dynres_headroom_that_does_not_last_changes_nothing")
{
	World w;
	w.set_by_hand(60.0f);
	w.settings.raise_after_s = 10.0f;

	for (int i = 0; i < 10; i++) {
		w.gpu_ms_per_100 = 4.0; // Room.
		w.run(6.0);
		w.gpu_ms_per_100 = 15.0; // None, and the frame rate is kept at 60%.
		w.run(6.0);
	}

	CHECK(w.changes.empty());
}

TEST_CASE("dynres_raises_no_further_than_the_gpu_takes")
{
	World w;
	w.gpu_ms_per_100 = 8.0; // 100% is 72% of a frame, 139% all of it.
	w.set_by_hand(50.0f);
	w.settings.max_percent = 300.0f;

	w.run(600.0);

	CHECK(w.fps() >= 89.0);
	CHECK(w.scale > 60.0f);
	CHECK(w.scale < 139.0f);
	// And does not go up and down for it.
	for (const World::Change &c : w.changes) {
		CHECK(c.to > c.from);
	}
	CHECK(w.changes.size() <= 3);
}

TEST_CASE("dynres_cpu_bound_with_gpu_headroom_is_not_lowered")
{
	World w;
	w.cpu_ms = 20.0;        // 50 fps whatever the scale.
	w.gpu_ms_per_100 = 8.0; // The GPU would do 90.

	w.run(300.0);

	CHECK(w.changes.empty());
	CHECK(w.scale == 100.0f);
	CHECK(w.dynres.state == IPC_DYNRES_STATE_CPU_BOUND);
	// Said once, not every tick.
	REQUIRE(w.notes.size() == 1);
	CHECK(w.notes[0].find("not GPU bound") != std::string::npos);
}

TEST_CASE("dynres_cpu_bound_app_gets_its_pixels_back")
{
	// A heavy scene took the scale down, the next one is light on the GPU but slow on the CPU.
	World w;
	w.gpu_ms_per_100 = 22.0;
	w.run(120.0);
	REQUIRE(w.scale < 60.0f);

	w.cpu_ms = 20.0;
	w.gpu_ms_per_100 = 4.0;
	w.run(300.0);

	CHECK(w.scale == 100.0f);
	CHECK(w.fps() == Catch::Approx(50.0));
}

TEST_CASE("dynres_app_that_does_not_get_faster_gets_its_scale_back")
{
	// The GPU time does not follow the pixel count at all.
	World w;
	w.gpu_ms_per_100 = 0.0;
	w.gpu_fixed_ms = 16.0;

	const int64_t start_ns = w.now_ns;
	w.run(100.0);

	// One try, taken back.
	REQUIRE(w.changes.size() == 2);
	CHECK(w.changes[0].to < 100.0f);
	CHECK(w.changes[1].to == 100.0f);
	CHECK(w.changes[1].text.find("did not help") != std::string::npos);
	CHECK(seconds_between(w.changes[0].at_ns, w.changes[1].at_ns) <= 12.0);
	CHECK(w.scale == 100.0f);

	// And not again and again: with the waits doubling that is few tries in an hour.
	w.run(3600.0 - seconds_between(start_ns, w.now_ns));
	CHECK(w.changes.size() <= 2 * 6);
	CHECK(w.scale >= 100.0f - 0.01f);
	for (size_t i = 0; i + 1 < w.changes.size(); i += 2) {
		CHECK(w.changes[i + 1].to == 100.0f);
	}
}

TEST_CASE("dynres_partly_pixel_bound_app_keeps_going_down")
{
	// Half of the GPU time follows the pixels: every step helps a little, so none is taken back.
	World w;
	w.gpu_fixed_ms = 6.0;
	w.gpu_ms_per_100 = 8.0; // 14 ms at 100%, 11.1 ms at 64%.

	w.run(300.0);

	CHECK(w.fps() >= 90.0 * 0.95);
	CHECK(w.scale >= 50.0f);
	for (const World::Change &c : w.changes) {
		CHECK(c.to < c.from);
	}
}

TEST_CASE("dynres_raise_that_costs_frames_is_taken_back")
{
	/*
	 * The load looks low (the GPU does most of its work before the frame
	 * is handed over), but more pixels cost frames all the same.
	 */
	World w;
	w.set_by_hand(60.0f);
	w.gpu_ms_per_100 = 4.0;
	w.settings.max_percent = 200.0f;
	w.run(8.0);

	// From the first raise on the app is CPU bound at the higher scale.
	const size_t before = w.changes.size();
	REQUIRE(before == 0);
	w.run(4.0);
	REQUIRE(w.changes.size() == 1);
	const float raised_to = w.changes[0].to;
	CHECK(raised_to > 60.0f);
	w.cpu_ms = 16.0; // 62 fps, as if the higher scale did it.
	w.run(12.0);

	REQUIRE(w.changes.size() == 2);
	CHECK(w.changes[1].to == 60.0f);
	CHECK(w.changes[1].text.find("cost frames") != std::string::npos);

	// Back at the old scale the app is fine again, and no raise is tried for a while.
	w.cpu_ms = 4.0;
	w.run(100.0);
	CHECK(w.changes.size() == 2);
	CHECK(w.scale == 60.0f);

	// But later it is, and with the app as fast as before it stays.
	w.run(60.0);
	REQUIRE(w.changes.size() > 2);
	for (size_t i = 2; i < w.changes.size(); i++) {
		CHECK(w.changes[i].to > w.changes[i].from);
	}
}

TEST_CASE("dynres_raise_turned_down_for_gpu_memory_is_not_asked_for_all_the_time")
{
	World w;
	w.gpu_ms_per_100 = 3.0;
	w.settings.max_percent = 200.0f;
	w.memory_limit_percent = 100.0f;

	w.run(110.0);

	CHECK(w.scale == 100.0f);
	CHECK(w.changes.size() == 1);
	REQUIRE(w.notes.size() == 1);
	CHECK(w.notes[0].find("turned down") != std::string::npos);
}

TEST_CASE("dynres_no_app_changes_nothing_and_goes_back_to_the_start")
{
	World w;
	w.app_present = false;
	w.run(120.0);
	CHECK(w.changes.empty());
	CHECK(w.dynres.state == IPC_DYNRES_STATE_NO_APP);

	// An app that took the scale down and left.
	w.app_present = true;
	w.gpu_ms_per_100 = 20.0;
	w.run(60.0);
	REQUIRE(w.scale < 100.0f);
	const size_t count = w.changes.size();

	w.app_present = false;
	w.run(5.0);
	CHECK(w.changes.size() == count);
	w.run(10.0);
	REQUIRE(w.changes.size() == count + 1);
	CHECK(w.changes.back().to == 100.0f);
	w.run(120.0);
	CHECK(w.changes.size() == count + 1);
	CHECK(w.scale == 100.0f);
}

TEST_CASE("dynres_app_that_does_not_render_changes_nothing")
{
	// A session, but no frames: a loading screen, the headset taken off.
	World w;
	w.gpu_ms_per_100 = 8.0;
	w.run(30.0);
	w.display_fps = 0.0001; // Rounds to no frames in a tick.
	w.run(120.0);
	CHECK(w.changes.empty());
}

TEST_CASE("dynres_scale_set_by_hand")
{
	World w;
	w.gpu_ms_per_100 = 3.0; // 300% is 81% of a frame.
	w.settings.min_percent = 50.0f;
	w.settings.max_percent = 150.0f;
	w.set_by_hand(150.0f);
	w.run(60.0);
	REQUIRE(w.changes.empty());

	SECTION("inside of the range it is where things go on from")
	{
		w.gpu_ms_per_100 = 9.0;
		w.set_by_hand(80.0f);
		w.run(8.0);
		CHECK(w.changes.empty());
		CHECK(w.scale == 80.0f);

		// From there on as from any scale: 80% leaves the GPU room, so up it goes.
		w.run(30.0);
		REQUIRE(w.changes.size() == 1);
		CHECK(w.changes[0].from == 80.0f);
		CHECK(w.changes[0].to > 80.0f);
	}

	SECTION("above the range it stays while the app keeps its frame rate")
	{
		w.set_by_hand(300.0f);
		w.run(300.0);
		CHECK(w.changes.empty());
		CHECK(w.scale == 300.0f);

		// And comes into the range once the app is seen to struggle with it.
		w.gpu_ms_per_100 = 5.0; // 15 ms at 300%.
		w.run(30.0);
		REQUIRE(w.changes.size() == 1);
		CHECK(w.changes[0].text.find("GPU bound") != std::string::npos);
		CHECK(w.scale <= 150.0f);
		CHECK(w.fps() >= 90.0 * 0.95);
	}

	SECTION("below the range it stays or goes up, never down")
	{
		w.gpu_ms_per_100 = 30.0; // Too slow even at 20%... but not for a lower scale than the lowest.
		w.set_by_hand(20.0f);
		w.run(120.0);
		for (const World::Change &c : w.changes) {
			CHECK(c.to > c.from);
		}
		CHECK(w.scale >= 20.0f);
	}
}

TEST_CASE("dynres_scale_it_picked_itself_follows_the_range")
{
	World w;
	w.gpu_ms_per_100 = 3.0;
	w.settings.max_percent = 300.0f;
	w.run(120.0);
	REQUIRE(w.scale > 150.0f);
	const size_t count = w.changes.size();

	// The highest scale is set to less than what it raised the scale to.
	w.settings.max_percent = 120.0f;
	w.run(5.0);
	REQUIRE(w.changes.size() == count + 1);
	CHECK(w.changes.back().to == 120.0f);
	CHECK(w.scale == 120.0f);
}

TEST_CASE("dynres_gpu_target_sets_how_far_the_scale_goes")
{
	// 100% keeps the GPU busy 36% of the time.
	World w;
	w.gpu_ms_per_100 = 4.0;
	w.settings.max_percent = 500.0f;

	float reached[2] = {};
	const float targets[2] = {70.0f, 95.0f};
	for (int i = 0; i < 2; i++) {
		World run = w;
		run.settings.gpu_target_percent = targets[i];
		run.run(600.0);
		reached[i] = run.scale;

		// Up to about that busy, not past it, and the frame rate is kept.
		CHECK(run.gpu_load() <= targets[i] / 100.0 + 0.01);
		CHECK(run.gpu_load() >= targets[i] / 100.0 * 0.85);
		CHECK(run.fps() >= 89.0);
		for (const World::Change &c : run.changes) {
			CHECK(c.to > c.from);
		}
	}
	CHECK(reached[1] > reached[0] * 1.2f);
}

TEST_CASE("dynres_cut_is_sized_by_what_the_gpu_has_to_do")
{
	World w;
	w.settings.max_percent = 300.0f;
	w.settings.lower_after_s = 1.0f;
	w.gpu_ms_per_100 = 4.0;
	w.set_by_hand(240.0f); // 9.6 ms of 11.1: fine.
	w.run(30.0);
	REQUIRE(w.changes.empty());

	// A stall of the CPU, and right after it a scene that is a little too heavy.
	w.cpu_ms = 40.0;
	w.run(3.0);
	w.cpu_ms = 4.0;
	w.gpu_ms_per_100 = 5.2; // 12.5 ms at 240%: 80 fps.
	w.run(20.0);

	// One cut, by what the 80 fps ask for and not by the 25 fps of the stall before it.
	REQUIRE(w.changes.size() == 1);
	CHECK(w.changes[0].to >= 240.0f * 0.7f);
	CHECK(w.fps() >= 90.0 * 0.95);
}

TEST_CASE("dynres_cpu_bound_app_is_raised_only_as_far_as_the_gpu_could_keep_up")
{
	// 50 fps for the CPU's sake, with a GPU that is nearly idle at that rate.
	World w;
	w.cpu_ms = 20.0;
	w.gpu_ms_per_100 = 4.0;
	w.settings.max_percent = 500.0f;
	w.run(600.0);

	// More pixels, but no more than 90 fps would still be there for (236% is 85% of a frame).
	CHECK(w.scale > 150.0f);
	CHECK(w.scale <= 240.0f);
	const size_t count = w.changes.size();

	// The CPU is free again: the frame rate is back, nothing has to be taken back.
	w.cpu_ms = 4.0;
	w.run(120.0);
	CHECK(w.changes.size() == count);
	CHECK(w.fps() >= 90.0 * 0.95);
}

TEST_CASE("dynres_scale_set_by_hand_while_a_change_is_on_its_way")
{
	// The slider is moved just as the controller asked for less: the hand wins and is not taken back.
	World w;
	w.gpu_ms_per_100 = 0.0;
	w.gpu_fixed_ms = 16.0; // Nothing helps this app, so a change of the controller's own would be taken back.
	w.change_delay_ns = 2 * S;

	while (w.changes.empty()) {
		w.tick();
	}
	REQUIRE(w.changes[0].to < 100.0f);
	w.change_pending = false;
	w.set_by_hand(90.0f);

	// It goes on from there: one more try that does not help, back to what the hand set, never to 100%.
	w.run(60.0);
	CHECK(w.scale == 90.0f);
	for (size_t i = 1; i < w.changes.size(); i++) {
		CHECK(w.changes[i].to <= 90.0f);
	}
}

TEST_CASE("dynres_change_is_not_judged_while_the_app_does_not_render")
{
	World w;
	w.gpu_ms_per_100 = 16.0;
	while (w.changes.empty()) {
		w.tick();
	}
	w.run(1.0);
	REQUIRE(w.scale < 100.0f);
	const float lowered = w.scale;

	// A loading screen right after the change, then the app as slow as before for a moment.
	const double display_fps = w.display_fps;
	w.display_fps = 0.0001;
	w.run(30.0);
	w.display_fps = display_fps;
	w.cpu_ms = 16.0;
	w.run(2.0);
	CHECK(w.changes.size() == 1);
	w.cpu_ms = 4.0;
	w.run(30.0);

	// The lower scale did help, and is kept.
	CHECK(w.scale <= lowered);
	for (const World::Change &c : w.changes) {
		CHECK(c.to < c.from);
	}
}

TEST_CASE("dynres_target_is_never_more_than_the_display_shows")
{
	// 90 asked for on a display at 75 Hz, or with every second frame: nothing is too low.
	World w;
	w.gpu_ms_per_100 = 10.0;
	w.settings.target_fps = 90.0f;

	SECTION("75 Hz")
	{
		w.display_fps = 75.0;
	}
	SECTION("every second frame")
	{
		w.display_fps = 45.0;
	}

	w.run(120.0);
	for (const World::Change &c : w.changes) {
		CHECK(c.to > c.from);
	}
	CHECK(w.scale >= 100.0f);
}

TEST_CASE("dynres_lower_target_than_the_display")
{
	// 60 is enough for the user: 14 ms of GPU time is fine then.
	World w;
	w.gpu_ms_per_100 = 14.0;
	w.settings.target_fps = 60.0f;
	w.run(120.0);
	CHECK(w.changes.empty());
}

TEST_CASE("dynres_settings_are_brought_into_range")
{
	struct ipc_dynres_settings s = {};
	ipc_dynres_default_settings(&s);
	CHECK_FALSE(s.enabled);

	s.min_percent = 400.0f;
	s.max_percent = 80.0f;
	s.target_fps = 1.0f;
	s.lower_after_s = 0.0f;
	s.raise_after_s = 1e9f;
	REQUIRE(ipc_dynres_sanitize_settings(&s));
	CHECK(s.min_percent <= s.max_percent);
	CHECK(s.target_fps >= 10.0f);
	CHECK(s.lower_after_s > 0.0f);
	CHECK(s.raise_after_s <= 600.0f);

	s.target_fps = NAN;
	CHECK_FALSE(ipc_dynres_sanitize_settings(&s));
}
