// Copyright 2017, James Sarrett.
// Copyright 2017, Bastiaan Olij.
// Copyright 2019, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
// Author: James Sarrett <jsarrett@gmail.com>
// Author: Bastiaan Olij <mux213@gmail.com>
// Author: Lubosz Sarnecki <lubosz.sarnecki@collabora.com>
// Author: Pete Black <pete.black@collabora.com>

#version 450


layout (binding = 0) uniform sampler2D tex_sampler;

// Must match the block in mesh.vert and render_gfx_mesh_ubo_data in C code.
layout (binding = 1, std140) uniform Config
{
	vec4 vertex_rot;
	vec4 post_transform;

	// Only used for timewarp.
	vec4 pre_transform;
	mat4 transform_scanout_begin;
	mat4 transform_scanout_end;

	// Final output colour gain (white point tint), w != 0 means apply it.
	// Must match render_color_gain_data in C code.
	vec4 color_gain;
} ubo;

layout (location = 0)  in vec2 in_ruv;
layout (location = 1)  in vec2 in_guv;
layout (location = 2)  in vec2 in_buv;
layout (location = 0) out vec4 out_color;


void main()
{
	float r = texture(tex_sampler, in_ruv).x;
	float g = texture(tex_sampler, in_guv).y;
	float b = texture(tex_sampler, in_buv).z;

	vec3 colour = vec3(r, g, b);

	// Output colour gain, on linear colour before the (hardware) sRGB
	// encoding of the target. The branch is uniform for the whole draw,
	// with a unity gain it's skipped so the output is bit identical.
	if (ubo.color_gain.w != 0.0) {
		colour = clamp(colour * ubo.color_gain.rgb, 0.0, 1.0);
	}

	out_color = vec4(colour, 1.0);
}
