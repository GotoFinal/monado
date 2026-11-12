// Copyright 2019-2023, Collabora, Ltd.
// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  OpenGL helper functions for drawing GUI elements.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup gui
 */

#pragma once

#include "xrt/xrt_compiler.h"


#ifdef __cplusplus
extern "C" {
#endif

/*!
 * Draw the given textures as igImage, scale of 1.0f == 100%.
 *
 * @ingroup gui
 */
void
gui_ogl_draw_image(uint32_t width, uint32_t height, uint32_t tex_id, float scale, bool rotate_180, bool flip_y);


/*!
 * Draw the given texture to the background of the current OS window.
 *
 * @ingroup gui
 */
void
gui_ogl_draw_background(uint32_t width, uint32_t height, uint32_t tex_id, bool rotate_180, bool flip_y);

/*!
 * Draw the given texture to the background of the current OS window, scaled
 * to fit inside of the given rectangle keeping the aspect ratio and centered.
 *
 * @ingroup gui
 */
void
gui_ogl_draw_background_rect(uint32_t width,
                             uint32_t height,
                             uint32_t tex_id,
                             bool rotate_180,
                             bool flip_y,
                             float min_x,
                             float min_y,
                             float max_x,
                             float max_y);

/*!
 * Draw a part of the given texture to a place in the background of the
 * current OS window: the part from @p u0, @p v0 to @p u1, @p v1 of the image
 * as it is seen (zero at the left and the top, one at the right and the
 * bottom), to the pixels from @p x0, @p y0 to @p x1, @p y1 of the window.
 *
 * @ingroup gui
 */
void
gui_ogl_draw_background_part(
    uint32_t tex_id, bool flip_y, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1);

/*!
 * Read a small version of a texture: @p tex_id of @p width by @p height
 * pixels scaled to @p size by @p size, four bytes a pixel, in the order the
 * texture is stored in, into @p out_rgba. Waits for the GPU, not for every
 * frame. False if the texture can not be read.
 *
 * @ingroup gui
 */
bool
gui_ogl_read_small(uint32_t tex_id, uint32_t width, uint32_t height, uint32_t size, uint8_t *out_rgba);


#ifdef __cplusplus
}
#endif
