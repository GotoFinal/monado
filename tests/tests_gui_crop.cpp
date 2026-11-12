// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief The debug window's finder of the part of an eye's image that has
 *        picture in it: what it leaves out, how much black it keeps when it
 *        is allowed some, the shapes, and that it holds still.
 */

#include "catch_amalgamated.hpp"

#include "gui/gui_crop.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace {

const int N = GUI_CROP_CELLS;

struct Free
{
	void
	operator()(void *p) const
	{
		free(p);
	}
};

std::unique_ptr<gui_crop, Free>
make_crop()
{
	return std::unique_ptr<gui_crop, Free>((gui_crop *)calloc(1, sizeof(gui_crop)));
}

/*!
 * What a view looks like when the head has turned since the app drew its
 * image: the picture is a four cornered piece that leaves a strip at the
 * left and at the bottom black, at a slant. @p dx and @p dy move it, in
 * cells.
 */
bool
in_picture(int x, int y, int dx = 0, int dy = 0)
{
	const float fx = (float)(x - dx) + 0.5f;
	const float fy = (float)(y - dy) + 0.5f;

	// Left edge from 11% at the top to 17% at the bottom, bottom edge from 83% at the left to 93% at the right.
	const float left = (0.11f + 0.06f * fy / (float)N) * (float)N;
	const float bottom = (0.83f + 0.10f * fx / (float)N) * (float)N;

	return fx >= left && fy <= bottom;
}

std::vector<uint8_t>
make_look(int dx = 0, int dy = 0)
{
	std::vector<uint8_t> rgba((size_t)N * N * 4, 0);
	for (int y = 0; y < N; y++) {
		for (int x = 0; x < N; x++) {
			uint8_t *p = &rgba[((size_t)y * N + x) * 4];
			if (!in_picture(x, y, dx, dy)) {
				// Black that the app drew, as it does where the lens hides its image: alpha says nothing.
				p[3] = (x + y) % 2 == 0 ? 255 : 0;
				continue;
			}
			p[0] = 90;
			p[1] = 60;
			p[2] = 40;
			p[3] = 255;
		}
	}
	return rgba;
}

void
fill(std::vector<uint8_t> &rgba, int x0, int y0, int x1, int y1, uint8_t value)
{
	for (int y = y0; y < y1; y++) {
		for (int x = x0; x < x1; x++) {
			memset(&rgba[((size_t)y * N + x) * 4], value, 3);
		}
	}
}

//! Share of the cells of a part that are outside of the picture.
float
black_share(const gui_crop_rect &r, int dx = 0, int dy = 0)
{
	const int x0 = (int)std::lround(r.u0 * N), x1 = (int)std::lround(r.u1 * N);
	const int y0 = (int)std::lround(r.v0 * N), y1 = (int)std::lround(r.v1 * N);

	int black = 0, all = 0;
	for (int y = y0; y < y1; y++) {
		for (int x = x0; x < x1; x++) {
			black += in_picture(x, y, dx, dy) ? 0 : 1;
			all++;
		}
	}
	return all > 0 ? (float)black / (float)all : 1.0f;
}

float
area(const gui_crop_rect &r)
{
	return (r.u1 - r.u0) * (r.v1 - r.v0);
}

bool
same(const gui_crop_rect &a, const gui_crop_rect &b)
{
	return a.u0 == b.u0 && a.v0 == b.v0 && a.u1 == b.u1 && a.v1 == b.v1;
}

} // namespace

TEST_CASE("gui_crop_nothing_seen")
{
	auto gc = make_crop();
	gui_crop_rect r = {};

	CHECK_FALSE(gui_crop_find(gc.get(), 1.0f, 0.0f, 0.0f, &r));
	CHECK(area(r) == 1.0f);

	// A black image says nothing, whatever its alpha.
	std::vector<uint8_t> black((size_t)N * N * 4, 0);
	for (size_t i = 3; i < black.size(); i += 4) {
		black[i] = 255;
	}
	gui_crop_look(gc.get(), black.data(), false);
	CHECK_FALSE(gui_crop_find(gc.get(), 1.0f, 0.0f, 0.0f, &r));
	CHECK(area(r) == 1.0f);
}

