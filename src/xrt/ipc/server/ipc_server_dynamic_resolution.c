// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Dynamic resolution: the decisions of when to change the render scale
 *         of the apps to keep a frame rate, apart from what carries them out.
 * @ingroup ipc_server
 */

#include "math/m_api.h"

#include "util/u_misc.h"
#include "util/u_time.h"

#include "ipc_server_dynamic_resolution.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/*
 * How the GPU is judged: by the share of the time its driver says it is busy.
 * The scale is raised until the GPU is as busy as the user allows (the GPU
 * target), and it is lowered only when the app struggles: too few frames
 * with the GPU about that busy. Too few frames on a GPU with time left means
 * the app waits for something else, its CPU most of the time, and it is left
 * alone. Room is judged by what the GPU would have to do at the target rate
 * (its load times the frames that are missing), so an app that is held back
 * gets more pixels only as far as the GPU could keep up without that.
 *
 * (The app pacer's time from a frame being handed over until the GPU is done
 * with it does not do: with VRChat it was 85% of the frame time from 30% to
 * 280% render scale, and only told a saturated GPU from one that is not.)
 *
 * The busy share is of the whole GPU, other programs included, and the cost
 * of a frame does not follow the pixel count exactly, which is why every
 * change is looked at again once the app has settled, see verify.
 */

//! The frame rate is too low below this share of the target.
#define FPS_LOW_SHARE (0.95f)
//! With the frame rate too low the GPU is what limits the app if it is this much below its target or busier...
#define LOAD_GPU_BOUND_BELOW_TARGET (0.05f)
//! ...but never needs to be busier than this for it: a saturated GPU reads 85 to 100%.
#define LOAD_GPU_BOUND_MAX (0.85f)
//! There is room to raise the scale below this share of the load it is raised to: no steps of less than a tenth.
#define LOAD_ROOM_SHARE (0.9f)

//! A change makes the apps allocate their render targets anew, so no small ones.
#define LOWER_FACTOR_MAX (0.9f)
#define LOWER_FACTOR_MIN (0.5f)
#define RAISE_FACTOR_MAX (1.5f)

//! How fast the frame rate and the load follow what is measured.
#define AVERAGE_TIME_S (1.5)
//! After a change the app stutters for a moment, nothing is judged in this time.
#define SETTLE_NS ((int64_t)3 * U_TIME_1S_IN_NS)
//! How long after that a change is looked at again.
#define VERIFY_NS ((int64_t)4 * U_TIME_1S_IN_NS)
//! A change that was asked for and has not come by now was turned down (GPU memory).
#define PENDING_TIMEOUT_NS ((int64_t)6 * U_TIME_1S_IN_NS)
//! With no app for this long the scale goes back to where apps start.
#define NO_APP_RESET_NS ((int64_t)10 * U_TIME_1S_IN_NS)

//! A lower scale helped if it brought this share of the frames it should have.
#define HELPED_SHARE (0.3f)
//! A higher scale did harm if less than this share of the frame rate is left.
#define HARM_SHARE (0.93f)
//! A change that was taken back is not tried again for this long, twice as long each time in a row.
#define BLOCK_NS ((int64_t)120 * U_TIME_1S_IN_NS)
#define BLOCK_DOUBLINGS_MAX (3)

void
ipc_dynres_default_settings(struct ipc_dynres_settings *out_settings)
{
	*out_settings = (struct ipc_dynres_settings){
	    .enabled = false,
	    .target_fps = IPC_DYNRES_DEFAULT_TARGET_FPS,
	    .min_percent = IPC_DYNRES_DEFAULT_MIN_PERCENT,
	    .max_percent = IPC_DYNRES_DEFAULT_MAX_PERCENT,
	    .lower_after_s = IPC_DYNRES_DEFAULT_LOWER_AFTER_S,
	    .raise_after_s = IPC_DYNRES_DEFAULT_RAISE_AFTER_S,
	    .gpu_target_percent = IPC_DYNRES_DEFAULT_GPU_TARGET_PERCENT,
	};
}

