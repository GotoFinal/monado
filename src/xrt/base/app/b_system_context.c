// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Base implementation of @ref xrt_system_context.
 * @author Jakob Bornecrantz <tbornecrantz@nvidia.com>
 * @ingroup base
 */

#include "b_system_context.h"

#include "util/u_logging.h"
#include "util/u_misc.h"

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>


static_assert(B_SYSTEM_CONTEXT_MAX_NODES < SIZE_MAX / 4, "B_SYSTEM_CONTEXT_MAX_NODES is too large");


/*
 *
 * Helpers.
 *
 */

static inline struct b_system_context *
b_system_context(struct xrt_system_context *xsctx)
{
	return container_of(xsctx, struct b_system_context, base);
}

/*!
 * Make sure there is room for one more node, must be called with the mutex held.
 */
static xrt_result_t
ensure_capacity_locked(struct b_system_context *bsctx)
{
	if (bsctx->node_count < bsctx->node_capacity) {
		return XRT_SUCCESS;
	}

	if (bsctx->node_capacity >= B_SYSTEM_CONTEXT_MAX_NODES) {
		U_LOG_E("System context is full (%d nodes)", B_SYSTEM_CONTEXT_MAX_NODES);
		return XRT_ERROR_SYSTEM_CONTEXT_LIMIT_REACHED;
	}

	size_t new_capacity = bsctx->node_capacity == 0 ? 8 : bsctx->node_capacity * 2;
	if (new_capacity > B_SYSTEM_CONTEXT_MAX_NODES) {
		new_capacity = B_SYSTEM_CONTEXT_MAX_NODES;
	}

	struct xrt_system_node **nodes = U_TYPED_ARRAY_CALLOC(struct xrt_system_node *, new_capacity);
	if (nodes == NULL) {
		U_LOG_E("Failed to allocate system context node array");
		return XRT_ERROR_ALLOCATION;
	}

	for (size_t i = 0; i < bsctx->node_count; i++) {
		nodes[i] = bsctx->nodes[i];
	}

	free(bsctx->nodes);
	bsctx->nodes = nodes;
	bsctx->node_capacity = new_capacity;

	return XRT_SUCCESS;
}


/*
 *
 * Member functions.
 *
 */

