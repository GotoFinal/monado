// Copyright 2023, Shawn Wallace
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief SteamVR driver device header - inherits xrt_device.
 * @author Shawn Wallace <yungwallace@live.com>
 * @ingroup drv_steamvr_lh
 */

#include "interfaces/context.hpp"

#include "math/m_relation_history.h"

#include "util/u_template_historybuf.hpp"
#include "util/u_pinned.hpp"
#include "xrt/xrt_device.h"

#include "vive/vive_common.h"

#include "xrt/xrt_config_drivers.h"

#include "vp2/vp2_hid.h"
#ifdef XRT_BUILD_DRIVER_PIMAX_P2
#include "pimax_p2/pimax_p2.h"
#endif

#include "openvr_driver.h"

#include <atomic>
#include <string>
#include <vector>
#include <memory>
#include <unordered_map>
#include <span>
#include <array>
#include <optional>

#include <atomic>
#include <condition_variable>
#include <mutex>

class Context;

struct InputClass
{
	xrt_device_name name;
	const std::vector<xrt_input_name> poses;
	const std::unordered_map<std::string_view, xrt_input_name> non_poses;
};

//! Look up an InputClass by profile name (e.g. "index_controller", "vive_tracker").
const InputClass *
find_input_class(std::string_view profile_name);

struct DeviceBuilder : public xrt::auxiliary::util::Pinned
{
	using ContextPtr = std::shared_ptr<Context>;
	ContextPtr ctx;
	vr::ITrackedDeviceServerDriver *driver;
	const char *serial;
	const std::string &steam_install;

	DeviceBuilder(const ContextPtr &p_ctx,
	              vr::ITrackedDeviceServerDriver *p_driver,
	              const char *p_serial,
	              const std::string &p_stream_install)
	    : ctx{p_ctx}, driver{p_driver}, serial{p_serial}, steam_install{p_stream_install}
	{}
};

class Property
{
public:
	Property(vr::PropertyTypeTag_t tag, void *buffer, uint32_t bufferSize);

	vr::PropertyTypeTag_t tag;
	std::vector<uint8_t> buffer;
};

class Device : public xrt_device
{
public:
	m_relation_history *relation_hist;

	//! The component handles that are attached to this device.
	std::vector<vr::VRInputComponentHandle_t> handles;

	//! Whether the physical device is currently connected (powered on),
	//! kept up to date from the deviceIsConnected flag of pose updates.
	//! Disconnected devices stay in the system but lose role assignment.
	mutable std::atomic<bool> connected{true};

	//! Whether the last pose update was fully tracked (valid, connected and
	//! Running_OK). Reported through @ref xrt_device::get_tracking_state.
	mutable std::atomic<bool> tracking{false};

	/*!
	 * The system button of a hand controller, which is held back for a moment so a screenshot chord
	 * can take it instead of the apps (`devices_mut`), see Context::handle_system_button_locked.
	 */
	struct
	{
		//! The input the button drives, once the driver has reported it.
		xrt_input *input{nullptr};
		//! The button is physically down.
		bool down{false};
		//! This press went to a screenshot, apps never see it.
		bool swallowed{false};
		//! When a press was seen that has not been passed on yet (monotonic ns), 0 if none.
		int64_t pending_since_ns{0};
		//! A press passed on after the button was already up: when to release it again, 0 if none.
		int64_t release_at_ns{0};
	} system_button;

	//! The driver's tracking result (vr::ETrackingResult) of the last pose update, and since when
	//! (monotonic ns) it has had that value.
	mutable std::atomic<int> tracking_result{0};
	mutable std::atomic<int64_t> tracking_result_since_ns{0};

	virtual ~Device();

	xrt_input *
	get_input_from_name(std::string_view name);

	void
	update_pose(const vr::DriverPose_t &newPose) const;

