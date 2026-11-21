// Copyright 2023, Shawn Wallace
// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief SteamVR driver context implementation and entrypoint.
 * @author Shawn Wallace <yungwallace@live.com>
 * @ingroup drv_steamvr_lh
 */

#include "xrt/xrt_config_arch.h"
#include "xrt/xrt_config_drivers.h"
#include "xrt/xrt_system.h"

#include "interfaces/context.hpp"

#include "os/os_time.h"

#include "util/u_var.h"
#include "util/u_device.h"
#include "util/u_time.h"
#include "util/u_tracking_origin.h"
#include "util/u_screenshot.h"

#include "math/m_api.h"

#ifdef XRT_BUILD_DRIVER_PIMAX_P2
#include "pimax_p2/pimax_p2.h"
#endif

#include "openvr_driver.h"

#include "vdf_parser.hpp"

#include "steamvr_lh_interface.h"
#include "device.hpp"

#include <cstring>
#include <dlfcn.h>
#include <pthread.h>
#include <memory>
#include <cmath>
#include <unordered_map>
#include <string_view>
#include <filesystem>
#include <istream>
#include <algorithm>

namespace {

// based on the logic at
// <https://github.com/ValveSoftware/openvr/blob/ae46a8dd0172580648c8922658a100439115d3eb/src/vrcore/pathtools_public.h#L143-L153>.
#if defined(XRT_OS_WINDOWS)
#error "steamvr_lh does not yet support windows!"
#define OVR_PLAT_EXT ".dll"

#if defined(XRT_ARCH_X86_64)
#define OVR_PLAT_SUBDIR "win64"
#elif defined(XRT_ARCH_X86)
#define OVR_PLAT_SUBDIR "win32"
#else
#error "steamvr_lh: Unknown Windows Architecture"
#endif

#elif defined(XRT_OS_OSX)
#define OVR_PLAT_EXT ".dylib"
// contains all architectures in a universal binary
#define OVR_PLAT_SUBDIR "osx32"

#elif defined(XRT_OS_LINUX)
#define OVR_PLAT_EXT ".so"

#if defined(XRT_ARCH_X86)
#define OVR_PLAT_SUBDIR "linux32"
#elif defined(XRT_OS_ANDROID) && defined(XRT_ARCH_ARM)
#define OVR_PLAT_SUBDIR "androidarm32"
#elif defined(XRT_OS_ANDROID) && defined(XRT_ARCH_ARM64)
#define OVR_PLAT_SUBDIR "androidarm64"
#elif defined(XRT_ARCH_ARM64)
#define OVR_PLAT_SUBDIR "linuxarm64"
#elif defined(XRT_ARCH_X86_64)
#define OVR_PLAT_SUBDIR "linux64"
// risc-v 64-bit support is not official - added so it can build
#elif defined(XRT_ARCH_RISCV64)
#define OVR_PLAT_SUBDIR "linuxrv64"
#else
#error "steamvr_lh: Unknown Linux Architecture"
#endif

#else
#error "steamvr_lh: Unknown OS"
#endif

DEBUG_GET_ONCE_LOG_OPTION(lh_log, "LIGHTHOUSE_LOG", U_LOGGING_INFO)
// Keep the proprietary driver's own log lines in the service log file, see Context::Log.
DEBUG_GET_ONCE_BOOL_OPTION(lh_driver_log, "LH_DRIVER_LOG", true)
// Also copy the interfaces the driver asks for, its vendor events and property reads into the service log
// file, and keep every driver log line however many there are. Off by default: it is a lot of synchronous
// writes on the driver's threads.
DEBUG_GET_ONCE_BOOL_OPTION(lh_log_copy, "LH_LOG_COPY", false)
DEBUG_GET_ONCE_BOOL_OPTION(lh_debug_cmd, "LH_DEBUG_CMD", false)
// Trigger + system button on a hand controller takes a screenshot, see Context::handle_system_button_locked.
DEBUG_GET_ONCE_BOOL_OPTION(lh_screenshot_chord, "LH_SCREENSHOT_CHORD", true)
// Reload the lighthouse driver when the HMD drops off USB and comes back, see Context::recover_lost_hmd.
DEBUG_GET_ONCE_BOOL_OPTION(lh_hmd_recovery, "LH_HMD_RECOVERY", true)
// Also reload when the HMD is connected and sees base stations but stays in "calibrating" this long
// (0 = never). The driver sometimes never finishes its bootstrap, after a reload or at startup.
DEBUG_GET_ONCE_NUM_OPTION(lh_hmd_stuck_reload_s, "LH_HMD_STUCK_RELOAD_S", 10)
// Reload the lighthouse driver when a receiver dongle comes back on USB or a new one is plugged in, see
// Context::recover_returned_dongles.
DEBUG_GET_ONCE_BOOL_OPTION(lh_dongle_recovery, "LH_DONGLE_RECOVERY", true)

//! The lighthouse driver library, kept so it can be unloaded and loaded again.
static void *g_lh_lib = nullptr;
static std::string g_lh_lib_path;
DEBUG_GET_ONCE_BOOL_OPTION(lh_load_slimevr, "LH_LOAD_SLIMEVR", false)
DEBUG_GET_ONCE_NUM_OPTION(lh_discover_wait_ms, "LH_DISCOVER_WAIT_MS", 3000)
DEBUG_GET_ONCE_FLOAT_OPTION(lh_stick_deadzone, "LH_STICK_DEADZONE", 0)
// Degrees added to every side of the HMD's field of view (0 = the driver's own), see widen_fov.
DEBUG_GET_ONCE_FLOAT_OPTION(lh_fov_margin_deg, "LH_FOV_MARGIN_DEG", 0)

static constexpr size_t MAX_CONTROLLERS = 16;


/*
 * The lighthouse driver is a process singleton (one driver_lighthouse.so, with
 * the working directory moved into its config folder), so one context serves
 * the C entry points at the end of this file. The devices own it; this only
 * observes.
 */
std::weak_ptr<Context> g_context;

// ~/.steam/root is a symlink to where the Steam root is
const std::string STEAM_INSTALL_DIR = std::string(getenv("HOME")) + "/.steam/root";
constexpr auto STEAMVR_APPID = "250820";

// Parse libraryfolder.vdf to find where SteamVR is installed
std::string
find_steamvr_install()
{
	using namespace tyti;
	u_logging_level level = debug_get_log_option_lh_log();
	std::ifstream file(STEAM_INSTALL_DIR + "/steamapps/libraryfolders.vdf");
	if (!file.is_open()) {
		U_LOG_IFL_E(level, "Failed to open libraryfolders.vdf");
		return std::string();
	}

	vdf::basic_object<char> root;
	try {
		root = vdf::read(file);
	} catch (std::exception &ex) {
		U_LOG_IFL_E(level, "Failed to read libraryfolders.vdf: %s", ex.what());
		return std::string();
	}

	assert(root.name == "libraryfolders");
	for (auto &[_, child] : root.childs) {
		U_LOG_D("Found library folder %s", child->attribs["path"].c_str());
		std::shared_ptr<vdf::object> apps = child->childs["apps"];
		for (auto &[appid, _] : apps->attribs) {
			if (appid == STEAMVR_APPID) {
				std::string path = child->attribs["path"] + "/steamapps/common/SteamVR";
				if (std::filesystem::exists(path)) {
					return path;
				}
			}
		}
	}
	return std::string();
}

} // namespace

#define CTX_ERR(...) U_LOG_IFL_E(log_level, __VA_ARGS__)
#define CTX_WARN(...) U_LOG_IFL_W(log_level, __VA_ARGS__)
#define CTX_INFO(...) U_LOG_IFL_I(log_level, __VA_ARGS__)
#define CTX_TRACE(...) U_LOG_IFL_T(log_level, __VA_ARGS__)
#define CTX_DEBUG(...) U_LOG_IFL_D(log_level, __VA_ARGS__)

/**
 * Since only the devices will live after our get_devices function is called, we make our Context
 * a shared ptr that is owned by the devices that exist, so that it is also cleaned up by the
 * devices that exist when they are all destroyed.
 */
std::shared_ptr<Context>
Context::create(const std::string &steam_install,
                const std::string &steamvr_install,
                std::vector<vr::IServerTrackedDeviceProvider *> providers)
{
	// xrt_tracking_origin initialization
	std::shared_ptr<Context> c =
	    std::make_shared<Context>(steam_install, steamvr_install, debug_get_log_option_lh_log());
	c->providers = std::move(providers);
	u_tracking_origin_init(c.get(), XRT_TRACKING_TYPE_LIGHTHOUSE, "SteamVR Lighthouse Tracking");
	c->note_dongles_opened();
	for (vr::IServerTrackedDeviceProvider *const &driver : c->providers) {
		vr::EVRInitError err = driver->Init(c.get());
		if (err != vr::VRInitError_None) {
			U_LOG_IFL_E(c->log_level, "OpenVR driver initialization failed: error %u", err);
			return nullptr;
		}
	}
	c->frame_thread = std::thread([ctx = c.get()] {
		while (ctx->frame_thread_run.load()) {
			using namespace std::chrono_literals;
			// SteamVR calls `RunFrame()` approximately every 10.1ms
			const std::chrono::time_point<std::chrono::steady_clock> next =
			    std::chrono::steady_clock::now() + 10ms;
			// Create/activate any queued devices on this frame thread, so
			// Activate() callbacks don't race with the Update* callbacks
			// that RunFrame() triggers below (see process_pending_additions).
			ctx->process_pending_additions();
			ctx->process_system_buttons();
			ctx->process_power_off_requests();
			if (debug_get_bool_option_lh_debug_cmd()) {
				ctx->run_debug_command();
			}
			if (debug_get_bool_option_lh_hmd_recovery()) {
				ctx->recover_lost_hmd();
			}
			if (debug_get_bool_option_lh_dongle_recovery()) {
				ctx->recover_returned_dongles();
			}
			for (vr::IServerTrackedDeviceProvider *const &provider : ctx->providers)
				provider->RunFrame();
			// Pick up a room setup written while we run (Monadeck, SteamVR).
			Device::poll_chaperone();
			ctx->frame_thread_event.try_acquire_until(next);
		}
	});
	return c;
}

namespace {
/*!
 * Writes the proprietary driver's log lines to the service log file from a thread of its own. The
 * driver logs from the threads that do its tracking, and a write to the file can block (the kernel
 * throttling writes under memory pressure, a slow disk): those threads only append to a queue here.
 * Lines still queued are lost if the service crashes.
 */
class DriverLogWriter
{
public:
	~DriverLogWriter()
	{
		stop();
	}

	void
	start()
	{
		{
			std::lock_guard lk(mutex);
			if (running) {
				return;
			}
			running = true;
		}
		thread = std::thread([this] { run(); });
	}

	//! Writes what is queued, then stops the thread. Lines pushed after this are dropped.
	void
	stop()
	{
		{
			std::lock_guard lk(mutex);
			if (!running) {
				return;
			}
			running = false;
		}
		cv.notify_all();
		if (thread.joinable()) {
			thread.join();
		}
	}

