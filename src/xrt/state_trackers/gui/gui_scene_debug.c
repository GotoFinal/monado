// Copyright 2019-2024, Collabora, Ltd.
// Copyright 2024-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A debugging scene.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup gui
 */

#include "xrt/xrt_frame.h"

#include "util/u_var.h"
#include "util/u_misc.h"
#include "util/u_debug.h"
#include "util/u_logging.h"
#include "util/u_pretty_print.h"
#include "util/u_file.h"

#include "math/m_api.h"

#include "gui_common.h"
#include "gui_crop.h"
#include "gui_ogl.h"
#include "gui_imgui.h"
#include "gui_var_views.h"
#include "gui_var_render.h"
#include "gui_var_finder.h"
#include "gui_var_window_picker.h"

#include <stdio.h>
#include <string.h>


/*
 *
 * Structs and defines.
 *
 */

/*!
 * @defgroup gui_debug Debug GUI
 * @ingroup gui
 *
 * @brief GUI for live inspecting Monado.
 */

/*!
 * Variables used by the curated debug UI, found each frame by the finder.
 *
 * @ingroup gui_debug
 */
struct curated_state
{
	struct
	{
		struct u_var_info *sink;
		struct u_var_info *enable;
	} readback; //!< Compositor readback variables.

	struct
	{
		struct u_var_info *view_0;
		struct u_var_info *view_1;
		struct u_var_info *enable;
		struct u_var_info *view_mask;
	} mirror; //!< Compositor mirror variables.

	struct
	{
		struct
		{
			struct u_var_info *min;
		} apps[4];
		uint32_t app_count;

		struct u_var_info *present_to_display;
	} timing; //!< Both compositor and app timing related things.

	struct
	{
		struct u_var_info *size;
		struct u_var_info *detect;
		struct u_var_info *cams;
		struct u_var_info *graph;
	} hand_tracking;

	struct u_var_info *clear;

	struct u_var_info *ipc_running;
};

/*!
 * A GUI scene for debugging Monado while it is running, it uses the variable
 * tracking code in the @ref util/u_var.h file to provide live updates state.
 *
 * @implements gui_scene
 * @ingroup gui_debug
 */
struct debug_scene
{
	struct gui_scene base;
	struct xrt_frame_context *xfctx;

	struct gui_var_views views;

	//! Finds the variables of the curated UI, set up at creation.
	struct gui_var_finder *finder;

	struct curated_state cs;

	struct gui_var_window_picker picker;

	//! In advanced UI, show every root instead of only picked ones.
	bool show_all_windows;

	struct gui_scale_controls scale_controls;
};

DEBUG_GET_ONCE_BOOL_OPTION(curated_gui, "XRT_CURATED_GUI", false)


/*
 *
 * Advanced UI.
 *
 */

static bool g_show_advanced_gui = false;

static void
advanced_scene_render(struct debug_scene *ds, struct gui_program *p)
{
	struct gui_var_render_state state;
	gui_var_render_state_init(&state, p, &ds->views);

	if (ds->show_all_windows) {
		gui_var_render_all_roots(&state);
	} else {
		gui_var_window_picker_render(&ds->picker, &state);
	}

	igBegin("Advanced UI", NULL, 0);
	igCheckbox("Show advanced UI", &g_show_advanced_gui);
	gui_program_render_scale_controls(p, &ds->scale_controls);
	igCheckbox("Show all windows", &ds->show_all_windows);
	if (!ds->show_all_windows && igCollapsingHeader_BoolPtr("Windows", NULL, ImGuiTreeNodeFlags_DefaultOpen)) {
		gui_var_window_picker_render_list(&ds->picker);
	}
	igEnd();
}


/*
 *
 * Curated UI.
 *
 */

#define DRAW(FIELD)                                                                                                    \
	if (cs->FIELD != NULL) {                                                                                       \
		gui_var_render_elem(&render, cs->FIELD);                                                               \
	}

static void
curated_on_app_min(struct u_var_info *info, uint32_t index, void *priv)
{
	struct curated_state *cs = (struct curated_state *)priv;

	// If we have too many app timing structs, ignore them.
	if (index >= ARRAY_SIZE(cs->timing.apps)) {
		return;
	}

	cs->timing.apps[index].min = info;
	cs->timing.app_count = index + 1;
}

