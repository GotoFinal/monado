// Copyright 2020, Collabora, Ltd.
// Copyright 2024-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Main file for Monado service.
 * @author Pete Black <pblack@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup ipc
 */

#include "xrt/xrt_config_os.h"

#include "util/u_debug.h"
#include "util/u_metrics.h"
#include "util/u_logging.h"
#include "util/u_trace_marker.h"

#ifdef XRT_OS_WINDOWS
#include "util/u_windows.h"
#endif

#include "server/ipc_server_interface.h"

#include "target_ipc_defaults.h"
#include "target_lists.h"

#ifdef XRT_OS_LINUX
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <execinfo.h>
#include <signal.h>
#include <unistd.h>
#endif

DEBUG_GET_ONCE_BOOL_OPTION(exit_on_disconnect, "IPC_EXIT_ON_DISCONNECT", false)


// Insert the on load constructor to init trace marker.
U_TRACE_TARGET_SETUP(U_TRACE_WHICH_SERVICE)


#ifdef XRT_OS_LINUX
/*
 * Keep a copy of the service log in $XDG_STATE_HOME/monado/monado-service.log
 * (previous run in .1), whoever started the service: a launcher like Envision
 * only shows the log in its own window. MONADO_SERVICE_LOG_COPY=0 turns it off.
 */
static void
setup_log_copy(void)
{
	const char *off = getenv("MONADO_SERVICE_LOG_COPY");
	if (off != NULL && strcmp(off, "0") == 0) {
		return;
	}

	char dir[1024];
	const char *state = getenv("XDG_STATE_HOME");
	const char *home = getenv("HOME");
	int ret;
	if (state != NULL && state[0] == '/') {
		ret = snprintf(dir, sizeof(dir), "%s/monado", state);
	} else if (home != NULL && home[0] == '/') {
		ret = snprintf(dir, sizeof(dir), "%s/.local/state", home);
		if (ret > 0 && (size_t)ret < sizeof(dir)) {
			mkdir(dir, 0755);
		}
		ret = snprintf(dir, sizeof(dir), "%s/.local/state/monado", home);
	} else {
		return;
	}
	if (ret <= 0 || (size_t)ret >= sizeof(dir)) {
		return;
	}
	mkdir(dir, 0755);

	char path[1100];
	char prev[1100];
	snprintf(path, sizeof(path), "%s/monado-service.log", dir);
	snprintf(prev, sizeof(prev), "%s/monado-service.log.1", dir);
	rename(path, prev);

	u_log_set_copy_file(path);
}
#endif

#ifdef XRT_OS_LINUX
/*
 * On a fatal signal, put the backtrace of the faulting thread into the log
 * file (and stderr), then let the default action run so a core is still made.
 * Addresses are module+offset, resolve them with addr2line.
 */
static void
fatal_signal_handler(int sig)
{
	static const char head[] = "\n=== monado-service: fatal signal, backtrace of the faulting thread ===\n";
	void *frames[64];
	int n = backtrace(frames, 64);
	int fds[2] = {u_log_copy_fd(), STDERR_FILENO};
	for (int i = 0; i < 2; i++) {
		if (fds[i] < 0) {
			continue;
		}
		ssize_t r = write(fds[i], head, sizeof(head) - 1);
		(void)r;
		backtrace_symbols_fd(frames, n, fds[i]);
	}
	signal(sig, SIG_DFL);
	raise(sig);
}

static void
setup_fatal_signal_handler(void)
{
	// Load libgcc's unwinder now: the first backtrace() call may allocate.
	void *warm[2];
	backtrace(warm, 2);

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = fatal_signal_handler;
	sa.sa_flags = SA_NODEFER | SA_RESETHAND;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGABRT, &sa, NULL);
	sigaction(SIGFPE, &sa, NULL);
	sigaction(SIGILL, &sa, NULL);
}
#endif

int
main(int argc, char *argv[])
{
#ifdef XRT_OS_LINUX
	setup_log_copy();
	setup_fatal_signal_handler();
#endif

#ifdef XRT_OS_WINDOWS
	u_win_try_privilege_or_priority_from_args(U_LOGGING_INFO, argc, argv);
#endif

	u_trace_marker_init();
	u_metrics_init();

	struct ipc_server_main_info ismi = {
	    .udgci =
	        {
	            .window_title = "Monado! ✨⚡🔥",
	            .open = U_DEBUG_GUI_OPEN_AUTO,
	        },
	    .exit_on_disconnect = debug_get_bool_option_exit_on_disconnect(),
	    .socket_filename = XRT_IPC_MSG_SOCK_FILENAME,
	    .pid_filename = XRT_IPC_SERVICE_PID_FILENAME,
	};

	int ret = ipc_server_main(argc, argv, &ismi);

	u_metrics_close();

	return ret;
}