	/*!
	 * Never blocks on the file. Lines over the limits are dropped and counted: at most
	 * LINES_PER_WINDOW per WINDOW_NS unless @p unlimited, so a driver that starts repeating itself
	 * cannot fill the disk, and at most MAX_QUEUED waiting for a file that is slow.
	 */
	void
	push(std::string &&line, bool unlimited)
	{
		const int64_t now_ns = os_monotonic_get_ns();
		{
			std::lock_guard lk(mutex);
			if (!running) {
				return;
			}
			if (now_ns - window_start_ns > WINDOW_NS) {
				window_start_ns = now_ns;
				window_lines = 0;
			}
			if ((!unlimited && window_lines >= LINES_PER_WINDOW) || queue.size() >= MAX_QUEUED) {
				dropped++;
				return;
			}
			window_lines++;
			queue.push_back({std::move(line), now_ns});
		}
		cv.notify_one();
	}

private:
	struct Line
	{
		std::string text;
		int64_t when_ns;
	};

	void
	run()
	{
		pthread_setname_np(pthread_self(), "LH driver log");

		std::unique_lock lk(mutex);
		while (true) {
			cv.wait(lk, [this] { return !queue.empty() || !running; });

			std::deque<Line> batch;
			batch.swap(queue);
			const uint32_t lost = dropped;
			dropped = 0;
			const bool last = !running;
			lk.unlock();

			for (Line &line : batch) {
				// The file stamps a line when it is written: say so when that was not when it was logged.
				const int64_t late_ms = (os_monotonic_get_ns() - line.when_ns) / U_TIME_1MS_IN_NS;
				if (late_ms >= 50) {
					line.text += " [logged " + std::to_string(late_ms) + " ms before this]";
				}
				u_log_copy_line(line.text.c_str());
			}
			if (lost > 0) {
				const std::string note = "[steamvr_lh] dropped " + std::to_string(lost) +
				                         " lighthouse driver log lines: too many at once, or the file was slow";
				u_log_copy_line(note.c_str());
			}
			if (last) {
				return;
			}
			lk.lock();
		}
	}

	static constexpr size_t MAX_QUEUED = 4096;
	static constexpr uint32_t LINES_PER_WINDOW = 2000;
	static constexpr int64_t WINDOW_NS = 10 * (int64_t)U_TIME_1S_IN_NS;

	std::mutex mutex;
	std::condition_variable cv;
	std::deque<Line> queue;
	std::thread thread;
	bool running = false;
	int64_t window_start_ns = 0;
	uint32_t window_lines = 0;
	uint32_t dropped = 0;
};

DriverLogWriter g_driver_log;
} // namespace

Context::Context(const std::string &steam_install, const std::string &steamvr_install, u_logging_level level)
    : xrt_tracking_origin{}, settings(steam_install, steamvr_install, this), resources(level, steamvr_install),
      log_level(level), frame_thread_run(true), frame_thread()
{
	if (debug_get_bool_option_lh_driver_log() || debug_get_bool_option_lh_log_copy()) {
		g_driver_log.start();
	}
}

Context::~Context()
{
	this->frame_thread_run.store(false);
	this->frame_thread_event.release();
	if (this->frame_thread.joinable())
		this->frame_thread.join();
	for (vr::IServerTrackedDeviceProvider *const &provider : providers)
		provider->Cleanup();
	// The driver's threads are gone, nothing logs any more.
	g_driver_log.stop();
}

/***** IVRDriverContext methods *****/

void *
Context::GetGenericInterface(const char *pchInterfaceVersion, vr::EVRInitError *peError)
{
	CTX_DEBUG("Requested interface %s", pchInterfaceVersion);
	if (debug_get_bool_option_lh_log_copy()) {
		std::string line = std::string("[steamvr_lh] driver requested interface ") + pchInterfaceVersion;
		u_log_copy_line(line.c_str());
	}
#define MATCH_INTERFACE(version, interface)                                                                            \
	if (std::strcmp(pchInterfaceVersion, version) == 0) {                                                          \
		return interface;                                                                                      \
	}
#define MATCH_INTERFACE_THIS(interface) MATCH_INTERFACE(interface##_Version, static_cast<interface *>(this))

	// Known interfaces
	MATCH_INTERFACE_THIS(vr::IVRServerDriverHost);
	MATCH_INTERFACE_THIS(vr::IVRDriverInput);
	// This interface is not in a public header yet, but just passing IVRDriverInput_003 seems to work.
	MATCH_INTERFACE("IVRDriverInput_004", static_cast<vr::IVRDriverInput *>(this));
	MATCH_INTERFACE("IVRDriverInput_005", static_cast<vr::IVRDriverInput *>(this));
	MATCH_INTERFACE_THIS(vr::IVRProperties);
	MATCH_INTERFACE_THIS(vr::IVRDriverLog);
	MATCH_INTERFACE(vr::IVRSettings_Version, &settings);
	MATCH_INTERFACE(vr::IVRResources_Version, &resources);
	MATCH_INTERFACE(vr::IVRIOBuffer_Version, &iobuf);
	MATCH_INTERFACE(vr::IVRDriverManager_Version, &man);
	MATCH_INTERFACE(vr::IVRBlockQueue_Version, &blockqueue);
	MATCH_INTERFACE(vr::IVRPaths_Version, &paths);
	// This version of the interface is not in a public header.
	// Luckily it seems to be compatible with the previous version.
	MATCH_INTERFACE("IVRPaths_002", &paths);

	// Internal interfaces
	MATCH_INTERFACE("IVRServer_XXX", &server);
	MATCH_INTERFACE("IVRServerInternal_XXX", &server);
	if (debug_get_bool_option_lh_log_copy()) {
		std::string line = std::string("[steamvr_lh] interface not provided: ") + pchInterfaceVersion;
		u_log_copy_line(line.c_str());
	}
	return nullptr;
}

vr::DriverHandle_t
Context::GetDriverHandle()
{
	return 1;
}


/*
 * The panel's edges against the field of view, from the driver's ComputeDistortion in the view of its
 * GetProjectionRaw (fov). A pixel of the panel that lands outside the view shows nothing of the app's
 * image: black. Logged in degrees for each side, at the middle of the edge and at its farthest point
 * (towards a corner), positive past the field of view.
 */
static void
log_panel_coverage(u_logging_level log_level, vr::IVRDisplayComponent *display, uint32_t view, const xrt_fov &fov)
{
	const double tl = tan((double)fov.angle_left);
	const double tr = tan((double)fov.angle_right);
	const double tu = tan((double)fov.angle_up);
	const double td = tan((double)fov.angle_down);
	const vr::EVREye eye = (view == 0) ? vr::Eye_Left : vr::Eye_Right;

	// Angles of the panel's point (u, v), as the compositor reads the UV (render_calc_uv_to_tangent_lengths_rect).
	double far_left = 0, far_right = 0, far_up = 0, far_down = 0;
	double mid_left = 0, mid_right = 0, mid_up = 0, mid_down = 0;
	const int n = 128;
	for (int side = 0; side < 4; side++) {
		for (int i = 0; i <= n; i++) {
			float t = (float)i / n;
			float u = side == 0 ? 0.0f : side == 1 ? 1.0f : t;
			float v = side == 2 ? 0.0f : side == 3 ? 1.0f : t;
			vr::DistortionCoordinates_t c = display->ComputeDistortion(eye, u, v);
			const float *uvs[3] = {c.rfRed, c.rfGreen, c.rfBlue};
			for (const float *uv : uvs) {
				double x = atan(tl + uv[0] * (tr - tl));
				double y = atan(tu - uv[1] * (tu - td));
				far_left = std::min(far_left, x);
				far_right = std::max(far_right, x);
				far_up = std::max(far_up, y);
				far_down = std::min(far_down, y);
				if (i == n / 2) {
					if (side == 0) mid_left = std::min(mid_left, x);
					if (side == 1) mid_right = std::max(mid_right, x);
					if (side == 2) mid_up = std::max(mid_up, y);
					if (side == 3) mid_down = std::min(mid_down, y);
				}
			}
		}
	}

	const double deg = 180.0 / M_PI;
	U_LOG_IFL_I(log_level,
	            "View %u: field of view left %.1f° right %.1f° up %.1f° down %.1f°. The panel's edges past it "
	            "(middle / farthest, negative is inside): left %+.1f° / %+.1f°, right %+.1f° / %+.1f°, "
	            "up %+.1f° / %+.1f°, down %+.1f° / %+.1f°",
	            view, -fov.angle_left * deg, fov.angle_right * deg, fov.angle_up * deg, -fov.angle_down * deg,
	            (fov.angle_left - mid_left) * deg, (fov.angle_left - far_left) * deg,
	            (mid_right - fov.angle_right) * deg, (far_right - fov.angle_right) * deg,
	            (mid_up - fov.angle_up) * deg, (far_up - fov.angle_up) * deg, (fov.angle_down - mid_down) * deg,
	            (fov.angle_down - far_down) * deg);
}

/*
 * A wider field of view than the driver's, by margin_deg on every side: the app renders a little more
 * than the panel shows. Where the compositor's timewarp turns the image for a head that moved since
 * the app rendered (more so when frames are reused at a low frame rate), and where the panel reaches
 * past the driver's field of view, the edge then shows the app's image and not black.
 *
 * The UV of ComputeDistortion is in the driver's view, it is moved into the wider one (uv_scale and
 * uv_offset, applied in HmdDevice::compute_distortion). The view's pixel size grows with the view in
 * tangent space, so the recommended render size keeps the same pixels per degree at the centre.
 */
static void
widen_fov(u_logging_level log_level, HmdDevice::Parts &parts, uint32_t view, float margin_deg)
{
	if (!(margin_deg > 0.0f)) {
		return;
	}

	xrt_fov &fov = parts.base.distortion.fov[view];
	const double m = (double)margin_deg * M_PI / 180.0;
	const double limit = 85.0 * M_PI / 180.0;

	const double tl = tan((double)fov.angle_left);
	const double tr = tan((double)fov.angle_right);
	const double tu = tan((double)fov.angle_up);
	const double td = tan((double)fov.angle_down);

	const double new_left = std::max((double)fov.angle_left - m, -limit);
	const double new_right = std::min((double)fov.angle_right + m, limit);
	const double new_up = std::min((double)fov.angle_up + m, limit);
	const double new_down = std::max((double)fov.angle_down - m, -limit);

	const double tl2 = tan(new_left);
	const double tr2 = tan(new_right);
	const double tu2 = tan(new_up);
	const double td2 = tan(new_down);

	// x = tl + u (tr - tl) = tl2 + u' (tr2 - tl2), y = tu - v (tu - td) = tu2 - v' (tu2 - td2).
	xrt_vec2 scale = {(float)((tr - tl) / (tr2 - tl2)), (float)((tu - td) / (tu2 - td2))};
	xrt_vec2 offset = {(float)((tl - tl2) / (tr2 - tl2)), (float)((tu2 - tu) / (tu2 - td2))};

	parts.uv_scale[view] = scale;
	parts.uv_offset[view] = offset;

	fov.angle_left = (float)new_left;
	fov.angle_right = (float)new_right;
	fov.angle_up = (float)new_up;
	fov.angle_down = (float)new_down;

	xrt_view &v = parts.base.views[view];
	uint32_t w = v.display.w_pixels;
	uint32_t h = v.display.h_pixels;
	v.display.w_pixels = (uint32_t)lround(w / scale.x);
	v.display.h_pixels = (uint32_t)lround(h / scale.y);

	U_LOG_IFL_I(log_level,
	            "View %u: field of view widened by %.1f° a side (LH_FOV_MARGIN_DEG), render size per 100%% "
	            "%ux%u -> %ux%u (%.0f%% of the pixels)",
	            view, (double)margin_deg, w, h, v.display.w_pixels, v.display.h_pixels,
	            100.0 * v.display.w_pixels * v.display.h_pixels / ((double)w * h));
}

