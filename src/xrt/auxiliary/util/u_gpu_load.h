// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  How busy the GPU is, as its driver tells it.
 * @ingroup aux_util
 */

#pragma once

#include "xrt/xrt_compiler.h"

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * A source of the GPU's load: NVIDIA's management library, loaded when asked
 * for, of the first NVIDIA GPU. There is none for other GPUs.
 *
 * @ingroup aux_util
 */
struct u_gpu_load;

/*!
 * Open the source, NULL if there is none. Takes some milliseconds, not for
 * a thread that draws.
 *
 * @param[out] out_name What the load is read from, for the log. May be NULL.
 * @param      name_size Size of @p out_name.
 *
 * @public @memberof u_gpu_load
 */
struct u_gpu_load *
u_gpu_load_create(char *out_name, size_t name_size);

/*!
 * The share of the last moment (a sixth of a second to a second, as the
 * driver has it) in which the GPU was busy, 0 to 1, whoever kept it busy.
 * Returns false if it could not be read.
 *
 * @public @memberof u_gpu_load
 */
bool
u_gpu_load_get(struct u_gpu_load *ugl, float *out_load);

/*!
 * @public @memberof u_gpu_load
 */
void
u_gpu_load_destroy(struct u_gpu_load **ugl_ptr);

#ifdef __cplusplus
}
#endif
