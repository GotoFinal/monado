// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Helpers shared between the IPC server handle functions.
 * @author Jakob Bornecrantz <tbornecrantz@nvidia.com>
 * @ingroup ipc_server
 */

#pragma once

#include "util/u_misc.h"

#include "server/ipc_server.h"


#ifdef __cplusplus
extern "C" {
#endif


/*
 *
 * IO blocking.
 *
 */

/*!
 * The @ref ipc_io_category of an input, @ref IPC_IO_CATEGORY_COUNT for the
 * ones no mode applies to: the head pose, face and body tracking.
 *
 * @ingroup ipc_server
 */
static inline enum ipc_io_category
ipc_server_input_io_category(enum xrt_input_name name)
{
	switch (XRT_GET_INPUT_TYPE(name)) {
	case XRT_INPUT_TYPE_POSE:
		return name == XRT_INPUT_GENERIC_HEAD_POSE ? IPC_IO_CATEGORY_COUNT : IPC_IO_CATEGORY_POSES;
	case XRT_INPUT_TYPE_HAND_TRACKING: return IPC_IO_CATEGORY_HAND_TRACKING;
	case XRT_INPUT_TYPE_BOOLEAN: return IPC_IO_CATEGORY_BUTTONS;
	case XRT_INPUT_TYPE_VEC1_ZERO_TO_ONE:
	case XRT_INPUT_TYPE_VEC1_MINUS_ONE_TO_ONE: return IPC_IO_CATEGORY_TRIGGERS;
	case XRT_INPUT_TYPE_VEC2_MINUS_ONE_TO_ONE:
	case XRT_INPUT_TYPE_VEC3_MINUS_ONE_TO_ONE: return IPC_IO_CATEGORY_THUMBSTICKS;
	case XRT_INPUT_TYPE_BODY_TRACKING:
	case XRT_INPUT_TYPE_FACE_TRACKING: return IPC_IO_CATEGORY_COUNT;
	}

	return IPC_IO_CATEGORY_COUNT;
}

/*!
 * The @ref ipc_io_mode that applies to @p category for this client.
 *
 * @ingroup ipc_server
 */
static inline enum ipc_io_mode
ipc_server_client_io_mode(volatile struct ipc_client_state *ics, enum ipc_io_category category)
{
	return (enum ipc_io_mode)ics->client_state.io_modes.modes[category];
}

/*!
 * Whether any input this client reads is changed by its IO modes.
 *
 * @ingroup ipc_server
 */
static inline bool
ipc_server_client_filters_inputs(volatile struct ipc_client_state *ics)
{
	for (uint32_t c = 0; c < IPC_IO_CATEGORY_COUNT; c++) {
		if (c != IPC_IO_CATEGORY_OUTPUTS && ics->client_state.io_modes.modes[c] != IPC_IO_MODE_PASS) {
			return true;
		}
	}

	return false;
}

/*!
 * Zero out the outputs if outputs are blocked for this client, in place.
 *
 * @ingroup ipc_server
 */
static inline void
ipc_server_client_filter_blocked_outputs(volatile struct ipc_client_state *ics,
                                         struct xrt_output *outputs,
                                         uint32_t output_count)
{
	if (ipc_server_client_io_mode(ics, IPC_IO_CATEGORY_OUTPUTS) != IPC_IO_MODE_ZERO) {
		return;
	}

	for (uint32_t i = 0; i < output_count; i++) {
		enum xrt_output_name name = outputs[i].name;

		// Keep the name, clients find outputs by name.
		U_ZERO(&outputs[i]);
		outputs[i].name = name;
	}
}


/*
 *
 * Validation.
 *
 */

/*!
 * Plain output calls copy the value as is, so reject PCM values: they hold
 * client pointers and must go through a varlen haptic output call.
 *
 * @ingroup ipc_server
 */
static inline xrt_result_t
ipc_server_validate_output_value(volatile struct ipc_client_state *ics, const struct xrt_output_value *value)
{
	if (value->type == XRT_OUTPUT_VALUE_TYPE_PCM_VIBRATION) {
		IPC_ERROR(ics->server, "PCM vibration must use a haptic output call");
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	return XRT_SUCCESS;
}

/*!
 * Reject haptic output calls with no samples, since the message channel can't
 * send zero bytes, or with more samples than the service will allocate, see
 * @ref IPC_MAX_PCM_HAPTIC_SAMPLES.
 *
 * @ingroup ipc_server
 */
static inline xrt_result_t
ipc_server_validate_pcm_haptic_buffer(volatile struct ipc_client_state *ics, const struct ipc_pcm_haptic_buffer *buffer)
{
	if (buffer->num_samples == 0) {
		IPC_ERROR(ics->server, "Sample count can't be zero");
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	if (buffer->num_samples > IPC_MAX_PCM_HAPTIC_SAMPLES) {
		IPC_ERROR(ics->server, "Sample count exceeds maximum allowed count (%u > %u)", buffer->num_samples,
		          IPC_MAX_PCM_HAPTIC_SAMPLES);
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	return XRT_SUCCESS;
}

#ifdef __cplusplus
}
#endif
