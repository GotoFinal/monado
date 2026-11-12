// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The settings of the service that are changed while it runs, kept
 *         over a restart.
 * @ingroup ipc_server
 */

#include "util/u_file.h"
#include "util/u_logging.h"
#include "util/u_misc.h"

#include "ipc_server_settings.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const struct
{
	const char *name;
	int value_count;
} setting_infos[IPC_SERVER_SETTING_COUNT] = {
    [IPC_SERVER_SETTING_VIEW_SCALE] = {"view_scale", 1},
    [IPC_SERVER_SETTING_FRAME_DIVISOR] = {"frame_divisor", 1},
    [IPC_SERVER_SETTING_SUPERSAMPLE_FILTER] = {"supersample_filter", 1},
    [IPC_SERVER_SETTING_COLOR_GAIN] = {"color_gain", 3},
    [IPC_SERVER_SETTING_HOLD_POSE_WHEN_OFF] = {"hold_pose_when_off", 1},
    [IPC_SERVER_SETTING_REFRESH_RATE] = {"refresh_rate", 1},
    [IPC_SERVER_SETTING_DYNAMIC_RESOLUTION] = {"dynamic_resolution", 3},
    [IPC_SERVER_SETTING_DYNAMIC_RESOLUTION_RANGE] = {"dynamic_resolution_range", 2},
    [IPC_SERVER_SETTING_DYNAMIC_RESOLUTION_HOLD] = {"dynamic_resolution_hold", 2},
};

static void
load(struct ipc_server_settings *iss)
{
	FILE *f = u_file_open_file_in_config_dir(IPC_SERVER_SETTINGS_FILE, "r");
	if (f == NULL) {
		return;
	}

	char line[256];
	while (fgets(line, sizeof(line), f) != NULL) {
		char name[64];
		float values[3] = {0.0f, 0.0f, 0.0f};
		const int count = sscanf(line, "%63s %f %f %f", name, &values[0], &values[1], &values[2]) - 1;

		for (int i = 0; i < IPC_SERVER_SETTING_COUNT; i++) {
			if (strcmp(name, setting_infos[i].name) != 0 || count < setting_infos[i].value_count) {
				continue;
			}
			if (!isfinite(values[0]) || !isfinite(values[1]) || !isfinite(values[2])) {
				continue;
			}

			iss->entries[i].set = true;
			memcpy(iss->entries[i].values, values, sizeof(values));
		}
	}

	fclose(f);
}

//! All of the file anew, next to it and then in its place: a crash leaves the old one or the new one.
static void
save_locked(struct ipc_server_settings *iss)
{
	char path[1024];
	char tmp_path[1024];
	if (u_file_get_path_in_config_dir(IPC_SERVER_SETTINGS_FILE, path, sizeof(path)) <= 0 ||
	    u_file_get_path_in_config_dir(IPC_SERVER_SETTINGS_FILE ".tmp", tmp_path, sizeof(tmp_path)) <= 0) {
		U_LOG_W("No config directory to keep the settings in");
		return;
	}

	// Makes the directory as well.
	FILE *f = u_file_open_file_in_config_dir(IPC_SERVER_SETTINGS_FILE ".tmp", "w");
	if (f == NULL) {
		U_LOG_W("Could not write '%s', the settings are not kept", tmp_path);
		return;
	}

	for (int i = 0; i < IPC_SERVER_SETTING_COUNT; i++) {
		if (!iss->entries[i].set) {
			continue;
		}

		fprintf(f, "%s", setting_infos[i].name);
		for (int k = 0; k < setting_infos[i].value_count; k++) {
			fprintf(f, " %.9g", (double)iss->entries[i].values[k]);
		}
		fprintf(f, "\n");
	}

	const bool failed = ferror(f) != 0;
	if (fclose(f) != 0 || failed || rename(tmp_path, path) != 0) {
		U_LOG_W("Could not write '%s', the settings are not kept", path);
	}
}

void
ipc_server_settings_init(struct ipc_server_settings *iss)
{
	U_ZERO(iss);
	os_mutex_init(&iss->lock);
	load(iss);
}

void
ipc_server_settings_fini(struct ipc_server_settings *iss)
{
	os_mutex_destroy(&iss->lock);
}

bool
ipc_server_settings_get(struct ipc_server_settings *iss, enum ipc_server_setting which, float out_values[3])
{
	os_mutex_lock(&iss->lock);
	const bool set = iss->entries[which].set;
	memcpy(out_values, iss->entries[which].values, sizeof(iss->entries[which].values));
	os_mutex_unlock(&iss->lock);

	return set;
}

void
ipc_server_settings_set(struct ipc_server_settings *iss, enum ipc_server_setting which, float a, float b, float c)
{
	const float values[3] = {a, b, c};

	os_mutex_lock(&iss->lock);

	// A slider that is dragged sets the same value many times.
	if (!iss->entries[which].set || memcmp(iss->entries[which].values, values, sizeof(values)) != 0) {
		iss->entries[which].set = true;
		memcpy(iss->entries[which].values, values, sizeof(values));
		save_locked(iss);
	}

	os_mutex_unlock(&iss->lock);
}
