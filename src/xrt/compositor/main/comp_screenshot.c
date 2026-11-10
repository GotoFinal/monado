// Copyright 2026, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  In-headset screenshot capture (off-thread PNG writer).
 * @ingroup comp_main
 */

#include "main/comp_screenshot.h"
#include "main/comp_screenshot_crop.h"

#include "util/u_misc.h"
#include "util/u_logging.h"
#include "util/u_screenshot.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/stat.h>

// Static so this copy of the encoder doesn't collide with the GUI's (gui_stb.c).
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"


/*
 *
 * Worker thread.
 *
 */

/*!
 * Best-effort camera-shutter sound, fired from the worker thread so it never
 * touches the compositor. Double-fork so the player is reparented to init: no
 * zombie, and we never block on playback (a stuck audio server can't wedge the
 * worker). Override the command with MONADO_SCREENSHOT_SOUND_CMD, or silence
 * it entirely with MONADO_SCREENSHOT_NO_SOUND.
 */
static void
play_shutter_sound(void)
{
	if (getenv("MONADO_SCREENSHOT_NO_SOUND") != NULL) {
		return;
	}

	// Read env in the parent: only async-signal-safe calls are allowed
	// between fork() and exec().
	const char *cmd = getenv("MONADO_SCREENSHOT_SOUND_CMD");
	if (cmd == NULL || cmd[0] == '\0') {
		// Play the freedesktop shutter sound file directly, trying the
		// players most likely to be installed.
		cmd = "paplay /usr/share/sounds/freedesktop/stereo/camera-shutter.oga 2>/dev/null || "
		      "pw-play /usr/share/sounds/freedesktop/stereo/camera-shutter.oga 2>/dev/null || "
		      "canberra-gtk-play -f /usr/share/sounds/freedesktop/stereo/camera-shutter.oga 2>/dev/null";
	}

	pid_t pid = fork();
	if (pid < 0) {
		return;
	}
	if (pid == 0) {
		pid_t pid2 = fork();
		if (pid2 == 0) {
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
			_exit(127); // exec failed
		}
		_exit(0); // intermediate child exits at once; the player reparents to init
	}

	// Parent: reap the intermediate child (returns immediately, it just forked).
	waitpid(pid, NULL, 0);
}

// Readback frames are XRT_FORMAT_R8G8B8X8: 4 bytes per pixel, and the row
// stride may exceed width*4. PNG wants tightly packed RGB, so repack and drop
// the unused 4th channel. The bytes are already sRGB-encoded, which is exactly
// what a PNG stores. Caller frees.
static uint8_t *
pack_rgb(const struct xrt_frame *frame)
{
	const uint32_t w = frame->width;
	const uint32_t h = frame->height;
	uint8_t *rgb = malloc((size_t)w * h * 3);
	if (rgb == NULL) {
		U_LOG_E("screenshot: out of memory packing %ux%u", w, h);
		return NULL;
	}
	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *src_row = frame->data + (size_t)y * frame->stride;
		uint8_t *dst_row = rgb + (size_t)y * w * 3;
		for (uint32_t x = 0; x < w; x++) {
			dst_row[x * 3 + 0] = src_row[x * 4 + 0];
			dst_row[x * 3 + 1] = src_row[x * 4 + 1];
			dst_row[x * 3 + 2] = src_row[x * 4 + 2];
		}
	}
	return rgb;
}

static void
write_frame_to_disk(struct comp_screenshot *cs, struct xrt_frame *frame)
{
	uint8_t *rgb = pack_rgb(frame);
	if (rgb == NULL) {
		return;
	}

	char stamp[32];
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", &tm);

	char path[1024];
	(void)snprintf(path, sizeof(path), "%s/monado_%s_%u.png", cs->dir, stamp, cs->counter++);

	// Leave out the mostly empty border (MONADO_SCREENSHOT_NO_CROP keeps the whole view).
	uint32_t cx = 0, cy = 0, cw = frame->width, ch = frame->height;
	if (getenv("MONADO_SCREENSHOT_NO_CROP") == NULL) {
		(void)comp_screenshot_find_content(rgb, frame->width, frame->height, 0.25f, &cx, &cy, &cw, &ch);
	}

	const uint8_t *first = rgb + ((size_t)cy * frame->width + cx) * 3;
	int ok = stbi_write_png(path, (int)cw, (int)ch, 3, first, (int)(frame->width * 3));
	free(rgb);

	if (ok) {
		U_LOG_I("screenshot: saved %s (%ux%u of %ux%u)", path, cw, ch, frame->width, frame->height);
		play_shutter_sound();
	} else {
		U_LOG_E("screenshot: failed to write %s", path);
	}
}

