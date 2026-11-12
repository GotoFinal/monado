// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief The settings the service keeps over a restart: what is set comes
 *        back from the file, what was never set stays unset, and a file
 *        that is damaged does no harm.
 */

#include "catch_amalgamated.hpp"

#include "../src/xrt/ipc/server/ipc_server_settings.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>

namespace {

//! A config directory of its own for a test, the user's is not touched.
struct ConfigDir
{
	std::string dir;

	ConfigDir()
	{
		char tmpl[] = "/tmp/monado-settings-test-XXXXXX";
		REQUIRE(mkdtemp(tmpl) != nullptr);
		dir = tmpl;
		setenv("XDG_CONFIG_HOME", dir.c_str(), 1);
	}

	~ConfigDir()
	{
		unlink(file().c_str());
		unlink((file() + ".tmp").c_str());
		rmdir((dir + "/monado").c_str());
		rmdir(dir.c_str());
	}

	std::string
	file() const
	{
		return dir + "/monado/" + IPC_SERVER_SETTINGS_FILE;
	}

	std::string
	read() const
	{
		std::ifstream f(file());
		std::stringstream ss;
		ss << f.rdbuf();
		return ss.str();
	}

	void
	write(const std::string &text) const
	{
		std::ofstream f(file());
		f << text;
	}
};

} // namespace

TEST_CASE("ipc_server_settings_come_back")
{
	ConfigDir config;
	float v[3] = {};

	{
		ipc_server_settings iss;
		ipc_server_settings_init(&iss);

		// Nothing was ever set, nothing is written.
		for (int i = 0; i < IPC_SERVER_SETTING_COUNT; i++) {
			CHECK_FALSE(ipc_server_settings_get(&iss, (ipc_server_setting)i, v));
		}
		CHECK(config.read().empty());

		ipc_server_settings_set(&iss, IPC_SERVER_SETTING_VIEW_SCALE, 162.5f, 0.0f, 0.0f);
		ipc_server_settings_set(&iss, IPC_SERVER_SETTING_COLOR_GAIN, 1.0f, 0.875f, 0.7f);
		ipc_server_settings_set(&iss, IPC_SERVER_SETTING_SUPERSAMPLE_FILTER, 0.0f, 0.0f, 0.0f);

		CHECK(config.read() == "view_scale 162.5\nsupersample_filter 0\ncolor_gain 1 0.875 0.699999988\n");

		ipc_server_settings_fini(&iss);
	}

	// The service starts again.
	{
		ipc_server_settings iss;
		ipc_server_settings_init(&iss);

		REQUIRE(ipc_server_settings_get(&iss, IPC_SERVER_SETTING_VIEW_SCALE, v));
		CHECK(v[0] == 162.5f);
		REQUIRE(ipc_server_settings_get(&iss, IPC_SERVER_SETTING_COLOR_GAIN, v));
		CHECK(v[0] == 1.0f);
		CHECK(v[1] == 0.875f);
		CHECK(v[2] == 0.7f);
		REQUIRE(ipc_server_settings_get(&iss, IPC_SERVER_SETTING_SUPERSAMPLE_FILTER, v));
		CHECK(v[0] == 0.0f);

		// Never set: left to what the service starts with.
		CHECK_FALSE(ipc_server_settings_get(&iss, IPC_SERVER_SETTING_FRAME_DIVISOR, v));
		CHECK_FALSE(ipc_server_settings_get(&iss, IPC_SERVER_SETTING_REFRESH_RATE, v));
		CHECK_FALSE(ipc_server_settings_get(&iss, IPC_SERVER_SETTING_HOLD_POSE_WHEN_OFF, v));

		// A change is in the file at once, the others stay.
		ipc_server_settings_set(&iss, IPC_SERVER_SETTING_VIEW_SCALE, 100.0f, 0.0f, 0.0f);
		ipc_server_settings_set(&iss, IPC_SERVER_SETTING_REFRESH_RATE, 75.0f, 0.0f, 0.0f);
		CHECK(config.read() ==
		      "view_scale 100\nsupersample_filter 0\ncolor_gain 1 0.875 0.699999988\nrefresh_rate 75\n");

		ipc_server_settings_fini(&iss);
	}
}

TEST_CASE("ipc_server_settings_damaged_file")
{
	ConfigDir config;

	// The directory is made by the first write.
	{
		ipc_server_settings iss;
		ipc_server_settings_init(&iss);
		ipc_server_settings_set(&iss, IPC_SERVER_SETTING_FRAME_DIVISOR, 2.0f, 0.0f, 0.0f);
		ipc_server_settings_fini(&iss);
	}

	config.write("view_scale\ncolor_gain 1 0.5\nwhat 3\nframe_divisor 3 trailing\nrefresh_rate nan\n\nhold_pose_when_off 1");

	ipc_server_settings iss;
	ipc_server_settings_init(&iss);

	float v[3] = {};
	CHECK_FALSE(ipc_server_settings_get(&iss, IPC_SERVER_SETTING_VIEW_SCALE, v));
	CHECK_FALSE(ipc_server_settings_get(&iss, IPC_SERVER_SETTING_COLOR_GAIN, v));
	CHECK_FALSE(ipc_server_settings_get(&iss, IPC_SERVER_SETTING_REFRESH_RATE, v));
	REQUIRE(ipc_server_settings_get(&iss, IPC_SERVER_SETTING_FRAME_DIVISOR, v));
	CHECK(v[0] == 3.0f);
	REQUIRE(ipc_server_settings_get(&iss, IPC_SERVER_SETTING_HOLD_POSE_WHEN_OFF, v));
	CHECK(v[0] == 1.0f);

	ipc_server_settings_fini(&iss);
}