static void
curated_setup_finder(struct gui_var_finder *f, struct curated_state *cs)
{
	gui_var_finder_add(f, "GUI Control", "Clear Colour", &cs->clear);
	gui_var_finder_add(f, "Readback", "Readback left eye to debug GUI", &cs->readback.enable);
	gui_var_finder_add(f, "Readback", "Left view!", &cs->readback.sink);
	gui_var_finder_add(f, "Camera-based Hand Tracker", "Hand size (Meters between wrist and middle-proximal joint)",
	                   &cs->hand_tracking.size);
	gui_var_finder_add(f, "Camera-based Hand Tracker", "Estimate hand sizes", &cs->hand_tracking.detect);
	gui_var_finder_add(f, "Camera-based Hand Tracker", "Annotated camera feeds", &cs->hand_tracking.cams);
	gui_var_finder_add(f, "Camera-based Hand Tracker", "Model inputs and outputs", &cs->hand_tracking.graph);
	gui_var_finder_add(f, "Compositor", "Debug: Disable fast path", &cs->mirror.enable);
	gui_var_finder_add(f, "Compositor", "Mirror views (bit per view)", &cs->mirror.view_mask);
	gui_var_finder_add(f, "Compositor", "View[0]", &cs->mirror.view_0);
	gui_var_finder_add(f, "Compositor", "View[1]", &cs->mirror.view_1);
	gui_var_finder_add(f, "Compositor timing info", "Present to display offset(ms)",
	                   &cs->timing.present_to_display);
	gui_var_finder_add(f, "IPC Server", "running", &cs->ipc_running);
	gui_var_finder_add_cb(f, "App timing info", "Minimum app time(ms)", curated_on_app_min, cs);
}

struct curated_visit
{
	struct gui_var_finder *finder;
	struct gui_var_window_picker *picker;
	struct gui_var_render_state *render;
};

static void
curated_on_root_enter(struct u_var_root_info *info, void *priv)
{
	struct curated_visit *cv = (struct curated_visit *)priv;
	gui_var_finder_on_root_enter(cv->finder, info);
	gui_var_window_picker_on_root_enter(cv->picker, cv->render, info);
}

static void
curated_on_elem(struct u_var_info *info, void *priv)
{
	struct curated_visit *cv = (struct curated_visit *)priv;
	gui_var_finder_on_elem(cv->finder, info);
	gui_var_window_picker_on_elem(cv->picker, cv->render, info);
}

static void
curated_on_root_exit(struct u_var_root_info *info, void *priv)
{
	struct curated_visit *cv = (struct curated_visit *)priv;
	gui_var_finder_on_root_exit(cv->finder, info);
	gui_var_window_picker_on_root_exit(cv->picker, cv->render, info);
}

/*
 *
 * The mirror of the curated window: the picture of the views in the
 * background of the window.
 *
 */

enum mirror_eyes
{
	MIRROR_EYES_LEFT,
	MIRROR_EYES_RIGHT,
	MIRROR_EYES_BOTH,
};

enum mirror_shape
{
	MIRROR_SHAPE_PICTURE,
	MIRROR_SHAPE_16_9,
	MIRROR_SHAPE_4_3,
	MIRROR_SHAPE_1_1,
};

/*!
 * What the mirror shows, kept in a file of its own in the config directory
 * so that a recording set up once stays as it is.
 */
struct mirror_settings
{
	/*!
	 * Should there be a picture at all. Without one the compositor is
	 * not asked for any, which saves it the squash of all layers that a
	 * picture costs per frame, and the window stays open and black.
	 */
	bool show;

	//! Which eyes, an @ref mirror_eyes. Both are next to each other.
	int eyes;

	//! The shape of the part of an eye's image that is shown, an @ref mirror_shape.
	int shape;

	//! Should the parts of an eye's image that have no picture be left out.
	bool crop;

	//! How much of what is shown may be without picture when they are left out, in percent.
	float black_allowed;

	//! Should the window take the shape of what is shown.
	bool fit_window;

	//! Should nothing be drawn over the mirror.
	bool hide_ui;

	//! The tab of the menu that is open, the window starts with it.
	int tab;
};

#define MIRROR_SETTINGS_FILE "debug_gui_mirror.conf"
#define MIRROR_BLACK_MAX (30.0f)

//! Seconds between two looks at an eye's image for where its picture is.
#define MIRROR_LOOK_INTERVAL (0.2)

/*!
 * Looks with picture in them before the part of an eye that is found is kept:
 * 20 s at five a second, time to look around once so every edge has moved.
 */
