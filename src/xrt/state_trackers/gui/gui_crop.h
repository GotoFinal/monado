// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Finds the part of an image that has picture in it.
 * @ingroup gui
 */

#pragma once

#include "xrt/xrt_compiler.h"

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * An image is looked at as this many cells in each direction.
 *
 * @ingroup gui
 */
#define GUI_CROP_CELLS (256)

/*!
 * How many looks the finder remembers: what a cell was that many looks ago
 * still counts for about a third.
 *
 * @ingroup gui
 */
#define GUI_CROP_MEMORY (150)

/*!
 * A part of an image, in fractions of its width and height, as it is seen:
 * v0 is the top.
 *
 * @ingroup gui
 */
struct gui_crop_rect
{
	float u0, v0, u1, v1;
};

/*!
 * Finds the part of an image that has picture in it, for an image of which
 * the edges are without picture some of the time: a view of a headset, where
 * the image of the app does not reach all of the view, moves in it with the
 * head, and has the parts that the lens hides blacked out. It is shown small versions of the image now and then
 * (@ref gui_crop_look), keeps for each cell how much of the time it was
 * without picture, and gives the largest part of which no more than a given
 * share is (@ref gui_crop_find).
 *
 * Large, keep it off the stack.
 *
 * @ingroup gui
 */
struct gui_crop
{
	//! Of each cell, the share of the recent looks in which it had no picture.
	float black[GUI_CROP_CELLS * GUI_CROP_CELLS];

	//! Number of looks so far that had picture in them.
	uint32_t looks;

	//! What @ref gui_crop_find gave last, kept as long as it is good enough.
	struct
	{
		bool valid;
		float shape;
		float allowed;
		int x0, y0, x1, y1;
		struct gui_crop_rect rect;
	} found;

	//! Scratch, the cells of one look.
	uint8_t cells[GUI_CROP_CELLS * GUI_CROP_CELLS];

	//! Scratch, sums of @ref black over all cells left of and above a corner.
	double sums[(GUI_CROP_CELLS + 1) * (GUI_CROP_CELLS + 1)];
};

/*!
 * Forget everything that was seen.
 *
 * @public @memberof gui_crop
 */
void
gui_crop_reset(struct gui_crop *gc);

/*!
 * Look at the image: @p rgba is the image scaled to @ref GUI_CROP_CELLS by
 * @ref GUI_CROP_CELLS pixels of four bytes. A pixel with red, green and blue
 * at zero is without picture. A look with close to nothing in it is passed
 * over.
 *
 * @param flip_y The first row of @p rgba is the bottom of the image.
 *
 * @public @memberof gui_crop
 */
void
gui_crop_look(struct gui_crop *gc, const uint8_t *rgba, bool flip_y);

/*!
 * The largest part of the image of which at most @p allowed (0 to 1) is
 * without picture, counted over the recent looks.
 *
 * @param image_aspect Width by height of the image.
 * @param shape_aspect Width by height that the part is to have, zero for
 *                     whichever the picture has.
 * @return False if there is nothing to go by yet, @p out_rect is then all of
 *         the image.
 *
 * @public @memberof gui_crop
 */
bool
gui_crop_find(
    struct gui_crop *gc, float image_aspect, float shape_aspect, float allowed, struct gui_crop_rect *out_rect);

#ifdef __cplusplus
}
#endif
