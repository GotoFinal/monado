// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Tests for glue/g_system_context.hpp
 * @author Jakob Bornecrantz <tbornecrantz@nvidia.com>
 */

#include "glue/g_frame_node.hpp"
#include "glue/g_system_context.hpp"

#include "catch_amalgamated.hpp"

#include <stdexcept>


namespace {

class RecordingSystemContext : public xrt::util::SystemContextBase<RecordingSystemContext>
{
public:
	int add_count = 0;
	int remove_count = 0;
	int enter_count = 0;
	int leave_count = 0;
	struct xrt_system_node *last_added = nullptr;
	struct xrt_system_node *last_removed = nullptr;
	bool next_entered = true;

	xrt_result_t
	nodeAdd(struct xrt_system_node *node)
	{
		add_count++;
		last_added = node;
		return XRT_SUCCESS;
	}

	xrt_result_t
	nodeRemove(struct xrt_system_node *node)
	{
		remove_count++;
		last_removed = node;
		return XRT_SUCCESS;
	}

	xrt_result_t
	changeEnter(bool *out_entered)
	{
		enter_count++;
		*out_entered = next_entered;
		return XRT_SUCCESS;
	}

	xrt_result_t
	changeLeave()
	{
		leave_count++;
		return XRT_SUCCESS;
	}
};

class ThrowingSystemContext : public xrt::util::SystemContextBase<ThrowingSystemContext>
{
public:
	xrt_result_t
	nodeAdd(struct xrt_system_node *)
	{
		throw std::runtime_error("nodeAdd failed");
	}

	xrt_result_t
	nodeRemove(struct xrt_system_node *)
	{
		throw std::runtime_error("nodeRemove failed");
	}

	xrt_result_t
	changeEnter(bool *)
	{
		throw std::runtime_error("changeEnter failed");
	}

	xrt_result_t
	changeLeave()
	{
		throw std::runtime_error("changeLeave failed");
	}
};

class MultiBaseSystemContext : public xrt::util::FrameNodeBase<MultiBaseSystemContext>,
                               public xrt::util::SystemContextBase<MultiBaseSystemContext>
{
public:
	int leave_count = 0;

	void
	breakApart()
	{}

	static void
	destroyFrameNode(struct xrt_frame_node *)
	{}

	xrt_result_t
	nodeAdd(struct xrt_system_node *)
	{
		return XRT_SUCCESS;
	}

	xrt_result_t
	nodeRemove(struct xrt_system_node *)
	{
		return XRT_SUCCESS;
	}

	xrt_result_t
	changeEnter(bool *out_entered)
	{
		*out_entered = true;
		return XRT_SUCCESS;
	}

	xrt_result_t
	changeLeave()
	{
		leave_count++;
		return XRT_SUCCESS;
	}
};

} // namespace


TEST_CASE("SystemContextBase: C callbacks are installed", "[glue][system_context]")
{
	RecordingSystemContext ctx;
	xrt_system_context *xsctx = ctx.getSystemContext();

	CHECK(xsctx->node_add != nullptr);
	CHECK(xsctx->node_remove != nullptr);
	CHECK(xsctx->change_enter != nullptr);
	CHECK(xsctx->change_leave != nullptr);
}

TEST_CASE("SystemContextBase: calls through C interface reach derived class", "[glue][system_context]")
{
	RecordingSystemContext ctx;
	xrt_system_context *xsctx = ctx.getSystemContext();
	xrt_system_node node = {};

	CHECK(xrt_system_context_node_add(xsctx, &node) == XRT_SUCCESS);
	CHECK(ctx.add_count == 1);
	CHECK(ctx.last_added == &node);

	CHECK(xrt_system_context_node_remove(xsctx, &node) == XRT_SUCCESS);
	CHECK(ctx.remove_count == 1);
	CHECK(ctx.last_removed == &node);

	bool entered = false;
	CHECK(xrt_system_context_change_enter(xsctx, &entered) == XRT_SUCCESS);
	CHECK(ctx.enter_count == 1);
	CHECK(entered);

	ctx.next_entered = false;
	CHECK(xrt_system_context_change_enter(xsctx, &entered) == XRT_SUCCESS);
	CHECK(ctx.enter_count == 2);
	CHECK(!entered);

	CHECK(xrt_system_context_change_leave(xsctx) == XRT_SUCCESS);
	CHECK(ctx.leave_count == 1);
}

TEST_CASE("SystemContextBase: pointer recovery round trips", "[glue][system_context]")
{
	RecordingSystemContext ctx;
	xrt_system_context *xsctx = ctx.getSystemContext();

	CHECK(RecordingSystemContext::fromSystemContext(xsctx) == &ctx);

	const RecordingSystemContext &cctx = ctx;
	CHECK(RecordingSystemContext::fromSystemContext(cctx.getSystemContext()) == &cctx);
	CHECK(&ctx.derived() == &ctx);
	CHECK(&cctx.derived() == &cctx);
}

TEST_CASE("SystemContextBase: exceptions are caught", "[glue][system_context]")
{
	ThrowingSystemContext ctx;
	xrt_system_context *xsctx = ctx.getSystemContext();
	xrt_system_node node = {};
	bool entered = false;

	CHECK(xrt_system_context_node_add(xsctx, &node) == XRT_ERROR_UNCAUGHT_EXCEPTION);
	CHECK(xrt_system_context_node_remove(xsctx, &node) == XRT_ERROR_UNCAUGHT_EXCEPTION);
	CHECK(xrt_system_context_change_enter(xsctx, &entered) == XRT_ERROR_UNCAUGHT_EXCEPTION);
	CHECK(xrt_system_context_change_leave(xsctx) == XRT_ERROR_UNCAUGHT_EXCEPTION);
}

TEST_CASE("SystemContextBase: works alongside other glue bases", "[glue][system_context]")
{
	MultiBaseSystemContext ctx;

	CHECK(xrt_system_context_change_leave(ctx.getSystemContext()) == XRT_SUCCESS);
	CHECK(ctx.leave_count == 1);
	CHECK(MultiBaseSystemContext::fromSystemContext(ctx.getSystemContext()) == &ctx);
	CHECK(MultiBaseSystemContext::fromFrameNode(ctx.getFrameNode()) == &ctx);
}