TEST_CASE("gui_crop_leaves_out_the_black")
{
	auto gc = make_crop();
	const auto look = make_look();
	gui_crop_look(gc.get(), look.data(), false);

	gui_crop_rect r = {};

	SECTION("none allowed, the picture's shape")
	{
		REQUIRE(gui_crop_find(gc.get(), 1.0f, 0.0f, 0.0f, &r));

		// No black to speak of, and most of the picture is still there: it covers 73% of the image.
		CHECK(black_share(r) <= 0.004f);
		CHECK(area(r) >= 0.62f);
		CHECK(r.u0 >= 0.14f);
		CHECK(r.v1 <= 0.86f);
		CHECK(r.u1 == 1.0f);
		CHECK(r.v0 == 0.0f);
	}

	SECTION("more allowed, more shown")
	{
		gui_crop_rect none = {}, some = {}, much = {};
		REQUIRE(gui_crop_find(gc.get(), 1.0f, 0.0f, 0.0f, &none));
		gui_crop_reset(gc.get());
		gui_crop_look(gc.get(), look.data(), false);
		REQUIRE(gui_crop_find(gc.get(), 1.0f, 0.0f, 0.05f, &some));
		gui_crop_reset(gc.get());
		gui_crop_look(gc.get(), look.data(), false);
		REQUIRE(gui_crop_find(gc.get(), 1.0f, 0.0f, 0.30f, &much));

		CHECK(area(some) > area(none));
		CHECK(black_share(some) <= 0.054f);
		CHECK(black_share(some) >= 0.03f);

		// The picture is 73% of the image: with 30% black allowed all of the image is shown.
		CHECK(area(much) == 1.0f);
	}

	SECTION("a shape")
	{
		for (float shape : {16.0f / 9.0f, 4.0f / 3.0f, 1.0f}) {
			gui_crop_reset(gc.get());
			gui_crop_look(gc.get(), look.data(), false);
			REQUIRE(gui_crop_find(gc.get(), 1.0f, shape, 0.0f, &r));

			CHECK((r.u1 - r.u0) / (r.v1 - r.v0) == Catch::Approx(shape).epsilon(0.001));
			CHECK(black_share(r) <= 0.004f);
			CHECK(r.u0 >= 0.0f);
			CHECK(r.u1 <= 1.0f);

			// As wide as the picture is, or as tall.
			const bool wide = r.u1 - r.u0 >= 0.82f;
			const bool tall = r.v1 - r.v0 >= 0.82f;
			CHECK((wide || tall));
		}
	}

	SECTION("a shape, an image that is not square")
	{
		// The same cells are an image twice as wide as it is tall.
		REQUIRE(gui_crop_find(gc.get(), 2.0f, 16.0f / 9.0f, 0.0f, &r));
		CHECK(2.0f * (r.u1 - r.u0) / (r.v1 - r.v0) == Catch::Approx(16.0f / 9.0f).epsilon(0.001));
		CHECK(black_share(r) <= 0.004f);
	}
}

TEST_CASE("gui_crop_dark_parts_of_the_picture")
{
	auto gc = make_crop();
	auto plain = make_crop();

	const auto look = make_look();
	auto dark = look;
	// A part of the picture that is all zero, in the middle and one that reaches the right edge.
	fill(dark, 100, 60, 150, 120, 0);
	fill(dark, 200, 20, N, 40, 0);

	gui_crop_look(gc.get(), dark.data(), false);
	gui_crop_look(plain.get(), look.data(), false);

	gui_crop_rect a = {}, b = {};
	REQUIRE(gui_crop_find(gc.get(), 1.0f, 0.0f, 0.0f, &a));
	REQUIRE(gui_crop_find(plain.get(), 1.0f, 0.0f, 0.0f, &b));
	CHECK(same(a, b));
}

