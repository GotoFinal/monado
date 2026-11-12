// Copyright 2019-2024, Collabora, Ltd.
// Copyright 2024-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  SDL2 Debug UI implementation
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Moshi Turner <moshiturner@protonmail.com>
 */

#include "xrt/xrt_system.h"
#include "xrt/xrt_config_build.h"
#include "util/u_debug_gui.h"


#ifndef XRT_FEATURE_DEBUG_GUI

int
u_debug_gui_create(const struct u_debug_gui_create_info *udgci, struct u_debug_gui **out_debug_ui)
{
	return 0;
}

void
u_debug_gui_start(struct u_debug_gui *debug_ui, struct xrt_instance *xinst, struct xrt_system_devices *xsysd)
{
	// No-op
}

void
u_debug_gui_stop(struct u_debug_gui **debug_ui)
{
	// No-op
}

#else /* XRT_FEATURE_DEBUG_GUI */

#include "xrt/xrt_config_drivers.h"

#include "os/os_threading.h"

#include "util/u_var.h"
#include "util/u_misc.h"
#include "util/u_debug.h"
#include "util/u_file.h"
#include "util/u_trace_marker.h"

#include "gui/gui_common.h"
#include "gui/gui_sdl2.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef XRT_BUILD_DRIVER_QWERTY
#include "qwerty_interface.h"
#endif

DEBUG_GET_ONCE_BOOL_OPTION(gui, "XRT_DEBUG_GUI", false)
#ifdef XRT_BUILD_DRIVER_QWERTY
DEBUG_GET_ONCE_BOOL_OPTION(qwerty_enable, "QWERTY_ENABLE", false)
#endif


/*!
 * Common struct holding state for the GUI interface.
 * @extends gui_program
 */
struct u_debug_gui
{
	struct gui_program base;

	//! Information passed in at create.
	struct u_debug_gui_create_info udgci;

	struct gui_sdl2 sdl2;

	struct os_thread_helper oth;

	//! The size and the wanted shape of the window when they were last looked at, see fit_window.
	struct
	{
		int w, h;
		float aspect;
	} fit;

	//! The size of the window is to be kept, it changed at that time (SDL ticks), see keep_size.
	bool size_changed;
	Uint64 size_changed_at;

#ifdef XRT_BUILD_DRIVER_QWERTY
	bool qwerty_enabled;
#endif
};

//! The size of the window is kept in this file in the config directory, so it opens as large as it was left.
#define WINDOW_SIZE_FILE "debug_gui_window.conf"

//! Milliseconds a new size of the window has to hold before it is kept: not every step of a drag is written.
#define WINDOW_SIZE_SETTLE_MS (1000)

static void
window_size_load(int *out_w, int *out_h)
{
	FILE *f = u_file_open_file_in_config_dir(WINDOW_SIZE_FILE, "r");
	if (f == NULL) {
		return;
	}

	char name[32];
	int value;
	int w = 0, h = 0;
	while (fscanf(f, "%31s %d", name, &value) == 2) {
		if (strcmp(name, "width") == 0) {
			w = value;
		} else if (strcmp(name, "height") == 0) {
			h = value;
		}
	}
	fclose(f);

	if (w >= 64 && h >= 64 && w <= 16384 && h <= 16384) {
		*out_w = w;
		*out_h = h;
	}
}

static void
window_size_save(int w, int h)
{
	FILE *f = u_file_open_file_in_config_dir(WINDOW_SIZE_FILE, "w");
	if (f == NULL) {
		return;
	}

	fprintf(f, "width %d\nheight %d\n", w, h);
	fclose(f);
}

/*!
 * Give the window the shape the scene asks for, a mirror that would
 * otherwise have bars next to it. The side that was changed leads: a new
 * height gives the width, otherwise the width gives the height, and both
 * shrink if that is larger than the screen. Only when the window or the
 * wanted shape has changed since the last look, so a window that does not
 * take the size (tiled) is left alone.
 */
