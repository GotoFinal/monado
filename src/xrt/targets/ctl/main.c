// Copyright 2020-2024, Collabora, Ltd.
// Copyright 2025-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Small cli application to control IPC service.
 * @author Pete Black <pblack@collabora.com>
 * @ingroup ipc
 */

#include "util/u_file.h"

#include "client/ipc_client.h"
#include "client/ipc_client_connection.h"

#include "ipc_client_generated.h"
#include "xrt/xrt_results.h"

#include "target_ipc_defaults.h"

#include <getopt.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>


#define P(...) fprintf(stdout, __VA_ARGS__)
#define PE(...) fprintf(stderr, __VA_ARGS__)

typedef enum op_mode
{
	MODE_GET,
	MODE_SET_PRIMARY,
	MODE_SET_FOCUSED,
	MODE_TOGGLE_IO,
	MODE_RECENTER,
	MODE_GET_BRIGHTNESS,
	MODE_SET_BRIGHTNESS,
	MODE_SET_CONTROLLER_FREEZE,
	MODE_HOLD_POSE,
	MODE_POWER_OFF,
	MODE_LIST_REFRESH_RATES,
	MODE_GET_REFRESH_RATE,
	MODE_SET_REFRESH_RATE,
	MODE_GET_SCALE,
	MODE_SET_SCALE,
	MODE_SCALE_CLIENT,
	MODE_GET_FPS_DIVISOR,
	MODE_SET_FPS_DIVISOR,
	MODE_FPS_DIVISOR_CLIENT,
	MODE_GET_COLOR_GAIN,
	MODE_SET_COLOR_GAIN,
	MODE_SUPERSAMPLE_FILTER,
	MODE_DYNAMIC_RESOLUTION,
	MODE_SET_COLOR_TEMP,
} op_mode_t;


struct full_device_info
{
	struct ipc_device_list list;
	struct ipc_device_info info[XRT_SYSTEM_MAX_DEVICES];
};

/*
 *
 * Helper functions.
 *
 */

/*!
 * Get the device list from a given connection.
 *
 * @param ipc_c The IPC connection.
 * @param[out] out_full The full device info struct to fill out.
 * @return XRT_SUCCESS on success, or an error code.
 */
static xrt_result_t
get_device_list(struct ipc_connection *ipc_c, struct full_device_info *out_full)
{
	xrt_result_t xret = XRT_SUCCESS;
	xret = ipc_call_system_devices_get_list(ipc_c, &out_full->list);
	if (xret != XRT_SUCCESS) {
		return xret;
	}

	for (uint32_t i = 0; i < out_full->list.device_count; i++) {
		uint32_t device_id = out_full->list.devices[i].id;

		xret = ipc_call_device_get_info_no_arrays(ipc_c, device_id, &out_full->info[i]);
		if (xret != XRT_SUCCESS) {
			PE("Failed to get device info for device %u.\n", device_id);
			return xret;
		}
	}

	return XRT_SUCCESS;
}

int
get_mode(struct ipc_connection *ipc_c)
{
	struct ipc_client_list clients;

	xrt_result_t r;

	r = ipc_call_system_get_clients(ipc_c, &clients);
	if (r != XRT_SUCCESS) {
		PE("Failed to get client list.\n");
		exit(1);
	}

	P("Clients:\n");
	for (uint32_t i = 0; i < clients.id_count; i++) {
		uint32_t id = clients.ids[i];

		struct ipc_app_state cs;
		r = ipc_call_system_get_client_info(ipc_c, id, &cs);
		if (r != XRT_SUCCESS) {
			PE("Failed to get client info for client %d.\n", id);
			return 1;
		}

		P("\tid: %d"
		  "\tact: %d"
		  "\tdisp: %d"
		  "\tfoc: %d"
		  "\tposes: %d"
		  "\thands: %d"
		  "\tinputs: %d"
		  "\toutputs: %d"
		  "\tovly: %d"
		  "\tz: %d"
		  "\tpid: %d"
		  "\t%s\n",
		  clients.ids[i],                    //
		  cs.session_active,                 //
		  cs.session_visible,                //
		  cs.session_focused,                //
		  !cs.io_blocks.block_poses,         //
		  !cs.io_blocks.block_hand_tracking, //
		  !cs.io_blocks.block_inputs,        //
		  !cs.io_blocks.block_outputs,       //
		  cs.session_overlay,                //
		  cs.z_order,                        //
		  cs.pid,                            //
		  cs.info.application_name);
	}

	struct full_device_info full_device_info;
	r = get_device_list(ipc_c, &full_device_info);
	if (r != XRT_SUCCESS) {
		PE("Failed to get device list.\n");
		return 1;
	}

	P("\nDevices:\n");
	for (uint32_t i = 0; i < full_device_info.list.device_count; i++) {
		P("\tid: %d"
		  "\tname: %d"
		  "\t\"%s\"\n",
		  full_device_info.list.devices[i].id, //
		  full_device_info.info[i].name,       //
		  full_device_info.info[i].str);       //
	}

	// Not every compositor has a colour gain, only show it if there is one.
	struct xrt_colour_rgb_f32 gain = {0};
	r = ipc_call_system_get_display_color_gain(ipc_c, &gain);
	if (r == XRT_SUCCESS) {
		P("\nDisplay:\n");
		P("\tcolor gain: %.4f,%.4f,%.4f\n", gain.r, gain.g, gain.b);
	}

	// Same for the supersample filter.
	bool filter = false;
	r = ipc_call_system_get_supersample_filter(ipc_c, &filter);
	if (r == XRT_SUCCESS) {
		P("\tsupersample filter: %s\n", filter ? "on" : "off");
	}

	return 0;
}

