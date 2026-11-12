// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The settings of the service that are changed while it runs, kept
 *         over a restart.
 * @ingroup ipc_server
 */

#pragma once

#include "xrt/xrt_compiler.h"

#include "os/os_threading.h"

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * The settings that are kept: what monado-ctl and libmonado change for all
 * of the service, not for one client.
 *
 * @ingroup ipc_server
 */
enum ipc_server_setting
{
	//! Render scale of the apps in percent, one value.
	IPC_SERVER_SETTING_VIEW_SCALE,
	//! The apps render every Nth display frame, one value.
	IPC_SERVER_SETTING_FRAME_DIVISOR,
	//! The supersample filter of the distortion, one value: zero is off.
	IPC_SERVER_SETTING_SUPERSAMPLE_FILTER,
	//! Colour gain of the display, red, green and blue.
	IPC_SERVER_SETTING_COLOR_GAIN,
	//! Hold the last pose of a device that is switched off, one value: zero is off.
	IPC_SERVER_SETTING_HOLD_POSE_WHEN_OFF,
	//! Refresh rate of the display in Hz, one value.
	IPC_SERVER_SETTING_REFRESH_RATE,
	//! Dynamic resolution: on (zero is off), the frame rate to keep and how busy the GPU may get in percent.
	IPC_SERVER_SETTING_DYNAMIC_RESOLUTION,
	//! Dynamic resolution: lowest and highest render scale in percent.
	IPC_SERVER_SETTING_DYNAMIC_RESOLUTION_RANGE,
	//! Dynamic resolution: seconds before the scale is lowered, and before it is raised.
	IPC_SERVER_SETTING_DYNAMIC_RESOLUTION_HOLD,
	IPC_SERVER_SETTING_COUNT,
};

//! Name of the file in the config directory.
#define IPC_SERVER_SETTINGS_FILE "runtime_settings.conf"

/*!
 * The settings as they were last asked for, and the file they are in: a line
 * for each one that was ever set, its name and its values. A setting that is
 * not in the file is left to what the service starts with.
 *
 * @ingroup ipc_server
 */
struct ipc_server_settings
{
	struct os_mutex lock;

	struct
	{
		bool set;
		float values[3];
	} entries[IPC_SERVER_SETTING_COUNT];
};

/*!
 * Set up and read the file, if there is one.
 *
 * @public @memberof ipc_server_settings
 */
void
ipc_server_settings_init(struct ipc_server_settings *iss);

/*!
 * @public @memberof ipc_server_settings
 */
void
ipc_server_settings_fini(struct ipc_server_settings *iss);

/*!
 * The values of a setting, false if it was never set.
 *
 * @public @memberof ipc_server_settings
 */
bool
ipc_server_settings_get(struct ipc_server_settings *iss, enum ipc_server_setting which, float out_values[3]);

/*!
 * Remember the values of a setting (those it does not have are zero), the
 * file is written if they are not what it has.
 *
 * @public @memberof ipc_server_settings
 */
void
ipc_server_settings_set(struct ipc_server_settings *iss, enum ipc_server_setting which, float a, float b, float c);

#ifdef __cplusplus
}
#endif