#define MIRROR_FIND_LOOKS (100)

static struct mirror_settings g_mirror = {
    .show = true,
    .eyes = MIRROR_EYES_LEFT,
    .shape = MIRROR_SHAPE_PICTURE,
    .crop = true,
    .black_allowed = 0.0f,
    .fit_window = true,
    .hide_ui = false,
    .tab = 0,
};

/*!
 * Which part of an eye's image is shown when the black around the picture is
 * left out. It is found once, by looking at the image for a while, and then
 * kept, also over a restart: a window that is recorded shows the same part
 * every time. It is found again only when asked to or when a setting needs
 * another part.
 */
struct mirror_eye_crop
{
	struct gui_crop crop;

	//! When the image was looked at last.
	double looked_at;

	//! Looking at the image, the part shown follows what is found until it is kept.
	bool finding;

	//! The shape and the black allowed that @ref part is for.
	float shape;
	float allowed;

	//! The part that is shown.
	bool has_part;
	struct gui_crop_rect part;

	//! The part that was kept last, the one in the settings file.
	bool has_kept;
	struct gui_crop_rect kept;

	//! Is the eye shown, and which part of it, for the menu.
	bool shown;
	struct gui_crop_rect shown_part;
};

static struct mirror_eye_crop g_mirror_crops[2];

static const char *const g_mirror_eye_keys[2] = {"left", "right"};

static float
mirror_shape_aspect(void)
{
	switch (g_mirror.shape) {
	case MIRROR_SHAPE_16_9: return 16.0f / 9.0f;
	case MIRROR_SHAPE_4_3: return 4.0f / 3.0f;
	case MIRROR_SHAPE_1_1: return 1.0f;
	default: return 0.0f;
	}
}

static float
mirror_black_allowed(void)
{
	return g_mirror.black_allowed / 100.0f;
}

static bool
mirror_part_is_valid(const struct gui_crop_rect *r)
{
	return r->u0 >= 0.0f && r->v0 >= 0.0f && r->u1 <= 1.0f && r->v1 <= 1.0f && r->u1 - r->u0 > 0.01f &&
	       r->v1 - r->v0 > 0.01f;
}

static void
mirror_settings_load(void)
{
	FILE *f = u_file_open_file_in_config_dir(MIRROR_SETTINGS_FILE, "r");
	if (f == NULL) {
		return;
	}

	struct gui_crop_rect parts[2] = {0};
	uint32_t part_fields[2] = {0, 0};

	char name[32];
	float value;
	while (fscanf(f, "%31s %f", name, &value) == 2) {
		if (strcmp(name, "show") == 0) {
			g_mirror.show = value != 0.0f;
		} else if (strcmp(name, "eyes") == 0) {
			g_mirror.eyes = CLAMP((int)value, MIRROR_EYES_LEFT, MIRROR_EYES_BOTH);
		} else if (strcmp(name, "shape") == 0) {
			g_mirror.shape = CLAMP((int)value, MIRROR_SHAPE_PICTURE, MIRROR_SHAPE_1_1);
		} else if (strcmp(name, "auto_crop") == 0) {
			g_mirror.crop = value != 0.0f;
		} else if (strcmp(name, "black_allowed") == 0) {
			g_mirror.black_allowed = CLAMP(value, 0.0f, MIRROR_BLACK_MAX);
		} else if (strcmp(name, "fit_window") == 0) {
			g_mirror.fit_window = value != 0.0f;
		} else if (strcmp(name, "hide_ui") == 0) {
			g_mirror.hide_ui = value != 0.0f;
		} else if (strcmp(name, "tab") == 0) {
			g_mirror.tab = CLAMP((int)value, 0, 3);
		}

		for (uint32_t i = 0; i < ARRAY_SIZE(parts); i++) {
			const size_t len = strlen(g_mirror_eye_keys[i]);
			if (strncmp(name, g_mirror_eye_keys[i], len) != 0 || name[len] != '_') {
				continue;
			}
			const char *field = name + len + 1;
			float *fields[4] = {&parts[i].u0, &parts[i].v0, &parts[i].u1, &parts[i].v1};
			const char *field_names[4] = {"u0", "v0", "u1", "v1"};
			for (uint32_t k = 0; k < 4; k++) {
				if (strcmp(field, field_names[k]) == 0) {
					*fields[k] = value;
					part_fields[i] |= 1u << k;
				}
			}
		}
	}

	fclose(f);

	// The parts were found with the settings that were saved with them.
	for (uint32_t i = 0; i < ARRAY_SIZE(g_mirror_crops); i++) {
		struct mirror_eye_crop *mc = &g_mirror_crops[i];
		mc->shape = mirror_shape_aspect();
		mc->allowed = mirror_black_allowed();
		if (part_fields[i] == 0xf && mirror_part_is_valid(&parts[i])) {
			mc->has_part = mc->has_kept = true;
			mc->part = mc->kept = parts[i];
		}
	}
}

