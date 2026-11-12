// Copyright 2019-2023, Collabora, Ltd.
// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  OpenGL helper functions for drawing GUI elements.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Moshi Turner <moshiturner@protonmail.com>
 * @ingroup gui
 */

#include "math/m_api.h"
#include "ogl/ogl_api.h"

#include "gui_ogl.h"
#include "gui_imgui.h"


/*
 *
 * Helpers.
 *
 */

static void
get_uvs(ImVec2 *uv0, ImVec2 *uv1, bool rotate_180, bool flip_y)
{
	// Flip direction of y (x) if we are rotating.
	float u0 = rotate_180 ? 1.f : 0.f;
	float u1 = rotate_180 ? 0.f : 1.f;

	// Flip direction of v (y) if either flip_y or rotate_180 is true.
	float v0 = (rotate_180 ^ flip_y) ? 1.f : 0.f;
	float v1 = (rotate_180 ^ flip_y) ? 0.f : 1.f;

	// Note: We can't easily do 90 or 270-degree rotations: https://github.com/ocornut/imgui/issues/3267
	*uv0 = (ImVec2){u0, v0};
	*uv1 = (ImVec2){u1, v1};
}


/*
 *
 * 'Exported' functions.
 *
 */

void
gui_ogl_draw_image(uint32_t width, uint32_t height, uint32_t tex_id, float scale, bool rotate_180, bool flip_y)
{
	ImVec2 uv0, uv1;
	get_uvs(&uv0, &uv1, rotate_180, flip_y);

	// Need to go via ints to get integer steps.
	int w = (float)width * scale;
	int h = (float)height * scale;

	ImVec2 size = {(float)w, (float)h};
	ImVec4 white = {1, 1, 1, 1};
	ImVec4 black = {0, 0, 0, 1};
	ImTextureID id = (ImTextureID)(intptr_t)tex_id;

	igImageBg(id, size, uv0, uv1, white, white, black);
}

void
gui_ogl_draw_background(uint32_t width, uint32_t height, uint32_t tex_id, bool rotate_180, bool flip_y)
{
	ImGuiIO *io = igGetIO_Nil();

	gui_ogl_draw_background_rect( //
	    width,                    // width
	    height,                   // height
	    tex_id,                   // tex_id
	    rotate_180,               // rotate_180
	    flip_y,                   // flip_y
	    0.0f,                     // min_x
	    0.0f,                     // min_y
	    io->DisplaySize.x,        // max_x
	    io->DisplaySize.y);       // max_y
}

void
gui_ogl_draw_background_rect(uint32_t width,
                             uint32_t height,
                             uint32_t tex_id,
                             bool rotate_180,
                             bool flip_y,
                             float min_x,
                             float min_y,
                             float max_x,
                             float max_y)
{
	if (width == 0 || height == 0 || max_x <= min_x || max_y <= min_y) {
		return;
	}

	ImVec2 uv0, uv1;
	get_uvs(&uv0, &uv1, rotate_180, flip_y);

	const ImU32 white = 0xffffffff;
	ImTextureRef_c ref = {
	    ._TexID = tex_id,
	};

	float in_w = (float)width;
	float in_h = (float)height;
	float out_w = max_x - min_x;
	float out_h = max_y - min_y;

	float scale_w = (float)out_w / in_w; // 128 / 1280 = 0.1
	float scale_h = (float)out_h / in_h; // 128 / 800 =  0.16

	float scale = MIN(scale_w, scale_h); // 0.1

	float inside_w = in_w * scale;
	float inside_h = in_h * scale;

	float translate_x = min_x + (out_w - inside_w) / 2; // Should be 0 for 1280x800
	float translate_y = min_y + (out_h - inside_h) / 2; // Should be (1280 - 800) / 2 = 240

	ImVec2 p_min = {translate_x, translate_y};
	ImVec2 p_max = {translate_x + inside_w, translate_y + inside_h};

	ImGuiViewport *viewport = igGetMainViewport();

	ImDrawList *bg = igGetBackgroundDrawList(viewport);
	ImDrawList_AddImage(bg, ref, p_min, p_max, uv0, uv1, white);
}

void
gui_ogl_draw_background_part(
    uint32_t tex_id, bool flip_y, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1)
{
	const ImU32 white = 0xffffffff;
	ImTextureRef_c ref = {
	    ._TexID = tex_id,
	};

	// The image is stored upside down, the part is given as it is seen.
	ImVec2 uv0 = {u0, flip_y ? 1.f - v0 : v0};
	ImVec2 uv1 = {u1, flip_y ? 1.f - v1 : v1};
	ImVec2 p_min = {x0, y0};
	ImVec2 p_max = {x1, y1};

	ImDrawList *bg = igGetBackgroundDrawList(igGetMainViewport());
	ImDrawList_AddImage(bg, ref, p_min, p_max, uv0, uv1, white);
}

bool
gui_ogl_read_small(uint32_t tex_id, uint32_t width, uint32_t height, uint32_t size, uint8_t *out_rgba)
{
	// Made once, for the one context the GUI has.
	static GLuint fbos[2] = {0, 0};
	static GLuint small_tex = 0;
	static uint32_t small_size = 0;

	GLint old_read = 0, old_draw = 0, old_tex = 0;
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_tex);

	if (fbos[0] == 0) {
		glGenFramebuffers(2, fbos);
	}
	if (small_tex == 0 || small_size != size) {
		if (small_tex != 0) {
			glDeleteTextures(1, &small_tex);
		}
		glGenTextures(1, &small_tex);
		glBindTexture(GL_TEXTURE_2D, small_tex);
		// As the images that are shown are, mostly: bytes are copied as they are.
		glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB8_ALPHA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glBindTexture(GL_TEXTURE_2D, old_tex);
		small_size = size;
	}

	glBindFramebuffer(GL_READ_FRAMEBUFFER, fbos[0]);
	glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex_id, 0);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbos[1]);
	glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, small_tex, 0);

	bool ok = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
	          glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	if (ok) {
		const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
		glDisable(GL_SCISSOR_TEST);
		glBlitFramebuffer(0, 0, width, height, 0, 0, size, size, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		if (scissor) {
			glEnable(GL_SCISSOR_TEST);
		}

		GLint old_pack = 4;
		glGetIntegerv(GL_PACK_ALIGNMENT, &old_pack);
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, fbos[1]);
		glReadPixels(0, 0, size, size, GL_RGBA, GL_UNSIGNED_BYTE, out_rgba);
		glPixelStorei(GL_PACK_ALIGNMENT, old_pack);
	}

	// Do not keep hold of the texture, it is not ours.
	glBindFramebuffer(GL_READ_FRAMEBUFFER, fbos[0]);
	glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);

	glBindFramebuffer(GL_READ_FRAMEBUFFER, old_read);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, old_draw);

	return ok;
}
