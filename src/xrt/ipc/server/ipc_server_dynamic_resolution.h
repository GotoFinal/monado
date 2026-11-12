// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Dynamic resolution: the decisions of when to change the render scale
 *         of the apps to keep a frame rate, apart from what carries them out.
 * @ingroup ipc_server
 */

#pragma once

#include "xrt/xrt_compiler.h"

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * What the user sets.
 *
 * @ingroup ipc_server
 */
struct ipc_dynres_settings
{
	bool enabled;
	//! The frame rate to keep, never taken to be more than the display shows.
	float target_fps;
	//! Lowest and highest render scale in percent of the pixel count.
	float min_percent;
	float max_percent;
	//! The frame rate has to be too low for this long before the scale is lowered.
	float lower_after_s;
	//! The GPU has to have room for this long before the scale is raised.
	float raise_after_s;
	//! How busy the scale may make the GPU, in percent of the time: it is raised up to this.
	float gpu_target_percent;
};

#define IPC_DYNRES_DEFAULT_TARGET_FPS (90.0f)
#define IPC_DYNRES_DEFAULT_MIN_PERCENT (50.0f)
#define IPC_DYNRES_DEFAULT_MAX_PERCENT (100.0f)
#define IPC_DYNRES_DEFAULT_LOWER_AFTER_S (3.0f)
#define IPC_DYNRES_DEFAULT_RAISE_AFTER_S (10.0f)
#define IPC_DYNRES_DEFAULT_GPU_TARGET_PERCENT (85.0f)

/*!
 * What the controller makes of the app right now.
 *
 * @ingroup ipc_server
 */
enum ipc_dynres_state
{
	//! Not enabled.
	IPC_DYNRES_STATE_OFF = 0,
	//! Enabled, but told to keep its hands off for now.
	IPC_DYNRES_STATE_SUSPENDED = 1,
	//! No app that renders.
	IPC_DYNRES_STATE_NO_APP = 2,
	//! A change of the scale is on its way or the app is still getting used to it.
	IPC_DYNRES_STATE_SETTLING = 3,
	//! The frame rate is kept and there is nothing to gain.
	IPC_DYNRES_STATE_STEADY = 4,
	//! The frame rate is too low and the GPU is what limits it.
	IPC_DYNRES_STATE_GPU_BOUND = 5,
	//! The frame rate is too low but the GPU has time left: the scale is not what limits it.
	IPC_DYNRES_STATE_CPU_BOUND = 6,
	//! The GPU has room for a higher scale.
	IPC_DYNRES_STATE_HEADROOM = 7,
	//! How busy the GPU is can not be read on this system, so nothing is done.
	IPC_DYNRES_STATE_NO_GPU_LOAD = 8,
};

/*!
 * What was measured since the sample before.
 *
 * @ingroup ipc_server
 */
struct ipc_dynres_sample
{
	int64_t now_ns;
	//! A main app (not an overlay) has a session running.
	bool app_present;
	//! Tells one app from the next.
	uint32_t app_id;
	//! Frames of the app the GPU finished since the last sample.
	uint32_t frames;
	//! The share of the time the GPU was busy, 0 to 1, negative if that can not be read.
	float gpu_load;
	//! What the display shows of the app at most: its refresh rate over the frame divisor.
	float display_fps;
	//! The render scale in effect.
	float scale_percent;
	//! The render scale set by hand, where the scale goes back to with no app running.
	float start_percent;
};

/*!
 * What to do about it.
 *
 * @ingroup ipc_server
 */
struct ipc_dynres_decision
{
	//! Ask for @ref percent.
	bool change;
	float percent;
	//! For the log, empty if there is nothing to say.
	char text[320];
};

enum ipc_dynres_change
{
	IPC_DYNRES_CHANGE_NONE = 0,
	IPC_DYNRES_CHANGE_LOWER,
	IPC_DYNRES_CHANGE_RAISE,
	//! Into the range, back after a change that did no good, or to where the apps start.
	IPC_DYNRES_CHANGE_OTHER,
};

/*!
 * The controller. The scale goes up until the GPU is as busy as the settings
 * allow, and comes down only when the app does not keep its frame rate with
 * the GPU about that busy. Every change it asks for is checked against what
 * it did: a lower scale that did not make the app faster and a higher one
 * that made it slower are taken back and not tried again for a while.
 *
 * @ingroup ipc_server
 */
struct ipc_dynres
{
	enum ipc_dynres_state state;
	//! Smoothed frame rate of the app, zero if it does not render.
	float fps;
	//! Smoothed share of the time the GPU is busy, 1 is all of it.
	float load;

	int64_t last_ns;
	bool have_avg;

	bool have_scale;
	float last_scale;
	uint32_t app_id;

	//! Since when the frame rate is too low with the GPU limiting it, and since when the GPU has room.
	int64_t low_since_ns;
	int64_t room_since_ns;
	//! What was measured since @ref low_since_ns: the cut is sized by that time alone.
	int64_t low_time_ns;
	uint64_t low_frames;
	double low_load_time;
	//! Since when the frame rate is too low without the GPU limiting it, and whether that was said.
	int64_t cpu_since_ns;
	bool cpu_noted;
	int64_t no_app_since_ns;

	//! No judging before this: the app is busy with its new render targets.
	int64_t settle_until_ns;

	//! A change that was asked for and has not shown up in the scale yet.
	struct
	{
		enum ipc_dynres_change kind;
		int64_t asked_ns;
		float from_percent;
		float to_percent;
		float fps_before;
		float load_before;
	} pending;

	//! A change that is in effect and waits to be checked.
	struct
	{
		enum ipc_dynres_change kind;
		int64_t at_ns;
		float from_percent;
		float fps_before;
		float load_before;
	} verify;

	//! Not lowering or raising again before these times, and how often in a row that was needed.
	int64_t no_lower_until_ns;
	int64_t no_raise_until_ns;
	uint32_t lower_fail_count;
	uint32_t raise_fail_count;
};

/*!
 * The settings as they are without anything set.
 *
 * @ingroup ipc_server
 */
void
ipc_dynres_default_settings(struct ipc_dynres_settings *out_settings);

/*!
 * Bring settings into the ranges that make sense, returns false if they are
 * not numbers at all.
 *
 * @ingroup ipc_server
 */
bool
ipc_dynres_sanitize_settings(struct ipc_dynres_settings *settings);

/*!
 * Take one sample, about twice a second, and say what to do.
 *
 * @public @memberof ipc_dynres
 */
void
ipc_dynres_tick(struct ipc_dynres *d,
                const struct ipc_dynres_settings *settings,
                bool suspended,
                const struct ipc_dynres_sample *sample,
                struct ipc_dynres_decision *out_decision);

#ifdef __cplusplus
}
#endif
