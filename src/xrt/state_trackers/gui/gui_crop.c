// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Finds the part of an image that has picture in it.
 * @ingroup gui
 */

#include "math/m_api.h"

#include "gui_crop.h"

#include <math.h>
#include <string.h>

#define N GUI_CROP_CELLS

//! A part smaller than this in a direction is no picture to show.
#define MIN_CELLS (16)

//! Black that is allowed on top of what is asked for: cells at the edge of the picture come and go.
#define SLACK (0.002f)

struct cell_rect
{
	int x0, y0, x1, y1;
};

void
gui_crop_reset(struct gui_crop *gc)
{
	gc->looks = 0;
	gc->found.valid = false;
}

void
gui_crop_look(struct gui_crop *gc, const uint8_t *rgba, bool flip_y)
{
	uint8_t *cells = gc->cells;
	uint32_t count = 0;

	for (int y = 0; y < N; y++) {
		const uint8_t *row = rgba + (size_t)(flip_y ? N - 1 - y : y) * N * 4;
		for (int x = 0; x < N; x++) {
			const uint8_t *p = row + x * 4;
			// Not the alpha: an app blacks out the parts of its image that the lens hides, with any alpha.
			const uint8_t cell = (p[0] | p[1] | p[2]) != 0 ? 1 : 0;
			cells[y * N + x] = cell;
			count += cell;
		}
	}

	// Nothing is shown, or nearly: says nothing about where the picture is.
	if (count < N * N / 16) {
		return;
	}

	/*
	 * The picture is one piece without holes: black inside of it is a dark
	 * part of the picture. So what is between the first and the last cell
	 * with picture of a row is picture, the same for the columns.
	 */
	for (int y = 0; y < N; y++) {
		uint8_t *row = cells + y * N;
		int first = 0, last = N - 1;
		while (first < N && row[first] == 0) {
			first++;
		}
		while (last > first && row[last] == 0) {
			last--;
		}
		for (int x = first; x <= last && x < N; x++) {
			row[x] = 1;
		}
	}
	for (int x = 0; x < N; x++) {
		int first = 0, last = N - 1;
		while (first < N && cells[first * N + x] == 0) {
			first++;
		}
		while (last > first && cells[last * N + x] == 0) {
			last--;
		}
		for (int y = first; y <= last && y < N; y++) {
			cells[y * N + x] = 1;
		}
	}

	// The first looks count in full, later ones for one in GUI_CROP_MEMORY.
	gc->looks++;
	const float weight = 1.0f / (float)MIN(gc->looks, (uint32_t)GUI_CROP_MEMORY);

	for (int i = 0; i < N * N; i++) {
		const float black = cells[i] != 0 ? 0.0f : 1.0f;
		gc->black[i] = gc->looks == 1 ? black : gc->black[i] + (black - gc->black[i]) * weight;
	}
}

//! Black in a part, in cells.
static inline double
black_in(const struct gui_crop *gc, int x0, int y0, int x1, int y1)
{
	const double *s = gc->sums;
	const int w = N + 1;

	return s[y1 * w + x1] - s[y0 * w + x1] - s[y1 * w + x0] + s[y0 * w + x0];
}

static inline double
black_share(const struct gui_crop *gc, const struct cell_rect *r)
{
	const double area = (double)(r->x1 - r->x0) * (double)(r->y1 - r->y0);
	return area > 0.0 ? black_in(gc, r->x0, r->y0, r->x1, r->y1) / area : 1.0;
}

/*!
 * Where a part of @p h cells high and @p w wide has the least black, nearest
 * to the middle of the picture if it is the same in many places. True if that
 * is little enough.
 */
static bool
try_size(const struct gui_crop *gc, int w, int h, float allowed, float mid_x, float mid_y, struct cell_rect *out_rect)
{
	double best_black = 1e30;
	float best_dist = 1e30f;
	int best_x = 0, best_y = 0;

	for (int y = 0; y + h <= N; y++) {
		for (int x = 0; x + w <= N; x++) {
			const double black = black_in(gc, x, y, x + w, y + h);
			if (black > best_black + 1e-6) {
				continue;
			}

			const float dx = (float)x + (float)w / 2.0f - mid_x;
			const float dy = (float)y + (float)h / 2.0f - mid_y;
			const float dist = dx * dx + dy * dy;
			if (black < best_black - 1e-6 || dist < best_dist) {
				best_black = black;
				best_dist = dist;
				best_x = x;
				best_y = y;
			}
		}
	}

	*out_rect = (struct cell_rect){best_x, best_y, best_x + w, best_y + h};

	return best_black <= (double)allowed * (double)w * (double)h;
}

/*!
 * The largest part of a shape, @p k is its width by its height in cells.
 * Larger parts have more black in them, near enough, so the size is found by
 * halving.
 */
static bool
find_shaped(const struct gui_crop *gc, float k, float allowed, float mid_x, float mid_y, struct cell_rect *out_rect)
{
#define WIDTH(H) CLAMP((int)lroundf((float)(H)*k), 1, N)

	// From the smallest that is a picture in both directions to the largest that the image holds.
	int lo = k < 1.0f ? (int)ceilf((float)MIN_CELLS / k) : MIN_CELLS;
	int hi = k > 1.0f ? (int)floorf((float)N / k) : N;
	if (hi < lo) {
		return false;
	}

	if (!try_size(gc, WIDTH(lo), lo, allowed, mid_x, mid_y, out_rect)) {
		return false;
	}

	while (lo < hi) {
		const int mid = (lo + hi + 1) / 2;
		struct cell_rect r;
		if (try_size(gc, WIDTH(mid), mid, allowed, mid_x, mid_y, &r)) {
			*out_rect = r;
			lo = mid;
		} else {
			hi = mid - 1;
		}
	}

#undef WIDTH

	return true;
}