int
set_primary(struct ipc_connection *ipc_c, int client_id)
{
	xrt_result_t r;

	r = ipc_call_system_set_primary_client(ipc_c, client_id);
	if (r != XRT_SUCCESS) {
		PE("Failed to set active client to %d.\n", client_id);
		return 1;
	}

	return 0;
}

int
set_focused(struct ipc_connection *ipc_c, int client_id)
{
	xrt_result_t r;

	r = ipc_call_system_set_focused_client(ipc_c, client_id);
	if (r != XRT_SUCCESS) {
		PE("Failed to set focused client to %d.\n", client_id);
		return 1;
	}

	return 0;
}

int
toggle_io(struct ipc_connection *ipc_c, int client_id)
{
	xrt_result_t r;

	r = ipc_call_system_toggle_io_client(ipc_c, client_id);
	if (r != XRT_SUCCESS) {
		PE("Failed to toggle io for client %d.\n", client_id);
		return 1;
	}

	return 0;
}

int
set_controller_freeze(struct ipc_connection *ipc_c, int client_id, bool freeze)
{
	xrt_result_t r;

	r = ipc_call_system_set_client_controller_freeze(ipc_c, client_id, freeze ? 1u : 0u);
	if (r != XRT_SUCCESS) {
		PE("Failed to set controller freeze for client %d.\n", client_id);
		return 1;
	}

	P("%s controllers for client %d.\n", freeze ? "Froze" : "Unfroze", client_id);
	return 0;
}

int
hold_pose_when_off(struct ipc_connection *ipc_c, const char *value)
{
	xrt_result_t r;

	if (value != NULL) {
		bool hold = strcmp(value, "on") == 0 || strcmp(value, "1") == 0;
		if (!hold && strcmp(value, "off") != 0 && strcmp(value, "0") != 0) {
			PE("--hold-pose takes on or off.\n");
			return 1;
		}
		r = ipc_call_system_set_hold_pose_when_off(ipc_c, hold ? 1u : 0u);
		if (r != XRT_SUCCESS) {
			PE("Failed to set hold-pose-when-off.\n");
			return 1;
		}
	}

	uint32_t hold = 0;
	r = ipc_call_system_get_hold_pose_when_off(ipc_c, &hold);
	if (r != XRT_SUCCESS) {
		PE("Failed to get hold-pose-when-off.\n");
		return 1;
	}

	P("Powered-off controllers %s.\n", hold ? "hold their last pose" : "report untracked");
	return 0;
}

int
power_off_device(struct ipc_connection *ipc_c, int device_id)
{
	if (device_id < 0) {
		PE("Not a device id: %d\n", device_id);
		return 1;
	}

	xrt_result_t r = ipc_call_device_power_off(ipc_c, (uint32_t)device_id);
	if (r == XRT_ERROR_FEATURE_NOT_SUPPORTED) {
		PE("Device %d can't be turned off.\n", device_id);
		return 1;
	}
	if (r != XRT_SUCCESS) {
		PE("Failed to turn off device %d.\n", device_id);
		return 1;
	}

	P("Turning off device %d.\n", device_id);

	return 0;
}

int
recenter_local_spaces(struct ipc_connection *ipc_c)
{
	xrt_result_t r;

	r = ipc_call_space_recenter_local_spaces(ipc_c);
	if (r != XRT_SUCCESS) {
		PE("Failed to recenter local spaces.\n");
		return 1;
	}

	return 0;
}

int
get_first_device_id(struct ipc_connection *ipc_c)
{
	struct full_device_info full_device_info;
	xrt_result_t xret;

	// Get device list using the new API
	xret = get_device_list(ipc_c, &full_device_info);
	if (xret != XRT_SUCCESS) {
		PE("Failed to get device list.\n");
		return -1;
	}

	// Look for the first HMD device
	for (uint32_t i = 0; i < full_device_info.list.device_count; i++) {
		if (full_device_info.list.devices[i].device_type == XRT_DEVICE_TYPE_HMD) {
			uint32_t device_id = full_device_info.list.devices[i].id;

			// Print to stderr to enable scripting
			PE("Picked device %u: %s\n", device_id, full_device_info.info[i].str);

			return device_id;
		}
	}

	return -1;
}

int
get_brightness(struct ipc_connection *ipc_c, int device_id)
{
	device_id = device_id >= 0 ? device_id : get_first_device_id(ipc_c);
	if (device_id < 0) {
		PE("Couldn't find a HMD device!\n");
		return 1;
	}

	float out_brightness;
	xrt_result_t r = ipc_call_device_get_brightness(ipc_c, device_id, &out_brightness);
	if (r != XRT_SUCCESS) {
		PE("Failed to get brightness for device %d\n", device_id);
		return 1;
	}

	P("%d\n", (int)(out_brightness * 100));

	return 0;
}

int
set_brightness(struct ipc_connection *ipc_c, int device_id, const char *value)
{
	if (value == NULL) {
		return 1;
	}

	const int length = strlen(value);
	if (length == 0) {
		return 1;
	}

	bool relative = (value[0] == '-' || value[0] == '+');

	char *end = NULL;
	float target_brightness = strtof(value, &end);

	if ((length > (end - value)) && *end == '%') {
		target_brightness /= 100.f;
	}

	device_id = device_id >= 0 ? device_id : get_first_device_id(ipc_c);
	if (device_id < 0) {
		PE("Couldn't find a HMD device!\n");
		return 1;
	}

	xrt_result_t r = ipc_call_device_set_brightness(ipc_c, device_id, target_brightness, relative);
	if (r != XRT_SUCCESS) {
		PE("Failed to set brightness for device %d\n", device_id);
		return 1;
	}

	float out_brightness;
	r = ipc_call_device_get_brightness(ipc_c, device_id, &out_brightness);
	if (r != XRT_SUCCESS) {
		PE("Failed to get brightness for device %d\n", device_id);
		return 1;
	}

	if (relative || out_brightness != target_brightness) {
		P("Set brightness to %d%%\n", (int)(out_brightness * 100));
	}

	return 0;
}