	//! The device's pose: where it is, or for an app's thread the pose it is overridden with.
	void
	get_pose(uint64_t at_timestamp_ns, xrt_space_relation *out_relation);

	//! Maps to @ref xrt_device::get_real_pose: where it is, overridden or not.
	xrt_result_t
	get_real_pose(int64_t at_timestamp_ns, xrt_space_relation *out_relation);

	//! Maps to @ref xrt_device::set_pose_override.
	xrt_result_t
	set_pose_override(const xrt_pose *pose, int64_t at_timestamp_ns, int64_t timeout_ns);

	vr::ETrackedPropertyError
	handle_properties(const vr::PropertyWrite_t *batch, uint32_t count);

	vr::ETrackedPropertyError
	handle_read_properties(vr::PropertyRead_t *batch, uint32_t count);

	//! Maps to @ref xrt_device::get_tracked_pose.
	virtual xrt_result_t
	get_tracked_pose(xrt_input_name name, uint64_t at_timestamp_ns, xrt_space_relation *out_relation) = 0;

	xrt_result_t
	get_battery_status(bool *out_present, bool *out_charging, float *out_charge);

	//! Maps to @ref xrt_device::get_tracking_state.
	xrt_result_t
	get_tracking_state(bool *out_connected, bool *out_tracking);

	//! Set the proprietary driver handle (used when a known device is re-added by the driver).
	void
	set_driver(vr::ITrackedDeviceServerDriver *new_driver);

	vr::ITrackedDeviceServerDriver *
	get_driver() const
	{
		return driver;
	}

	//! Forget what the driver stored on this device, as a freshly created device would have. Call with
	//! `devices_mut` held.
	void
	clear_properties_locked()
	{
		properties.clear();
	}

	//! Re-read SteamVR's room setup if its files changed (at most once a second).
	static void
	poll_chaperone();

	//! Call with `devices_mut` held.
	inline vr::VRInputComponentHandle_t
	new_input_handle_locked()
	{
		vr::VRInputComponentHandle_t h = ++this->ctx->input.next_handle;
		this->handles.push_back(h);
		return h;
	}

protected:
	Device(const DeviceBuilder &builder);
	std::shared_ptr<Context> ctx;
	vr::PropertyContainerHandle_t container_handle{0};
	std::unordered_map<vr::ETrackedDeviceProperty, Property> properties;
	std::unordered_map<std::string_view, xrt_input *> inputs_map;
	std::vector<xrt_input> inputs_vec;
	//! Room setup transform applied to every pose, see @ref poll_chaperone.
	inline static xrt_pose chaperone = XRT_POSE_IDENTITY;
	//! Guards @ref chaperone: update_pose reads it on the driver's threads.
	inline static std::mutex chaperone_mutex;
	const InputClass *input_class{nullptr};
	//! Index in @ref inputs_vec of the inactive hand tracking slot set_input_class() pre-allocated, if any.
	std::optional<size_t> ht_placeholder_index;
	std::string manufacturer;
	std::string model;
	std::atomic<time_duration_ns> vsync_to_photon_ns{0};
	bool provides_battery_status{false};
	bool charging{false};
	float charge{1.0F};

	vr::ETrackedPropertyError
	handle_generic_property_write(const vr::PropertyWrite_t &prop);
	vr::ETrackedPropertyError
	handle_generic_property_read(vr::PropertyRead_t &prop);

	virtual vr::ETrackedPropertyError
	handle_property_write(const vr::PropertyWrite_t &prop);

	void
	set_input_class(const InputClass *input_class);

private:
	vr::ITrackedDeviceServerDriver *driver;