/*!
 * A part of whichever shape: starts with all of the image and takes off the
 * row or column at an edge that has the most black, until little enough is
 * left.
 */
static bool
find_free(const struct gui_crop *gc, float allowed, struct cell_rect *out_rect)
{
	struct cell_rect r = {0, 0, N, N};

	while (true) {
		const int w = r.x1 - r.x0;
		const int h = r.y1 - r.y0;
		if (w < MIN_CELLS || h < MIN_CELLS) {
			return false;
		}

		if (black_in(gc, r.x0, r.y0, r.x1, r.y1) <= (double)allowed * (double)w * (double)h) {
			break;
		}

		const double left = black_in(gc, r.x0, r.y0, r.x0 + 1, r.y1) / (double)h;
		const double right = black_in(gc, r.x1 - 1, r.y0, r.x1, r.y1) / (double)h;
		const double top = black_in(gc, r.x0, r.y0, r.x1, r.y0 + 1) / (double)w;
		const double bottom = black_in(gc, r.x0, r.y1 - 1, r.x1, r.y1) / (double)w;
		const double most = MAX(MAX(left, right), MAX(top, bottom));

		if (most == left) {
			r.x0++;
		} else if (most == right) {
			r.x1--;
		} else if (most == top) {
			r.y0++;
		} else {
			r.y1--;
		}
	}

	*out_rect = r;

	return true;
}

bool
gui_crop_find(
    struct gui_crop *gc, float image_aspect, float shape_aspect, float allowed, struct gui_crop_rect *out_rect)
{
	*out_rect = (struct gui_crop_rect){0.0f, 0.0f, 1.0f, 1.0f};

	if (gc->looks == 0 || image_aspect <= 0.0f) {
		gc->found.valid = false;
		return false;
	}

	allowed = CLAMP(allowed, 0.0f, 1.0f) + SLACK;

	// Sums of the black, and the middle of the picture.
	double pic = 0.0, pic_x = 0.0, pic_y = 0.0;
	for (int x = 0; x <= N; x++) {
		gc->sums[x] = 0.0;
	}
	for (int y = 0; y < N; y++) {
		double row = 0.0;
		gc->sums[(y + 1) * (N + 1)] = 0.0;
		for (int x = 0; x < N; x++) {
			const double black = (double)gc->black[y * N + x];
			row += black;
			gc->sums[(y + 1) * (N + 1) + x + 1] = gc->sums[y * (N + 1) + x + 1] + row;

			pic += 1.0 - black;
			pic_x += (1.0 - black) * ((double)x + 0.5);
			pic_y += (1.0 - black) * ((double)y + 0.5);
		}
	}
	const float mid_x = pic > 0.0 ? (float)(pic_x / pic) : (float)N / 2.0f;
	const float mid_y = pic > 0.0 ? (float)(pic_y / pic) : (float)N / 2.0f;

	// Width by height in cells.
	const float k = shape_aspect > 0.0f ? shape_aspect / image_aspect : 0.0f;

	struct cell_rect r;
	const bool found = k > 0.0f ? find_shaped(gc, k, allowed, mid_x, mid_y, &r) : find_free(gc, allowed, &r);
	if (!found) {
		gc->found.valid = false;
		return false;
	}

	/*
	 * What was given last time stays while it is about as good: the picture
	 * moves a little all the time, the part that is shown should not.
	 */
	if (gc->found.valid && gc->found.shape == shape_aspect && gc->found.allowed == allowed) {
		const struct cell_rect old = {gc->found.x0, gc->found.y0, gc->found.x1, gc->found.y1};
		const double old_area = (double)(old.x1 - old.x0) * (double)(old.y1 - old.y0);
		const double new_area = (double)(r.x1 - r.x0) * (double)(r.y1 - r.y0);
		const double margin = MAX(0.002, (double)allowed * 0.25);

		if (black_share(gc, &old) <= (double)allowed + margin && new_area <= old_area * 1.05) {
			*out_rect = gc->found.rect;
			return true;
		}
	}

	struct gui_crop_rect rect = {
	    (float)r.x0 / (float)N,
	    (float)r.y0 / (float)N,
	    (float)r.x1 / (float)N,
	    (float)r.y1 / (float)N,
	};

	// Cells are whole, the shape is not: make the width what the shape asks for.
	if (k > 0.0f) {
		const float width = MIN((rect.v1 - rect.v0) * k, 1.0f);
		const float middle = (rect.u0 + rect.u1) / 2.0f;
		rect.u0 = CLAMP(middle - width / 2.0f, 0.0f, 1.0f - width);
		rect.u1 = rect.u0 + width;
	}

	gc->found.valid = true;
	gc->found.shape = shape_aspect;
	gc->found.allowed = allowed;
	gc->found.x0 = r.x0;
	gc->found.y0 = r.y0;
	gc->found.x1 = r.x1;
	gc->found.y1 = r.y1;
	gc->found.rect = rect;

	*out_rect = rect;

	return true;
}