bool
ipc_dynres_sanitize_settings(struct ipc_dynres_settings *settings)
{
	if (!isfinite(settings->target_fps) || !isfinite(settings->min_percent) || !isfinite(settings->max_percent) ||
	    !isfinite(settings->lower_after_s) || !isfinite(settings->raise_after_s) ||
	    !isfinite(settings->gpu_target_percent)) {
		return false;
	}

	settings->target_fps = CLAMP(settings->target_fps, 10.0f, 1000.0f);
	settings->min_percent = CLAMP(settings->min_percent, 10.0f, 500.0f);
	settings->max_percent = CLAMP(settings->max_percent, 10.0f, 500.0f);
	if (settings->max_percent < settings->min_percent) {
		settings->max_percent = settings->min_percent;
	}
	settings->lower_after_s = CLAMP(settings->lower_after_s, 0.5f, 600.0f);
	settings->raise_after_s = CLAMP(settings->raise_after_s, 0.5f, 600.0f);
	settings->gpu_target_percent = CLAMP(settings->gpu_target_percent, 50.0f, 100.0f);

	return true;
}

static int64_t
seconds_to_ns(float s)
{
	return (int64_t)((double)s * (double)U_TIME_1S_IN_NS);
}

static void
say(struct ipc_dynres_decision *out, const char *fmt, ...) XRT_PRINTF_FORMAT(2, 3);

static void
say(struct ipc_dynres_decision *out, const char *fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	vsnprintf(out->text, sizeof(out->text), fmt, args);
	va_end(args);
}

//! Forget what was measured, not what was learned about the app.
static void
clear_measuring(struct ipc_dynres *d)
{
	d->have_avg = false;
	d->fps = 0.0f;
	d->load = 0.0f;
	d->low_since_ns = 0;
	d->room_since_ns = 0;
	d->cpu_since_ns = 0;
	d->cpu_noted = false;
}

static void
clear_learned(struct ipc_dynres *d)
{
	d->verify.kind = IPC_DYNRES_CHANGE_NONE;
	d->no_lower_until_ns = 0;
	d->no_raise_until_ns = 0;
	d->lower_fail_count = 0;
	d->raise_fail_count = 0;
}

static void
ask(struct ipc_dynres *d,
    const struct ipc_dynres_sample *sample,
    enum ipc_dynres_change kind,
    float percent,
    struct ipc_dynres_decision *out)
{
	out->change = true;
	out->percent = percent;

	d->pending.kind = kind;
	d->pending.asked_ns = sample->now_ns;
	d->pending.from_percent = sample->scale_percent;
	d->pending.to_percent = percent;
	d->pending.fps_before = d->fps;
	d->pending.load_before = d->load;

	d->verify.kind = IPC_DYNRES_CHANGE_NONE;
	d->low_since_ns = 0;
	d->room_since_ns = 0;
}

//! How long a change that did no good is not tried again, and for the log in minutes.
static int64_t
block_ns(uint32_t fail_count)
{
	uint32_t doublings = fail_count > 0 ? fail_count - 1 : 0;
	if (doublings > BLOCK_DOUBLINGS_MAX) {
		doublings = BLOCK_DOUBLINGS_MAX;
	}

	return BLOCK_NS << doublings;
}

static double
ns_to_min(int64_t ns)
{
	return (double)ns / (60.0 * (double)U_TIME_1S_IN_NS);
}

/*!
 * Look at a change again: did the lower scale make the app faster, did the
 * higher one leave it as fast? Returns true if the change is taken back.
 */
static bool
verify(struct ipc_dynres *d, const struct ipc_dynres_sample *sample, float target_fps, struct ipc_dynres_decision *out)
{
	const enum ipc_dynres_change kind = d->verify.kind;
	const float from = d->verify.from_percent;
	const float fps_before = d->verify.fps_before;
	const float load_before = d->verify.load_before;
	const float scale = sample->scale_percent;

	d->verify.kind = IPC_DYNRES_CHANGE_NONE;

	if (kind == IPC_DYNRES_CHANGE_LOWER && scale < from && fps_before > 0.0f) {
		// What all of the GPU time following the pixel count would have brought.
		const float pixels = scale / from;
		const float fps_wanted = MIN(target_fps, fps_before / pixels);
		const float fps_needed = fps_before + HELPED_SHARE * (fps_wanted - fps_before);

		// It was lowered for frames, so frames are what counts.
		const bool helped = d->fps >= target_fps * FPS_LOW_SHARE || d->fps >= fps_needed;
		if (helped) {
			d->lower_fail_count = 0;
			return false;
		}

		d->lower_fail_count++;
		const int64_t block = block_ns(d->lower_fail_count);
		d->no_lower_until_ns = sample->now_ns + block;

		say(out,
		    "Dynamic resolution: %.0f%% -> %.0f%%, back again. The lower scale did not help: %.0f fps before, "
		    "%.0f fps now, GPU %.0f%% busy before, %.0f%% now, so the pixel count is not what limits the app. "
		    "Not lowering again for %.0f min.",
		    scale, from, fps_before, d->fps, load_before * 100.0f, d->load * 100.0f, ns_to_min(block));
		ask(d, sample, IPC_DYNRES_CHANGE_OTHER, from, out);
		return true;
	}

	if (kind == IPC_DYNRES_CHANGE_RAISE && scale > from && fps_before > 0.0f) {
		const bool harmed = d->fps < fps_before * HARM_SHARE && d->fps < target_fps * FPS_LOW_SHARE;
		if (!harmed) {
			d->raise_fail_count = 0;
			return false;
		}

		d->raise_fail_count++;
		const int64_t block = block_ns(d->raise_fail_count);
		d->no_raise_until_ns = sample->now_ns + block;

		say(out,
		    "Dynamic resolution: %.0f%% -> %.0f%%, back again. The higher scale cost frames: %.0f fps before, "
		    "%.0f fps now. Not raising again for %.0f min.",
		    scale, from, fps_before, d->fps, ns_to_min(block));
		ask(d, sample, IPC_DYNRES_CHANGE_OTHER, from, out);
		return true;
	}

	return false;
}