TEST_CASE("gui_crop_upside_down")
{
	auto gc = make_crop();
	const auto look = make_look();
	gui_crop_look(gc.get(), look.data(), true);

	gui_crop_rect r = {};
	REQUIRE(gui_crop_find(gc.get(), 1.0f, 0.0f, 0.0f, &r));

	// The black strip of the last rows is at the top now.
	CHECK(r.v0 >= 0.14f);
	CHECK(r.v1 == 1.0f);
}

TEST_CASE("gui_crop_holds_still")
{
	auto gc = make_crop();
	const auto look = make_look();

	gui_crop_rect first = {}, r = {};
	gui_crop_look(gc.get(), look.data(), false);
	REQUIRE(gui_crop_find(gc.get(), 1.0f, 16.0f / 9.0f, 0.0f, &first));

	SECTION("the picture trembles")
	{
		// The head is never still: the picture is a cell or two off in most looks.
		for (int i = 0; i < 400; i++) {
			const auto moved = make_look((i * 7) % 5 - 2, (i * 3) % 5 - 2);
			gui_crop_look(gc.get(), moved.data(), false);
			REQUIRE(gui_crop_find(gc.get(), 1.0f, 16.0f / 9.0f, 0.0f, &r));
		}

		// It gave way once or twice at most, by little, and shows next to no black.
		CHECK(std::fabs(r.u0 - first.u0) <= 0.02f);
		CHECK(std::fabs(r.v1 - first.v1) <= 0.02f);
		CHECK(black_share(r) <= 0.01f);

		// And then it stays.
		int changes = 0;
		gui_crop_rect last = r;
		for (int i = 0; i < 400; i++) {
			const auto moved = make_look((i * 7) % 5 - 2, (i * 3) % 5 - 2);
			gui_crop_look(gc.get(), moved.data(), false);
			REQUIRE(gui_crop_find(gc.get(), 1.0f, 16.0f / 9.0f, 0.0f, &r));
			changes += same(r, last) ? 0 : 1;
			last = r;
		}
		CHECK(changes == 0);
	}

	SECTION("something passes through the black, the screen goes black")
	{
		for (int i = 0; i < 200; i++) {
			auto with = look;
			if (i >= 50 && i < 60) {
				// An overlay in the corner that has no picture, for two seconds.
				fill(with, 4, 230, 24, 250, 200);
			}
			if (i >= 100 && i < 130) {
				// Nothing at all.
				fill(with, 0, 0, N, N, 0);
			}
			gui_crop_look(gc.get(), with.data(), false);
			REQUIRE(gui_crop_find(gc.get(), 1.0f, 16.0f / 9.0f, 0.0f, &r));
			CHECK(same(r, first));
		}
	}
}

TEST_CASE("gui_crop_follows_the_picture")
{
	auto gc = make_crop();

	gui_crop_rect before = {}, r = {};
	for (int i = 0; i < 100; i++) {
		const auto look = make_look();
		gui_crop_look(gc.get(), look.data(), false);
	}
	REQUIRE(gui_crop_find(gc.get(), 1.0f, 0.0f, 0.0f, &before));

	// The headset is put on: from now the picture is somewhere else. Four minutes at five looks a second.
	for (int i = 0; i < 1200; i++) {
		const auto look = make_look(-20, 30);
		gui_crop_look(gc.get(), look.data(), false);
		REQUIRE(gui_crop_find(gc.get(), 1.0f, 0.0f, 0.0f, &r));
	}

	CHECK(black_share(r, -20, 30) <= 0.004f);
	CHECK(r.u0 < before.u0 - 0.05f);
	CHECK(r.v1 > before.v1 + 0.08f);
}
