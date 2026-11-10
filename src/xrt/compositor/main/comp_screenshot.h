// Copyright 2026, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  In-headset screenshot capture (off-thread PNG writer).
 * @ingroup comp_main
 */
#pragma once

#include "xrt/xrt_compiler.h"
#include "xrt/xrt_frame.h"
#include "os/os_threading.h"

#include "main/comp_mirror_to_debug_gui.h"

#include <stdatomic.h>

#ifdef __cplusplus
extern "C" {
#endif


/*!
 * Off-thread screenshot writer. Readback frames whose GPU copy has only been
 * submitted (@ref comp_mirror_blit_to_frame_async) are queued here: the worker
 * thread waits for the GPU, encodes the PNG and writes it, so the compositor
 * thread blocks on none of that.
 *
 * @ingroup comp_main
 */
struct comp_screenshot
{
	struct os_thread_helper oth;
	//! Pending frame to write, protected by @ref oth. Owns one reference.
	struct xrt_frame *pending;
	//! The GPU work filling @ref pending, protected by @ref oth.
	struct comp_mirror_pending_blit pending_blit;
	//! Set while a submitted capture's GPU work has not been finished: the readback can't take another.
	atomic_bool gpu_busy;
	//! Where the frames come from, for finishing their GPU work.
	struct vk_bundle *vk;
	struct comp_mirror_to_debug_gui *readback;
	//! Directory screenshots are written to.
	char dir[512];
	//! Counter for filename uniqueness within a run.
	uint32_t counter;
};

/*!
 * Initialise and start the worker thread.
 *
 * @public @memberof comp_screenshot
 */
int
comp_screenshot_init(struct comp_screenshot *cs, struct vk_bundle *vk, struct comp_mirror_to_debug_gui *readback);

/*!
 * True while the previous capture's GPU work is still pending: no new one can
 * be started until then.
 *
 * @public @memberof comp_screenshot
 */
bool
comp_screenshot_is_busy(struct comp_screenshot *cs);

/*!
 * Returns true if a screenshot has been requested (see @ref
 * u_screenshot_request) since the last call, clearing the request. Cheap to
 * poll once per frame.
 *
 * @public @memberof comp_screenshot
 */
bool
comp_screenshot_consume_request(struct comp_screenshot *cs);

/*!
 * Hand a readback frame and its pending GPU work to the worker thread to be
 * finished and written to disk. Takes ownership of the caller's reference to
 * @p frame.
 *
 * @public @memberof comp_screenshot
 */
void
comp_screenshot_submit(struct comp_screenshot *cs,
                       struct xrt_frame *frame,
                       const struct comp_mirror_pending_blit *blit);

/*!
 * Stop the worker thread and release resources. Must be called before the
 * readback pool that produced any queued frames is destroyed.
 *
 * @public @memberof comp_screenshot
 */
void
comp_screenshot_fini(struct comp_screenshot *cs);


#ifdef __cplusplus
}
#endif