	/*
	 * What the relation history holds while the device is dark: its last good
	 * pose (held) or an untracked entry (released). Kept in step with
	 * u_device_get_hold_pose_when_off(), also when that changes while the
	 * device is already off.
	 */
	mutable std::mutex dark_mutex;
	//! Last fully valid relation pushed, re-served when holding again.
	mutable xrt_space_relation last_good{};
	mutable bool has_last_good{false};
	//! What the newest history entry is. A live one still carries the device's
	//! velocity, which prediction keeps integrating once no newer pose comes.
	enum class HistoryTail
	{
		LIVE,     //!< A tracked pose from the driver, velocities and all.
		HELD,     //!< The last good pose standing still.
		RELEASED, //!< An untracked entry, so apps can take over.
	};
	mutable HistoryTail history_tail{HistoryTail::LIVE};
	//! Whether the last pose update was valid (connected and poseIsValid).
	mutable std::atomic<bool> pose_valid{false};
	mutable std::atomic<int> hmd_last_logged_state{-1};

	//! Bring the history in line with the hold mode while the device is dark.
	void
	sync_dark_pose() const;

	/*
	 * A pose reported in place of the real one (xrt_device::set_pose_override):
	 * the path the caller sent, and until when it lasts (monotonic ns, 0 when
	 * there is none). The history has its own lock; the mutex keeps a new
	 * path from being started twice.
	 */
	m_relation_history *override_hist;
	std::mutex override_mutex;
	std::atomic<int64_t> override_until_ns{0};

protected:
	//! Replace @p relation by the override's pose, if one lasts and this thread asks for an app.
	void
	apply_pose_override(int64_t at_timestamp_ns, xrt_space_relation *relation);

private:
	void
	init_chaperone(const std::string &steam_install);
};

struct VivePro2Data
{
	vp2_hid *hid{nullptr};

	~VivePro2Data()
	{
		if (hid != nullptr) {
			vp2_hid_destroy(hid);
			hid = nullptr;
		}
	}
};

#ifdef XRT_BUILD_DRIVER_PIMAX_P2
struct PimaxData
{
	pimax_p2_device *dev{nullptr};

	~PimaxData()
	{
		if (dev != nullptr) {
			pimax_p2_destroy(dev);
		}
	}
};
#endif

class HmdDevice : public Device
{
public:
	VIVE_VARIANT variant{VIVE_UNKNOWN};
	xrt_pose eye[2] = {XRT_POSE_IDENTITY, XRT_POSE_IDENTITY};
	float lh_ipd{0.063}; // meters
	struct Parts
	{
		xrt_hmd_parts base{};
		//! Replaced when the HMD is reactivated (see set_display), read by compute_distortion.
		std::atomic<vr::IVRDisplayComponent *> display{nullptr};

		/*!
		 * Per view: from the UV of the driver's ComputeDistortion, which is in the view of its
		 * GetProjectionRaw, to the UV of base.distortion.fov, when that is wider (LH_FOV_MARGIN_DEG):
		 * uv * scale + offset. Set once in setup_hmd, the identity without a margin.
		 */
		xrt_vec2 uv_scale[2]{{1.0f, 1.0f}, {1.0f, 1.0f}};
		xrt_vec2 uv_offset[2]{{0.0f, 0.0f}, {0.0f, 0.0f}};
	};

	struct AnalogGainRange
	{
		float min{0.1f};
		float max{1.0f};
	};

	// @todo Remove when clang-format is updated in CI
	// clang-format off
	struct VivePro2Data vp2{};
#ifdef XRT_BUILD_DRIVER_PIMAX_P2
	struct PimaxData pimax{};
#endif
	// clang-format on

	HmdDevice(const DeviceBuilder &builder);

	float
	getIpdM();

	xrt_result_t
	update_inputs();

	xrt_result_t
	get_tracked_pose(xrt_input_name name, uint64_t at_timestamp_ns, xrt_space_relation *out_relation) override;

	void
	SetDisplayEyeToHead(uint32_t unWhichDevice,
	                    const vr::HmdMatrix34_t &eyeToHeadLeft,
	                    const vr::HmdMatrix34_t &eyeToHeadRight);

