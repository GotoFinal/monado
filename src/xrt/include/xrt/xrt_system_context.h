// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Header for @ref xrt_system_context and @ref xrt_system_node.
 * @author Jakob Bornecrantz <tbornecrantz@nvidia.com>
 * @ingroup xrt_iface
 */

#pragma once

#include "xrt/xrt_compiler.h"
#include "xrt/xrt_defines.h"
#include "xrt/xrt_results.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif


/*!
 * @interface xrt_system_node
 *
 * Embedded in system-owned objects that participate in two-phase LIFO teardown
 * via an @ref xrt_system_context. Unlike @ref xrt_frame_node, this struct has
 * no intrusive list pointers; the context tracks nodes externally. None of the
 * callbacks may be NULL.
 *
 * @see container_of, xrt_system_context, hotplug
 * @ingroup xrt_iface
 */
struct xrt_system_node
{
	/*!
	 * Phase 1 of teardown.
	 *
	 * Stop threads, producers, and callbacks while sibling nodes are still
	 * alive. Passive, thread-safe APIs must stay usable until @ref destroy
	 * runs. Provide a no-op callback if there is nothing to stop.
	 *
	 * @param node Pointer to self.
	 */
	void (*break_apart)(struct xrt_system_node *node);

	/*!
	 * Phase 2 of teardown.
	 *
	 * Free resources and memory after @ref break_apart has finished on all
	 * nodes in the @ref xrt_system_context.
	 *
	 * @param node Pointer to self.
	 */
	void (*destroy)(struct xrt_system_node *node);
};

/*!
 * @interface xrt_system_context
 *
 * System-internal registry and two-phase LIFO teardown coordinator for
 * @ref xrt_system_node objects. Moves monotonically through three states:
 *
 * - `RUNNING`: Normal operation; @ref change_enter sets `*out_entered = true`.
 * - `DRAINING`: Teardown started, waiting for active change sections to finish.
 *   @ref change_enter sets `*out_entered = false`; in-flight sections may
 *   still call @ref node_add / @ref node_remove before @ref change_leave.
 * - `BREAKING_APART`: All change sections have drained and teardown is running.
 *   @ref node_add and @ref node_remove are invalid (assert in debug builds,
 *   return @ref XRT_ERROR_SYSTEM_CONTEXT_TEARING_DOWN in `NDEBUG` builds).
 *
 * Intentionally has no `destroy` method; it is internal to the system
 * implementation (never exposed to state trackers or over IPC) and torn down
 * directly by its owner. See @ref hotplug for change-section rules and how
 * @ref xrt_frame_context lifetimes relate to this context.
 *
 * @see xrt_system_node, hotplug
 * @ingroup xrt_iface
 */
struct xrt_system_context
{
	/*!
	 * Add a @ref xrt_system_node to this context.
	 *
	 * @param xsctx Pointer to self.
	 * @param node  Node to add; `break_apart` and `destroy` must be non-NULL.
	 *
	 * @return @ref XRT_SUCCESS on success,
	 *         @ref XRT_ERROR_INVALID_ARGUMENT if either callback is NULL,
	 *         @ref XRT_ERROR_SYSTEM_NODE_ALREADY_ADDED if already added,
	 *         @ref XRT_ERROR_SYSTEM_CONTEXT_TEARING_DOWN if in `BREAKING_APART`,
	 *         @ref XRT_ERROR_SYSTEM_CONTEXT_LIMIT_REACHED if the context is full, or
	 *         @ref XRT_ERROR_ALLOCATION on out-of-memory.
	 */
	xrt_result_t (*node_add)(struct xrt_system_context *xsctx, struct xrt_system_node *node);

	/*!
	 * Remove a previously added @ref xrt_system_node from this context.
	 *
	 * The context will no longer call its callbacks during teardown; the
	 * relative order of remaining nodes is preserved.
	 *
	 * @param xsctx Pointer to self.
	 * @param node  Node to remove.
	 *
	 * @return @ref XRT_SUCCESS on success,
	 *         @ref XRT_ERROR_SYSTEM_NODE_NOT_ADDED if not currently added, or
	 *         @ref XRT_ERROR_SYSTEM_CONTEXT_TEARING_DOWN if in `BREAKING_APART`.
	 */
	xrt_result_t (*node_remove)(struct xrt_system_context *xsctx, struct xrt_system_node *node);

	/*!
	 * Enter a change section for adding or removing nodes.
	 *
	 * In `RUNNING`, increments the active change count and sets
	 * `*out_entered = true` (caller must later call @ref change_leave). In
	 * `DRAINING` or `BREAKING_APART`, sets `*out_entered = false` (caller
	 * must NOT call @ref change_leave).
	 *
	 * Sections must stay bounded and must not be nested on the same thread;
	 * see @ref hotplug.
	 *
	 * @param      xsctx       Pointer to self.
	 * @param[out] out_entered True if entered, false if teardown has started.
	 *
	 * @return @ref XRT_SUCCESS on success, or
	 *         @ref XRT_ERROR_SYSTEM_CONTEXT_LIMIT_REACHED if the active
	 *         change count would overflow.
	 */
	xrt_result_t (*change_enter)(struct xrt_system_context *xsctx, bool *out_entered);

	/*!
	 * Leave a change section previously entered via @ref change_enter.
	 *
	 * Must be called once for each @ref change_enter that set
	 * `*out_entered = true`.
	 *
	 * @param xsctx Pointer to self.
	 *
	 * @return @ref XRT_SUCCESS on success, or
	 *         @ref XRT_ERROR_INVALID_ARGUMENT if no change section is active
	 *         (asserts in debug builds).
	 */
	xrt_result_t (*change_leave)(struct xrt_system_context *xsctx);
};


/*
 *
 * Inline functions.
 *
 */

/*!
 * @copydoc xrt_system_context::node_add
 *
 * Helper for calling through the function pointer.
 *
 * @public @memberof xrt_system_context
 */
XRT_NONNULL_ALL static inline xrt_result_t
xrt_system_context_node_add(struct xrt_system_context *xsctx, struct xrt_system_node *node)
{
	return xsctx->node_add(xsctx, node);
}

/*!
 * @copydoc xrt_system_context::node_remove
 *
 * Helper for calling through the function pointer.
 *
 * @public @memberof xrt_system_context
 */
XRT_NONNULL_ALL static inline xrt_result_t
xrt_system_context_node_remove(struct xrt_system_context *xsctx, struct xrt_system_node *node)
{
	return xsctx->node_remove(xsctx, node);
}

/*!
 * @copydoc xrt_system_context::change_enter
 *
 * Helper for calling through the function pointer.
 *
 * @public @memberof xrt_system_context
 */
XRT_NONNULL_ALL static inline xrt_result_t
xrt_system_context_change_enter(struct xrt_system_context *xsctx, bool *out_entered)
{
	return xsctx->change_enter(xsctx, out_entered);
}

/*!
 * @copydoc xrt_system_context::change_leave
 *
 * Helper for calling through the function pointer.
 *
 * @public @memberof xrt_system_context
 */
XRT_NONNULL_ALL static inline xrt_result_t
xrt_system_context_change_leave(struct xrt_system_context *xsctx)
{
	return xsctx->change_leave(xsctx);
}


#ifdef __cplusplus
}
#endif