/*!
 * Parse a number with an optional trailing %, returns false if @p str isn't fully a number.
 */
static bool
parse_float(const char *str, float *out_value)
{
	if (str == NULL || *str == '\0') {
		return false;
	}

	char *end = NULL;
	float value = strtof(str, &end);
	if (end == str || (*end != '\0' && strcmp(end, "%") != 0)) {
		return false;
	}

	*out_value = value;
	return true;
}

static bool
parse_u32(const char *str, uint32_t *out_value)
{
	if (str == NULL || *str == '\0' || *str == '-') {
		return false;
	}

	char *end = NULL;
	unsigned long value = strtoul(str, &end, 10);
	if (end == str || *end != '\0' || value > UINT32_MAX) {
		return false;
	}

	*out_value = (uint32_t)value;
	return true;
}

int
get_scale(struct ipc_connection *ipc_c)
{
	float percent = 0.0f;
	xrt_result_t r = ipc_call_system_get_default_view_scale(ipc_c, &percent);
	if (r != XRT_SUCCESS) {
		PE("Failed to get default render scale.\n");
		return 1;
	}

	P("%g\n", percent);

	return 0;
}

int
set_scale(struct ipc_connection *ipc_c, const char *value)
{
	float percent = 0.0f;
	if (!parse_float(value, &percent)) {
		PE("--set-scale takes a percentage, got '%s'.\n", value);
		return 1;
	}

	xrt_result_t r = ipc_call_system_set_default_view_scale(ipc_c, percent);
	if (r == XRT_ERROR_INVALID_ARGUMENT) {
		PE("Render scale %g%% is out of range (10-500).\n", percent);
		return 1;
	}
	if (r != XRT_SUCCESS) {
		PE("Failed to set default render scale.\n");
		return 1;
	}

	P("Default render scale set to %g%%.\n", percent);

	return 0;
}

/*!
 * Set a per-client recommended view config with @p value percent of the pixel
 * count of the system recommendation (each side scaled by the square root, as
 * the default render scale does), zero clears the override (the client follows
 * the default render scale again).
 */
int
scale_client(struct ipc_connection *ipc_c, int client_id, const char *value)
{
	float percent = 0.0f;
	if (!parse_float(value, &percent)) {
		PE("--scale-client takes a client id and a percentage, got '%s'.\n", value ? value : "");
		return 1;
	}

	bool clear = percent == 0.0f;
	if (!clear && (percent < 10.0f || percent > 500.0f)) {
		PE("Render scale %g%% is out of range (10-500, or 0 to follow the default).\n", percent);
		return 1;
	}

	struct xrt_system_compositor_info info;
	xrt_result_t r = ipc_call_system_compositor_get_info(ipc_c, &info);
	if (r != XRT_SUCCESS) {
		PE("Failed to get system compositor info.\n");
		return 1;
	}

	for (uint32_t i = 0; i < info.view_type_count; i++) {
		enum xrt_view_type view_type = info.view_types[i];

		struct xrt_view_config default_view_config;
		struct xrt_recommended_view_config recommended = {.valid = false};
		r = ipc_call_system_get_client_view_config(ipc_c, client_id, view_type, &default_view_config,
		                                           &recommended);
		if (r != XRT_SUCCESS) {
			PE("Failed to get view config for client %d.\n", client_id);
			return 1;
		}

		// An invalid recommendation makes the client follow the default render scale again.
		recommended = (struct xrt_recommended_view_config){
		    .valid = !clear,
		    .view_count = default_view_config.view_count,
		};

		for (uint32_t v = 0; !clear && v < default_view_config.view_count && v < XRT_MAX_VIEWS; v++) {
			const struct xrt_view_config_properties *props = &default_view_config.views[v];

			const double side_scale = sqrt((double)percent / 100.0);
			uint32_t w = (uint32_t)((double)props->recommended.width_pixels * side_scale + 0.5);
			uint32_t h = (uint32_t)((double)props->recommended.height_pixels * side_scale + 0.5);

			w = w < 1 ? 1 : w;
			h = h < 1 ? 1 : h;
			w = w > props->max.width_pixels ? props->max.width_pixels : w;
			h = h > props->max.height_pixels ? props->max.height_pixels : h;

			recommended.views[v].width_pixels = w;
			recommended.views[v].height_pixels = h;
			recommended.views[v].sample_count = props->recommended.sample_count;
		}

		r = ipc_call_system_set_client_recommended_view_config(ipc_c, client_id, view_type, &recommended);
		if (r != XRT_SUCCESS) {
			PE("Failed to set recommended view config for client %d.\n", client_id);
			return 1;
		}

		if (!clear && default_view_config.view_count > 0) {
			P("Client %d view type %d: %ux%u per view.\n", client_id, view_type,
			  recommended.views[0].width_pixels, recommended.views[0].height_pixels);
		}
	}

	if (clear) {
		P("Client %d follows the default render scale.\n", client_id);
	}

	return 0;
}

int
get_fps_divisor(struct ipc_connection *ipc_c)
{
	uint32_t divisor = 0;
	xrt_result_t r = ipc_call_system_get_default_frame_divisor(ipc_c, &divisor);
	if (r != XRT_SUCCESS) {
		PE("Failed to get default frame divisor.\n");
		return 1;
	}

	P("%u\n", divisor);

	return 0;
}