static void *
run_worker(void *ptr)
{
	struct comp_screenshot *cs = (struct comp_screenshot *)ptr;

	os_thread_helper_lock(&cs->oth);
	while (os_thread_helper_is_running_locked(&cs->oth)) {
		if (cs->pending == NULL) {
			os_thread_helper_wait_locked(&cs->oth);
			continue;
		}

		// Take ownership of the pending frame and release the lock for
		// the (slow) GPU wait, encode and write.
		struct xrt_frame *frame = cs->pending;
		struct comp_mirror_pending_blit blit = cs->pending_blit;
		cs->pending = NULL;
		os_thread_helper_unlock(&cs->oth);

		// The pixels are only there once the GPU is done with the copy.
		const bool valid = comp_mirror_blit_finish(cs->readback, cs->vk, &blit);
		atomic_store(&cs->gpu_busy, false);

		if (valid) {
			write_frame_to_disk(cs, frame);
		} else {
			U_LOG_E("screenshot: the GPU readback did not complete, nothing saved");
		}
		xrt_frame_reference(&frame, NULL); // returns the frame to the readback pool

		os_thread_helper_lock(&cs->oth);
	}

	// Drop anything still queued at shutdown, once the GPU is done with it.
	if (cs->pending != NULL) {
		(void)comp_mirror_blit_finish(cs->readback, cs->vk, &cs->pending_blit);
		atomic_store(&cs->gpu_busy, false);
		xrt_frame_reference(&cs->pending, NULL);
	}
	os_thread_helper_unlock(&cs->oth);

	return NULL;
}


/*
 *
 * 'Exported' functions.
 *
 */

// Create `path` and any missing parent directories (best-effort).
static void
make_dirs(const char *path)
{
	char tmp[512];
	size_t len = (size_t)snprintf(tmp, sizeof(tmp), "%s", path);
	if (len == 0 || len >= sizeof(tmp)) {
		return;
	}
	if (tmp[len - 1] == '/') {
		tmp[len - 1] = '\0';
	}
	for (char *p = tmp + 1; *p != '\0'; p++) {
		if (*p == '/') {
			*p = '\0';
			(void)mkdir(tmp, 0755);
			*p = '/';
		}
	}
	(void)mkdir(tmp, 0755);
}

int
comp_screenshot_init(struct comp_screenshot *cs, struct vk_bundle *vk, struct comp_mirror_to_debug_gui *readback)
{
	U_ZERO(cs);
	cs->vk = vk;
	cs->readback = readback;

	const char *env = getenv("MONADO_SCREENSHOT_DIR");
	const char *home = getenv("HOME");
	if (env != NULL && env[0] != '\0') {
		(void)snprintf(cs->dir, sizeof(cs->dir), "%s", env);
	} else if (home != NULL && home[0] != '\0') {
		(void)snprintf(cs->dir, sizeof(cs->dir), "%s/Pictures/Monado", home);
	} else {
		(void)snprintf(cs->dir, sizeof(cs->dir), "%s", "/tmp");
	}
	make_dirs(cs->dir);

	int ret = os_thread_helper_init(&cs->oth);
	if (ret != 0) {
		U_LOG_E("screenshot: os_thread_helper_init failed");
		return ret;
	}

	ret = os_thread_helper_start(&cs->oth, run_worker, cs);
	if (ret != 0) {
		U_LOG_E("screenshot: os_thread_helper_start failed");
		os_thread_helper_destroy(&cs->oth);
		return ret;
	}

	U_LOG_I("screenshot: ready, writing to %s (MONADO_SCREENSHOT_NO_SOUND mutes the shutter sound)", cs->dir);

	return 0;
}

bool
comp_screenshot_consume_request(struct comp_screenshot *cs)
{
	(void)cs;
	return u_screenshot_consume_request();
}

bool
comp_screenshot_is_busy(struct comp_screenshot *cs)
{
	return atomic_load(&cs->gpu_busy);
}

void
comp_screenshot_submit(struct comp_screenshot *cs, struct xrt_frame *frame, const struct comp_mirror_pending_blit *blit)
{
	os_thread_helper_lock(&cs->oth);

	// One-slot mailbox. The caller checks comp_screenshot_is_busy() first, so
	// the slot is free: the worker has taken the previous frame and finished
	// its GPU work.
	assert(cs->pending == NULL);
	atomic_store(&cs->gpu_busy, true);
	cs->pending = frame; // transfer caller's reference
	cs->pending_blit = *blit;

	os_thread_helper_signal_locked(&cs->oth);
	os_thread_helper_unlock(&cs->oth);
}

void
comp_screenshot_fini(struct comp_screenshot *cs)
{
	if (!cs->oth.initialized) {
		return;
	}

	// Stops the worker and joins; the worker drops any pending frame on exit.
	os_thread_helper_destroy(&cs->oth);
}