void
ipc_dynres_tick(struct ipc_dynres *d,
                const struct ipc_dynres_settings *settings,
                bool suspended,
                const struct ipc_dynres_sample *sample,
                struct ipc_dynres_decision *out)
{
	U_ZERO(out);

	const int64_t now_ns = sample->now_ns;
	const int64_t dt_ns = d->last_ns != 0 ? now_ns - d->last_ns : 0;
	d->last_ns = now_ns;

	if (!settings->enabled || suspended) {
		U_ZERO(d);
		d->last_ns = now_ns;
		d->state = settings->enabled ? IPC_DYNRES_STATE_SUSPENDED : IPC_DYNRES_STATE_OFF;
		return;
	}

	const float scale = sample->scale_percent;
	const float lo = settings->min_percent;
	const float hi = MAX(settings->max_percent, lo);

	/*
	 * Did the scale move? If a change was asked for this is it, or what
	 * the GPU memory guard made of it. Otherwise it was set by hand, and
	 * that is where things go on from.
	 */
	const bool moved = d->have_scale && fabsf(scale - d->last_scale) > 0.01f;
	d->have_scale = true;
	d->last_scale = scale;

	if (moved) {
		const enum ipc_dynres_change kind = d->pending.kind;

		// What was asked for, or less of a raise than that. Anything else was set by hand meanwhile.
		const bool ours = fabsf(scale - d->pending.to_percent) < 0.5f ||
		                  (kind == IPC_DYNRES_CHANGE_RAISE && scale > d->pending.from_percent &&
		                   scale < d->pending.to_percent);

		d->verify.kind = IPC_DYNRES_CHANGE_NONE;
		if (ours && (kind == IPC_DYNRES_CHANGE_LOWER || kind == IPC_DYNRES_CHANGE_RAISE)) {
			d->verify.kind = kind;
			d->verify.at_ns = now_ns + SETTLE_NS + VERIFY_NS;
			d->verify.from_percent = d->pending.from_percent;
			d->verify.fps_before = d->pending.fps_before;
			d->verify.load_before = d->pending.load_before;
		}

		d->pending.kind = IPC_DYNRES_CHANGE_NONE;
		d->settle_until_ns = now_ns + SETTLE_NS;
		clear_measuring(d);
	} else if (d->pending.kind != IPC_DYNRES_CHANGE_NONE && now_ns - d->pending.asked_ns >= PENDING_TIMEOUT_NS) {
		// Only a higher scale is ever turned down.
		if (d->pending.kind == IPC_DYNRES_CHANGE_RAISE) {
			d->raise_fail_count++;
			const int64_t block = block_ns(d->raise_fail_count);
			d->no_raise_until_ns = now_ns + block;
			say(out,
			    "Dynamic resolution: the scale stays at %.0f%%, a higher one was turned down (GPU memory). "
			    "Not raising again for %.0f min.",
			    scale, ns_to_min(block));
		}
		d->pending.kind = IPC_DYNRES_CHANGE_NONE;
		clear_measuring(d);
	}

	if (d->pending.kind != IPC_DYNRES_CHANGE_NONE) {
		d->state = IPC_DYNRES_STATE_SETTLING;
		return;
	}