/***** IVRServerDriverHost methods *****/

bool
Context::setup_hmd(const char *serial, vr::ITrackedDeviceServerDriver *driver)
{
	auto *hmd = new HmdDevice(DeviceBuilder{this->shared_from_this(), driver, serial, STEAM_INSTALL_DIR});

	{
		// Publish the device before activating it: the driver writes its properties and creates its
		// input components from within Activate, and those callbacks have to be able to find it.
		std::lock_guard lk(this->devices_mut);
		this->hmd = hmd;
	}

#define VERIFY(expr, msg)                                                                                              \
	if (!(expr)) {                                                                                                 \
		CTX_ERR("Activating HMD failed: %s", msg);                                                             \
		std::lock_guard lk(this->devices_mut);                                                                 \
		if (this->hmd == hmd) {                                                                                \
			this->hmd = nullptr;                                                                           \
		}                                                                                                      \
		delete hmd;                                                                                            \
		return false;                                                                                          \
	}
	// Never call into the driver with `devices_mut` held: it takes its own locks here, and calls back into
	// us (WritePropertyBatch, TrackedDevicePoseUpdated, ...) from its own threads while holding them.
	vr::EVRInitError err = driver->Activate(0);
	VERIFY(err == vr::VRInitError_None, std::to_string(err).c_str());

	auto *display = static_cast<vr::IVRDisplayComponent *>(driver->GetComponent(vr::IVRDisplayComponent_Version));
	VERIFY(display, "IVRDisplayComponent is null");
#undef VERIFY

	auto hmd_parts = std::make_unique<HmdDevice::Parts>();
	hmd_parts->base.view_count = 2;
	for (size_t idx = 0; idx < 2; ++idx) {
		vr::EVREye eye = (idx == 0) ? vr::Eye_Left : vr::Eye_Right;
		xrt_view &view = hmd_parts->base.views[idx];

		display->GetEyeOutputViewport(eye, &view.viewport.x_pixels, &view.viewport.y_pixels,
		                              &view.viewport.w_pixels, &view.viewport.h_pixels);

		view.display.w_pixels = view.viewport.w_pixels;
		view.display.h_pixels = view.viewport.h_pixels;
		view.rot = u_device_rotation_ident;
	}

	hmd_parts->base.screens[0].w_pixels =
	    hmd_parts->base.views[0].display.w_pixels + hmd_parts->base.views[1].display.w_pixels;
	hmd_parts->base.screens[0].h_pixels = hmd_parts->base.views[0].display.h_pixels;
	// nominal frame interval will be set when lighthouse gives us the display frequency
	// see HmdDevice::handle_property_write

	hmd_parts->base.blend_modes[0] = XRT_BLEND_MODE_OPAQUE;
	hmd_parts->base.blend_mode_count = 1;

	auto &distortion = hmd_parts->base.distortion;
	distortion.models = XRT_DISTORTION_MODEL_COMPUTE;
	distortion.preferred = XRT_DISTORTION_MODEL_COMPUTE;
	for (size_t idx = 0; idx < 2; ++idx) {
		xrt_fov &fov = distortion.fov[idx];
		float tan_left, tan_right, tan_top, tan_bottom;
		display->GetProjectionRaw((vr::EVREye)idx, &tan_left, &tan_right, &tan_top, &tan_bottom);
		fov.angle_left = atanf(tan_left);
		fov.angle_right = atanf(tan_right);
		fov.angle_up = atanf(tan_bottom);
		fov.angle_down = atanf(tan_top);

		log_panel_coverage(log_level, display, (uint32_t)idx, fov);

		// Those have a field of view and distortion of their own, not the driver's (the model number
		// that tells is written during Activate).
		if (hmd->variant != VIVE_VARIANT_PRO2 && hmd->variant != VIVE_VARIANT_PIMAX_P2) {
			widen_fov(log_level, *hmd_parts, (uint32_t)idx, debug_get_float_option_lh_fov_margin_deg());
		}
	}

	u_var_add_root(hmd, "SteamVR HMD Device", true);
	u_var_add_f32(hmd, &hmd->lh_ipd, "Lighthouse IPD");

	u_var_add_f32(hmd, &distortion.fov[0].angle_up, "View 0 FovAngleUp");
	u_var_add_f32(hmd, &distortion.fov[0].angle_down, "View 0 FovAngleDown");
	u_var_add_f32(hmd, &distortion.fov[0].angle_left, "View 0 FovAngleLeft");
	u_var_add_f32(hmd, &distortion.fov[0].angle_right, "View 0 FovAngleRight");

	u_var_add_f32(hmd, &distortion.fov[1].angle_up, "View 1 FovAngleUp");
	u_var_add_f32(hmd, &distortion.fov[1].angle_down, "View 1 FovAngleDown");
	u_var_add_f32(hmd, &distortion.fov[1].angle_left, "View 1 FovAngleLeft");
	u_var_add_f32(hmd, &distortion.fov[1].angle_right, "View 1 FovAngleRight");

	hmd_parts->display = display;
	hmd->set_hmd_parts(std::move(hmd_parts));

	return true;
}

bool
Context::setup_controller(const char *serial, vr::ITrackedDeviceServerDriver *driver)
{
	// Defer creation to the frame thread: TrackedDeviceAdded may be called
	// from the lighthouse driver's background threads, and activating there
	// would have the Activate() callbacks race the Update* callbacks that
	// RunFrame() triggers (see process_pending_additions).
	{
		std::lock_guard lk(pending_addition_mut);
		pending_additions.push_back({serial, driver});
	}

	// Handed to the frame thread: discovery stays open until it has activated the device.
	{
		std::lock_guard lk(this->devices_mut);
		this->devices_in_setup++;
	}

	return true;
}

void
Context::process_pending_additions()
{
	std::vector<PendingAddition> to_add;
	{
		std::lock_guard lk(pending_addition_mut);
		to_add.swap(pending_additions);
	}

	for (const PendingAddition &pa : to_add) {
		activate_pending(pa);

		{
			std::lock_guard lk(this->devices_mut);
			this->devices_in_setup--;
		}
		this->discover_cv.notify_all();
	}
}

namespace {
//! Is a USB device with this serial number on the bus?
bool
usb_serial_present(const char *serial)
{
	std::error_code ec;
	for (const auto &entry : std::filesystem::directory_iterator("/sys/bus/usb/devices", ec)) {
		FILE *f = fopen((entry.path() / "serial").c_str(), "r");
		if (f == nullptr) {
			continue;
		}
		char buf[128] = {0};
		const bool got = fgets(buf, sizeof(buf), f) != nullptr;
		fclose(f);
		if (!got) {
			continue;
		}
		buf[strcspn(buf, "\r\n")] = 0;
		if (std::strcmp(buf, serial) == 0) {
			return true;
		}
	}
	return false;
}

//! First line of a sysfs attribute file, empty if it can't be read.
std::string
read_sysfs_line(const std::filesystem::path &path)
{
	FILE *f = fopen(path.c_str(), "r");
	if (f == nullptr) {
		return {};
	}
	char buf[128] = {0};
	const bool got = fgets(buf, sizeof(buf), f) != nullptr;
	fclose(f);
	if (!got) {
		return {};
	}
	buf[strcspn(buf, "\r\n")] = 0;
	return buf;
}

/*!
 * Serials of the lighthouse receiver dongles on USB (28de:2102: the Watchman dongles of trackers and the
 * radios of hand controllers), sorted.
 */
std::vector<std::string>
usb_receiver_serials()
{
	std::vector<std::string> serials;
	std::error_code ec;
	for (const auto &entry : std::filesystem::directory_iterator("/sys/bus/usb/devices", ec)) {
		if (read_sysfs_line(entry.path() / "idVendor") != "28de" ||
		    read_sysfs_line(entry.path() / "idProduct") != "2102") {
			continue;
		}
		std::string serial = read_sysfs_line(entry.path() / "serial");
		if (!serial.empty()) {
			serials.push_back(std::move(serial));
		}
	}
	std::sort(serials.begin(), serials.end());
	serials.erase(std::unique(serials.begin(), serials.end()), serials.end());
	return serials;
}

std::string
join_serials(const std::vector<std::string> &serials)
{
	std::string out;
	for (const std::string &s : serials) {
		if (!out.empty()) {
			out += ", ";
		}
		out += s;
	}
	return out;
}
} // namespace

void
Context::note_dongles_opened()
{
	auto &d = this->dongle_recovery;
	d.opened = usb_receiver_serials();
	d.initialized = true;
	d.arrived.clear();
}

void
Context::recover_returned_dongles()
{
	using namespace std::chrono_literals;
	auto &d = this->dongle_recovery;
	const auto now = std::chrono::steady_clock::now();
	if (now < d.next_check) {
		return;
	}
	d.next_check = now + 1s;

	{
		std::lock_guard lk(this->devices_mut);
		if (this->in_setup || this->hotplug_closed) {
			return;
		}
	}
	// The HMD's own recovery reloads the driver once it is back, which opens the dongles as well.
	if (this->hmd_recovery.lost) {
		return;
	}

	const std::vector<std::string> present = usb_receiver_serials();
	if (!d.initialized) {
		d.opened = present;
		d.initialized = true;
		return;
	}

	// A dongle that dropped off USB is gone for the driver, even once it is back.
	std::vector<std::string> gone;
	std::set_difference(d.opened.begin(), d.opened.end(), present.begin(), present.end(),
	                    std::back_inserter(gone));
	if (!gone.empty()) {
		CTX_WARN("Receiver dongle(s) %s dropped off USB, reloading the lighthouse driver once back",
		         join_serials(gone).c_str());
		std::vector<std::string> still;
		std::set_intersection(d.opened.begin(), d.opened.end(), present.begin(), present.end(),
		                      std::back_inserter(still));
		d.opened = std::move(still);
	}

	std::vector<std::string> arrived;
	std::set_difference(present.begin(), present.end(), d.opened.begin(), d.opened.end(),
	                    std::back_inserter(arrived));
	if (arrived.empty()) {
		d.arrived.clear();
		return;
	}
	/*
	 * Reload only once the same dongles have been there for two checks in a row: a hub that resets
	 * brings its dongles back one by one over a few seconds, and they should all be up for one reload.
	 */
	if (arrived != d.arrived) {
		d.arrived = std::move(arrived);
		return;
	}

	CTX_INFO("Receiver dongle(s) %s on USB but not open, reloading the lighthouse driver",
	         join_serials(arrived).c_str());
	const bool ok = reload_lighthouse_driver();
	CTX_INFO("Lighthouse driver reload %s", ok ? "done" : "failed");
	if (!ok) {
		// Don't reload over and over: take the dongles as open, a later change tries again.
		d.opened = present;
		d.arrived.clear();
	}
	// Give the new instance time to open the dongles and add the devices before looking again.
	d.next_check = std::chrono::steady_clock::now() + 5s;
}

