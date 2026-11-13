// Copyright 2026, Monado contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Test that the space overseer refuses broken reference space offsets.
 */

#include "catch_amalgamated.hpp"

#include "xrt/xrt_session.h"
#include "xrt/xrt_space.h"
#include "math/m_api.h"

#include "b_space_overseer.h"
#include "b_system_context.h"

#include <cmath>
#include <limits>


static int event_count = 0;

static xrt_result_t
count_event(struct xrt_session_event_sink *xses, const union xrt_session_event *xse)
{
	event_count++;
	return XRT_SUCCESS;
}

struct Overseer
{
	struct xrt_session_event_sink sink = {count_event};
	struct b_system_context bsctx = {};
	struct xrt_space_overseer *xso = nullptr;

	Overseer()
	{
		REQUIRE(b_system_context_init(&bsctx));
		struct b_space_overseer *uso = nullptr;
		REQUIRE(b_space_overseer_create(&bsctx.base, &sink, &uso) == XRT_SUCCESS);
		xso = (struct xrt_space_overseer *)uso;

		struct xrt_pose identity = XRT_POSE_IDENTITY;
		REQUIRE(b_space_overseer_create_offset_space(uso, xso->semantic.root, &identity,
		                                             &xso->semantic.stage) == XRT_SUCCESS);
		REQUIRE(b_space_overseer_create_offset_space(uso, xso->semantic.root, &identity,
		                                             &xso->semantic.local_floor) == XRT_SUCCESS);
	}

	~Overseer()
	{
		xso = nullptr;
		b_system_context_fini(&bsctx);
	}

	struct xrt_pose
	stage_offset()
	{
		struct xrt_pose out = {};
		REQUIRE(xrt_space_overseer_get_reference_space_offset(xso, XRT_SPACE_REFERENCE_TYPE_STAGE, &out) ==
		        XRT_SUCCESS);
		return out;
	}
};

TEST_CASE("Reference space offset: broken offsets are refused")
{
	Overseer o;

	struct xrt_pose good = {{0.f, 0.38268343f, 0.f, 0.92387953f}, {1.f, -0.5f, 2.f}};
	REQUIRE(xrt_space_overseer_set_reference_space_offset(o.xso, XRT_SPACE_REFERENCE_TYPE_STAGE, &good) ==
	        XRT_SUCCESS);

	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float inf = std::numeric_limits<float>::infinity();

	struct xrt_pose bad[] = {
	    {{nan, nan, nan, nan}, {0.f, 0.f, 0.f}}, // what a diverged playspace rotation sent
	    {{0.f, 0.f, 0.f, 0.f}, {0.f, 0.f, 0.f}}, // no rotation at all
	    {{0.f, 0.f, 0.f, 1.f}, {inf, 0.f, 0.f}}, // infinite position
	    {{0.f, 0.f, 0.f, 1.f}, {0.f, nan, 0.f}}, // NaN position
	    {{inf, 0.f, 0.f, 1.f}, {0.f, 0.f, 0.f}}, // infinite rotation
	};

	for (const struct xrt_pose &pose : bad) {
		int events_before = event_count;
		CHECK(xrt_space_overseer_set_reference_space_offset(o.xso, XRT_SPACE_REFERENCE_TYPE_STAGE, &pose) ==
		      XRT_ERROR_INVALID_ARGUMENT);
		CHECK(event_count == events_before); // apps are not told about a change that did not happen

		// The last good offset stays.
		struct xrt_pose now = o.stage_offset();
		CHECK(now.orientation.y == Catch::Approx(good.orientation.y));
		CHECK(now.orientation.w == Catch::Approx(good.orientation.w));
		CHECK(now.position.x == Catch::Approx(good.position.x));
		CHECK(now.position.z == Catch::Approx(good.position.z));
	}
}

TEST_CASE("Reference space offset: the rotation is normalized")
{
	Overseer o;

	// A yaw of 90 degrees, at twice the unit length.
	struct xrt_pose scaled = {{0.f, 1.4142135f, 0.f, 1.4142135f}, {0.f, 0.f, 0.f}};
	REQUIRE(xrt_space_overseer_set_reference_space_offset(o.xso, XRT_SPACE_REFERENCE_TYPE_STAGE, &scaled) ==
	        XRT_SUCCESS);

	struct xrt_pose now = o.stage_offset();
	CHECK(math_quat_validate(&now.orientation));
	CHECK(now.orientation.y == Catch::Approx(0.70710678f));
	CHECK(now.orientation.w == Catch::Approx(0.70710678f));
}