	/*
	 * A scale from outside of the range. The one that was set by hand
	 * stays: it only comes down when the app is seen to struggle with it.
	 */
	const bool by_hand = fabsf(scale - sample->start_percent) < 0.5f;
	if (!by_hand && (scale < lo - 0.5f || scale > hi + 0.5f)) {
		const float to = CLAMP(scale, lo, hi);
		say(out, "Dynamic resolution: %.0f%% -> %.0f%%, into the range of %.0f%% to %.0f%%.", scale, to, lo,
		    hi);
		ask(d, sample, IPC_DYNRES_CHANGE_OTHER, to, out);
		d->state = IPC_DYNRES_STATE_SETTLING;
		return;
	}

	// Another app is another matter.
	if (sample->app_present && sample->app_id != d->app_id) {
		d->app_id = sample->app_id;
		clear_measuring(d);
		clear_learned(d);
	}

	if (!sample->app_present) {
		d->state = IPC_DYNRES_STATE_NO_APP;
		clear_measuring(d);

		if (d->no_app_since_ns == 0) {
			d->no_app_since_ns = now_ns;
		}
		if (now_ns - d->no_app_since_ns < NO_APP_RESET_NS) {
			return;
		}

		// Nothing renders, so this costs nothing, and the next app starts where the user put the scale.
		clear_learned(d);
		d->app_id = 0;

		const float to = sample->start_percent;
		if (fabsf(to - scale) > 0.5f) {
			say(out, "Dynamic resolution: %.0f%% -> %.0f%%, no app is running, back to where apps start.",
			    scale, to);
			ask(d, sample, IPC_DYNRES_CHANGE_OTHER, to, out);
		}
		return;
	}
	d->no_app_since_ns = 0;

	if (now_ns < d->settle_until_ns) {
		d->state = IPC_DYNRES_STATE_SETTLING;
		return;
	}

	// Nothing to go by.
	if (sample->gpu_load < 0.0f) {
		d->state = IPC_DYNRES_STATE_NO_GPU_LOAD;
		clear_measuring(d);
		return;
	}

	// An app that does not render (it loads, or the headset is off) says nothing.
	if (sample->frames == 0 || dt_ns <= 0) {
		d->state = IPC_DYNRES_STATE_NO_APP;
		clear_measuring(d);

		// A change that waits to be looked at needs frames to look at first.
		if (d->verify.kind != IPC_DYNRES_CHANGE_NONE) {
			d->verify.at_ns = now_ns + VERIFY_NS;
		}
		return;
	}

	/*
	 * The frame rate and the load.
	 */

	float target_fps = settings->target_fps;
	if (sample->display_fps > 0.0f && sample->display_fps < target_fps) {
		target_fps = sample->display_fps;
	}

	const double dt_s = (double)dt_ns / (double)U_TIME_1S_IN_NS;
	const float fps_now = (float)((double)sample->frames / dt_s);
	const float load_now = MIN(sample->gpu_load, 1.0f);

	if (!d->have_avg) {
		d->have_avg = true;
		d->fps = fps_now;
		d->load = load_now;
	} else {
		const float alpha = (float)(1.0 - exp(-dt_s / AVERAGE_TIME_S));
		d->fps += alpha * (fps_now - d->fps);
		d->load += alpha * (load_now - d->load);
	}

	if (d->verify.kind != IPC_DYNRES_CHANGE_NONE && now_ns >= d->verify.at_ns) {
		if (verify(d, sample, target_fps, out)) {
			d->state = IPC_DYNRES_STATE_SETTLING;
			return;
		}
	}

	// One change at a time: the next one waits until the last one was looked at.
	const bool checking = d->verify.kind != IPC_DYNRES_CHANGE_NONE;

	// How busy the GPU may get, and from where on it is the suspect when frames are missing.
	const float aim = settings->gpu_target_percent / 100.0f;
	const float bound = MIN(aim - LOAD_GPU_BOUND_BELOW_TARGET, LOAD_GPU_BOUND_MAX);

	const double busy = (double)d->load * 100.0;
	const bool low = d->fps < target_fps * FPS_LOW_SHARE;

	/*
	 * Too few frames and a busy GPU: fewer pixels. The smoothed values
	 * trail behind, so the frames have to be missing right now as well.
	 */