static void
fit_window(struct u_debug_gui *p)
{
	const float aspect = p->base.window_aspect;
	if (!(aspect > 0.01f)) {
		p->fit.aspect = 0.0f;
		return;
	}

	const Uint32 flags = SDL_GetWindowFlags(p->sdl2.win);
	if ((flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)) != 0) {
		return;
	}

	int w = 0, h = 0;
	SDL_GetWindowSize(p->sdl2.win, &w, &h);
	if (w <= 0 || h <= 0) {
		return;
	}

	// The shape is compared in what it makes of the height, it comes from pixel counts.
	const bool same_aspect = fabsf(aspect - p->fit.aspect) * (float)h < 0.5f * aspect;
	if (w == p->fit.w && h == p->fit.h && same_aspect) {
		return;
	}
	const bool height_led = same_aspect && w == p->fit.w && h != p->fit.h;
	p->fit.w = w;
	p->fit.h = h;
	p->fit.aspect = aspect;

	int new_w = w;
	int new_h = h;
	if (height_led) {
		new_w = (int)lroundf((float)h * aspect);
	} else {
		new_h = (int)lroundf((float)w / aspect);
	}

	SDL_Rect screen;
	const int display = SDL_GetWindowDisplayIndex(p->sdl2.win);
	if (display >= 0 && SDL_GetDisplayUsableBounds(display, &screen) == 0) {
		// Some room for the title bar of the window.
		const int max_h = screen.h * 9 / 10;
		if (new_h > max_h) {
			new_h = max_h;
			new_w = (int)lroundf((float)new_h * aspect);
		}
		if (new_w > screen.w) {
			new_w = screen.w;
			new_h = (int)lroundf((float)new_w / aspect);
		}
	}

	if (new_w < 1 || new_h < 1 || (new_w == w && new_h == h)) {
		return;
	}

	SDL_SetWindowSize(p->sdl2.win, new_w, new_h);
}

/*!
 * Keep the size of the window for the next start, once it has held for a
 * moment, or right away when @p now is set. Not a maximised or full screen
 * size: the window opens as large as it was before that.
 */
static void
keep_size(struct u_debug_gui *p, bool now)
{
	if (!p->size_changed) {
		return;
	}
	if (!now && SDL_GetTicks64() - p->size_changed_at < WINDOW_SIZE_SETTLE_MS) {
		return;
	}
	p->size_changed = false;

	const Uint32 flags = SDL_GetWindowFlags(p->sdl2.win);
	if ((flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)) != 0) {
		return;
	}

	int w = 0, h = 0;
	SDL_GetWindowSize(p->sdl2.win, &w, &h);
	if (w > 0 && h > 0) {
		window_size_save(w, h);
	}
}

static void
on_event(struct gui_program *p, const SDL_Event *event, void *userdata)
{
	struct u_debug_gui *debug_gui = (struct u_debug_gui *)userdata;

	if (event->type == SDL_WINDOWEVENT && event->window.event == SDL_WINDOWEVENT_SIZE_CHANGED &&
	    event->window.windowID == SDL_GetWindowID(debug_gui->sdl2.win)) {
		debug_gui->size_changed = true;
		debug_gui->size_changed_at = SDL_GetTicks64();
	}

#ifdef XRT_BUILD_DRIVER_QWERTY
	/*
	 * Caution here, qwerty driver is being accessed by the main thread as
	 * well. Programs that host their own scene may start the GUI without
	 * devices.
	 */
	if (debug_gui->qwerty_enabled && p->xsysd != NULL) {
		qwerty_process_event(p->xsysd->static_xdevs, p->xsysd->static_xdev_count, *event);
	}
#endif
}

static void
on_frame_end(struct gui_program *p, void *userdata)
{
	struct u_debug_gui *debug_gui = (struct u_debug_gui *)userdata;

	fit_window(debug_gui);
	keep_size(debug_gui, false);
}