int
set_fps_divisor(struct ipc_connection *ipc_c, const char *value)
{
	uint32_t divisor = 0;
	if (!parse_u32(value, &divisor)) {
		PE("--set-fps-divisor takes a number, got '%s'.\n", value);
		return 1;
	}

	xrt_result_t r = ipc_call_system_set_default_frame_divisor(ipc_c, divisor);
	if (r == XRT_ERROR_INVALID_ARGUMENT) {
		PE("Frame divisor %u is out of range (1-4).\n", divisor);
		return 1;
	}
	if (r != XRT_SUCCESS) {
		PE("Failed to set default frame divisor.\n");
		return 1;
	}

	P("Default frame divisor set to %u.\n", divisor);

	return 0;
}

int
fps_divisor_client(struct ipc_connection *ipc_c, int client_id, const char *value)
{
	uint32_t divisor = 0;
	if (!parse_u32(value, &divisor)) {
		PE("--fps-divisor-client takes a client id and a number, got '%s'.\n", value ? value : "");
		return 1;
	}

	xrt_result_t r = ipc_call_system_set_client_frame_divisor(ipc_c, client_id, divisor);
	if (r == XRT_ERROR_INVALID_ARGUMENT) {
		PE("Frame divisor %u is out of range (1-4, or 0 to follow the default).\n", divisor);
		return 1;
	}
	if (r != XRT_SUCCESS) {
		PE("Failed to set frame divisor for client %d.\n", client_id);
		return 1;
	}

	if (divisor == 0) {
		P("Client %d follows the default frame divisor.\n", client_id);
	} else {
		P("Client %d frame divisor set to %u.\n", client_id, divisor);
	}

	return 0;
}

/*!
 * Parse "r,g,b", returns false if @p str isn't exactly three numbers
 * separated by commas.
 */
static bool
parse_color_gain(const char *str, struct xrt_colour_rgb_f32 *out_gain)
{
	if (str == NULL) {
		return false;
	}

	float values[3];
	const char *ptr = str;
	for (int i = 0; i < 3; i++) {
		char *end = NULL;
		values[i] = strtof(ptr, &end);
		if (end == ptr || (i < 2 ? *end != ',' : *end != '\0')) {
			return false;
		}
		ptr = end + 1;
	}

	*out_gain = (struct xrt_colour_rgb_f32){values[0], values[1], values[2]};
	return true;
}

/*!
 * Colour temperature in Kelvin to an RGB gain, Tanner Helland's
 * approximation as used by OyasumiVR. Clamped to 1000-10000 K, 6600 K gives
 * exactly (1, 1, 1).
 */
static struct xrt_colour_rgb_f32
kelvin_to_color_gain(double kelvin)
{
	if (kelvin < 1000.0) {
		kelvin = 1000.0;
	} else if (kelvin > 10000.0) {
		kelvin = 10000.0;
	}

	double t = kelvin / 100.0;
	double r, g, b;

	if (t <= 66.0) {
		r = 255.0;
		g = 99.4708025861 * log(t) - 161.1195681661;
	} else {
		r = 329.698727446 * pow(t - 60.0, -0.1332047592);
		g = 288.1221695283 * pow(t - 60.0, -0.0755148492);
	}

	if (t >= 66.0) {
		b = 255.0;
	} else if (t <= 19.0) {
		b = 0.0;
	} else {
		b = 138.5177312231 * log(t - 10.0) - 305.0447927307;
	}

	r = r < 0.0 ? 0.0 : (r > 255.0 ? 255.0 : r);
	g = g < 0.0 ? 0.0 : (g > 255.0 ? 255.0 : g);
	b = b < 0.0 ? 0.0 : (b > 255.0 ? 255.0 : b);

	return (struct xrt_colour_rgb_f32){(float)(r / 255.0), (float)(g / 255.0), (float)(b / 255.0)};
}

static int
set_color_gain_value(struct ipc_connection *ipc_c, const struct xrt_colour_rgb_f32 *gain)
{
	xrt_result_t r = ipc_call_system_set_display_color_gain(ipc_c, gain);
	switch (r) {
	case XRT_SUCCESS: break;
	case XRT_ERROR_INVALID_ARGUMENT:
		PE("Color gain %g,%g,%g is out of range, each channel must be in 0-1.\n", gain->r, gain->g, gain->b);
		return 1;
	case XRT_ERROR_NOT_IMPLEMENTED: PE("The compositor can not apply a display color gain.\n"); return 1;
	default: PE("Failed to set the display color gain (%d).\n", r); return 1;
	}

	struct xrt_colour_rgb_f32 current = {0};
	r = ipc_call_system_get_display_color_gain(ipc_c, &current);
	if (r != XRT_SUCCESS) {
		PE("Set, but failed to read back the display color gain (%d).\n", r);
		return 1;
	}

	P("Display color gain set to %.4f,%.4f,%.4f\n", current.r, current.g, current.b);

	return 0;
}

int
get_color_gain(struct ipc_connection *ipc_c)
{
	struct xrt_colour_rgb_f32 gain = {0};
	xrt_result_t r = ipc_call_system_get_display_color_gain(ipc_c, &gain);
	if (r == XRT_ERROR_NOT_IMPLEMENTED) {
		PE("The compositor has no display color gain.\n");
		return 1;
	}
	if (r != XRT_SUCCESS) {
		PE("Failed to get the display color gain (%d).\n", r);
		return 1;
	}

	P("%.4f,%.4f,%.4f\n", gain.r, gain.g, gain.b);

	return 0;
}

/*!
 * Switch the supersample filter on or off, or print it without a value.
 */