static void
mirror_settings_save(void)
{
	FILE *f = u_file_open_file_in_config_dir(MIRROR_SETTINGS_FILE, "w");
	if (f == NULL) {
		return;
	}

	fprintf(f, "show %d\neyes %d\nshape %d\nauto_crop %d\nblack_allowed %.1f\nfit_window %d\nhide_ui %d\ntab %d\n",
	        g_mirror.show ? 1 : 0, g_mirror.eyes, g_mirror.shape, g_mirror.crop ? 1 : 0, g_mirror.black_allowed,
	        g_mirror.fit_window ? 1 : 0, g_mirror.hide_ui ? 1 : 0, g_mirror.tab);

	for (uint32_t i = 0; i < ARRAY_SIZE(g_mirror_crops); i++) {
		const struct mirror_eye_crop *mc = &g_mirror_crops[i];
		if (!mc->has_kept) {
			continue;
		}
		const char *k = g_mirror_eye_keys[i];
		fprintf(f, "%s_u0 %.6f\n%s_v0 %.6f\n%s_u1 %.6f\n%s_v1 %.6f\n", k, mc->kept.u0, k, mc->kept.v0, k,
		        mc->kept.u1, k, mc->kept.v1);
	}

	fclose(f);
}

static void
mirror_start_finding(struct mirror_eye_crop *mc)
{
	gui_crop_reset(&mc->crop);
	mc->looked_at = 0.0;
	mc->finding = true;
}

//! Keep the part that is shown. True if that changed what is kept.
static bool
mirror_keep_part(struct mirror_eye_crop *mc)
{
	mc->finding = false;
	if (!mc->has_part) {
		return false;
	}

	const bool same = mc->has_kept && memcmp(&mc->kept, &mc->part, sizeof(mc->part)) == 0;
	mc->has_kept = true;
	mc->kept = mc->part;

	return !same;
}

//! The part from what was seen, if anything was. Keeps the one there is if nothing is found.
static void
mirror_find_from_looks(struct mirror_eye_crop *mc, float image_aspect)
{
	struct gui_crop_rect part;
	if (gui_crop_find(&mc->crop, image_aspect, mc->shape, mc->allowed, &part)) {
		mc->has_part = true;
		mc->part = part;
	}
}

/*!
 * The widget of a view's images, with the image to show right now, or NULL
 * if there is none yet.
 */
static struct gui_widget_native_images *
mirror_get_images(struct u_var_info *var, struct debug_scene *ds)
{
	if (var == NULL) {
		return NULL;
	}

	struct u_native_images_debug *unid = (struct u_native_images_debug *)var->ptr;
	struct gui_widget_native_images *gwni = gui_var_views_ensure_native_images(&ds->views, unid);
	if (gwni == NULL) {
		return NULL;
	}

	if (gwni->active_index == GUI_WIDGET_SWAPCHAIN_INVALID_INDEX || gwni->width == 0 || gwni->height == 0) {
		return NULL;
	}

	return gwni;
}

/*!
 * The part of an eye's image that has the picture, of the shape asked for.
 * The part that was kept is shown as it is. Without one, or when the shape
 * or the black allowed changed and what was seen in this run is too little to
 * go by, the image is looked at until enough was seen and that part is kept.
 * False if no part is known, @p out_changed is set when a part was kept.
 */