static void *
u_debug_gui_run_thread(void *ptr)
{
	U_TRACE_SET_THREAD_NAME("Debug GUI");

	struct u_debug_gui *debug_gui = (struct u_debug_gui *)ptr;

	int width = 1920;
	int height = 1080;
	window_size_load(&width, &height);

	struct gui_sdl2_config cfg = {
	    .window_title = debug_gui->udgci.window_title,
	    .width = width,
	    .height = height,
	    .gl_major = 4,
	    .gl_minor = 5,
	    .init_sdl = false,
	    //! @todo: Properly quit SDL without crashing SDL client apps
	    .quit_sdl = false,
	};

	if (gui_sdl2_init(&debug_gui->sdl2, &debug_gui->base, &cfg) != 0) {
		gui_sdl2_close(&debug_gui->sdl2);
		return NULL;
	}

	// To manage the scenes.
	gui_scene_manager_init(&debug_gui->base);

	// Start the scene.
	if (debug_gui->udgci.create_scene != NULL) {
		debug_gui->udgci.create_scene(&debug_gui->base);
	} else {
		gui_scene_debug(&debug_gui->base);
	}

#ifdef XRT_BUILD_DRIVER_QWERTY
	// Setup qwerty driver usage
	debug_gui->qwerty_enabled = debug_get_bool_option_qwerty_enable();
#endif

	struct gui_sdl2_callbacks cbs = {
	    .on_event = on_event,
	    .on_frame_end = on_frame_end,
	    .userdata = debug_gui,
	};

	gui_sdl2_loop(&debug_gui->sdl2, &debug_gui->base, &cbs);

	keep_size(debug_gui, true);

	// All scenes should be destroyed by now.
	gui_scene_manager_destroy(&debug_gui->base);

	gui_sdl2_close(&debug_gui->sdl2);

	return NULL;
}

int
u_debug_gui_create(const struct u_debug_gui_create_info *udgci, struct u_debug_gui **out_debug_gui)
{
	XRT_TRACE_MARKER();

	switch (udgci->open) {
	case U_DEBUG_GUI_OPEN_AUTO:
		if (!debug_get_bool_option_gui()) {
			return 0;
		}
		break;
	case U_DEBUG_GUI_OPEN_ALWAYS: break;
	case U_DEBUG_GUI_OPEN_NEVER: return 0; // No-op
	}

	// Need to do this as early as possible.
	u_var_force_on();

	struct u_debug_gui *p = U_TYPED_CALLOC(struct u_debug_gui);
	if (p == NULL) {
		return -1;
	}

	// Copy the data.
	p->udgci = *udgci;

	os_thread_helper_init(&p->oth);

	*out_debug_gui = p;

	return 0;
}

void
u_debug_gui_start(struct u_debug_gui *debug_gui, struct xrt_instance *xinst, struct xrt_system_devices *xsysd)
{
	XRT_TRACE_MARKER();

	if (debug_gui == NULL) {
		return;
	}

	// Share the system devices.
	debug_gui->base.xsysd = xsysd;

	if (SDL_Init(SDL_INIT_EVERYTHING) < 0) {
		U_LOG_E("Failed to init SDL2!");
		return;
	}

	(void)os_thread_helper_start(&debug_gui->oth, u_debug_gui_run_thread, (void *)debug_gui);
}

void
u_debug_gui_stop(struct u_debug_gui **debug_gui)
{
	XRT_TRACE_MARKER();

	struct u_debug_gui *p = *(struct u_debug_gui **)debug_gui;
	if (p == NULL) {
		return;
	}

	p->base.stopped = true;

	// Destroy the thread object.
	os_thread_helper_destroy(&p->oth);

	free(p);
	*debug_gui = NULL;
}

#endif /* XRT_FEATURE_DEBUG_GUI */