bool
Context::reload_lighthouse_driver()
{
	if (g_lh_lib == nullptr || providers.empty()) {
		return false;
	}

	// The driver stops its threads and destroys its device objects here.
	providers[0]->Cleanup();

	{
		std::lock_guard lk(this->devices_mut);
		if (this->hotplug_closed) {
			// Being torn down: the context destructor cleans the driver up once more, which it
			// tolerates, and nothing is activated again.
			return false;
		}
		/*
		 * Our devices stay, the driver's are gone: drop the pointers to them, and what the old
		 * instance stored on our devices. It reads some of that back, and with the previous universe
		 * still set on the HMD a new instance never finishes its bootstrap (poses stay "calibrating").
		 */
		if (this->hmd != nullptr) {
			this->hmd->set_driver(nullptr);
			this->hmd->set_display(nullptr);
			this->hmd->clear_properties_locked();
		}
		for (ControllerDevice *cd : this->controller) {
			if (cd != nullptr) {
				cd->set_driver(nullptr);
				cd->clear_properties_locked();
				cd->connected = false;
			}
		}
	}

	/*
	 * A real unload, not just Cleanup() + Init(): the driver keeps state in globals (it would not read
	 * its base station database again, nor report the base stations).
	 */
	dlclose(g_lh_lib);
	g_lh_lib = dlopen(g_lh_lib_path.c_str(), RTLD_LAZY);
	void *sym = g_lh_lib != nullptr ? dlsym(g_lh_lib, "HmdDriverFactory") : nullptr;
	vr::IServerTrackedDeviceProvider *provider = nullptr;
	if (sym != nullptr) {
		using HmdDriverFactory_t = void *(*)(const char *, int *);
		int ferr = 0;
		provider = static_cast<vr::IServerTrackedDeviceProvider *>(
		    reinterpret_cast<HmdDriverFactory_t>(sym)(vr::IServerTrackedDeviceProvider_Version, &ferr));
	}
	if (provider == nullptr) {
		CTX_ERR("Could not load the lighthouse driver again, tracking is gone until the service restarts");
		providers.erase(providers.begin());
		g_lh_lib = nullptr;
		return false;
	}
	providers[0] = provider;

	// The driver adds the devices it finds from within Init and from RunFrame, see TrackedDeviceAdded.
	note_dongles_opened();
	vr::EVRInitError err = provider->Init(this);
	if (err != vr::VRInitError_None) {
		CTX_ERR("Initialising the reloaded lighthouse driver failed: error %u", err);
		return false;
	}
	return true;
}

void
Context::recover_lost_hmd()
{
	using namespace std::chrono_literals;
	auto &r = this->hmd_recovery;
	const auto now = std::chrono::steady_clock::now();
	if (now < r.next_check) {
		return;
	}
	r.next_check = now + 500ms;

	char serial[XRT_DEVICE_NAME_LEN];
	bool connected = false;
	bool stuck = false;
	{
		std::lock_guard lk(this->devices_mut);
		if (this->hmd == nullptr || this->in_setup || this->hotplug_closed) {
			return;
		}
		std::strncpy(serial, this->hmd->serial, sizeof(serial));
		serial[sizeof(serial) - 1] = 0;

		connected = this->hmd->connected.load(std::memory_order_relaxed);
		if (connected) {
			if (r.lost) {
				CTX_INFO("HMD %s is connected again", serial);
			}
			r.lost = false;
			r.present_last_check = false;
			r.attempts = 0;

			const int result = this->hmd->tracking_result.load(std::memory_order_relaxed);
			const int64_t since_ns = this->hmd->tracking_result_since_ns.load(std::memory_order_relaxed);
			const int64_t now_ns = os_monotonic_get_ns();
			if (result == vr::TrackingResult_Running_OK) {
				r.stuck_reloads = 0;
			}
			/*
			 * Connected and seeing base stations, but the driver does not finish its bootstrap:
			 * that happens now and then, after a reload and at startup, and a fresh driver
			 * instance gets another go at it. This state only exists before the first lock (a
			 * tracked HMD that loses sight reports "out of range" instead), so keep trying, a
			 * little less often after the first few.
			 */
			const int64_t limit_s = debug_get_num_option_lh_hmd_stuck_reload_s();
			const int64_t wait_s = r.stuck_reloads < 6 ? limit_s : std::max<int64_t>(limit_s, 30);
			stuck = limit_s > 0 && result == vr::TrackingResult_Calibrating_InProgress && since_ns != 0 &&
			        now_ns - since_ns > wait_s * (int64_t)U_TIME_1S_IN_NS;
			if (stuck) {
				r.stuck_reloads++;
				// Restart the clock, the new instance needs time to get anywhere.
				this->hmd->tracking_result_since_ns.store(now_ns, std::memory_order_relaxed);
			}
		}
	}

	if (connected) {
		if (stuck) {
			CTX_WARN("HMD %s has been calibrating for too long, reloading the lighthouse driver (try %d)",
			         serial, r.stuck_reloads);
			const bool ok = reload_lighthouse_driver();
			CTX_INFO("Lighthouse driver reload %s", ok ? "done" : "failed");
		}
		return;
	}

	if (!r.lost) {
		// The driver gave up on the HMD (USB error). It never opens a device again by itself.
		r.lost = true;
		r.present_last_check = false;
		r.stuck_reloads = 0;
		CTX_WARN("HMD %s disconnected, reloading the lighthouse driver once it is back on USB", serial);
		r.next_check = now + 1s;
		return;
	}

	// Wait until the device has been there for two checks in a row, so all its interfaces are up.
	const bool present = usb_serial_present(serial);
	if (!present || !r.present_last_check) {
		r.present_last_check = present;
		r.next_check = now + 1s;
		return;
	}

	r.attempts++;
	CTX_INFO("HMD %s is back on USB, reloading the lighthouse driver (attempt %d)", serial, r.attempts);
	const bool ok = reload_lighthouse_driver();
	CTX_INFO("Lighthouse driver reload %s", ok ? "done" : "failed");

	// A successful reload makes the driver add the HMD again right away, which marks it connected.
	// Otherwise try again, less and less often.
	r.present_last_check = false;
	r.next_check = std::chrono::steady_clock::now() + std::chrono::seconds(std::min(5 * r.attempts, 30));
}

void
Context::process_power_off_requests()
{
	if (!this->power_off_pending.exchange(false)) {
		return;
	}

	struct Request
	{
		vr::ITrackedDeviceServerDriver *driver;
		std::string serial;
	};
	std::vector<Request> requests;
	{
		std::lock_guard lk(this->devices_mut);
		for (ControllerDevice *dev : this->controller) {
			if (dev == nullptr || !dev->power_off_requested.exchange(false)) {
				continue;
			}
			// No driver object while the device has not come back after a driver reload.
			vr::ITrackedDeviceServerDriver *driver = dev->get_driver();
			if (driver == nullptr || !dev->connected.load(std::memory_order_relaxed)) {
				CTX_INFO("Asked to turn off %s, which is off already", dev->serial);
				continue;
			}
			requests.push_back({driver, dev->serial});
		}
	}

	// Never call into the driver with `devices_mut` held, see setup_hmd. The driver objects stay until
	// the driver is reloaded, which only this thread does.
	for (const Request &r : requests) {
		CTX_INFO("Turning off %s", r.serial.c_str());
		r.driver->EnterStandby();
	}
}

void
Context::run_debug_command()
{
	static int tick = 0;
	if (++tick % 50 != 0) {
		return; // twice a second
	}
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (rt == nullptr) {
		return;
	}
	std::string path = std::string(rt) + "/monado-lh-debug-cmd";
	FILE *f = fopen(path.c_str(), "r");
	if (f == nullptr) {
		return;
	}
	char cmd[64] = {0};
	int n = fscanf(f, "%63s", cmd);
	fclose(f);
	remove(path.c_str());
	if (n < 1) {
		return;
	}
	if (std::strcmp(cmd, "screenshot") == 0) {
		CTX_INFO("debug command: requesting a screenshot");
		u_screenshot_request();
	} else if (std::strcmp(cmd, "reload") == 0) {
		CTX_INFO("debug command: reloading the lighthouse driver");
		const bool ok = reload_lighthouse_driver();
		CTX_INFO("debug command: reload %s", ok ? "done" : "failed");
	} else {
		CTX_WARN("debug command: unknown command '%s'", cmd);
	}
}

void
Context::reactivate_hmd(const PendingAddition &pa)
{
	HmdDevice *hmd = nullptr;

	{
		std::lock_guard lk(this->devices_mut);

		hmd = this->hmd;
		if (hmd == nullptr || hotplug_closed || std::strcmp(hmd->serial, pa.serial.c_str()) != 0) {
			CTX_INFO("Not reactivating HMD %s, it is gone or the system is being torn down",
			         pa.serial.c_str());
			return;
		}
		hmd->set_driver(pa.driver);
	}

	// Never call into the driver with `devices_mut` held, see setup_hmd. The driver writes the HMD's
	// properties and creates its input components again from within Activate: both land on the device
	// we already published, which keeps its inputs (see HmdDevice::set_hmd_class).
	vr::EVRInitError err = pa.driver->Activate(0);
	if (err != vr::VRInitError_None) {
		CTX_ERR("Reactivating HMD %s failed: error %u", pa.serial.c_str(), err);
		return;
	}

	// The display component belongs to the driver's device object, which may be a new one.
	auto *display =
	    static_cast<vr::IVRDisplayComponent *>(pa.driver->GetComponent(vr::IVRDisplayComponent_Version));
	if (display != nullptr) {
		hmd->set_display(display);
	} else {
		CTX_WARN("Reactivated HMD %s has no IVRDisplayComponent, keeping the previous one", pa.serial.c_str());
	}

	hmd->connected = true;
	CTX_INFO("HMD %s reactivated", pa.serial.c_str());
}

