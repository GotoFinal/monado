// Copyright 2019-2023, Collabora, Ltd.
// Copyright 2025-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Interface of libmonado
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Rylie Pavlik <rylie.pavlik@collabora.com>
 */

#include <stdint.h>
#include <stdbool.h>


#ifdef __cplusplus
extern "C" {
#endif


/*
 *
 * Enums, defines and objects.
 *
 */

//! Major version of the API.
#define MND_API_VERSION_MAJOR 1
//! Minor version of the API.
#define MND_API_VERSION_MINOR 18
//! Patch version of the API.
#define MND_API_VERSION_PATCH 0

/*!
 * Result codes for operations, negative are errors, zero or positives are
 * success.
 */
typedef enum mnd_result
{
	MND_SUCCESS = 0,
	MND_ERROR_INVALID_VERSION = -1,
	MND_ERROR_INVALID_VALUE = -2,
	MND_ERROR_CONNECTING_FAILED = -3,
	MND_ERROR_OPERATION_FAILED = -4,
	//! Supported in version 1.1 and above.
	MND_ERROR_RECENTERING_NOT_SUPPORTED = -5,
	//! Supported in version 1.2 and above.
	MND_ERROR_INVALID_PROPERTY = -6,
	//! Supported in version 1.3 and above.
	MND_ERROR_INVALID_OPERATION = -7,
	//! Supported in version 1.5 and above.
	MND_ERROR_UNSUPPORTED_OPERATION = -8,
} mnd_result_t;

/*!
 * Bitflags for client application state.
 */
typedef enum mnd_client_flags
{
	MND_CLIENT_PRIMARY_APP = (1u << 0u),
	MND_CLIENT_SESSION_ACTIVE = (1u << 1u),
	MND_CLIENT_SESSION_VISIBLE = (1u << 2u),
	MND_CLIENT_SESSION_FOCUSED = (1u << 3u),
	MND_CLIENT_SESSION_OVERLAY = (1u << 4u),
	//! @deprecated Deprecated in version 1.6.
	MND_CLIENT_IO_ACTIVE = (1u << 5u),
	//! Supported in version 1.6 and above.
	MND_CLIENT_POSES_BLOCKED = (1u << 6u),
	//! Supported in version 1.6 and above.
	MND_CLIENT_HT_BLOCKED = (1u << 7u),
	//! Supported in version 1.6 and above.
	MND_CLIENT_INPUTS_BLOCKED = (1u << 8u),
	//! Supported in version 1.6 and above.
	MND_CLIENT_OUTPUTS_BLOCKED = (1u << 9u),
} mnd_client_flags_t;

/*!
 * A property to get from an object.
 *
 * Supported in version 1.2 and above.
 */
typedef enum mnd_property
{
	// Devices

	//! Supported in version 1.2 and above. Supported by devices.
	MND_PROPERTY_NAME_STRING = 0,

	//! Supported in version 1.2 and above. Supported by devices.
	MND_PROPERTY_SERIAL_STRING = 1,

	//! Supported in version 1.4.0 and above. Supported by devices.
	MND_PROPERTY_TRACKING_ORIGIN_U32 = 2,

	//! Supported in version 1.4.0 and above. Supported by devices.
	MND_PROPERTY_SUPPORTS_POSITION_BOOL = 3,

	//! Supported in version 1.4.0 and above. Supported by devices.
	MND_PROPERTY_SUPPORTS_ORIENTATION_BOOL = 4,

	//! Supported in version 1.5.0 and above. Supported by devices.
	MND_PROPERTY_SUPPORTS_BRIGHTNESS_BOOL = 5,

	//! Supported in version 1.16.0 and above. Supported by devices: it can be
	//! turned off with @ref mnd_root_power_off_device.
	MND_PROPERTY_SUPPORTS_POWER_OFF_BOOL = 6,

	//! Supported in version 1.16.0 and above. Supported by devices: what kind
	//! of device it is, a @ref mnd_device_type_t.
	MND_PROPERTY_DEVICE_TYPE_U32 = 7,

	//! Supported in version 1.17.0 and above. Supported by devices: its pose
	//! can be overridden with @ref mnd_root_set_device_pose_override.
	MND_PROPERTY_SUPPORTS_POSE_OVERRIDE_BOOL = 8,

	//! Supported in version 1.8.0 and above. Supported by clients.
	MND_PROPERTY_SUPPORTS_VIEW_CONFIGURATION_CHANGE_BOOL = 100,
} mnd_property_t;

/*!
 * What kind of device a device is, the value of
 * @ref MND_PROPERTY_DEVICE_TYPE_U32. The name of a device (the id from
 * @ref mnd_root_get_device_info) is a model, and those ids move when models are
 * added; this is what tells a controller from a tracker.
 *
 * Supported in version 1.16 and above.
 */
typedef enum mnd_device_type
{
	MND_DEVICE_TYPE_UNKNOWN = 0,
	MND_DEVICE_TYPE_HMD = 1,
	MND_DEVICE_TYPE_RIGHT_HAND_CONTROLLER = 2,
	MND_DEVICE_TYPE_LEFT_HAND_CONTROLLER = 3,
	//! A hand controller that is not for one hand, or not known yet for which.
	MND_DEVICE_TYPE_ANY_HAND_CONTROLLER = 4,
	MND_DEVICE_TYPE_GAMEPAD = 5,
	MND_DEVICE_TYPE_GENERIC_TRACKER = 6,
	MND_DEVICE_TYPE_HAND_TRACKER = 7,
	MND_DEVICE_TYPE_EYE_TRACKER = 8,
	MND_DEVICE_TYPE_FACE_TRACKER = 9,
	MND_DEVICE_TYPE_BODY_TRACKER = 10,
} mnd_device_type_t;

/*!
 * Opaque type for libmonado state
 */
typedef struct mnd_root mnd_root_t;

/*!
 * A pose composed of a position and orientation.
 */
typedef struct mnd_pose
{
	struct
	{
		float x, y, z, w;
	} orientation;
	struct
	{
		float x, y, z;
	} position;
} mnd_pose_t;


/*!
 * A 3 element colour with floating point channels.
 */
struct mnd_colour
{
	float r;
	float g;
	float b;
};

/*!
 * A 3 element HSV colour with floating point channels.
 * All values are in [0, 1] range, with hue wrapping at 1.
 */
struct mnd_colour_hsv
{
	float h;
	float s;
	float v;
};

/*!
 * Types of reference space.
 */
typedef enum mnd_reference_space_type
{
	MND_SPACE_REFERENCE_TYPE_VIEW,
	MND_SPACE_REFERENCE_TYPE_LOCAL,
	MND_SPACE_REFERENCE_TYPE_LOCAL_FLOOR,
	MND_SPACE_REFERENCE_TYPE_STAGE,
	MND_SPACE_REFERENCE_TYPE_UNBOUNDED,
} mnd_reference_space_type_t;

/*!
 * Bitflags for IO blocking.
 *
 * Bitflags are only to be used here, this should not be used as a template
 * for future libmonado interfaces.
 *
 * Supported in version 1.6.0 and above.
 */
typedef enum mnd_io_block_flags
{
	MND_IO_BLOCK_POSES = (1u << 0u),
	MND_IO_BLOCK_HT = (1u << 1u),
	MND_IO_BLOCK_INPUTS = (1u << 2u),
	MND_IO_BLOCK_OUTPUTS = (1u << 3u),
} mnd_io_block_flags_t;

/*!
 * Kinds of IO a client can be given a @ref mnd_io_mode_t for, see
 * @ref mnd_root_set_client_io_modes.
 *
 * Supported in version 1.18 and above.
 */
typedef enum mnd_io_category
{
	//! Poses of everything but the head.
	MND_IO_CATEGORY_POSES = 0,
	MND_IO_CATEGORY_HAND_TRACKING = 1,
	//! Clicks and touches.
	MND_IO_CATEGORY_BUTTONS = 2,
	//! One-dimensional analog inputs: triggers, grip, force.
	MND_IO_CATEGORY_TRIGGERS = 3,
	//! Thumbsticks and trackpads.
	MND_IO_CATEGORY_THUMBSTICKS = 4,
	//! Haptics.
	MND_IO_CATEGORY_OUTPUTS = 5,
	MND_IO_CATEGORY_COUNT = 6,
} mnd_io_category_t;

/*!
 * What a client gets for one @ref mnd_io_category_t. When several clients ask
 * for modes, the strictest applies: zero over hold over pass.
 *
 * Supported in version 1.18 and above.
 */
typedef enum mnd_io_mode
{
	//! The live values.
	MND_IO_MODE_PASS = 0,
	/*!
	 * The values the client saw when holding started, so a held grip stays
	 * held and a pushed thumbstick stays pushed. For poses: the controllers
	 * stay where they were, as with @ref mnd_root_set_client_controller_freeze.
	 * Not for hand tracking and outputs.
	 */
	MND_IO_MODE_HOLD = 1,
	//! Nothing: inputs read as zero and inactive, poses as untracked, outputs are dropped.
	MND_IO_MODE_ZERO = 2,
} mnd_io_mode_t;

/*!
 * Types of view configurations.
 *
 * Supported in version 1.8.0 and above.
 */
typedef enum mnd_view_type
{
	//! Invalid view type, no data is here.
	MND_VIEW_TYPE_INVALID = 0,
	//! Mono view type, with a single view.
	MND_VIEW_TYPE_MONO = 1,
	//! Stereo view type, with two views.
	MND_VIEW_TYPE_STEREO = 2,
	//! Quad view type, with two outer views, and two inset views.
	MND_VIEW_TYPE_QUAD = 3,
} mnd_view_type_t;

#define MND_MAX_VIEWS 4

/*!
 * The state of a client's session.
 *
 * Supported in version 1.8.0 and above.
 */
typedef struct mnd_session_state
{
	//! Whether the session is currently running/has been begun.
	bool running;
	//! The active view type of the running session.
	mnd_view_type_t active_view_type;
} mnd_session_state_t;

/*!
 * A view configuration, describing the resolution and sample count of a single view.
 *
 * Supported in version 1.8.0 and above.
 */
typedef struct mnd_view_config_view
{
	uint32_t width_pixels;
	uint32_t height_pixels;
	uint32_t sample_count;
} mnd_view_config_view_t;

/*!
 * A view configuration, describing the resolution and sample count of multiple views.
 *
 * Supported in version 1.8.0 and above.
 */
typedef struct mnd_recommended_view_config
{
	bool valid;
	mnd_view_config_view_t view_configs[MND_MAX_VIEWS];
} mnd_recommended_view_config_t;

/*
 *
 * Functions
 *
 */

/*!
 * Returns the version of the API (not Monado itself), follows the versioning
 * semantics of https://semver.org/ standard. In short if the major version
 * mismatch then the interface is incompatible.
 *
 * @param[out] out_major Major version number, must be valid pointer.
 * @param[out] out_minor Minor version number, must be valid pointer.
 * @param[out] out_patch Patch version number, must be valid pointer.
 *
 * Always succeeds, or crashes if any pointer isn't valid.
 */
void
mnd_api_get_version(uint32_t *out_major, uint32_t *out_minor, uint32_t *out_patch);

/*!
 * Create libmonado state and connect to service
 *
 * @param[out] out_root Address to populate with the opaque state type.
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_create(mnd_root_t **out_root);

/*!
 * Destroy libmonado state, disconnecting from the service, and zeroing the
 * pointer.
 *
 * @param root_ptr Pointer to your libmonado state. Null-checked, will be set to null.
 */
void
mnd_root_destroy(mnd_root_t **root_ptr);

/*!
 * Update our local cached copy of the client list
 *
 * @param root The libmonado state.
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_update_client_list(mnd_root_t *root);

/*!
 * Get the number of active clients
 *
 * This value only changes on calls to @ref mnd_root_update_client_list
 *
 * @param root         The libmonado state.
 * @param[out] out_num Pointer to value to populate with the number of clients.
 *
 * @pre Called @ref mnd_root_update_client_list at least once
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_number_clients(mnd_root_t *root, uint32_t *out_num);

/*!
 * Get the id from the current client list.
 *
 * @param root               The libmonado state.
 * @param index              Index to retrieve id for.
 * @param[out] out_client_id Pointer to value to populate with the id at the given index.
 */
mnd_result_t
mnd_root_get_client_id_at_index(mnd_root_t *root, uint32_t index, uint32_t *out_client_id);

/*!
 * Get the name of the client at the given index.
 *
 * The string returned is only valid until the next call into libmonado.
 *
 * @param root          The libmonado state.
 * @param client_id     ID of client to retrieve name from.
 * @param[out] out_name Pointer to populate with the client name.
 *
 * @pre Called @ref mnd_root_update_client_list at least once
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_client_name(mnd_root_t *root, uint32_t client_id, const char **out_name);

/*!
 * Get the state flags of the client at the given index.
 *
 * This result only changes on calls to @ref mnd_root_update_client_list
 *
 * @param root           The libmonado state.
 * @param client_id      ID of client to retrieve flags from.
 * @param[out] out_flags Pointer to populate with the flags, a bitwise combination of @ref mnd_client_flags.
 *
 * @pre Called @ref mnd_root_update_client_list at least once
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_client_state(mnd_root_t *root, uint32_t client_id, uint32_t *out_flags);

/*!
 * Set the client at the given index as "primary".
 *
 * @param root      The libmonado state.
 * @param client_id ID of the client set as primary.
 *
 * @pre Called @ref mnd_root_update_client_list at least once
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_set_client_primary(mnd_root_t *root, uint32_t client_id);

/*!
 * Set the client at the given index as "focused".
 *
 * @param root      The libmonado state.
 * @param client_id ID of the client set as focused.
 *
 * @pre Called @ref mnd_root_update_client_list at least once
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_set_client_focused(mnd_root_t *root, uint32_t client_id);

/*!
 * Toggle io activity for the client at the given index.
 *
 * @deprecated Deprecated in version 1.6.
 *
 * @param root      The libmonado state.
 * @param client_id ID of the client to toggle IO for.
 *
 * @pre Called @ref mnd_root_update_client_list at least once
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_toggle_client_io_active(mnd_root_t *root, uint32_t client_id);

/*!
 * Block certain types of IO for the client at the given index.
 *
 * Supported in version 1.6 and above.
 *
 * @param root        The libmonado state.
 * @param client_id   ID of the client to block IO for.
 * @param block_flags Which types of IO to block.
 */
mnd_result_t
mnd_root_set_client_io_blocks(mnd_root_t *root, uint32_t client_id, mnd_io_block_flags_t block_flags);

/*!
 * Set what the client with the given ID gets for each kind of IO, on behalf
 * of this connection. The modes last until set again or until this connection
 * closes, so a crashed caller gives the client its IO back. Modes set by other
 * connections and by @ref mnd_root_set_client_io_blocks are kept apart; the
 * strictest of them applies.
 *
 * Supported in version 1.18 and above.
 *
 * @param root       The libmonado state.
 * @param client_id  ID of the client to set the modes for.
 * @param modes      A mode for each @ref mnd_io_category_t, indexed by it.
 * @param mode_count How many entries @p modes has, at most
 *                   @ref MND_IO_CATEGORY_COUNT; categories past it are passed.
 *
 * @return MND_SUCCESS on success, MND_ERROR_INVALID_VALUE for a mode a
 *         category doesn't have
 */
mnd_result_t
mnd_root_set_client_io_modes(mnd_root_t *root, uint32_t client_id, const mnd_io_mode_t *modes, uint32_t mode_count);

/*!
 * Get the modes that apply to the client with the given ID: what every
 * connection asked for combined.
 *
 * Supported in version 1.18 and above.
 *
 * @param root       The libmonado state.
 * @param client_id  ID of the client.
 * @param out_modes  Receives a mode for each @ref mnd_io_category_t, indexed by it.
 * @param mode_count How many entries @p out_modes has room for.
 */
mnd_result_t
mnd_root_get_client_io_modes(mnd_root_t *root, uint32_t client_id, mnd_io_mode_t *out_modes, uint32_t mode_count);

/*!
 * Get the session state for the client at the given index.
 *
 * Supported in version 1.8 and above.
 *
 * @param root                   The libmonado state.
 * @param client_id              ID of client to retrieve active view type from.
 * @param[out] out_session_state Pointer to populate with the session state.
 *
 * @pre Called @ref mnd_root_update_client_list at least once
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_client_session_running_state(mnd_root_t *root, uint32_t client_id, mnd_session_state_t *out_session_state);

/*!
 * Get the view configurations of the client's first system. Returns the default and the recommended view configuration,
 * if available.
 *
 * Supported in version 1.8 and above.
 *
 * @param root                             The libmonado state.
 * @param client_id                        ID of the client to get the view configuration for.
 * @param view_type                        The type of view configuration to retrieve.
 * @param[out] out_default_view_config     Pointer to populate with the default view configuration. Must point to at
 *                                         least the number of views as is contained within the passed view type.
 * @param[out] recommendation_present      Pointer to populate with whether a recommended view configuration is present.
 * @param[out] out_recommended_view_config Pointer to populate with the recommended view configuration.
 *                                         Must point to at least the number of views as is contained within the
 *                                         passed view type.
 *
 * @pre Called @ref mnd_root_update_client_list at least once
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_client_system_view_config(mnd_root_t *root,
                                       uint32_t client_id,
                                       mnd_view_type_t view_type,
                                       mnd_view_config_view_t *out_default_view_config,
                                       mnd_recommended_view_config_t *out_recommended_view_config);

/*!
 * Set the recommended view configuration for a client's first system.
 *
 * Supported in version 1.8 and above.
 *
 * @param root                    The libmonado state.
 * @param client_id               ID of the client to set the recommended view configuration for.
 * @param view_type               The type of view configuration to set.
 * @param recommended_view_config The view configuration to set as recommended. Must point to at least the number of
 *                                views as is contained within the passed view type.
 *
 * @pre Called @ref mnd_root_update_client_list at least once
 *
 * @return MND_SUCCESS on success, MND_ERROR_UNSUPPORTED_OPERATION if the client doesn't support changing the
 *         recommended view configuration
 */
mnd_result_t
mnd_root_set_client_recommended_view_config(mnd_root_t *root,
                                            uint32_t client_id,
                                            mnd_view_type_t view_type,
                                            const mnd_recommended_view_config_t *recommended_view_config);

/*!
 * Get boolean property for the client at the given index.
 *
 * Supported in version 1.8.0 and above.
 *
 * @param root          The libmonado state.
 * @param client_index  Index of client to retrieve property from.
 * @param prop          A boolean property enum.
 * @param[out] out_bool Pointer to populate with the boolean.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_client_property_bool(mnd_root_t *root, uint32_t client_id, mnd_property_t prop, bool *out_bool);

/*!
 * Freeze (or unfreeze) the hand-controller poses delivered to the given client,
 * holding the hands at their last position. The same controllers keep tracking
 * live in every other client (overlays, other apps), so e.g. VRChat hands can be
 * pinned in place while a WayVR menu stays usable.
 *
 * Supported in version 1.8 and above.
 *
 * @param root      The libmonado state.
 * @param client_id ID of the client to freeze controllers for.
 * @param freeze    True to hold the hands still, false to resume live tracking.
 *
 * @pre Called @ref mnd_root_update_client_list at least once
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_set_client_controller_freeze(mnd_root_t *root, uint32_t client_id, bool freeze);

/*!
 * Choose what apps see when a controller or tracker powers off (or loses its
 * pose). Holding (the default) keeps serving the last good pose, so in-game
 * hands freeze in place. Releasing reports the device untracked, so an app can
 * take over (e.g. an avatar's own idle or sleeping pose). Applies to every
 * client and takes effect immediately, also for devices that are already off.
 *
 * Supported in version 1.9 and above.
 *
 * @param root The libmonado state.
 * @param hold True to hold the last pose, false to report the device untracked.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_set_hold_pose_when_off(mnd_root_t *root, bool hold);

/*!
 * Get the current hold-pose-when-off mode, see @ref mnd_root_set_hold_pose_when_off.
 *
 * Supported in version 1.9 and above.
 *
 * @param root          The libmonado state.
 * @param[out] out_hold Whether powered-off devices hold their last pose.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_hold_pose_when_off(mnd_root_t *root, bool *out_hold);

/*!
 * Get the number of devices
 *
 * @param root                  The libmonado state.
 * @param[out] out_device_count Pointer to value to populate with the number of devices.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_device_count(mnd_root_t *root, uint32_t *out_device_count);

/*!
 * Get boolean property for the device at the given index.
 *
 * Supported in version 1.2 and above.
 *
 * @param root          The libmonado state.
 * @param device_index  Index of device to retrieve name from.
 * @param prop          A boolean property enum.
 * @param[out] out_bool Pointer to populate with the boolean.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_device_info_bool(mnd_root_t *root, uint32_t device_index, mnd_property_t prop, bool *out_bool);

/*!
 * Get int32_t property for the device at the given index.
 *
 * Supported in version 1.2 and above.
 *
 * @param root         The libmonado state.
 * @param device_index Index of device to retrieve name from.
 * @param prop         A int32_t property enum.
 * @param[out] out_i32 Pointer to populate with the int32_t.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_device_info_i32(mnd_root_t *root, uint32_t device_index, mnd_property_t prop, uint32_t *out_i32);

/*!
 * Get uint32_t property for the device at the given index.
 *
 * Supported in version 1.2 and above.
 *
 * @param root          The libmonado state.
 * @param device_index  Index of device to retrieve name from.
 * @param prop          A uint32_t property enum.
 * @param[out] out_u32 Pointer to populate with the uint32_t.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_device_info_u32(mnd_root_t *root, uint32_t device_index, mnd_property_t prop, uint32_t *out_u32);

/*!
 * Get float property for the device at the given index.
 *
 * Supported in version 1.2 and above.
 *
 * @param root           The libmonado state.
 * @param device_index   Index of device to retrieve name from.
 * @param prop           A float property enum.
 * @param[out] out_float Pointer to populate with the float.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_device_info_float(mnd_root_t *root, uint32_t device_index, mnd_property_t prop, float *out_float);

/*!
 * Get string property for the device at the given index.
 *
 * Supported in version 1.2 and above.
 *
 * @param root            The libmonado state.
 * @param device_index    Index of device to retrieve name from.
 * @param prop            A string property enum.
 * @param[out] out_string Pointer to populate with the string.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_device_info_string(mnd_root_t *root, uint32_t device_index, mnd_property_t prop, const char **out_string);

/*!
 * Get device info at the given index.
 *
 * @deprecated Deprecated in version 1.2, scheduled for removal in version 2.0.0 currently.
 *
 * @param root               The libmonado state.
 * @param device_index       Index of device to retrieve name from.
 * @param[out] out_device_id Pointer to value to populate with the device id at the given index.
 * @param[out] out_dev_name  Pointer to populate with the device name.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_device_info(mnd_root_t *root, uint32_t device_index, uint32_t *out_device_id, const char **out_dev_name);

/*!
 * Get the device index associated for a given role name.
 *
 *
 * @param root           The libmonado state.
 * @param role_name      Name of the role. Possible values are:
 *                       - "head"
 *                       - "left"
 *                       - "right"
 *                       - "gamepad"
 *                       - "eyes"
 *                       - "hand-tracking-unobstructed-[left|right]"
 *                       - "hand-tracking-conforming-[left|right]"
 *
 *                       **DEPRECATED**: The role names "hand-tracking-[left|right]"
 *                       are deprecated as of v1.5. They now map to
 *                       "hand-tracking-unobstructed-[left|right]" and are
 *                       scheduled for removal in v2.0.
 *
 * @param[out] out_index Pointer to value to populate with the device index
 *                       associated with given role name, -1 if not role is set.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_device_from_role(mnd_root_t *root, const char *role_name, int32_t *out_index);

/*!
 * Trigger a recenter of the local spaces.
 *
 * Supported in version 1.1 and above.
 *
 * @param root The libmonado state.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_recenter_local_spaces(mnd_root_t *root);

/*!
 * Get the current offset value of the specified reference space.
 *
 * Supported in version 1.3 and above.
 *
 * @param root The libmonado state.
 * @param type The reference space.
 * @param[out] out_offset A pointer to where the offset should be written.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_reference_space_offset(mnd_root_t *root, mnd_reference_space_type_t type, mnd_pose_t *out_offset);

/*!
 * Apply an offset to the specified reference space.
 *
 * Supported in version 1.3 and above.
 *
 * @param root The libmonado state.
 * @param type The reference space.
 * @param offset A pointer to valid xrt_pose.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_set_reference_space_offset(mnd_root_t *root, mnd_reference_space_type_t type, const mnd_pose_t *offset);

/*!
 * Read the current offset of a tracking origin.
 *
 * Supported in version 1.3 and above.
 *
 * @param root The libmonado state.
 * @param origin_index The index of the tracking origin into the internal list.
 * @param[out] out_offset A pointer to where the offset should be written.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_tracking_origin_offset(mnd_root_t *root, uint32_t origin_index, mnd_pose_t *out_offset);

/*!
 * Apply an offset to the specified tracking origin.
 *
 * Supported in version 1.3 and above.
 *
 * @param root The libmonado state.
 * @param origin_index The index of the tracking origin into the internal list.
 * @param offset A pointer to valid xrt_pose.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_set_tracking_origin_offset(mnd_root_t *root, uint32_t origin_index, const mnd_pose_t *offset);

/*!
 * Retrieve the number of tracking origins available.
 *
 * Supported in version 1.3 and above.
 *
 * @param root The libmonado state.
 * @param out_track_count Pointer to where the count should be written.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_tracking_origin_count(mnd_root_t *root, uint32_t *out_track_count);

/*!
 * Retrieve the name of the indicated tracking origin.
 *
 * Supported in version 1.3 and above.
 *
 * @param root The libmonado state.
 * @param origin_index The index of the tracking origin into the internal list.
 * @param out_string The pointer to write the name's pointer to.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_tracking_origin_name(mnd_root_t *root, uint32_t origin_index, const char **out_string);

/*!
 * Get battery status of a device.
 *
 * @param root               The libmonado state.
 * @param device_index       Index of device to retrieve battery info from.
 * @param[out] out_present   Pointer to value to populate with whether the device provides battery status info.
 * @param[out] out_charging  Pointer to value to populate with whether the device is currently being charged.
 * @param[out] out_charge    Pointer to value to populate with the battery charge as a value between 0 and 1.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_device_battery_status(
    mnd_root_t *root, uint32_t device_index, bool *out_present, bool *out_charging, float *out_charge);

/*!
 * Get whether a device is connected (powered on and linked) and whether its
 * pose is currently tracked. Devices stay in the device list while they are
 * powered off, so this is how to tell a live device from a dead one.
 *
 * Supported in version 1.9 and above.
 *
 * @param root               The libmonado state.
 * @param device_index       Index of the device.
 * @param[out] out_connected Whether the device is connected.
 * @param[out] out_tracking  Whether the device's pose is fully tracked.
 *
 * @return MND_SUCCESS on success, MND_ERROR_UNSUPPORTED_OPERATION if the
 *         device doesn't report its tracking state.
 */
mnd_result_t
mnd_root_get_device_tracking_state(mnd_root_t *root, uint32_t device_index, bool *out_connected, bool *out_tracking);

/*!
 * Turn a device off: a wireless controller or tracker, as its own power
 * button would. It stays in the device list (see
 * @ref mnd_root_get_device_tracking_state) and comes back when it is switched
 * on again. Returns once the service has taken the request, the device goes
 * dark a moment later. Nothing happens to a device that is off already.
 *
 * Whether a device can be turned off: @ref MND_PROPERTY_SUPPORTS_POWER_OFF_BOOL.
 *
 * Supported in version 1.16 and above.
 *
 * @param root          The libmonado state.
 * @param device_index  Index of the device.
 *
 * @return MND_SUCCESS on success, MND_ERROR_UNSUPPORTED_OPERATION if the
 *         device can't be turned off.
 */
mnd_result_t
mnd_root_power_off_device(mnd_root_t *root, uint32_t device_index);

/*!
 * Show apps a given pose in place of where a device really is, as a tracked
 * device standing still at that pose. Made to play a recorded pose for a
 * headset, controller or tracker that fell off or lost tracking while the
 * user sleeps.
 *
 * Only apps see it. Overlay sessions and the compositor keep the real pose,
 * and so do the calls of this library: an app renders from the overridden
 * head while the compositor reprojects its picture to the real one, so the
 * picture stays put in the room instead of sticking to the face, and overlays
 * can still be pointed at with hands the app sees somewhere else.
 *
 * The poses of successive calls are a path. The device is at @p pose
 * @p reach_in_ns from now and moves there from the pose of the call before,
 * so poses sent a little ahead of time (more than the time between two calls
 * plus what apps predict ahead, 100 ms is plenty at 30 calls a second) give
 * smooth motion. The first pose of an override applies at once.
 *
 * The override ends by itself @p timeout_ns after the pose is reached unless
 * another call comes: a caller has to keep calling, and one that dies gives
 * the device back. @ref mnd_root_clear_device_pose_override ends it now.
 *
 * The pose is in the space @ref mnd_root_get_device_real_pose reports in.
 * Whether a device can be overridden:
 * @ref MND_PROPERTY_SUPPORTS_POSE_OVERRIDE_BOOL.
 *
 * Supported in version 1.17 and above.
 *
 * @param root          The libmonado state.
 * @param device_index  Index of the device.
 * @param pose          The pose to report.
 * @param reach_in_ns   In how long the device is at @p pose, 0 or more.
 * @param timeout_ns    How long the override lasts after that without
 *                      another call, more than 0.
 *
 * @return MND_SUCCESS on success, MND_ERROR_UNSUPPORTED_OPERATION if the
 *         device's pose can't be overridden, MND_ERROR_INVALID_VALUE for a
 *         pose that is none or a time out of range.
 */
mnd_result_t
mnd_root_set_device_pose_override(
    mnd_root_t *root, uint32_t device_index, const mnd_pose_t *pose, int64_t reach_in_ns, int64_t timeout_ns);

/*!
 * End a device's pose override, see @ref mnd_root_set_device_pose_override:
 * apps see where it is again. Nothing happens to a device that has none.
 *
 * Supported in version 1.17 and above.
 *
 * @param root          The libmonado state.
 * @param device_index  Index of the device.
 *
 * @return MND_SUCCESS on success, MND_ERROR_UNSUPPORTED_OPERATION if the
 *         device's pose can't be overridden.
 */
mnd_result_t
mnd_root_clear_device_pose_override(mnd_root_t *root, uint32_t device_index);

/*!
 * Get where a device really is right now, also while its pose is overridden:
 * the pose of the device itself in its tracking origin's space, before the
 * offsets of its pose inputs (@ref mnd_root_get_device_pose reports the first
 * of those) and before origin and reference space offsets. Poses for
 * @ref mnd_root_set_device_pose_override are in this space.
 *
 * Supported in version 1.17 and above.
 *
 * @param root          The libmonado state.
 * @param device_index  Index of the device.
 * @param out_pose      Pointer to populate with the pose.
 * @param out_tracked   Pointer to populate with whether both position and
 *                      orientation are tracked right now.
 *
 * @return MND_SUCCESS on success, MND_ERROR_UNSUPPORTED_OPERATION if the
 *         device's pose can't be overridden.
 */
mnd_result_t
mnd_root_get_device_real_pose(mnd_root_t *root, uint32_t device_index, mnd_pose_t *out_pose, bool *out_tracked);

/*!
 * Get where a device is right now: the pose of its first pose input (the head
 * for a headset, the grip for a controller), in its tracking origin's space,
 * before the origin's offset (see @ref mnd_root_get_tracking_origin_offset) and
 * any reference space offset are applied.
 *
 * Supported in version 1.10 and above.
 *
 * @param root              The libmonado state.
 * @param device_index      Index of the device.
 * @param[out] out_pose     The device's pose.
 * @param[out] out_tracked  Whether its position and orientation are both tracked.
 *
 * @return MND_SUCCESS on success, MND_ERROR_UNSUPPORTED_OPERATION if the
 *         device has no pose.
 */
mnd_result_t
mnd_root_get_device_pose(mnd_root_t *root, uint32_t device_index, mnd_pose_t *out_pose, bool *out_tracked);

/*!
 * Get current brightness of a display device.
 *
 * @param root                 The libmonado state.
 * @param device_index         Index of device to retrieve brightness from.
 * @param[out] out_brightness  Pointer to value to populate with the current device brightness, where 0 is 0%, and 1 is
 * 100%.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_device_brightness(mnd_root_t *root, uint32_t device_index, float *out_brightness);

/*!
 * @brief Set the display brightness.
 *
 * @param root                 The libmonado state.
 * @param device_index         Index of device to retrieve battery info from.
 * @param[in] brightness       Desired display brightness, usually between 0 and 1. Some devices may
 *                             allow exceeding 1 if the supported range exceeds 100%, but it will be clamped to
 *                             the supported range.
 * @param[in] relative         Whether to add \a brightness to the current brightness, instead of overwriting
 *                             the current brightness.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_set_device_brightness(mnd_root_t *root, uint32_t device_index, float brightness, bool relative);

/*!
 * Set the chroma key parameters to be applied to the base application (if there is any).
 *
 * HSV values are in [0, 1] range. Hue wrapping is supported (min > max spans across 0).
 * Set curve to 0 to disable chroma keying.
 *
 * @param root    The libmonado state.
 * @param hsv_min Minimum HSV bounds (hue, saturation, value).
 * @param hsv_max Maximum HSV bounds (hue, saturation, value).
 * @param curve   Power curve for alpha falloff (1.0 = linear, <1 = softer, >1 = harder, 0 = disabled).
 * @param despill Despill strength (0.0 = none, 1.0 = full desaturation near key color).
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_set_chroma_key_params(
    mnd_root_t *root, struct mnd_colour_hsv hsv_min, struct mnd_colour_hsv hsv_max, float curve, float despill);

/*!
 * Get the default render scale applied to clients, in percent of the pixel
 * count of the system compositor's recommended view size (100 = the system
 * recommendation). While a change is being carried out this is the requested
 * scale, afterwards the applied one, which is lower if the requested one did
 * not fit into the GPU memory.
 *
 * Supported in version 1.12 and above.
 *
 * @param root             The libmonado state.
 * @param[out] out_percent Pointer to populate with the scale in percent.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_default_view_scale(mnd_root_t *root, float *out_percent);

/*!
 * Set the default render scale applied to clients, in percent of the pixel
 * count of the system compositor's recommended view size, as SteamVR's render
 * resolution: 100 = the system recommendation, 200 = twice the pixels, which
 * is 1.41 times the width and the height. The resulting size never exceeds
 * the system's maximum. The call returns at once, the service applies the
 * change a moment after the last request and may settle on a lower scale if
 * the GPU memory does not hold the requested one, see
 * @ref mnd_root_get_default_view_scale. It is applied to every
 * client that connects afterwards, and re-applied to all connected clients
 * that don't have a per-client recommendation set with
 * @ref mnd_root_set_client_recommended_view_config. Clients with
 * XR_EXT_view_configuration_views_change get notified, others pick it up the
 * next time they query the view configuration outside of a session.
 *
 * Supported in version 1.12 and above.
 *
 * @param root    The libmonado state.
 * @param percent The scale in percent, in the range [10, 500].
 *
 * @return MND_SUCCESS on success, MND_ERROR_INVALID_VALUE if out of range
 */
mnd_result_t
mnd_root_set_default_view_scale(mnd_root_t *root, float percent);

/*!
 * Get the default frame divisor applied to clients, a divisor of N means
 * clients render every Nth display frame and the compositor reprojects in
 * between, 1 means no frame rate cap.
 *
 * Supported in version 1.12 and above.
 *
 * @param root             The libmonado state.
 * @param[out] out_divisor Pointer to populate with the frame divisor.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_default_frame_divisor(mnd_root_t *root, uint32_t *out_divisor);

/*!
 * Set the default frame divisor applied to clients, see
 * @ref mnd_root_get_default_frame_divisor. It is applied to every client
 * that creates a session afterwards, and to all connected clients that don't
 * have a per-client divisor set with @ref mnd_root_set_client_frame_divisor.
 *
 * Supported in version 1.12 and above.
 *
 * @param root    The libmonado state.
 * @param divisor The frame divisor, in the range [1, 4].
 *
 * @return MND_SUCCESS on success, MND_ERROR_INVALID_VALUE if out of range
 */
mnd_result_t
mnd_root_set_default_frame_divisor(mnd_root_t *root, uint32_t divisor);

/*!
 * Set the frame divisor of a single client, overriding the default set with
 * @ref mnd_root_set_default_frame_divisor.
 *
 * Supported in version 1.12 and above.
 *
 * @param root      The libmonado state.
 * @param client_id ID of the client to set the frame divisor for.
 * @param divisor   The frame divisor in the range [1, 4], or 0 to clear the
 *                  override so the client follows the default again.
 *
 * @return MND_SUCCESS on success, MND_ERROR_INVALID_VALUE if out of range
 */
mnd_result_t
mnd_root_set_client_frame_divisor(mnd_root_t *root, uint32_t client_id, uint32_t divisor);

/*!
 * Maximum number of display refresh rates @ref mnd_root_get_display_refresh_rates returns.
 *
 * Supported in version 1.12 and above.
 */
#define MND_MAX_DISPLAY_REFRESH_RATES 16

/*!
 * Get the display refresh rates (in Hz) the headset supports, this does not
 * need an OpenXR session to be running.
 *
 * Supported in version 1.12 and above.
 *
 * @param root          The libmonado state.
 * @param[out] out_count    Number of rates written to @p out_rates_hz.
 * @param[out] out_rates_hz Array with room for @ref MND_MAX_DISPLAY_REFRESH_RATES
 *                          floats, filled in ascending order. May be NULL to
 *                          only query the count.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_display_refresh_rates(mnd_root_t *root, uint32_t *out_count, float *out_rates_hz);

/*!
 * Get the current display refresh rate (in Hz) of the headset.
 *
 * Supported in version 1.12 and above.
 *
 * @param root        The libmonado state.
 * @param[out] out_hz The current refresh rate.
 *
 * @return MND_SUCCESS on success
 */
mnd_result_t
mnd_root_get_display_refresh_rate(mnd_root_t *root, float *out_hz);

/*!
 * Request the headset to switch to the given display refresh rate (in Hz),
 * must be one of the rates from @ref mnd_root_get_display_refresh_rates. This
 * does not need an OpenXR session to be running; running sessions get a
 * display-refresh-rate-changed event. Blocks until the compositor has
 * applied the change (a few hundred milliseconds, the display goes black for
 * the mode set) or a timeout of a few seconds.
 *
 * Supported in version 1.12 and above.
 *
 * @param root The libmonado state.
 * @param hz   The requested refresh rate.
 *
 * @return MND_SUCCESS on success, MND_ERROR_INVALID_VALUE if the rate is not
 *         supported, MND_ERROR_UNSUPPORTED_OPERATION if the compositor can not
 *         switch rates, MND_ERROR_OPERATION_FAILED otherwise (including the
 *         compositor failing to switch and reverting to the old rate).
 */
mnd_result_t
mnd_root_request_display_refresh_rate(mnd_root_t *root, float hz);

/*!
 * Set the display colour gain: a per-channel multiplier the compositor
 * applies to the final, linear, output colour of the headset display (before
 * sRGB encoding, clamped to [0, 1]), a white point / colour temperature tint
 * like SteamVR's hmdDisplayColorGain. (1, 1, 1) leaves the output untouched.
 * Applies to the whole system, does not need an OpenXR session and takes
 * effect from the next composited frame; it is not persisted across service
 * restarts (see XRT_COMPOSITOR_COLOR_GAIN for the startup value).
 *
 * Supported in version 1.13 and above.
 *
 * @since 1.13
 *
 * @param root The libmonado state.
 * @param r    Gain of the red channel, finite and in [0, 1].
 * @param g    Gain of the green channel, finite and in [0, 1].
 * @param b    Gain of the blue channel, finite and in [0, 1].
 *
 * @return MND_SUCCESS on success, MND_ERROR_INVALID_VALUE if any channel is
 *         not finite or outside [0, 1] (the gain is left unchanged),
 *         MND_ERROR_UNSUPPORTED_OPERATION if the service's compositor can not
 *         apply a gain, MND_ERROR_OPERATION_FAILED otherwise.
 */
mnd_result_t
mnd_root_set_display_color_gain(mnd_root_t *root, float r, float g, float b);

/*!
 * Get the current display colour gain, see @ref mnd_root_set_display_color_gain.
 *
 * Supported in version 1.13 and above.
 *
 * @since 1.13
 *
 * @param root       The libmonado state.
 * @param[out] out_r Gain of the red channel.
 * @param[out] out_g Gain of the green channel.
 * @param[out] out_b Gain of the blue channel.
 *
 * @return MND_SUCCESS on success, MND_ERROR_UNSUPPORTED_OPERATION if the
 *         service's compositor has no colour gain, MND_ERROR_OPERATION_FAILED
 *         otherwise.
 */
mnd_result_t
mnd_root_get_display_color_gain(mnd_root_t *root, float *out_r, float *out_g, float *out_b);

/*!
 * Switch the compositor's supersample filter on or off. With it an app image
 * that has more texels than the view it is shown in has pixels (a render
 * scale above 100%, see @ref mnd_root_set_default_view_scale) is read with
 * several samples per pixel and averaged, which removes the shimmer a single
 * sample gives and makes the image a little softer. Every pixel takes as many
 * samples as the texels it covers ask for, so towards the edge of a lens,
 * which squeezes the image there, it also acts at 100%. Takes effect from the
 * next frame.
 *
 * Supported in version 1.14 and above.
 *
 * @since 1.14
 *
 * @param root    The libmonado state.
 * @param enabled True to switch the filter on.
 *
 * @return MND_SUCCESS on success, MND_ERROR_UNSUPPORTED_OPERATION if the
 *         service's compositor has no such filter, MND_ERROR_OPERATION_FAILED
 *         otherwise.
 */
mnd_result_t
mnd_root_set_supersample_filter(mnd_root_t *root, bool enabled);

/*!
 * Is the compositor's supersample filter on, see
 * @ref mnd_root_set_supersample_filter.
 *
 * Supported in version 1.14 and above.
 *
 * @since 1.14
 *
 * @param root             The libmonado state.
 * @param[out] out_enabled True if the filter is on.
 *
 * @return MND_SUCCESS on success, MND_ERROR_UNSUPPORTED_OPERATION if the
 *         service's compositor has no such filter, MND_ERROR_OPERATION_FAILED
 *         otherwise.
 */
mnd_result_t
mnd_root_get_supersample_filter(mnd_root_t *root, bool *out_enabled);

/*!
 * What dynamic resolution makes of the main app, see
 * @ref mnd_root_get_dynamic_resolution_state.
 */
typedef enum mnd_dynamic_resolution_state
{
	//! Not turned on.
	MND_DYNAMIC_RESOLUTION_STATE_OFF = 0,
	//! Turned on, but suspended, see @ref mnd_root_set_dynamic_resolution_suspended.
	MND_DYNAMIC_RESOLUTION_STATE_SUSPENDED = 1,
	//! No app that renders.
	MND_DYNAMIC_RESOLUTION_STATE_NO_APP = 2,
	//! A change of the render scale is on its way, or the app is getting used to it.
	MND_DYNAMIC_RESOLUTION_STATE_SETTLING = 3,
	//! The frame rate is kept and the GPU has no room for more.
	MND_DYNAMIC_RESOLUTION_STATE_STEADY = 4,
	//! The frame rate is too low and the GPU is what limits it: the scale goes down.
	MND_DYNAMIC_RESOLUTION_STATE_GPU_BOUND = 5,
	//! The frame rate is too low but the GPU has time left: a lower scale would not help.
	MND_DYNAMIC_RESOLUTION_STATE_NOT_GPU_BOUND = 6,
	//! The frame rate is kept and the GPU has room: the scale goes up.
	MND_DYNAMIC_RESOLUTION_STATE_HEADROOM = 7,
	//! How busy the GPU is can not be read on this system (not an NVIDIA GPU): nothing is done.
	MND_DYNAMIC_RESOLUTION_STATE_NO_GPU_LOAD = 8,
} mnd_dynamic_resolution_state_t;

/*!
 * Set dynamic resolution up. While it is on the service changes the default
 * render scale (see @ref mnd_root_set_default_view_scale) by itself: up when
 * the GPU has been less busy than @p gpu_target_percent allows for
 * @p raise_after_s, down when the main app has been below the frame rate for
 * @p lower_after_s with the GPU about that busy, never by itself outside of
 * @p min_percent to @p max_percent. An app
 * that is slow for another reason (its CPU) keeps its scale. How busy the GPU
 * is comes from its driver, which only NVIDIA's lets the service read. Every change is
 * looked at again a few seconds later, and is taken back and not tried again
 * for some minutes if it did not do what it was for.
 *
 * A render scale set by hand while it is on is where it goes on from, also
 * outside of the range (it then stays until the app does not keep its frame
 * rate with it), where the scale returns to when no app runs, and what comes
 * back when dynamic resolution is turned off.
 * @ref mnd_root_get_default_view_scale gives the scale in use.
 *
 * The settings are kept over a restart of the service. Values out of range
 * are brought into it: the frame rate to 10 to 1000, the scales to 10 to 500
 * with the highest not below the lowest, the times to 0.5 to 600 seconds, the
 * GPU target to 50 to 100.
 *
 * Supported in version 1.15 and above.
 *
 * @since 1.15
 *
 * @param root          The libmonado state.
 * @param enabled       True to turn it on.
 * @param target_fps    The frame rate to keep. What the display shows of the
 *                      app (its refresh rate over the frame divisor) is used
 *                      if that is less.
 * @param min_percent   Lowest render scale, in percent of the pixel count.
 * @param max_percent   Highest render scale, in percent of the pixel count.
 * @param lower_after_s Seconds the frame rate has to be too low before the
 *                      scale is lowered.
 * @param raise_after_s Seconds the GPU has to have room before the scale is
 *                      raised.
 * @param gpu_target_percent How busy the scale may make the GPU, in percent
 *                      of the time, 50 to 100: the scale is raised up to
 *                      this. With more than 95 the GPU runs at its limit and
 *                      the scale comes down as soon as frames are missing.
 *
 * @return MND_SUCCESS on success, MND_ERROR_INVALID_VALUE if a value is not
 *         a number, MND_ERROR_OPERATION_FAILED otherwise.
 */
mnd_result_t
mnd_root_set_dynamic_resolution(mnd_root_t *root,
                                bool enabled,
                                float target_fps,
                                float min_percent,
                                float max_percent,
                                float lower_after_s,
                                float raise_after_s,
                                float gpu_target_percent);

/*!
 * The settings of dynamic resolution, see
 * @ref mnd_root_set_dynamic_resolution. Any of the out pointers may be NULL.
 *
 * Supported in version 1.15 and above.
 *
 * @since 1.15
 *
 * @return MND_SUCCESS on success, MND_ERROR_OPERATION_FAILED otherwise.
 */
mnd_result_t
mnd_root_get_dynamic_resolution(mnd_root_t *root,
                                bool *out_enabled,
                                float *out_target_fps,
                                float *out_min_percent,
                                float *out_max_percent,
                                float *out_lower_after_s,
                                float *out_raise_after_s,
                                float *out_gpu_target_percent);

/*!
 * Have dynamic resolution leave the render scale alone until told otherwise.
 * For a program that wants a scale of its own for a while, such as a low one
 * while the user sleeps: suspend, set the scale, and later set the scale back
 * and end the suspension. It does not change whether dynamic resolution is
 * turned on, does nothing if it is off, and is not kept over a restart of the
 * service.
 *
 * Supported in version 1.15 and above.
 *
 * @since 1.15
 *
 * @param root      The libmonado state.
 * @param suspended True to suspend, false to let it work again.
 *
 * @return MND_SUCCESS on success, MND_ERROR_OPERATION_FAILED otherwise.
 */
mnd_result_t
mnd_root_set_dynamic_resolution_suspended(mnd_root_t *root, bool suspended);

/*!
 * What dynamic resolution is doing. Any of the out pointers may be NULL.
 *
 * Supported in version 1.15 and above.
 *
 * @since 1.15
 *
 * @param root                      The libmonado state.
 * @param[out] out_suspended        True if it was told to leave the scale alone.
 * @param[out] out_state            What it makes of the main app.
 * @param[out] out_fps              The frame rate of the main app, zero if
 *                                  none renders or it is off.
 * @param[out] out_gpu_load_percent The share of the time the GPU is busy, in
 *                                  percent, as its driver tells it.
 *
 * @return MND_SUCCESS on success, MND_ERROR_OPERATION_FAILED otherwise.
 */
mnd_result_t
mnd_root_get_dynamic_resolution_state(mnd_root_t *root,
                                      bool *out_suspended,
                                      mnd_dynamic_resolution_state_t *out_state,
                                      float *out_fps,
                                      float *out_gpu_load_percent);

#ifdef __cplusplus
}
#endif