static xrt_result_t
node_add(struct xrt_system_context *xsctx, struct xrt_system_node *node)
{
	struct b_system_context *bsctx = b_system_context(xsctx);
	xrt_result_t xret = XRT_SUCCESS;

	if (node->break_apart == NULL || node->destroy == NULL) {
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	os_mutex_lock(&bsctx->mutex);

	if (bsctx->state == B_SYSTEM_CONTEXT_STATE_BREAKING_APART) {
		U_LOG_E("Attempted to add system node while system context is breaking apart");
		assert(false);
		xret = XRT_ERROR_SYSTEM_CONTEXT_TEARING_DOWN;
		goto err_unlock;
	}

	for (size_t i = 0; i < bsctx->node_count; i++) {
		if (bsctx->nodes[i] == node) {
			xret = XRT_ERROR_SYSTEM_NODE_ALREADY_ADDED;
			goto err_unlock;
		}
	}

	xret = ensure_capacity_locked(bsctx);
	U_LOG_CHK_WITH_GOTO(u_log_get_global_level(), xret, "ensure_capacity_locked", err_unlock);

	bsctx->nodes[bsctx->node_count++] = node;

	os_mutex_unlock(&bsctx->mutex);

	return XRT_SUCCESS;

err_unlock:
	os_mutex_unlock(&bsctx->mutex);

	return xret;
}

static xrt_result_t
node_remove(struct xrt_system_context *xsctx, struct xrt_system_node *node)
{
	struct b_system_context *bsctx = b_system_context(xsctx);

	os_mutex_lock(&bsctx->mutex);

	if (bsctx->state == B_SYSTEM_CONTEXT_STATE_BREAKING_APART) {
		U_LOG_E("Attempted to remove system node while system context is breaking apart");
		os_mutex_unlock(&bsctx->mutex);
		assert(false);
		return XRT_ERROR_SYSTEM_CONTEXT_TEARING_DOWN;
	}

	size_t idx = 0;
	while (idx < bsctx->node_count && bsctx->nodes[idx] != node) {
		idx++;
	}

	if (idx >= bsctx->node_count) {
		os_mutex_unlock(&bsctx->mutex);
		return XRT_ERROR_SYSTEM_NODE_NOT_ADDED;
	}

	for (size_t j = idx + 1; j < bsctx->node_count; j++) {
		bsctx->nodes[j - 1] = bsctx->nodes[j];
	}

	bsctx->node_count--;
	bsctx->nodes[bsctx->node_count] = NULL;

	os_mutex_unlock(&bsctx->mutex);

	return XRT_SUCCESS;
}

static xrt_result_t
change_enter(struct xrt_system_context *xsctx, bool *out_entered)
{
	struct b_system_context *bsctx = b_system_context(xsctx);
	xrt_result_t xret = XRT_SUCCESS;

	os_mutex_lock(&bsctx->mutex);

	if (bsctx->state != B_SYSTEM_CONTEXT_STATE_RUNNING) {
		os_mutex_unlock(&bsctx->mutex);
		*out_entered = false;
		return XRT_SUCCESS;
	}

	if (bsctx->change_count == UINT32_MAX) {
		U_LOG_E("System context change section count overflow");
		assert(false);
		xret = XRT_ERROR_SYSTEM_CONTEXT_LIMIT_REACHED;
		goto err_unlock;
	}

	bsctx->change_count++;

	os_mutex_unlock(&bsctx->mutex);

	*out_entered = true;

	return XRT_SUCCESS;

err_unlock:
	os_mutex_unlock(&bsctx->mutex);

	return xret;
}

static xrt_result_t
change_leave(struct xrt_system_context *xsctx)
{
	struct b_system_context *bsctx = b_system_context(xsctx);

	os_mutex_lock(&bsctx->mutex);

	if (bsctx->change_count == 0) {
		U_LOG_E("Attempted to leave system context change section when none is active");
		os_mutex_unlock(&bsctx->mutex);
		assert(false);
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	bsctx->change_count--;

	if (bsctx->change_count == 0 && bsctx->state == B_SYSTEM_CONTEXT_STATE_DRAINING) {
		bsctx->state = B_SYSTEM_CONTEXT_STATE_BREAKING_APART;
		os_cond_signal(&bsctx->cond);
	}

	os_mutex_unlock(&bsctx->mutex);

	return XRT_SUCCESS;
}


/*
 *
 * 'Exported' functions.
 *
 */

bool
b_system_context_init(struct b_system_context *bsctx)
{
	U_ZERO(bsctx);

	bsctx->base.node_add = node_add;
	bsctx->base.node_remove = node_remove;
	bsctx->base.change_enter = change_enter;
	bsctx->base.change_leave = change_leave;
	bsctx->state = B_SYSTEM_CONTEXT_STATE_RUNNING;

	if (os_mutex_init(&bsctx->mutex) != 0) {
		U_LOG_E("Failed to initialize system context mutex");
		return false;
	}

	if (os_cond_init(&bsctx->cond) != 0) {
		U_LOG_E("Failed to initialize system context cond");
		os_mutex_destroy(&bsctx->mutex);
		return false;
	}

	return true;
}

void
b_system_context_fini(struct b_system_context *bsctx)
{
	os_mutex_lock(&bsctx->mutex);

	assert(bsctx->state == B_SYSTEM_CONTEXT_STATE_RUNNING);
	bsctx->state = B_SYSTEM_CONTEXT_STATE_DRAINING;

	while (bsctx->change_count > 0) {
		os_cond_wait(&bsctx->cond, &bsctx->mutex);
	}

	bsctx->state = B_SYSTEM_CONTEXT_STATE_BREAKING_APART;

	struct xrt_system_node **nodes = bsctx->nodes;
	size_t count = bsctx->node_count;
	bsctx->nodes = NULL;
	bsctx->node_count = 0;
	bsctx->node_capacity = 0;

	os_mutex_unlock(&bsctx->mutex);

	for (size_t i = count; i > 0; i--) {
		struct xrt_system_node *node = nodes[i - 1];
		assert(node->break_apart != NULL);
		node->break_apart(node);
	}

	for (size_t i = count; i > 0; i--) {
		struct xrt_system_node *node = nodes[i - 1];
		node->destroy(node);
	}

	free(nodes);

	os_cond_destroy(&bsctx->cond);
	os_mutex_destroy(&bsctx->mutex);
}