void
Context::activate_pending(const PendingAddition &pa)
{
	if (pa.hmd_readd) {
		reactivate_hmd(pa);
		return;
	}

	size_t device_idx = 0;
	ControllerDevice *device = nullptr;
	bool readded = false;

	{
		std::lock_guard lk(this->devices_mut);

		// Re-add of a known device (e.g. dongle reconnect): reuse its slot.
		for (; device_idx < MAX_CONTROLLERS; ++device_idx) {
			if (controller[device_idx] &&
			    std::strcmp(controller[device_idx]->serial, pa.serial.c_str()) == 0) {
				break;
			}
		}

		if (device_idx != MAX_CONTROLLERS) {
			CTX_INFO("Device %s re-added, reactivating at slot %zu", pa.serial.c_str(), device_idx);
			device = controller[device_idx];
			device->set_driver(pa.driver);
			readded = true;
		} else if (hotplug_closed) {
			CTX_INFO("Not creating device %s, the system is being torn down", pa.serial.c_str());
			return;
		} else {
			// Find the first available slot for a new controller
			for (device_idx = 0; device_idx < MAX_CONTROLLERS; ++device_idx) {
				if (!controller[device_idx])
					break;
			}

			// Check if we've exceeded the maximum number of controllers
			if (device_idx == MAX_CONTROLLERS) {
				CTX_WARN("Attempted to activate more than %zu controllers - this is unsupported",
				         MAX_CONTROLLERS);
				return;
			}

			// Create the new controller and claim its slot before activating it: the driver writes
			// its properties and creates its input components from within Activate, and those
			// callbacks have to be able to find it.
			device =
			    new ControllerDevice(device_idx + 1, DeviceBuilder{this->shared_from_this(), pa.driver,
			                                                       pa.serial.c_str(), STEAM_INSTALL_DIR});
			controller[device_idx] = device;
		}
	}

	// Never call into the driver with `devices_mut` held: it takes its own locks here, and calls back into
	// us (WritePropertyBatch, TrackedDevicePoseUpdated, ...) from its own threads while holding them.
	vr::EVRInitError err = pa.driver->Activate(device_idx + 1);

	if (readded) {
		if (err != vr::VRInitError_None) {
			CTX_ERR("Reactivating controller %s failed: error %u", pa.serial.c_str(), err);
			return;
		}
		device->connected = true;
		return;
	}

	if (err != vr::VRInitError_None) {
		// Published all the same, like a device that fails during boot: it is
		// torn down with the system, and a later re-add revives it in place.
		// Until then it reports disconnected and never gets a role.
		CTX_ERR("Activating controller %s failed: error %u", pa.serial.c_str(), err);
		device->connected = false;
	}

	// Until steamvr_lh_create_devices has assembled the system it picks the
	// device up from controller[]; after that this is a hotplug and we publish
	// it ourselves.
	std::lock_guard lk(this->devices_mut);
	if (xsysd != nullptr) {
		CTX_INFO("Hotplugged device %s at slot %zu", pa.serial.c_str(), device_idx);
		append_to_xsysd_locked(device);
	} else if (!in_setup) {
		// Setup is over but the builder has not installed its callback yet (or is tearing down):
		// published from steamvr_lh_set_device_added_callback.
		unpublished.push_back(device);
	}
}

void
Context::wait_for_discover()
{
	std::unique_lock lk(this->devices_mut);

	this->discover_end_time =
	    std::chrono::steady_clock::now() + std::chrono::milliseconds(debug_get_num_option_lh_discover_wait_ms());

	while (true) {
		if (std::chrono::steady_clock::now() < this->discover_end_time) {
			this->discover_cv.wait_until(lk, this->discover_end_time);
			continue;
		}

		// The window is not over while a device we already know about is still being activated.
		if (this->devices_in_setup == 0)
			break;

		this->discover_cv.wait(lk, [this] { return this->devices_in_setup == 0; });
	}
}

void
Context::append_to_xsysd_locked(struct xrt_device *xdev)
{
	uint32_t count = xsysd->static_xdev_count;
	for (uint32_t i = 0; i < count; i++) {
		if (xsysd->static_xdevs[i] == xdev) {
			return; // Already published by steamvr_lh_create_devices.
		}
	}
	if (count >= XRT_SYSTEM_MAX_DEVICES) {
		CTX_WARN("Out of device slots, not exposing %s", xdev->str);
		return;
	}

	// Let the owner add the device to the space overseer first, so poses
	// can be located as soon as the device is visible.
	if (device_added_cb != nullptr) {
		device_added_cb(xdev, device_added_ud);
	}

	// Fill the slot, then publish it: IPC per-client threads read the
	// count before the slots, so they never see an empty published slot.
	xsysd->static_xdevs[count] = xdev;
	__atomic_store_n(&xsysd->static_xdev_count, count + 1, __ATOMIC_RELEASE);
}