static bool
mirror_eye_part(struct mirror_eye_crop *mc,
                struct gui_widget_native_images *gwni,
                float shape,
                struct gui_crop_rect *out,
                bool *out_changed)
{
	// Read back here, large for the stack.
	static uint8_t look[GUI_CROP_CELLS * GUI_CROP_CELLS * 4];

	const float allowed = mirror_black_allowed();
	const float image_aspect = (float)gwni->width / (float)gwni->height;
	const bool settings_changed = mc->shape != shape || mc->allowed != allowed;
	mc->shape = shape;
	mc->allowed = allowed;

	if (!mc->finding && settings_changed && mc->crop.looks >= MIRROR_FIND_LOOKS) {
		mirror_find_from_looks(mc, image_aspect);
		*out_changed |= mirror_keep_part(mc);
	} else if (!mc->finding && (settings_changed || !mc->has_part)) {
		mirror_start_finding(mc);
	}

	if (mc->finding) {
		const double now = igGetTime();
		bool looked = false;
		if (now - mc->looked_at >= MIRROR_LOOK_INTERVAL || now < mc->looked_at) {
			mc->looked_at = now;

			const uint32_t tex_id = gwni->textures[gwni->active_index];
			if (gui_ogl_read_small(tex_id, gwni->width, gwni->height, GUI_CROP_CELLS, look)) {
				gui_crop_look(&mc->crop, look, gwni->flip_y);
				looked = true;
			}
		}

		if (looked || settings_changed) {
			mirror_find_from_looks(mc, image_aspect);
		}

		if (mc->crop.looks >= MIRROR_FIND_LOOKS && mc->has_part) {
			*out_changed |= mirror_keep_part(mc);
		}
	}

	*out = mc->part;

	return mc->has_part;
}

/*!
 * Draw the eyes that are asked for into the background of the window, both
 * next to each other, as large as the window takes them: of each the part
 * that has the picture if the black is to be left out, of the shape that is
 * asked for. Tells the window which shape that has. True if a part was kept
 * that is to be saved.
 */
static bool
mirror_draw(struct u_var_info *view_0, struct u_var_info *view_1, struct debug_scene *ds, struct gui_program *p)
{
	struct gui_widget_native_images *eyes[2] = {NULL, NULL};
	struct mirror_eye_crop *crops[2] = {NULL, NULL};
	uint32_t count = 0;
	bool kept_changed = false;

	p->window_aspect = 0.0f;
	g_mirror_crops[0].shown = false;
	g_mirror_crops[1].shown = false;

	// No picture: the window is black and keeps the shape it has.
	if (!g_mirror.show) {
		return false;
	}

	// A device with one view has no right eye.
	if (view_1 == NULL) {
		view_1 = view_0;
	}

	if (g_mirror.eyes != MIRROR_EYES_RIGHT) {
		eyes[count] = mirror_get_images(view_0, ds);
		crops[count] = &g_mirror_crops[0];
		count += eyes[count] != NULL ? 1 : 0;
	}
	if (g_mirror.eyes != MIRROR_EYES_LEFT && (view_1 != view_0 || count == 0)) {
		eyes[count] = mirror_get_images(view_1, ds);
		crops[count] = &g_mirror_crops[1];
		count += eyes[count] != NULL ? 1 : 0;
	}
	if (count == 0) {
		return false;
	}

	const float shape = mirror_shape_aspect();

	// The part of each eye, and the shape of all of them next to each other at one height.
	struct gui_crop_rect parts[2];
	float aspects[2];
	float total_aspect = 0.0f;

	for (uint32_t i = 0; i < count; i++) {
		const float image_aspect = (float)eyes[i]->width / (float)eyes[i]->height;
		struct gui_crop_rect part = {0.0f, 0.0f, 1.0f, 1.0f};

		if ((!g_mirror.crop || !mirror_eye_part(crops[i], eyes[i], shape, &part, &kept_changed)) &&
		    shape > 0.0f) {
			// The largest part of the shape, around the middle.
			const float w = MIN(shape / image_aspect, 1.0f);
			const float h = MIN(image_aspect / shape, 1.0f);
			part = (struct gui_crop_rect){0.5f - w / 2.0f, 0.5f - h / 2.0f, 0.5f + w / 2.0f, 0.5f + h / 2.0f};
		}

		parts[i] = part;
		aspects[i] = image_aspect * (part.u1 - part.u0) / (part.v1 - part.v0);
		total_aspect += aspects[i];

		crops[i]->shown = true;
		crops[i]->shown_part = part;
	}

	ImGuiIO *io = igGetIO_Nil();
	const float height = MIN(io->DisplaySize.y, io->DisplaySize.x / total_aspect);
	const float y = (io->DisplaySize.y - height) / 2.0f;
	float x = (io->DisplaySize.x - height * total_aspect) / 2.0f;

	for (uint32_t i = 0; i < count; i++) {
		const float width = height * aspects[i];

		gui_ogl_draw_background_part(                 //
		    eyes[i]->textures[eyes[i]->active_index], // tex_id
		    eyes[i]->flip_y,                          // flip_y
		    parts[i].u0,                              //
		    parts[i].v0,                              //
		    parts[i].u1,                              //
		    parts[i].v1,                              //
		    x,                                        //
		    y,                                        //
		    x + width,                                //
		    y + height);                              //

		x += width;
	}

	if (g_mirror.fit_window) {
		p->window_aspect = total_aspect;
	}

	return kept_changed;
}

