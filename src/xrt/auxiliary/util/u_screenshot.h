// Copyright 2026, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Process-global one-shot screenshot request flag.
 * @ingroup aux_util
 *
 * A tiny thread-safe channel so an input driver in the service process can ask
 * the compositor to grab a screenshot, without depending on the compositor.
 */
#pragma once

#include "xrt/xrt_compiler.h"

#ifdef __cplusplus
extern "C" {
#endif


/*!
 * Request a one-shot screenshot of the view. Thread-safe.
 *
 * @ingroup aux_util
 */
void
u_screenshot_request(void);

/*!
 * Consume a pending request, returning true at most once per request. Polled
 * by the compositor once per frame.
 *
 * @ingroup aux_util
 */
bool
u_screenshot_consume_request(void);


#ifdef __cplusplus
}
#endif