	if (low && d->load >= bound && fps_now < target_fps * FPS_LOW_SHARE) {
		d->state = IPC_DYNRES_STATE_GPU_BOUND;
		d->room_since_ns = 0;
		d->cpu_since_ns = 0;
		d->cpu_noted = false;

		if (scale <= lo + 0.5f || now_ns < d->no_lower_until_ns) {
			d->low_since_ns = 0;
			return;
		}
		if (d->low_since_ns == 0) {
			d->low_since_ns = now_ns;
			d->low_time_ns = 0;
			d->low_frames = 0;
			d->low_load_time = 0.0;
		} else {
			d->low_time_ns += dt_ns;
			d->low_frames += sample->frames;
			d->low_load_time += (double)load_now * dt_s;
		}
		if (now_ns - d->low_since_ns < seconds_to_ns(settings->lower_after_s) || checking) {
			return;
		}

		/*
		 * By how much: what the GPU would have to do for the target
		 * rate at this scale, from the frames and the load of the time
		 * it was struggling alone, brought down to what it may do. As
		 * if a frame's cost went with the pixel count, of which a part
		 * does not, so the cut is rather too small than too large, and
		 * there is another one if it was.
		 */
		const double low_s = (double)d->low_time_ns / (double)U_TIME_1S_IN_NS;
		const float fps_low = low_s > 0.0 ? (float)((double)d->low_frames / low_s) : d->fps;
		const float load_low = low_s > 0.0 ? (float)(d->low_load_time / low_s) : d->load;
		const float demand = MAX(load_low, bound) * target_fps / MAX(fps_low, 1.0f);

		const float factor = CLAMP(aim / demand, LOWER_FACTOR_MIN, LOWER_FACTOR_MAX);
		const float to = CLAMP(roundf(scale * factor), lo, MAX(hi, lo));
		if (to >= scale - 0.5f) {
			return;
		}

		say(out,
		    "Dynamic resolution: %.0f%% -> %.0f%%. %.0f fps is below the target of %.0f for %.1f s and the GPU "
		    "is %.0f%% busy: GPU bound.",
		    scale, to, fps_low, target_fps, (double)(now_ns - d->low_since_ns) / (double)U_TIME_1S_IN_NS,
		    (double)load_low * 100.0);
		ask(d, sample, IPC_DYNRES_CHANGE_LOWER, to, out);
		d->pending.fps_before = fps_low;
		return;
	}
	d->low_since_ns = 0;

	/*
	 * Too few frames and a GPU with time left: fewer pixels would not
	 * help. Said once, when it has lasted as long as lowering waits.
	 */

	d->state = IPC_DYNRES_STATE_STEADY;
	if (low) {
		d->state = d->load >= bound ? IPC_DYNRES_STATE_GPU_BOUND : IPC_DYNRES_STATE_CPU_BOUND;
	}

	if (low && d->load < bound) {
		if (d->cpu_since_ns == 0) {
			d->cpu_since_ns = now_ns;
		}
		if (!d->cpu_noted && now_ns - d->cpu_since_ns >= seconds_to_ns(settings->lower_after_s)) {
			d->cpu_noted = true;
			say(out,
			    "Dynamic resolution: the scale stays at %.0f%%. %.0f fps is below the target of %.0f, but "
			    "the GPU is only %.0f%% busy: not GPU bound, a lower scale would not help.",
			    scale, d->fps, target_fps, busy);
		}
	} else if (!low) {
		d->cpu_since_ns = 0;
		d->cpu_noted = false;
	}

	/*
	 * A GPU with room: more pixels, up to what it may do. What counts is
	 * what it would have to do at the target rate, so an app that is held
	 * back by something else gets more pixels only as far as the GPU
	 * could still keep up once it is not held back any more.
	 */

	const float demand = d->load * MAX(target_fps / MAX(d->fps, 1.0f), 1.0f);

	if (demand > aim * LOAD_ROOM_SHARE || scale >= hi - 0.5f || now_ns < d->no_raise_until_ns) {
		d->room_since_ns = 0;
		return;
	}

	if (!low) {
		d->state = IPC_DYNRES_STATE_HEADROOM;
	}
	if (d->room_since_ns == 0) {
		d->room_since_ns = now_ns;
	}
	if (now_ns - d->room_since_ns < seconds_to_ns(settings->raise_after_s) || checking) {
		return;
	}

	const float factor = demand > 0.0f ? MIN(aim / demand, RAISE_FACTOR_MAX) : RAISE_FACTOR_MAX;
	const float to = MIN(hi, roundf(scale * factor));
	if (to <= scale + 0.5f) {
		return;
	}

	say(out,
	    "Dynamic resolution: %.0f%% -> %.0f%%. The GPU is %.0f%% busy for %.1f s, at %.0f fps, and may be %.0f%% "
	    "busy: room for more.",
	    scale, to, busy, (double)(now_ns - d->room_since_ns) / (double)U_TIME_1S_IN_NS, d->fps,
	    (double)settings->gpu_target_percent);
	ask(d, sample, IPC_DYNRES_CHANGE_RAISE, to, out);
}