/*!
 * The settings of the mirror, a tab of the curated window. True if one of
 * them was changed.
 */
static bool
mirror_draw_settings(void)
{
	bool changed = false;

	changed |= igCheckbox("Show the picture", &g_mirror.show);
	if (!g_mirror.show) {
		igPushTextWrapPos(igGetCursorPosX() + 460.0f);
		igTextDisabled("Off: no picture is made for this window, which saves the compositor the "
		               "work of one. The window stays open.");
		igPopTextWrapPos();

		changed |= igCheckbox("Hide this menu", &g_mirror.hide_ui);
		igTextDisabled("Tab or a right click on the window hides it and brings it back.");

		return changed;
	}

	changed |= igCombo_Str("Eyes", &g_mirror.eyes, "Left\0Right\0Both\0\0", -1);
	changed |= igCombo_Str("Shape", &g_mirror.shape, "As the picture\0" "16:9\0" "4:3\0" "1:1\0\0", -1);
	changed |= igCheckbox("Leave out the black around the picture", &g_mirror.crop);

	if (g_mirror.crop) {
		changed |= igSliderFloat("Black allowed", &g_mirror.black_allowed, 0.0f, MIRROR_BLACK_MAX, "%.1f%%", 0);

		igPushTextWrapPos(igGetCursorPosX() + 460.0f);
		igTextDisabled("The game's image does not reach all of an eye's view, and where it ends moves with "
		               "the head. The window looks for 20 s, look around in that time, and then keeps the "
		               "largest part of which no more than this was black, also after a restart.");
		igPopTextWrapPos();

		bool any_finding = false;
		for (uint32_t i = 0; i < ARRAY_SIZE(g_mirror_crops); i++) {
			const struct mirror_eye_crop *mc = &g_mirror_crops[i];
			if (!mc->shown) {
				continue;
			}
			const char *eye = i == 0 ? "Left" : "Right";
			if (mc->finding) {
				any_finding = true;
				igText("%s eye: looking, %u%%, look around", eye,
				       MIN(mc->crop.looks, (uint32_t)MIRROR_FIND_LOOKS) * 100u / MIRROR_FIND_LOOKS);
			} else if (!mc->has_part) {
				igText("%s eye: no picture found yet, all of it is shown", eye);
			} else {
				igText("%s eye: kept, %.0f%% of the width, %.0f%% of the height", eye,
				       (mc->shown_part.u1 - mc->shown_part.u0) * 100.0f,
				       (mc->shown_part.v1 - mc->shown_part.v0) * 100.0f);
			}
		}

		if (igButton("Find the picture again", (ImVec2){0, 0})) {
			for (uint32_t i = 0; i < ARRAY_SIZE(g_mirror_crops); i++) {
				mirror_start_finding(&g_mirror_crops[i]);
			}
		}
		if (any_finding) {
			igSameLine(0.0f, -1.0f);
			if (igButton("Keep this part", (ImVec2){0, 0})) {
				for (uint32_t i = 0; i < ARRAY_SIZE(g_mirror_crops); i++) {
					changed |= mirror_keep_part(&g_mirror_crops[i]);
				}
			}
		}
	}

	changed |= igCheckbox("Window takes the shape of the picture", &g_mirror.fit_window);
	changed |= igCheckbox("Hide this menu", &g_mirror.hide_ui);
	igTextDisabled("Tab or a right click on the picture hides it and brings it back.");

	return changed;
}

