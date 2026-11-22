// Copyright 2026, Monado contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Test that the space overseer refuses broken reference space offsets,
 *        and that a device pose held still moves with the playspace.
 */

#include "catch_amalgamated.hpp"

#include "xrt/xrt_session.h"
#include "xrt/xrt_space.h"
#include "math/m_api.h"

#include "util/u_device.h"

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


//! A device that is always at the same place: 1 m up, 2 m in front.
static xrt_result_t
fixed_tracked_pose(struct xrt_device *xdev,
                   enum xrt_input_name name,
                   int64_t at_timestamp_ns,
                   struct xrt_space_relation *out_relation)
{
	*out_relation = {};
	out_relation->relation_flags = (enum xrt_space_relation_flags)(
	    XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
	    XRT_SPACE_RELATION_POSITION_TRACKED_BIT | XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT);
	out_relation->pose = {{0.f, 0.f, 0.f, 1.f}, {0.f, 1.f, -2.f}};
	return XRT_SUCCESS;
}

TEST_CASE("A device pose held still moves with the playspace")
{
	Overseer o;
	struct b_space_overseer *uso = (struct b_space_overseer *)o.xso;

	// A controller in a tracking origin at the root.
	struct xrt_device xdev = {};
	xdev.get_tracked_pose = fixed_tracked_pose;
	struct xrt_pose identity = XRT_POSE_IDENTITY;
	struct xrt_space *origin = nullptr;
	REQUIRE(b_space_overseer_create_offset_space(uso, o.xso->semantic.root, &identity, &origin) == XRT_SUCCESS);
	b_space_overseer_link_space_to_device(uso, origin, &xdev);
	struct xrt_space *grip = nullptr;
	REQUIRE(xrt_space_overseer_create_pose_space(o.xso, &xdev, XRT_INPUT_GENERIC_TRACKER_POSE, &grip) ==
	        XRT_SUCCESS);

	auto locate = [&]() {
		struct xrt_space_relation rel = {};
		REQUIRE(xrt_space_overseer_locate_space(o.xso, o.xso->semantic.stage, &identity, 1000, grip, &identity,
		                                        &rel) == XRT_SUCCESS);
		return rel.pose.position;
	};

	// Live: where the device says it is.
	struct xrt_vec3 live = locate();
	CHECK(live.x == Catch::Approx(0.f));
	CHECK(live.y == Catch::Approx(1.f));
	CHECK(live.z == Catch::Approx(-2.f));

	// Held half a metre to the right of where it really is.
	struct xrt_space_relation held = {};
	fixed_tracked_pose(&xdev, XRT_INPUT_GENERIC_TRACKER_POSE, 1000, &held);
	held.pose.position.x = 0.5f;
	REQUIRE(u_device_held_poses_add(&xdev, XRT_INPUT_GENERIC_TRACKER_POSE, &held));
	struct xrt_vec3 frozen = locate();
	CHECK(frozen.x == Catch::Approx(0.5f));
	CHECK(frozen.y == Catch::Approx(1.f));
	CHECK(frozen.z == Catch::Approx(-2.f));

	// Another pose of the same device is not held.
	struct xrt_space_relation other = {};
	CHECK_FALSE(u_device_held_pose_get(&xdev, XRT_INPUT_GENERIC_HEAD_POSE, &other));

	// The playspace is moved 3 m along x: the held pose goes with it, as a live one does.
	struct xrt_pose moved = {{0.f, 0.f, 0.f, 1.f}, {3.f, 0.f, 0.f}};
	REQUIRE(xrt_space_overseer_set_reference_space_offset(o.xso, XRT_SPACE_REFERENCE_TYPE_STAGE, &moved) ==
	        XRT_SUCCESS);
	struct xrt_vec3 frozen_moved = locate();
	CHECK(frozen_moved.x - frozen.x == Catch::Approx(-3.f));
	CHECK(frozen_moved.y == Catch::Approx(1.f));
	CHECK(frozen_moved.z == Catch::Approx(-2.f));

	// Let go: live again, in the moved playspace.
	u_device_held_poses_clear();
	struct xrt_vec3 live_moved = locate();
	CHECK(live_moved.x - live.x == Catch::Approx(-3.f));
	CHECK(frozen_moved.x - live_moved.x == Catch::Approx(0.5f));

	xrt_space_reference(&grip, nullptr);
	xrt_space_reference(&origin, nullptr);
}