void
Context::extend_discover()
{
	// Only ever push the deadline out - a device showing up must not cut `LH_DISCOVER_WAIT_MS` short.
	this->discover_end_time =
	    std::max(this->discover_end_time, std::chrono::steady_clock::now() + std::chrono::milliseconds(2000));
	this->discover_cv.notify_all();
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool
Context::TrackedDeviceAdded(const char *pchDeviceSerialNumber,
                            vr::ETrackedDeviceClass eDeviceClass,
                            vr::ITrackedDeviceServerDriver *pDriver)
{
	bool hmd_readd = false;

	{
		std::lock_guard lk(this->devices_mut);

		if (this->in_setup) {
			// Boot: keep the discovery window open a little longer for every
			// device that shows up, so late controllers still make the cut.
			this->extend_discover();
		} else if (eDeviceClass == vr::TrackedDeviceClass_HMD) {
			// The HMD we started with can come back (its USB dropped and re-enumerated): it is
			// activated again in place. A new HMD can't be taken in: setup_hmd would replace `hmd`
			// with a device that is never published, leaving the one the compositor uses without
			// poses.
			if (this->hmd == nullptr || this->hotplug_closed ||
			    std::strcmp(this->hmd->serial, pchDeviceSerialNumber) != 0) {
				CTX_WARN("Ignoring HMD %s added after setup, only the HMD present at startup can "
				         "come back",
				         pchDeviceSerialNumber);
				return false;
			}
			hmd_readd = true;
		}
		// Unlike upstream, devices appearing after setup are welcome: the frame
		// thread creates them and publishes them to xrt_system_devices itself
		// (see process_pending_additions).

		// The setup below runs without `devices_mut` held, and publishes the device before the driver has
		// finished activating it - keep discovery from ending in the middle of that.
		this->devices_in_setup++;
	}

	if (hmd_readd) {
		// Handed to the frame thread like a controller (see setup_controller), which also gives
		// `devices_in_setup` back once it has activated the device.
		CTX_INFO("HMD %s re-added, reactivating", pchDeviceSerialNumber);
		reactivate_hmd({pchDeviceSerialNumber, pDriver, true});
		{
			std::lock_guard lk(this->devices_mut);
			this->devices_in_setup--;
		}
		this->discover_cv.notify_all();
		return true;
	}

	bool added = false;

	CTX_INFO("New device added: %s", pchDeviceSerialNumber);
	switch (eDeviceClass) {
	case vr::TrackedDeviceClass_HMD: {
		CTX_INFO("Found lighthouse HMD: %s", pchDeviceSerialNumber);
		added = setup_hmd(pchDeviceSerialNumber, pDriver);
		break;
	}
	case vr::TrackedDeviceClass_Controller: {
		CTX_INFO("Found lighthouse controller: %s", pchDeviceSerialNumber);
		added = setup_controller(pchDeviceSerialNumber, pDriver);
		break;
	}
	case vr::TrackedDeviceClass_TrackingReference: {
		CTX_INFO("Found lighthouse base station: %s", pchDeviceSerialNumber);
		break;
	}
	case vr::TrackedDeviceClass_GenericTracker: {
		CTX_INFO("Found lighthouse tracker: %s", pchDeviceSerialNumber);
		added = setup_controller(pchDeviceSerialNumber, pDriver);
		break;
	}
	default: {
		CTX_WARN("Attempted to add unsupported device class: %u", eDeviceClass);
		break;
	}
	}

	{
		std::lock_guard lk(this->devices_mut);
		this->devices_in_setup--;
	}
	this->discover_cv.notify_all();

	return added;
}

void
Context::TrackedDevicePoseUpdated(uint32_t unWhichDevice, const vr::DriverPose_t &newPose, uint32_t unPoseStructSize)
{
	assert(sizeof(newPose) == unPoseStructSize);

	// Check for valid device index, allowing for the HMD plus up to MAX_CONTROLLERS controllers
	if (unWhichDevice > MAX_CONTROLLERS)
		return;

	Device *dev = nullptr;

	std::lock_guard lk(this->devices_mut);

	// If unWhichDevice is 0, it refers to the HMD; otherwise, it refers to one of the controllers
	if (unWhichDevice == 0) {
		dev = static_cast<Device *>(this->hmd);
	} else {
		// unWhichDevice - 1 will give the index into the controller array
		dev = static_cast<Device *>(this->controller[unWhichDevice - 1]);
	}

	// The slot is empty: Monado destroyed the device, or the frame thread has
	// not created a hotplugged one yet (the driver's threads can send poses
	// for it before that).
	if (dev == nullptr) {
		return;
	}

	dev->update_pose(newPose);
}

void
Context::VsyncEvent(double vsyncTimeOffsetSeconds)
{}

void
Context::add_event_locked(vr::VREvent_t event)
{
	this->events.emplace_back(std::chrono::steady_clock::now(), event);
	this->frame_thread_event.try_acquire();
	this->frame_thread_event.release();
}

void
Context::VendorSpecificEvent(uint32_t unWhichDevice,
                             vr::EVREventType eventType,
                             const vr::VREvent_Data_t &eventData,
                             double eventTimeOffset)
{
	if (debug_get_bool_option_lh_log_copy()) {
		// The first few of each kind, for the service log file.
		static std::atomic<int> counts[256];
		int c = ++counts[static_cast<uint32_t>(eventType) & 255];
		if (c <= 5) {
			char buf[96];
			std::snprintf(buf, sizeof(buf), "[steamvr_lh] VendorSpecificEvent device=%u type=%u (#%d)",
			              unWhichDevice, static_cast<uint32_t>(eventType), c);
			u_log_copy_line(buf);
		}
	}
	std::lock_guard lk(event_queue_mut);
	this->add_event_locked({
	    .eventType = static_cast<uint32_t>(eventType),
	    .trackedDeviceIndex = unWhichDevice,
	    .eventAgeSeconds = {},
	    .data = eventData,
	});
}

bool
Context::IsExiting()
{
	return false;
}

size_t
Context::add_haptic_event(vr::VREvent_HapticVibration_t event, const size_t old_event_handle)
{
	vr::VREvent_t e;
	e.eventType = vr::EVREventType::VREvent_Input_HapticVibration;
	e.trackedDeviceIndex = event.containerHandle - 1;
	vr::VREvent_Data_t d;
	d.hapticVibration = event;
	e.data = d;

	std::unique_lock lk(event_queue_mut);
	while (events.size() >= 120) { // avoid unbounded allocation if misbehaving apps send too many events at once
		event_popped.wait(lk);
	}
	const size_t old_event_index = old_event_handle - events_tail;
	if (old_event_index < size_t(events.size())) {
		vr::VREvent_t *const old_event = &events[old_event_index].inner;
		if (old_event->eventType == e.eventType &&
		    old_event->data.hapticVibration.containerHandle == e.data.hapticVibration.containerHandle &&
		    old_event->data.hapticVibration.componentHandle == e.data.hapticVibration.componentHandle) {
			old_event->eventType = vr::EVREventType::VREvent_None;
		}
	}
	this->add_event_locked(e);
	return events_tail + events.size() - 1;
}

bool
Context::PollNextEvent(vr::VREvent_t *pEvent, uint32_t uncbVREvent)
{
	std::lock_guard lk(event_queue_mut);
	while (!events.empty()) {
		assert(sizeof(vr::VREvent_t) == uncbVREvent);
		Event e = events.front();
		events.pop_front();
		++events_tail;
		if (e.inner.eventType == vr::EVREventType::VREvent_None) {
			continue;
		}
		event_popped.notify_all();
		*pEvent = e.inner;
		using float_sec = std::chrono::duration<float>;
		float_sec event_age = std::chrono::steady_clock::now() - e.insert_time;
		pEvent->eventAgeSeconds = event_age.count();
		return true;
	}
	return false;
}

void
Context::GetRawTrackedDevicePoses(float fPredictedSecondsFromNow,
                                  vr::TrackedDevicePose_t *pTrackedDevicePoseArray,
                                  uint32_t unTrackedDevicePoseArrayCount)
{
	// This is the bare minimum required for SlimeVR's HMD feedback to work
	if (unTrackedDevicePoseArrayCount != 10 || this->hmd == nullptr)
		return;
	const int64_t time = os_monotonic_get_ns();
	xrt_space_relation head = {};
	xrt_device_get_tracked_pose(this->hmd, XRT_INPUT_GENERIC_HEAD_POSE, time, &head);
	xrt_matrix_3x3 rot = {};
	math_matrix_3x3_from_quat(&head.pose.orientation, &rot);
	pTrackedDevicePoseArray[0].mDeviceToAbsoluteTracking = {{
	    {rot.v[0], rot.v[3], rot.v[6], head.pose.position.x},
	    {rot.v[1], rot.v[4], rot.v[7], head.pose.position.y},
	    {rot.v[2], rot.v[5], rot.v[8], head.pose.position.z},
	}};
}

void
Context::RequestRestart(const char *pchLocalizedReason,
                        const char *pchExecutableToStart,
                        const char *pchArguments,
                        const char *pchWorkingDirectory)
{}

uint32_t
Context::GetFrameTimings(vr::Compositor_FrameTiming *pTiming, uint32_t nFrames)
{
	return 0;
}

void
Context::SetDisplayEyeToHead(uint32_t unWhichDevice,
                             const vr::HmdMatrix34_t &eyeToHeadLeft,
                             const vr::HmdMatrix34_t &eyeToHeadRight)
{
	hmd->SetDisplayEyeToHead(unWhichDevice, eyeToHeadLeft, eyeToHeadRight);
}

void
Context::SetDisplayProjectionRaw(uint32_t unWhichDevice, const vr::HmdRect2_t &eyeLeft, const vr::HmdRect2_t &eyeRight)
{}

void
Context::SetRecommendedRenderTargetSize(uint32_t unWhichDevice, uint32_t nWidth, uint32_t nHeight)
{}

/***** IVRDriverInput methods *****/


vr::EVRInputError
Context::create_component_common(vr::PropertyContainerHandle_t container,
                                 const char *name,
                                 vr::VRInputComponentHandle_t *pHandle)
{
	*pHandle = vr::k_ulInvalidInputComponentHandle;

	std::lock_guard lk(this->devices_mut);
	Device *device = prop_container_to_device(container);
	if (!device) {
		return vr::VRInputError_InvalidHandle;
	}

	if (xrt_input *input = device->get_input_from_name(name); input) {
		CTX_DEBUG("creating component %s for %p", name, (void *)device);
		vr::VRInputComponentHandle_t handle = device->new_input_handle_locked();
		this->input.handle_to_input[handle] = input;
		this->input.handle_to_device[handle] = device;
		*pHandle = handle;
	}

	return vr::VRInputError_None;
}

xrt_input *
Context::update_component_common_locked(vr::VRInputComponentHandle_t handle, double offset)
{
	xrt_input *input{nullptr};

	if (handle != vr::k_ulInvalidInputComponentHandle) {
		// A destroyed device's handles are gone from the table, haptic handles map to no input.
		auto it = this->input.handle_to_input.find(handle);
		if (it == this->input.handle_to_input.end() || it->second == nullptr) {
			return nullptr;
		}
		input = it->second;
		input->active = true;
		input->timestamp = os_monotonic_get_ns() + time_s_to_ns(offset);
	}

	return input;
}

vr::EVRInputError
Context::CreateBooleanComponent(vr::PropertyContainerHandle_t ulContainer,
                                const char *pchName,
                                vr::VRInputComponentHandle_t *pHandle)
{
	return create_component_common(ulContainer, pchName, pHandle);
}

// True if this device's analog trigger is currently pulled (or fully clicked).
static bool
device_trigger_held(const xrt_device *dev)
{
	bool held = false;
	for (uint32_t i = 0; i < dev->input_count; i++) {
		const xrt_input *in = &dev->inputs[i];
		if (in->name == XRT_INPUT_INDEX_TRIGGER_VALUE && in->value.vec1.x >= 0.5f) {
			held = true;
		}
		if (in->name == XRT_INPUT_INDEX_TRIGGER_CLICK && in->value.boolean) {
			held = true;
		}
	}
	return held;
}

/*
 * Screenshot chord, like SteamVR: trigger + system button on a hand controller, in either order. The
 * system press is held back for a moment so it can go to the screenshot instead of the apps (WayVR opens
 * on it): a press with the trigger already held is a screenshot right away, one followed by the trigger
 * within the window too, and only a press that stays alone is passed on, that much later.
 */
static constexpr int64_t SYSTEM_CHORD_WINDOW_NS = 100 * (int64_t)U_TIME_1MS_IN_NS;
//! How long a press that was passed on after the button was already up stays down.
static constexpr int64_t SYSTEM_TAP_HOLD_NS = 50 * (int64_t)U_TIME_1MS_IN_NS;

void
Context::handle_system_button_locked(Device *dev, xrt_input *input, bool down)
{
	auto &sb = dev->system_button;
	sb.input = input;
	if (down == sb.down) {
		return;
	}
	sb.down = down;

	const int64_t now_ns = os_monotonic_get_ns();
	if (down) {
		if (device_trigger_held(dev)) {
			CTX_INFO("Screenshot requested (trigger + system on %s)", dev->serial);
			u_screenshot_request();
			sb.swallowed = true;
			sb.pending_since_ns = 0;
		} else {
			sb.pending_since_ns = now_ns;
		}
		return;
	}

	if (sb.swallowed) {
		// The whole press belonged to the screenshot.
		sb.swallowed = false;
	} else if (sb.pending_since_ns != 0) {
		// A tap shorter than the window: pass it on now, as a short press.
		sb.pending_since_ns = 0;
		input->value.boolean = true;
		sb.release_at_ns = now_ns + SYSTEM_TAP_HOLD_NS;
	} else {
		input->value.boolean = false;
		sb.release_at_ns = 0;
	}
}

void
Context::process_system_buttons()
{
	std::lock_guard lk(this->devices_mut);

	const int64_t now_ns = os_monotonic_get_ns();
	for (ControllerDevice *dev : this->controller) {
		if (dev == nullptr || dev->system_button.input == nullptr) {
			continue;
		}
		auto &sb = dev->system_button;

		if (sb.pending_since_ns != 0) {
			if (device_trigger_held(dev)) {
				CTX_INFO("Screenshot requested (system + trigger on %s)", dev->serial);
				u_screenshot_request();
				sb.swallowed = true;
				sb.pending_since_ns = 0;
			} else if (now_ns - sb.pending_since_ns >= SYSTEM_CHORD_WINDOW_NS) {
				sb.pending_since_ns = 0;
				sb.input->value.boolean = true;
				sb.input->timestamp = now_ns;
			}
		}

		if (sb.release_at_ns != 0 && now_ns >= sb.release_at_ns) {
			sb.release_at_ns = 0;
			// Unless the button went down again and that press has been passed on already.
			const bool passed_on_again = sb.down && sb.pending_since_ns == 0 && !sb.swallowed;
			if (!passed_on_again) {
				sb.input->value.boolean = false;
				sb.input->timestamp = now_ns;
			}
		}
	}
}

vr::EVRInputError
Context::UpdateBooleanComponent(vr::VRInputComponentHandle_t ulComponent, bool bNewValue, double fTimeOffset)
{
	std::lock_guard lk(this->devices_mut);
	xrt_input *input = update_component_common_locked(ulComponent, fTimeOffset);
	if (input) {
		bool is_system = input->name == XRT_INPUT_INDEX_SYSTEM_CLICK || //
		                 input->name == XRT_INPUT_VIVE_SYSTEM_CLICK;
		Device *dev = nullptr;
		if (is_system && debug_get_bool_option_lh_screenshot_chord()) {
			if (auto it = this->input.handle_to_device.find(ulComponent);
			    it != this->input.handle_to_device.end()) {
				dev = it->second;
			}
		}
		bool is_hand = dev != nullptr && (dev->device_type == XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER ||
		                                  dev->device_type == XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER);
		if (is_hand) {
			handle_system_button_locked(dev, input, bNewValue);
		} else {
			input->value.boolean = bNewValue;
		}
	}
	return vr::VRInputError_None;
}

vr::EVRInputError
Context::CreateScalarComponent(vr::PropertyContainerHandle_t ulContainer,
                               const char *pchName,
                               vr::VRInputComponentHandle_t *pHandle,
                               vr::EVRScalarType eType,
                               vr::EVRScalarUnits eUnits)
{
	std::string_view name{pchName};
	// Lighthouse gives thumbsticks/trackpads as x/y components,
	// we need to combine them for Monado
	auto end = name.back();
	auto second_last = name.at(name.size() - 2);
	if (second_last == '/' && (end == 'x' || end == 'y')) {
		std::lock_guard lk(this->devices_mut);

		Device *device = this->prop_container_to_device(ulContainer);
		if (!device) {
			return vr::VRInputError_InvalidHandle;
		}

		bool x = end == 'x';
		name.remove_suffix(2);
		std::string n(name);
		xrt_input *input = device->get_input_from_name(n);
		if (!input) {
			return vr::VRInputError_None;
		}

		// Create the component mapping if it hasn't been created yet
		Vec2Components *components =
		    this->input.vec2_input_to_components.try_emplace(input, new Vec2Components).first->second.get();

		vr::VRInputComponentHandle_t new_handle = device->new_input_handle_locked();
		if (x)
			components->x = new_handle;
		else
			components->y = new_handle;

		this->input.handle_to_input[new_handle] = input;
		*pHandle = new_handle;
		return vr::VRInputError_None;
	}
	return create_component_common(ulContainer, pchName, pHandle);
}

static struct xrt_vec2
applyDeadzone(struct xrt_vec2 input)
{
	static const float deadzone = [] {
		float raw = debug_get_float_option_lh_stick_deadzone();
		// we apply deadzone to the input's absolute value; valid range is 0..1
		float clamped = CLAMP(raw, 0.0f, 0.99f);
		if (raw != clamped) {
			U_LOG_W("LH_STICK_DEADZONE value of %.2f falls outside of expected range 0..1 - clamp to %.2f",
			        raw, clamped);
		}
		return clamped;
	}();

	if (input.x * input.x + input.y * input.y <= deadzone * deadzone) {
		input.x = 0.0f;
		input.y = 0.0f;
	}

	return input;
}

vr::EVRInputError
Context::UpdateScalarComponent(vr::VRInputComponentHandle_t ulComponent, float fNewValue, double fTimeOffset)
{
	std::lock_guard lk(this->devices_mut);

	auto h = this->input.handle_to_input.find(ulComponent);
	if (h != this->input.handle_to_input.end() && h->second) {
		xrt_input *input = update_component_common_locked(ulComponent, fTimeOffset);
		if (XRT_GET_INPUT_TYPE(input->name) == XRT_INPUT_TYPE_VEC2_MINUS_ONE_TO_ONE) {
			std::unique_ptr<Vec2Components> &components = this->input.vec2_input_to_components.at(input);
			if (components->x == ulComponent) {
				input->value.vec2.x = fNewValue;
			} else if (components->y == ulComponent) {
				input->value.vec2.y = fNewValue;
			} else {
				CTX_WARN("Attempted to update component with handle %" PRIu64
				         " but it was neither the x nor y "
				         "component of its associated input",
				         ulComponent);
			}
			input->value.vec2 = applyDeadzone(input->value.vec2);

		} else {
			input->value.vec1.x = fNewValue;
		}
	}

	return vr::VRInputError_None;
}

vr::EVRInputError
Context::CreateHapticComponent(vr::PropertyContainerHandle_t ulContainer,
                               const char *pchName,
                               vr::VRInputComponentHandle_t *pHandle)
{
	*pHandle = vr::k_ulInvalidInputComponentHandle;

	std::lock_guard lk(this->devices_mut);
	Device *d = prop_container_to_device(ulContainer);
	if (!d) {
		return vr::VRInputError_InvalidHandle;
	}

	// Assuming HMDs won't have haptics.
	// Maybe a wrong assumption.
	if (d == hmd) {
		CTX_WARN("Didn't expect HMD with haptics.");
		return vr::VRInputError_InvalidHandle;
	}

	auto *device = static_cast<ControllerDevice *>(d);
	vr::VRInputComponentHandle_t handle = device->new_input_handle_locked();
	this->input.handle_to_input[handle] = nullptr;
	device->set_haptic_handle(handle);
	*pHandle = handle;

	return vr::VRInputError_None;
}

vr::EVRInputError
Context::CreateSkeletonComponent(vr::PropertyContainerHandle_t ulContainer,
                                 const char *pchName,
                                 const char *pchSkeletonPath,
                                 const char *pchBasePosePath,
                                 vr::EVRSkeletalTrackingLevel eSkeletalTrackingLevel,
                                 const vr::VRBoneTransform_t *pGripLimitTransforms,
                                 uint32_t unGripLimitTransformCount,
                                 vr::VRInputComponentHandle_t *pHandle)
{
	std::string_view path(pchSkeletonPath); // should be /skeleton/hand/left or /skeleton/hand/right
	std::string_view skeleton_pfx("/skeleton/hand/");
	if (!path.starts_with(skeleton_pfx)) {
		CTX_ERR("Got invalid skeleton path: %s", std::string(path).c_str());
		return vr::VRInputError_InvalidSkeleton;
	}

	if (auto ret = create_component_common(ulContainer, pchSkeletonPath, pHandle); ret != vr::VRInputError_None) {
		return ret;
	}

	std::lock_guard lk(this->devices_mut);

	auto *device = static_cast<ControllerDevice *>(prop_container_to_device(ulContainer));
	path.remove_prefix(skeleton_pfx.size());
	xrt_hand hand;
	if (path == "left") {
		hand = XRT_HAND_LEFT;
	} else if (path == "right") {
		hand = XRT_HAND_RIGHT;
	} else {
		CTX_ERR("Got invalid skeleton path suffix: %s", std::string(path).c_str());
		return vr::VRInputError_InvalidSkeleton;
	}

	device->set_skeleton(std::span(pGripLimitTransforms, unGripLimitTransformCount), hand,
	                     eSkeletalTrackingLevel == vr::VRSkeletalTracking_Estimated, pchSkeletonPath);
	this->input.skeleton_to_controller[*pHandle] = device;

	return vr::VRInputError_None;
}

vr::EVRInputError
Context::UpdateSkeletonComponent(vr::VRInputComponentHandle_t ulComponent,
                                 vr::EVRSkeletalMotionRange eMotionRange,
                                 const vr::VRBoneTransform_t *pTransforms,
                                 uint32_t unTransformCount)
{
	if (eMotionRange != vr::VRSkeletalMotionRange_WithoutController) {
		return vr::VRInputError_None;
	}

	std::lock_guard lk(this->devices_mut);
	if (!update_component_common_locked(ulComponent, 0)) {
		return vr::VRInputError_InvalidHandle;
	}

	auto *device = this->input.skeleton_to_controller[ulComponent];
	if (!device) {
		CTX_ERR("Got unknown component handle %" PRIu64, ulComponent);
		return vr::VRInputError_InvalidHandle;
	}

	device->update_skeleton_transforms(std::span(pTransforms, unTransformCount));

	return vr::VRInputError_None;
}

vr::EVRInputError
Context::CreatePoseComponent(vr::PropertyContainerHandle_t ulContainer,
                             const char *pchName,
                             vr::VRInputComponentHandle_t *pHandle)
{
	return vr::VRInputError_None;
}

vr::EVRInputError
Context::UpdatePoseComponent(vr::VRInputComponentHandle_t ulComponent,
                             const vr::HmdMatrix34_t *pMatPoseOffset,
                             double fTimeOffset)
{
	return vr::VRInputError_None;
}

vr::EVRInputError
Context::CreateEyeTrackingComponent(vr::PropertyContainerHandle_t ulContainer,
                                    const char *pchName,
                                    vr::VRInputComponentHandle_t *pHandle)
{
	return vr::VRInputError_None;
}

vr::EVRInputError
Context::UpdateEyeTrackingComponent(vr::VRInputComponentHandle_t ulComponent,
                                    const vr::VREyeTrackingData_t *pEyeTrackingData,
                                    double fTimeOffset)
{
	return vr::VRInputError_None;
}

/***** IVRProperties methods *****/

vr::ETrackedPropertyError
Context::ReadPropertyBatch(vr::PropertyContainerHandle_t ulContainerHandle,
                           vr::PropertyRead_t *pBatch,
                           uint32_t unBatchEntryCount)
{
	std::lock_guard lk(this->devices_mut);

	Device *device = prop_container_to_device(ulContainerHandle);
	if (!device)
		return vr::TrackedProp_InvalidContainer;
	if (!pBatch)
		return vr::TrackedProp_InvalidOperation; // not verified vs steamvr
	vr::ETrackedPropertyError rerr = device->handle_read_properties(pBatch, unBatchEntryCount);
	if (debug_get_bool_option_lh_log_copy()) {
		// What the driver asks us for, the first few times per property.
		static std::atomic<int> counts[4096];
		for (uint32_t i = 0; i < unBatchEntryCount; i++) {
			uint32_t prop = static_cast<uint32_t>(pBatch[i].prop);
			if (++counts[prop & 4095] <= 3) {
				char buf[128];
				std::snprintf(buf, sizeof(buf), "[steamvr_lh] driver read property %u of container %llu -> error %d",
				              prop, (unsigned long long)ulContainerHandle, (int)pBatch[i].eError);
				u_log_copy_line(buf);
			}
		}
	}
	return rerr;
}

vr::ETrackedPropertyError
Context::WritePropertyBatch(vr::PropertyContainerHandle_t ulContainerHandle,
                            vr::PropertyWrite_t *pBatch,
                            uint32_t unBatchEntryCount)
{
	std::lock_guard lk(this->devices_mut);

	Device *device = prop_container_to_device(ulContainerHandle);
	if (!device)
		return vr::TrackedProp_InvalidContainer;
	if (!pBatch)
		return vr::TrackedProp_InvalidOperation; // not verified vs steamvr
	return device->handle_properties(pBatch, unBatchEntryCount);
}

const char *
Context::GetPropErrorNameFromEnum(vr::ETrackedPropertyError error)
{
	return nullptr;
}

Device *
Context::prop_container_to_device(vr::PropertyContainerHandle_t handle)
{
	switch (handle) {
	case 1: {
		return hmd;
		break;
	}
	default: {
		// If the handle corresponds to a controller
		if (handle >= 2 && handle <= MAX_CONTROLLERS + 1) {
			return controller[handle - 2];
		} else {
			return nullptr;
		}
		break;
	}
	}
}

vr::PropertyContainerHandle_t
Context::TrackedDeviceToPropertyContainer(vr::TrackedDeviceIndex_t nDevice)
{
	size_t container = nDevice + 1;
	if (nDevice == 0 && this->hmd) {
		return container;
	}
	if (nDevice >= 1 && nDevice <= MAX_CONTROLLERS && this->controller[nDevice - 1]) {
		return container;
	}

	return vr::k_ulInvalidPropertyContainer;
}

void
Context::Log(const char *pchLogMessage)
{
	CTX_TRACE("[lighthouse]: %s", pchLogMessage);

	/*
	 * Kept in the service log file: this is the only place the proprietary driver says what its
	 * tracking is doing (which base station a device starts from, base stations it decided have
	 * moved, tracking resets, device loss, reconnects, errors). Without it a tracking fault leaves
	 * nothing behind to look at. At trace level the line above is in that file already.
	 */
	if (pchLogMessage == nullptr || log_level <= U_LOGGING_TRACE) {
		return;
	}
	const bool everything = debug_get_bool_option_lh_log_copy();
	if (!everything && !debug_get_bool_option_lh_driver_log()) {
		return;
	}
	g_driver_log.push(std::string("[lighthouse] ") + pchLogMessage, everything);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

Device *
Context::device_from_xdev_locked(struct xrt_device *xdev)
{
	if (xdev == nullptr) {
		return nullptr;
	}
	if (this->hmd != nullptr && xdev == this->hmd) {
		return this->hmd;
	}
	for (ControllerDevice *controller : this->controller) {
		if (controller != nullptr && xdev == controller) {
			return controller;
		}
	}
	return nullptr;
}

xrt_result_t
Context::get_roles(struct xrt_system_devices *xsysd, struct xrt_system_roles *out_roles)
{
	int head, eyes, face, left, right, gamepad;

	// Devices can be appended concurrently from the frame thread: the count
	// is published after the slot is filled, so load it once with acquire.
	uint32_t count = __atomic_load_n(&xsysd->static_xdev_count, __ATOMIC_ACQUIRE);
	if (count > XRT_SYSTEM_MAX_DEVICES) {
		count = XRT_SYSTEM_MAX_DEVICES;
	}

	/*
	 * Only consider devices this driver owns and that are currently
	 * powered on. The builder may have appended foreign devices, which
	 * must not be cast to Device and never get a role here.
	 */
	struct xrt_device *candidates[XRT_SYSTEM_MAX_DEVICES] = {};
	{
		std::lock_guard lk(this->devices_mut);
		for (uint32_t i = 0; i < count; i++) {
			Device *dev = device_from_xdev_locked(xsysd->static_xdevs[i]);
			if (dev != nullptr && dev->connected.load(std::memory_order_relaxed)) {
				candidates[i] = dev;
			}
		}
	}

	u_device_assign_xdev_roles(candidates, count, &head, &eyes, &face, &left, &right, &gamepad);

	std::lock_guard lk(roles_mutex);

	/*
	 * Sticky roles: a powered-off device keeps its role until some
	 * connected device can actually take it over. In-game hands freeze in
	 * place instead of snapping back to the body, matching what users of
	 * this fork are used to.
	 */
	if (left == XRT_DEVICE_ROLE_UNASSIGNED && cached_roles.left != XRT_DEVICE_ROLE_UNASSIGNED &&
	    cached_roles.left < (int32_t)count) {
		left = cached_roles.left;
	}
	if (right == XRT_DEVICE_ROLE_UNASSIGNED && cached_roles.right != XRT_DEVICE_ROLE_UNASSIGNED &&
	    cached_roles.right < (int32_t)count) {
		right = cached_roles.right;
	}

	if (left != cached_roles.left || right != cached_roles.right || gamepad != cached_roles.gamepad) {
		CTX_INFO("Controller roles changed: left=%d right=%d gamepad=%d", left, right, gamepad);

		cached_roles.generation_id++;

		cached_roles.left = left;
		cached_roles.right = right;
		cached_roles.gamepad = gamepad;

		cached_roles.left_profile =
		    left != XRT_DEVICE_ROLE_UNASSIGNED ? xsysd->static_xdevs[left]->name : XRT_DEVICE_INVALID;
		cached_roles.right_profile =
		    right != XRT_DEVICE_ROLE_UNASSIGNED ? xsysd->static_xdevs[right]->name : XRT_DEVICE_INVALID;
		cached_roles.gamepad_profile =
		    gamepad != XRT_DEVICE_ROLE_UNASSIGNED ? xsysd->static_xdevs[gamepad]->name : XRT_DEVICE_INVALID;

		// Tell the devices which hand they are now, as b_system_devices does for the boot roles.
		if (left != XRT_DEVICE_ROLE_UNASSIGNED && xsysd->static_xdevs[left]->supported.notify_chirality) {
			xrt_device_notify_chirality(xsysd->static_xdevs[left], true, XRT_HAND_LEFT);
		}
		if (right != XRT_DEVICE_ROLE_UNASSIGNED && xsysd->static_xdevs[right]->supported.notify_chirality) {
			xrt_device_notify_chirality(xsysd->static_xdevs[right], true, XRT_HAND_RIGHT);
		}
	}

	*out_roles = cached_roles;

	return XRT_SUCCESS;
}

extern "C" xrt_result_t
steamvr_lh_get_roles(struct xrt_system_devices *xsysd, struct xrt_system_roles *out_roles)
{
	std::shared_ptr<Context> ctx = g_context.lock();
	if (ctx == nullptr) {
		// No system has been created (yet, or any more).
		return XRT_ERROR_DEVICE_CREATION_FAILED;
	}

	return ctx->get_roles(xsysd, out_roles);
}

extern "C" void
steamvr_lh_set_device_added_callback(struct xrt_system_devices *xsysd,
                                     steamvr_lh_device_added_callback callback,
                                     void *userdata)
{
	std::shared_ptr<Context> ctx = g_context.lock();
	if (ctx == nullptr) {
		return;
	}

	std::lock_guard lk(ctx->devices_mut);
	ctx->device_added_cb = callback;
	ctx->device_added_ud = userdata;

	if (callback == nullptr) {
		// Teardown: stop publishing, the space overseer the callback feeds is going away.
		ctx->xsysd = nullptr;
		ctx->hotplug_closed = true;
		return;
	}

	// Only now hotplugs can be published: the builder has finished filling xsysd, and the callback
	// can add them to the space overseer.
	ctx->xsysd = xsysd;
	for (ControllerDevice *device : ctx->unpublished) {
		U_LOG_IFL_I(ctx->log_level, "Hotplugged device %s (activated during setup)", device->serial);
		ctx->append_to_xsysd_locked(device);
	}
	ctx->unpublished.clear();
}

extern "C" enum xrt_result
steamvr_lh_create_devices(struct xrt_prober *xp, struct xrt_system_devices *xsysd)
{
	// Pimax P2 init needs to happen before lighthouse init, as it may disconnect the HMD lighthouse USB device if
	// PIMAX_REBOOT is enabled, which resets the USB hub in the headset.
	// The lighthouse driver does not reconnect to USB devices and will stop tracking devices that have been
	// disconnected.
#ifdef XRT_BUILD_DRIVER_PIMAX_P2
	pimax_p2_device *pdev = nullptr;
	pimax_p2_init(&pdev);
#endif

	u_logging_level level = debug_get_log_option_lh_log();
	// The driver likes to create a bunch of transient folders -
	// let's try to make sure they're created where they normally are.
	std::filesystem::path dir = STEAM_INSTALL_DIR + "/config/lighthouse";
	if (!std::filesystem::exists(dir)) {
		U_LOG_IFL_W(level,
		            "Couldn't find lighthouse config folder (%s)- transient folders will be created in current "
		            "working directory (%s)",
		            dir.c_str(), std::filesystem::current_path().c_str());
	} else {
		std::filesystem::current_path(dir);
	}

	std::string steamvr{};
	if (getenv("STEAMVR_PATH") != nullptr) {
		steamvr = getenv("STEAMVR_PATH");
	} else {
		steamvr = find_steamvr_install();
	}

	if (steamvr.empty()) {
		U_LOG_IFL_E(level, "Could not find where SteamVR is installed!");
		return xrt_result::XRT_ERROR_DEVICE_CREATION_FAILED;
	}

	U_LOG_IFL_I(level, "Found SteamVR install: %s", steamvr.c_str());

	std::vector<vr::IServerTrackedDeviceProvider *> drivers = {};
	const auto loadDriver = [&](const std::string &soPath, bool require) {
		// TODO: support windows?
		void *driver_lib = dlopen((steamvr + soPath).c_str(), RTLD_LAZY);
		if (!driver_lib) {
			U_LOG_IFL_E(level, "Couldn't open driver lib: %s", dlerror());
			return !require;
		}
		if (g_lh_lib == nullptr) {
			g_lh_lib = driver_lib;
			g_lh_lib_path = steamvr + soPath;
		}

		void *sym = dlsym(driver_lib, "HmdDriverFactory");
		if (!sym) {
			U_LOG_IFL_E(level, "Couldn't find HmdDriverFactory in driver lib: %s", dlerror());
			return false;
		}
		using HmdDriverFactory_t = void *(*)(const char *, int *);
		auto factory = reinterpret_cast<HmdDriverFactory_t>(sym);

		vr::EVRInitError err = vr::VRInitError_None;
		drivers.push_back(static_cast<vr::IServerTrackedDeviceProvider *>(
		    factory(vr::IServerTrackedDeviceProvider_Version, (int *)&err)));
		if (err != vr::VRInitError_None) {
			U_LOG_IFL_E(level, "Couldn't get tracked device driver: error %u", err);
			return false;
		}
		return true;
	};
	if (!loadDriver("/drivers/lighthouse/bin/" OVR_PLAT_SUBDIR "/driver_lighthouse" OVR_PLAT_EXT, true))
		return xrt_result::XRT_ERROR_DEVICE_CREATION_FAILED;
	if (debug_get_bool_option_lh_load_slimevr() &&
	    !loadDriver("/drivers/slimevr/bin/" OVR_PLAT_SUBDIR "/driver_slimevr" OVR_PLAT_EXT, false))
		return xrt_result::XRT_ERROR_DEVICE_CREATION_FAILED;
	auto ctx = Context::create(STEAM_INSTALL_DIR, steamvr, std::move(drivers));
	if (ctx == nullptr)
		return xrt_result::XRT_ERROR_DEVICE_CREATION_FAILED;

	U_LOG_IFL_I(level, "Lighthouse initialization complete, giving time to setup connected devices...");
	// RunFrame needs to be called to detect controllers
	ctx->wait_for_discover();
	U_LOG_IFL_I(level, "Device search time complete.");

	if (xsysd == NULL) {
		U_LOG_IFL_E(level, "Invalid system pointer");
		return xrt_result::XRT_ERROR_DEVICE_CREATION_FAILED;
	}

	std::lock_guard lk(ctx->devices_mut);
	ctx->in_setup = false;

	// Include the HMD
	if (ctx->hmd) {
		if (ctx->hmd->variant == VIVE_VARIANT_PRO2 && !ctx->hmd->init_vive_pro_2(xp)) {
			U_LOG_IFL_W(level, "Found Vive Pro 2, but failed to initialize.");
		}
#ifdef XRT_BUILD_DRIVER_PIMAX_P2
		if (ctx->hmd->variant == VIVE_VARIANT_PIMAX_P2 && (pdev == nullptr || !ctx->hmd->init_pimax(pdev))) {
			U_LOG_IFL_W(level, "Found Pimax P2, but failed to initialize.");
		}
#else
		if (ctx->hmd->variant == VIVE_VARIANT_PIMAX_P2) {
			U_LOG_IFL_W(level, "Found Pimax P2, but the driver is not compiled in.");
		}
#endif

		xsysd->static_xdevs[xsysd->static_xdev_count++] = ctx->hmd;
	}

	// Include the controllers
	for (size_t i = 0; i < MAX_CONTROLLERS; i++) {
		if (ctx->controller[i]) {
			xsysd->static_xdevs[xsysd->static_xdev_count++] = ctx->controller[i];
		}
	}

	// The frame thread publishes devices hotplugged after boot once the builder
	// hands us xsysd again, see steamvr_lh_set_device_added_callback.

	// Valid generations start at 1 (clients cache starting from 0).
	ctx->cached_roles.generation_id = 1;

	g_context = ctx;

	return xrt_result::XRT_SUCCESS;
}