static void
curated_render(struct debug_scene *ds, struct gui_program *p)
{
	struct curated_state *cs = &ds->cs;

	struct gui_var_render_state render;
	gui_var_render_state_init(&render, p, &ds->views);

	// Collect the curated variables and draw any picked roots in one visit.
	struct curated_visit cv = {
	    .finder = ds->finder,
	    .picker = &ds->picker,
	    .render = &render,
	};
	U_ZERO(&cs->timing.apps);
	cs->timing.app_count = 0;
	gui_var_finder_begin(ds->finder);
	gui_var_window_picker_begin(&ds->picker);
	u_var_visit(curated_on_root_enter, curated_on_root_exit, curated_on_elem, &cv);

	static bool mirror_loaded = false;
	static bool mirror_changed = false;
	static double mirror_hidden_at = -100.0;
	static bool mirror_menu_back = false;
	static bool mirror_menu_in_view = true;
	if (!mirror_loaded) {
		mirror_settings_load();
		mirror_loaded = true;
		mirror_hidden_at = g_mirror.hide_ui ? igGetTime() : -100.0;
	}

	/*
	 * The compositor fills the scratch images of the views that are
	 * shown with the whole picture, each costs it a squash of all layers
	 * per frame. One that does not have the choice fills all of them.
	 * With the picture turned off none is asked for.
	 */
	if (cs->mirror.view_mask != NULL && cs->mirror.view_mask->kind == U_VAR_KIND_U32) {
		const bool has_right = cs->mirror.view_1 != NULL;
		uint32_t view_mask = 1;
		if (!g_mirror.show) {
			view_mask = 0;
		} else if (has_right && g_mirror.eyes == MIRROR_EYES_RIGHT) {
			view_mask = 2;
		} else if (has_right && g_mirror.eyes == MIRROR_EYES_BOTH) {
			view_mask = 3;
		}
		*(uint32_t *)cs->mirror.view_mask->ptr = view_mask;
	} else if (cs->mirror.enable != NULL) {
		*(bool *)cs->mirror.enable->ptr = g_mirror.show;
	}

	// The menu can be put away, for a window that is recorded.
	ImGuiIO *io = igGetIO_Nil();
	if ((!io->WantTextInput && igIsKeyPressed_Bool(ImGuiKey_Tab, false)) ||
	    (!io->WantCaptureMouse && igIsMouseClicked_Bool(ImGuiMouseButton_Right, false))) {
		if (!g_mirror.hide_ui && !mirror_menu_in_view) {
			// Not hidden but folded up or pushed out of the window: that is not a menu to put away.
			mirror_menu_back = true;
		} else {
			g_mirror.hide_ui = !g_mirror.hide_ui;
			mirror_changed = true;
			mirror_hidden_at = g_mirror.hide_ui ? igGetTime() : -100.0;
			mirror_menu_back = !g_mirror.hide_ui;
		}
	}

	// Always set the clear colour.
	if (cs->clear != NULL) {
		*(struct xrt_colour_rgb_f32 *)cs->clear->ptr = (struct xrt_colour_rgb_f32){0.f, 0.f, 0.f};
	}

	// Without the menu the mirror is all there is, and for a moment how to get the menu back.
	if (g_mirror.hide_ui) {
		mirror_changed |= mirror_draw(cs->mirror.view_0, cs->mirror.view_1, ds, p);

		if (igGetTime() - mirror_hidden_at < 4.0) {
			ImDrawList *fg = igGetForegroundDrawList_ViewportPtr(igGetMainViewport());
			ImDrawList_AddText_Vec2(fg, (ImVec2){12, 12}, 0xffffffff,
			                        "Tab or a right click brings the menu back", NULL);
		}

		if (mirror_changed) {
			mirror_settings_save();
			mirror_changed = false;
		}
		return;
	}

	// Asked back, the menu comes to where it can be seen, wherever it was left.
	if (mirror_menu_back) {
		igSetNextWindowPos((ImVec2){16, 16}, ImGuiCond_Always, (ImVec2){0, 0});
		igSetNextWindowCollapsed(false, ImGuiCond_Always);
		mirror_menu_back = false;
	}

	// Start drawing.
	igBegin("Monado", NULL, ImGuiWindowFlags_AlwaysAutoResize);

	// Can the menu be used where it is: open, and enough of it inside of the window to get hold of.
	{
		const ImVec2_c pos = igGetWindowPos();
		const ImVec2_c size = igGetWindowSize();
		const float inside_x = MIN(pos.x + size.x, io->DisplaySize.x) - MAX(pos.x, 0.0f);
		const float inside_y = MIN(pos.y + size.y, io->DisplaySize.y) - MAX(pos.y, 0.0f);
		mirror_menu_in_view = !igIsWindowCollapsed() && inside_x >= MIN(size.x, 120.0f) && inside_y >= 20.0f;
	}

	// Top exit button, at a fixed place: the window is as wide as what is in it, not the other way around.
	ImVec2 button_dims = {48, 24};
	igSameLine(440.0f, -1);
	if (igButton("Exit", button_dims) && cs->ipc_running != NULL) {
		*(bool *)cs->ipc_running->ptr = false;
	}

	// The menu opens with the tab it was left on, and keeps track of which one is open from then on.
	static uint32_t mirror_tab_frames = 0;
	const bool tab_restore = mirror_tab_frames < 2;
	int tab_open = g_mirror.tab;
#define TAB_FLAGS(INDEX) (tab_restore && g_mirror.tab == (INDEX) ? ImGuiTabItemFlags_SetSelected : 0)

	ImGuiTabBarFlags tab_bar_flags = ImGuiTabBarFlags_None;
	if (igBeginTabBar("Tabs", tab_bar_flags)) {
		mirror_tab_frames++;

		if (igBeginTabItem("Main", NULL, TAB_FLAGS(0))) {
			tab_open = 0;
			DRAW(ipc_running);
			igCheckbox("Show advanced UI", &g_show_advanced_gui);
			gui_program_render_scale_controls(p, &ds->scale_controls);
			igEndTabItem();
		}

		if (igBeginTabItem("Timing", NULL, TAB_FLAGS(1))) {
			tab_open = 1;
			for (uint32_t i = 0; i < cs->timing.app_count; i++) {
				igText("App %u", i + 1);
				DRAW(timing.apps[i].min);
			}

			if (cs->timing.present_to_display != NULL) {
				igText("Compositor");
				DRAW(timing.present_to_display);
			}

			igEndTabItem();
		}

		if (igBeginTabItem("Mirror", NULL, TAB_FLAGS(2))) {
			tab_open = 2;
			if (mirror_draw_settings()) {
				mirror_changed = true;
				mirror_hidden_at = g_mirror.hide_ui ? igGetTime() : -100.0;
			}
			igEndTabItem();
		}

		if (igBeginTabItem("Windows", NULL, TAB_FLAGS(3))) {
			tab_open = 3;
			gui_var_window_picker_render_list(&ds->picker);
			igEndTabItem();
		}

		// Close tab bar.
		igEndTabBar();
	}

#undef TAB_FLAGS

	if (!tab_restore && tab_open != g_mirror.tab) {
		g_mirror.tab = tab_open;
		mirror_changed = true;
	}

	// Written once a change is done, not for every step of a slider.
	if (mirror_changed && !igIsAnyItemActive()) {
		mirror_settings_save();
		mirror_changed = false;
	}

	// If available draw the mirror native images the background.
	mirror_changed |= mirror_draw(cs->mirror.view_0, cs->mirror.view_1, ds, p);

	igEnd();
}