	xrt_result_t
	get_view_poses(const xrt_vec3 *default_eye_relation,
	               uint64_t at_timestamp_ns,
	               xrt_view_type view_type,
	               uint32_t view_count,
	               xrt_space_relation *out_head_relation,
	               xrt_fov *out_fovs,
	               xrt_pose *out_poses);

	xrt_result_t
	compute_distortion(uint32_t view, float u, float v, xrt_uv_triplet *out_result);

	void
	set_hmd_parts(std::unique_ptr<Parts> parts);

	//! Swap in the display component of a reactivated HMD.
	void
	set_display(vr::IVRDisplayComponent *display);

	xrt_result_t
	get_brightness(float *out_brightness);
	xrt_result_t
	set_brightness(float brightness, bool relative);

	xrt_result_t
	get_compositor_info(const struct xrt_device_compositor_mode *mode, struct xrt_device_compositor_info *out_info);

	bool
	init_vive_pro_2(struct xrt_prober *xp);

#ifdef XRT_BUILD_DRIVER_PIMAX_P2
	bool
	init_pimax(pimax_p2_device *pdev);
#endif

private:
	std::unique_ptr<Parts> hmd_parts{nullptr};

	void
	set_hmd_class(const InputClass *hmd_class);

	vr::ETrackedPropertyError
	handle_property_write(const vr::PropertyWrite_t &prop) override;

	void
	set_nominal_frame_interval(uint64_t interval_ns);

	std::condition_variable hmd_parts_cv;
	std::mutex hmd_parts_mut;
	float brightness{1.0f};
	AnalogGainRange analog_gain_range{};
};

class ControllerDevice : public Device
{
public:
	ControllerDevice(vr::PropertyContainerHandle_t container_handle, const DeviceBuilder &builder);

	xrt_result_t
	set_output(xrt_output_name name, const xrt_output_value *value);

	void
	set_haptic_handle(vr::VRInputComponentHandle_t handle);

	xrt_result_t
	get_tracked_pose(xrt_input_name name, uint64_t at_timestamp_ns, xrt_space_relation *out_relation) override;

	xrt_result_t
	get_hand_tracking(enum xrt_input_name name,
	                  int64_t desired_timestamp_ns,
	                  struct xrt_hand_joint_set *out_value,
	                  int64_t *out_timestamp_ns);

	xrt_hand
	get_xrt_hand();

	void
	update_skeleton_transforms(std::span<const vr::VRBoneTransform_t> bones);

	void
	set_skeleton(std::span<const vr::VRBoneTransform_t> bones, xrt_hand hand, bool is_simulated, const char *path);

	xrt_result_t
	notify_chirality(bool has_chirality, xrt_hand chirality);

	//! Pre-initialize the haptic output so output_count is stable before IPC clients connect.
	void
	init_output();

	//! Maps to @ref xrt_device::power_off: has the frame thread put the device in standby.
	xrt_result_t
	power_off();

	//! Set by power_off(), taken by Context::process_power_off_requests on the frame thread.
	std::atomic<bool> power_off_requested{false};

protected:
	void
	generate_palm_pose_offset(std::span<const vr::VRBoneTransform_t> bones, xrt_hand hand);

private:
	vr::VRInputComponentHandle_t haptic_handle{0};
	size_t latest_haptic_event{0};
	std::unique_ptr<xrt_output> output{nullptr};
	bool has_hand_tracking{false};
	xrt_hand skeleton_hand = XRT_HAND_LEFT;
	std::array<std::optional<xrt_pose>, 2> palm_offsets;
	std::array<xrt_input, 2> hand_tracking_inputs{};

	struct JointsWithTimestamp
	{
		xrt_hand_joint_set joint_set;
		int64_t timestamp{0};
	};
	xrt::auxiliary::util::HistoryBuffer<JointsWithTimestamp, 5> joint_history;

	vr::ETrackedPropertyError
	handle_property_write(const vr::PropertyWrite_t &prop) override;
};