int
supersample_filter(struct ipc_connection *ipc_c, const char *value)
{
	xrt_result_t r;

	if (value != NULL) {
		bool enable = strcmp(value, "on") == 0 || strcmp(value, "1") == 0;
		if (!enable && strcmp(value, "off") != 0 && strcmp(value, "0") != 0) {
			PE("--supersample-filter takes on or off.\n");
			return 1;
		}

		r = ipc_call_system_set_supersample_filter(ipc_c, enable);
		if (r == XRT_ERROR_NOT_IMPLEMENTED) {
			PE("The compositor has no supersample filter.\n");
			return 1;
		}
		if (r != XRT_SUCCESS) {
			PE("Failed to set the supersample filter (%d).\n", r);
			return 1;
		}
	}

	bool enabled = false;
	r = ipc_call_system_get_supersample_filter(ipc_c, &enabled);
	if (r == XRT_ERROR_NOT_IMPLEMENTED) {
		PE("The compositor has no supersample filter.\n");
		return 1;
	}
	if (r != XRT_SUCCESS) {
		PE("Failed to get the supersample filter (%d).\n", r);
		return 1;
	}

	P("Supersample filter %s.\n", enabled ? "on" : "off");

	return 0;
}

static const char *
dynamic_resolution_state_str(uint32_t state)
{
	switch (state) {
	case 0: return "off";
	case 1: return "suspended";
	case 2: return "no app renders";
	case 3: return "settling after a change";
	case 4: return "steady";
	case 5: return "GPU bound";
	case 6: return "below the target, but not GPU bound";
	case 7: return "GPU has room";
	case 8: return "does nothing, the GPU's load can not be read";
	default: return "unknown";
	}
}

/*!
 * Set dynamic resolution up from words with commas in between, or print it
 * without a value.
 */
int
dynamic_resolution(struct ipc_connection *ipc_c, const char *value)
{
	struct ipc_dynamic_resolution dynres = {0};
	xrt_result_t r = ipc_call_system_get_dynamic_resolution(ipc_c, &dynres);
	if (r != XRT_SUCCESS) {
		PE("Failed to get the dynamic resolution settings (%d).\n", r);
		return 1;
	}

	if (value != NULL) {
		bool set = false;
		int suspend = -1;

		char words[256];
		snprintf(words, sizeof(words), "%s", value);

		char *save = NULL;
		for (char *word = strtok_r(words, ",", &save); word != NULL; word = strtok_r(NULL, ",", &save)) {
			float number = 0.0f;
			char rest = 0;

			if (strcmp(word, "on") == 0 || strcmp(word, "off") == 0) {
				dynres.enabled = strcmp(word, "on") == 0;
				set = true;
			} else if (strcmp(word, "suspend") == 0 || strcmp(word, "resume") == 0) {
				suspend = strcmp(word, "suspend") == 0;
			} else if (sscanf(word, "target=%f%c", &number, &rest) == 1) {
				dynres.target_fps = number;
				set = true;
			} else if (sscanf(word, "min=%f%c", &number, &rest) == 1) {
				dynres.min_percent = number;
				set = true;
			} else if (sscanf(word, "max=%f%c", &number, &rest) == 1) {
				dynres.max_percent = number;
				set = true;
			} else if (sscanf(word, "lower-after=%f%c", &number, &rest) == 1) {
				dynres.lower_after_s = number;
				set = true;
			} else if (sscanf(word, "raise-after=%f%c", &number, &rest) == 1) {
				dynres.raise_after_s = number;
				set = true;
			} else if (sscanf(word, "gpu=%f%c", &number, &rest) == 1) {
				dynres.gpu_target_percent = number;
				set = true;
			} else {
				PE("--dynamic-resolution does not know '%s'. It takes on, off, suspend, resume, "
				   "target=<fps>, min=<percent>, max=<percent>, lower-after=<seconds>, "
				   "raise-after=<seconds> and gpu=<percent>.\n",
				   word);
				return 1;
			}
		}

		if (set) {
			r = ipc_call_system_set_dynamic_resolution(ipc_c, &dynres);
			if (r != XRT_SUCCESS) {
				PE("Failed to set dynamic resolution up (%d).\n", r);
				return 1;
			}
		}
		if (suspend >= 0) {
			r = ipc_call_system_set_dynamic_resolution_suspended(ipc_c, suspend != 0);
			if (r != XRT_SUCCESS) {
				PE("Failed to %s dynamic resolution (%d).\n", suspend != 0 ? "suspend" : "resume", r);
				return 1;
			}
		}

		r = ipc_call_system_get_dynamic_resolution(ipc_c, &dynres);
		if (r != XRT_SUCCESS) {
			PE("Failed to get the dynamic resolution settings (%d).\n", r);
			return 1;
		}
	}

	float scale = 0.0f;
	ipc_call_system_get_default_view_scale(ipc_c, &scale);

	P("Dynamic resolution %s%s.\n", dynres.enabled ? "on" : "off", dynres.suspended ? ", suspended" : "");
	P("\ttarget: %g fps\n", dynres.target_fps);
	P("\trender scale: %g%% to %g%%, now %g%%\n", dynres.min_percent, dynres.max_percent, scale);
	P("\tlower after: %g s, raise after: %g s\n", dynres.lower_after_s, dynres.raise_after_s);
	P("\tGPU up to: %g%% busy\n", dynres.gpu_target_percent);
	if (dynres.fps > 0.0f) {
		P("\tnow: %s, %.0f fps, GPU %.0f%% busy\n", dynamic_resolution_state_str(dynres.state), dynres.fps,
		  dynres.gpu_load_percent);
	} else {
		P("\tnow: %s\n", dynamic_resolution_state_str(dynres.state));
	}

	return 0;
}

int
set_color_gain(struct ipc_connection *ipc_c, const char *value)
{
	struct xrt_colour_rgb_f32 gain;
	if (!parse_color_gain(value, &gain)) {
		PE("--color-gain takes R,G,B (each 0-1, 1,1,1 = no tint), got '%s'.\n", value ? value : "");
		return 1;
	}

	return set_color_gain_value(ipc_c, &gain);
}