/*
 *
 * Scene functions.
 *
 */

static void
scene_render(struct gui_scene *scene, struct gui_program *p)
{
	struct debug_scene *ds = (struct debug_scene *)scene;

	static bool first = true;
	if (first) {
		g_show_advanced_gui = !debug_get_bool_option_curated_gui();
		first = false;
	}

	if (g_show_advanced_gui) {
		p->window_aspect = 0.0f;
		advanced_scene_render(ds, p);
	} else {
		curated_render(ds, p);
	}
}

static void
scene_destroy(struct gui_scene *scene, struct gui_program *p)
{
	struct debug_scene *ds = (struct debug_scene *)scene;

	// The sinks can outlive the GUI, the record windows hold frames from them and have their own threads.
	gui_var_views_release(&ds->views);

	if (ds->xfctx != NULL) {
		xrt_frame_context_destroy_nodes(ds->xfctx);
		ds->xfctx = NULL;
	}

	gui_var_finder_destroy(&ds->finder);

	free(ds);
}


/*
 *
 * 'Exported' functions.
 *
 */

void
gui_scene_debug(struct gui_program *p)
{
	struct debug_scene *ds = U_TYPED_CALLOC(struct debug_scene);

	ds->base.render = scene_render;
	ds->base.destroy = scene_destroy;
	ds->show_all_windows = true;

	xrt_result_t xret = gui_var_finder_create(&ds->finder);
	if (xret != XRT_SUCCESS) {
		U_LOG_E("Failed to create var finder: %s", u_str_xrt_result(xret));
		free(ds);
		return;
	}

	curated_setup_finder(ds->finder, &ds->cs);

	gui_scene_push_front(p, &ds->base);
}
