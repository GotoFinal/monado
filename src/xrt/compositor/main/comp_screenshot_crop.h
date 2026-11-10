// Copyright 2026, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Find the part of a screenshot that is not empty border.
 * @ingroup comp_main
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>


/*!
 * A screenshot is the view as the compositor composed it: where the app's
 * image doesn't reach (it was rendered for a slightly different head pose and
 * field of view) the view is left black, as slanted wedges along the edges.
 *
 * Shrink the rect from each edge while that edge's row or column is more than
 * @p max_black empty, so a little of the wedges stays rather than cutting into
 * the picture. Returns false, with the rect covering everything, if that would
 * remove so much that the black is more likely to be the scene itself.
 *
 * @p rgb is tightly packed 8-bit RGB.
 */
static inline bool
comp_screenshot_find_content(
    const uint8_t *rgb, uint32_t w, uint32_t h, float max_black, uint32_t *out_x, uint32_t *out_y, uint32_t *out_w, uint32_t *out_h)
{
	*out_x = 0;
	*out_y = 0;
	*out_w = w;
	*out_h = h;

	if (w < 16 || h < 16) {
		return false;
	}

	uint32_t *cols = (uint32_t *)malloc(sizeof(uint32_t) * w);
	uint32_t *rows = (uint32_t *)malloc(sizeof(uint32_t) * h);
	if (cols == NULL || rows == NULL) {
		free(cols);
		free(rows);
		return false;
	}

	// No side gives up more than this.
	const uint32_t max_cut_x = w * 35 / 100;
	const uint32_t max_cut_y = h * 35 / 100;

	uint32_t x0 = 0, y0 = 0, x1 = w, y1 = h;

	// Cutting one side changes how empty the others are, so go round a few times.
	for (int pass = 0; pass < 8; pass++) {
		for (uint32_t x = x0; x < x1; x++) {
			cols[x] = 0;
		}
		for (uint32_t y = y0; y < y1; y++) {
			const uint8_t *p = rgb + ((size_t)y * w + x0) * 3;
			uint32_t n = 0;
			for (uint32_t x = x0; x < x1; x++, p += 3) {
				// The empty parts are exactly black, the darkest corner of a scene rarely is.
				if ((p[0] | p[1] | p[2]) <= 1) {
					cols[x]++;
					n++;
				}
			}
			rows[y] = n;
		}

		const float col_limit = max_black * (float)(y1 - y0);
		const float row_limit = max_black * (float)(x1 - x0);

		uint32_t nx0 = x0, nx1 = x1, ny0 = y0, ny1 = y1;
		while (nx0 < max_cut_x && nx0 + 1 < nx1 && (float)cols[nx0] > col_limit) {
			nx0++;
		}
		while (w - nx1 < max_cut_x && nx1 > nx0 + 1 && (float)cols[nx1 - 1] > col_limit) {
			nx1--;
		}
		while (ny0 < max_cut_y && ny0 + 1 < ny1 && (float)rows[ny0] > row_limit) {
			ny0++;
		}
		while (h - ny1 < max_cut_y && ny1 > ny0 + 1 && (float)rows[ny1 - 1] > row_limit) {
			ny1--;
		}

		if (nx0 == x0 && nx1 == x1 && ny0 == y0 && ny1 == y1) {
			break;
		}
		x0 = nx0;
		x1 = nx1;
		y0 = ny0;
		y1 = ny1;
	}

	free(cols);
	free(rows);

	// Losing half the picture means it wasn't border: a dark scene, keep all of it.
	if ((uint64_t)(x1 - x0) * (y1 - y0) * 100 < (uint64_t)w * h * 55) {
		return false;
	}

	*out_x = x0;
	*out_y = y0;
	*out_w = x1 - x0;
	*out_h = y1 - y0;
	return x0 != 0 || y0 != 0 || x1 != w || y1 != h;
}