int
set_color_temp(struct ipc_connection *ipc_c, const char *value)
{
	float kelvin = 0.0f;
	if (!parse_float(value, &kelvin) || !isfinite(kelvin)) {
		PE("--color-temp takes a temperature in Kelvin (1000-10000, 6600 = no tint), got '%s'.\n",
		   value ? value : "");
		return 1;
	}

	struct xrt_colour_rgb_f32 gain = kelvin_to_color_gain(kelvin);

	return set_color_gain_value(ipc_c, &gain);
}

int
list_refresh_rates(struct ipc_connection *ipc_c)
{
	struct ipc_display_refresh_rates rates = {0};

	xrt_result_t r = ipc_call_system_get_display_refresh_rates(ipc_c, &rates);
	if (r != XRT_SUCCESS) {
		PE("Failed to get display refresh rates (%d).\n", r);
		return 1;
	}

	for (uint32_t i = 0; i < rates.count; i++) {
		bool current = (int)(rates.rates_hz[i] * 100.f) == (int)(rates.current_hz * 100.f);
		P("%.2f%s\n", rates.rates_hz[i], current ? " (current)" : "");
	}

	return 0;
}

int
get_refresh_rate(struct ipc_connection *ipc_c)
{
	struct ipc_display_refresh_rates rates = {0};

	xrt_result_t r = ipc_call_system_get_display_refresh_rates(ipc_c, &rates);
	if (r != XRT_SUCCESS) {
		PE("Failed to get display refresh rate (%d).\n", r);
		return 1;
	}

	P("%.2f\n", rates.current_hz);

	return 0;
}

int
set_refresh_rate(struct ipc_connection *ipc_c, const char *value)
{
	if (value == NULL || value[0] == '\0') {
		PE("--set-refresh-rate needs a rate in Hz.\n");
		return 1;
	}

	char *end = NULL;
	float hz = strtof(value, &end);
	if (end == value || hz <= 0.f) {
		PE("Invalid refresh rate '%s'.\n", value);
		return 1;
	}

	xrt_result_t r = ipc_call_system_request_display_refresh_rate(ipc_c, hz);
	switch (r) {
	case XRT_SUCCESS: break;
	case XRT_ERROR_INVALID_ARGUMENT:
		PE("Refresh rate %.2f Hz is not supported, see --list-refresh-rates.\n", hz);
		return 1;
	case XRT_ERROR_NOT_IMPLEMENTED:
	case XRT_ERROR_COMPOSITOR_NOT_SUPPORTED: PE("The compositor can not switch refresh rate.\n"); return 1;
	case XRT_TIMEOUT: PE("Timed out waiting for the refresh rate change, it may still happen.\n"); return 1;
	default: PE("Failed to set refresh rate to %.2f Hz (%d).\n", hz, r); return 1;
	}

	struct ipc_display_refresh_rates rates = {0};
	r = ipc_call_system_get_display_refresh_rates(ipc_c, &rates);
	if (r != XRT_SUCCESS) {
		PE("Switched, but failed to read back the refresh rate (%d).\n", r);
		return 1;
	}

	P("Set refresh rate to %.2f Hz\n", rates.current_hz);

	return 0;
}

enum LongOptions
{
	OPTION_DEVICE = 1,
	OPTION_GET_BRIGHTNESS,
	OPTION_SET_BRIGHTNESS,
	OPTION_FREEZE,
	OPTION_UNFREEZE,
	OPTION_HOLD_POSE,
	OPTION_POWER_OFF,
	OPTION_LIST_REFRESH_RATES,
	OPTION_GET_REFRESH_RATE,
	OPTION_SET_REFRESH_RATE,
	OPTION_GET_SCALE,
	OPTION_SET_SCALE,
	OPTION_SCALE_CLIENT,
	OPTION_GET_FPS_DIVISOR,
	OPTION_SET_FPS_DIVISOR,
	OPTION_FPS_DIVISOR_CLIENT,
	OPTION_GET_COLOR_GAIN,
	OPTION_COLOR_GAIN,
	OPTION_SUPERSAMPLE_FILTER,
	OPTION_DYNAMIC_RESOLUTION,
	OPTION_COLOR_TEMP,
};

int
main(int argc, char *argv[])
{
	op_mode_t op_mode = MODE_GET;

	// parse arguments
	const char *refresh_rate = NULL;
	int c;
	int s_val = 0;
	int device_val = -1;
	bool freeze_val = false;
	char *brightness;
	const char *hold_pose = NULL;
	const char *value = NULL;

	static struct option long_options[] = {
	    {"list-refresh-rates", no_argument, NULL, OPTION_LIST_REFRESH_RATES},
	    {"get-refresh-rate", no_argument, NULL, OPTION_GET_REFRESH_RATE},
	    {"set-refresh-rate", required_argument, NULL, OPTION_SET_REFRESH_RATE},
	    {"device", required_argument, NULL, OPTION_DEVICE},
	    {"get-brightness", no_argument, NULL, OPTION_GET_BRIGHTNESS},
	    {"set-brightness", required_argument, NULL, OPTION_SET_BRIGHTNESS},
	    {"freeze", required_argument, NULL, OPTION_FREEZE},
	    {"unfreeze", required_argument, NULL, OPTION_UNFREEZE},
	    {"hold-pose", optional_argument, NULL, OPTION_HOLD_POSE},
	    {"power-off", required_argument, NULL, OPTION_POWER_OFF},
	    {"get-scale", no_argument, NULL, OPTION_GET_SCALE},
	    {"set-scale", required_argument, NULL, OPTION_SET_SCALE},
	    {"scale-client", required_argument, NULL, OPTION_SCALE_CLIENT},
	    {"get-fps-divisor", no_argument, NULL, OPTION_GET_FPS_DIVISOR},
	    {"set-fps-divisor", required_argument, NULL, OPTION_SET_FPS_DIVISOR},
	    {"fps-divisor-client", required_argument, NULL, OPTION_FPS_DIVISOR_CLIENT},
	    {"get-color-gain", no_argument, NULL, OPTION_GET_COLOR_GAIN},
	    {"color-gain", required_argument, NULL, OPTION_COLOR_GAIN},
	    {"supersample-filter", optional_argument, NULL, OPTION_SUPERSAMPLE_FILTER},
	    {"dynamic-resolution", optional_argument, NULL, OPTION_DYNAMIC_RESOLUTION},
	    {"color-temp", required_argument, NULL, OPTION_COLOR_TEMP},
	    {NULL, 0, NULL, 0},
	};

	int option_index = 0;
	opterr = 0;
	while ((c = getopt_long(argc, argv, "+p:f:i:c", long_options, &option_index)) != -1) {
		switch (c) {
		case 'p':
			s_val = atoi(optarg);
			op_mode = MODE_SET_PRIMARY;
			break;
		case 'f':
			s_val = atoi(optarg);
			op_mode = MODE_SET_FOCUSED;
			break;
		case 'i':
			s_val = atoi(optarg);
			op_mode = MODE_TOGGLE_IO;
			break;
		case 'c': op_mode = MODE_RECENTER; break;
		case OPTION_DEVICE: {
			device_val = atoi(optarg);
			break;
		}
		case OPTION_GET_BRIGHTNESS: {
			op_mode = MODE_GET_BRIGHTNESS;
			break;
		}
		case OPTION_SET_BRIGHTNESS: {
			brightness = optarg;
			op_mode = MODE_SET_BRIGHTNESS;
			break;
		}
		case OPTION_FREEZE: {
			s_val = atoi(optarg);
			freeze_val = true;
			op_mode = MODE_SET_CONTROLLER_FREEZE;
			break;
		}
		case OPTION_UNFREEZE: {
			s_val = atoi(optarg);
			freeze_val = false;
			op_mode = MODE_SET_CONTROLLER_FREEZE;
			break;
		}
		case OPTION_POWER_OFF: {
			device_val = atoi(optarg);
			op_mode = MODE_POWER_OFF;
			break;
		}
		case OPTION_HOLD_POSE: {
			hold_pose = optarg;
			op_mode = MODE_HOLD_POSE;
			break;
		}
		case OPTION_GET_SCALE: op_mode = MODE_GET_SCALE; break;
		case OPTION_SET_SCALE: {
			value = optarg;
			op_mode = MODE_SET_SCALE;
			break;
		}
		case OPTION_SCALE_CLIENT: {
			// Takes two arguments: <id> <percent>.
			s_val = atoi(optarg);
			value = optind < argc ? argv[optind++] : NULL;
			op_mode = MODE_SCALE_CLIENT;
			break;
		}
		case OPTION_GET_FPS_DIVISOR: op_mode = MODE_GET_FPS_DIVISOR; break;
		case OPTION_SET_FPS_DIVISOR: {
			value = optarg;
			op_mode = MODE_SET_FPS_DIVISOR;
			break;
		}
		case OPTION_FPS_DIVISOR_CLIENT: {
			// Takes two arguments: <id> <divisor>.
			s_val = atoi(optarg);
			value = optind < argc ? argv[optind++] : NULL;
			op_mode = MODE_FPS_DIVISOR_CLIENT;
			break;
		}
		case OPTION_GET_COLOR_GAIN: op_mode = MODE_GET_COLOR_GAIN; break;
		case OPTION_SUPERSAMPLE_FILTER: {
			value = optarg;
			op_mode = MODE_SUPERSAMPLE_FILTER;
			break;
		}
		case OPTION_DYNAMIC_RESOLUTION: {
			value = optarg;
			op_mode = MODE_DYNAMIC_RESOLUTION;
			break;
		}
		case OPTION_COLOR_GAIN: {
			value = optarg;
			op_mode = MODE_SET_COLOR_GAIN;
			break;
		}
		case OPTION_COLOR_TEMP: {
			value = optarg;
			op_mode = MODE_SET_COLOR_TEMP;
			break;
		}
		case OPTION_LIST_REFRESH_RATES: op_mode = MODE_LIST_REFRESH_RATES; break;
		case OPTION_GET_REFRESH_RATE: op_mode = MODE_GET_REFRESH_RATE; break;
		case OPTION_SET_REFRESH_RATE: {
			refresh_rate = optarg;
			op_mode = MODE_SET_REFRESH_RATE;
			break;
		}
		case '?':
			if (optopt == 's') {
				PE("Option -s requires an id to set.\n");
			} else if (isprint(optopt)) {
				PE("Option `-%c' unknown. Usage:\n", optopt);
				PE("    -c: Recenter local spaces\n");
				PE("    -f <id>: Set focused client\n");
				PE("    -p <id>: Set primary client\n");
				PE("    -i <id>: Toggle whether client receives input\n");
				PE("    --device <id>: Set device for subsequent command, otherwise defaults to the "
				   "primary device\n");
				PE("    --get-brightness: Get current display brightness in percent\n");
				PE("    --set-brightness <[+-]brightness[%%]>: Set display brightness\n");
				PE("    --freeze <id>: Hold a client's hand-controller poses in place\n");
				PE("    --unfreeze <id>: Resume live controller tracking for a client\n");
				PE("    --hold-pose[=on|off]: Whether powered-off controllers hold their last pose "
				   "(no value: print the current mode)\n");
				PE("    --power-off <id>: Turn a wireless controller or tracker off (the device id "
				   "from the list)\n");
				PE("    --list-refresh-rates: List the supported display refresh rates (Hz)\n");
				PE("    --get-refresh-rate: Print the current display refresh rate (Hz)\n");
				PE("    --set-refresh-rate <hz>: Switch the display refresh rate, no OpenXR session "
				   "needed\n");
				PE("    --get-scale: Print the default render scale in percent\n");
				PE("    --set-scale <percent>: Set the default render scale for all clients, in percent "
				   "of the recommended pixel count as in SteamVR (10-500)\n");
				PE("    --scale-client <id> <percent>: Set the render scale of one client "
				   "(0: follow the default)\n");
				PE("    --get-fps-divisor: Print the default frame divisor (apps render every Nth "
				   "frame)\n");
				PE("    --set-fps-divisor <N>: Set the default frame divisor for all clients (1-4)\n");
				PE("    --fps-divisor-client <id> <N>: Set the frame divisor of one client "
				   "(0: follow the default)\n");
				PE("    --get-color-gain: Print the display color gain (R,G,B)\n");
				PE("    --color-gain <R,G,B>: Set the display color gain, a white point tint "
				   "(each 0-1, 1,1,1 = none)\n");
				PE("    --color-temp <kelvin>: Set the display color gain from a color temperature "
				   "(1000-10000, 6600 = none)\n");
				PE("    --supersample-filter[=on|off]: Smooth app images rendered above 100%% render "
				   "scale (no value: print it)\n");
				PE("    --dynamic-resolution[=<words>]: Let the service change the render scale to "
				   "keep a frame rate (no value: print it).\n"
				   "        Words, with commas in between: on, off, suspend, resume, target=<fps>, "
				   "min=<percent>, max=<percent>,\n"
				   "        lower-after=<seconds>, raise-after=<seconds>, gpu=<percent the GPU may be "
				   "busy>\n");
			} else {
				PE("Option `\\x%x' unknown.\n", optopt);
			}
			exit(1);
		default: exit(0);
		}
	}

	// Connection struct on the stack, super simple.
	struct ipc_connection ipc_c = {0};

	struct xrt_instance_info info = {
	    .app_info.application_name = "monado-ctl",
	};

	//! @todo Allow connecting to services other than the default one.
	struct ipc_client_connection_info icci = {
	    .socket_filename = XRT_IPC_MSG_SOCK_FILENAME,
	};

	xrt_result_t xret = ipc_client_connection_init(&ipc_c, U_LOGGING_INFO, &icci, &info);
	if (xret != XRT_SUCCESS) {
		U_LOG_E("ipc_client_connection_init: %u", xret);
		return -1;
	}

	bool is_system_available = false;
	xret = ipc_call_instance_is_system_available(&ipc_c, &is_system_available);
	if (xret != XRT_SUCCESS) {
		U_LOG_E("ipc_call_instance_is_system_available: %u", xret);
		return -1;
	}
	if (!is_system_available) {
		PE("System isn't available, devices won't be available!");
	}

	switch (op_mode) {
	case MODE_LIST_REFRESH_RATES: exit(list_refresh_rates(&ipc_c)); break;
	case MODE_GET_REFRESH_RATE: exit(get_refresh_rate(&ipc_c)); break;
	case MODE_SET_REFRESH_RATE: exit(set_refresh_rate(&ipc_c, refresh_rate)); break;
	case MODE_GET: exit(get_mode(&ipc_c)); break;
	case MODE_SET_PRIMARY: exit(set_primary(&ipc_c, s_val)); break;
	case MODE_SET_FOCUSED: exit(set_focused(&ipc_c, s_val)); break;
	case MODE_TOGGLE_IO: exit(toggle_io(&ipc_c, s_val)); break;
	case MODE_RECENTER: exit(recenter_local_spaces(&ipc_c)); break;
	case MODE_GET_BRIGHTNESS: exit(get_brightness(&ipc_c, device_val)); break;
	case MODE_SET_BRIGHTNESS: exit(set_brightness(&ipc_c, device_val, brightness)); break;
	case MODE_SET_CONTROLLER_FREEZE: exit(set_controller_freeze(&ipc_c, s_val, freeze_val)); break;
	case MODE_HOLD_POSE: exit(hold_pose_when_off(&ipc_c, hold_pose)); break;
	case MODE_POWER_OFF: exit(power_off_device(&ipc_c, device_val)); break;
	case MODE_GET_SCALE: exit(get_scale(&ipc_c)); break;
	case MODE_SET_SCALE: exit(set_scale(&ipc_c, value)); break;
	case MODE_SCALE_CLIENT: exit(scale_client(&ipc_c, s_val, value)); break;
	case MODE_GET_FPS_DIVISOR: exit(get_fps_divisor(&ipc_c)); break;
	case MODE_SET_FPS_DIVISOR: exit(set_fps_divisor(&ipc_c, value)); break;
	case MODE_FPS_DIVISOR_CLIENT: exit(fps_divisor_client(&ipc_c, s_val, value)); break;
	case MODE_GET_COLOR_GAIN: exit(get_color_gain(&ipc_c)); break;
	case MODE_SET_COLOR_GAIN: exit(set_color_gain(&ipc_c, value)); break;
	case MODE_SUPERSAMPLE_FILTER: exit(supersample_filter(&ipc_c, value)); break;
	case MODE_DYNAMIC_RESOLUTION: exit(dynamic_resolution(&ipc_c, value)); break;
	case MODE_SET_COLOR_TEMP: exit(set_color_temp(&ipc_c, value)); break;
	default: P("Unrecognised operation mode.\n"); exit(1);
	}

	return 0;
}
