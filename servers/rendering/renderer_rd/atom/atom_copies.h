/**************************************************************************/
/*  atom_copies.h                                                         */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#include "core/templates/local_vector.h"
#include "servers/rendering/renderer_rd/atom/atom_bridge.h"
#include "servers/rendering/renderer_rd/pipeline_deferred_rd.h"
#include "servers/rendering/renderer_rd/shaders/atom_copies.glsl.gen.h"

// How a material places and shows its mesh, apart from its surface.
struct AtomPlacement {
	enum Billboard : uint32_t { // Known by atom_copies.glsl.
		BILLBOARD_DISABLED,
		BILLBOARD_ENABLED,
		BILLBOARD_FIXED_Y,
		BILLBOARD_PARTICLES,
	};

	uint32_t billboard = BILLBOARD_DISABLED;
	bool keep_scale = false;
	bool fixed_size = false;
	bool uses_color = false;
	bool custom_shader = false; // Gets the color and custom values of a copy as they are.
	bool srgb_color = false;
	bool loop_frames = false;
	uint32_t frames[2] = { 1, 1 };

	bool follows_camera() const { return billboard != BILLBOARD_DISABLED || fixed_size; }
	bool needs_copies() const { return follows_camera() || uses_color || frames[0] * frames[1] > 1; }
	bool operator==(const AtomPlacement &p_other) const {
		return billboard == p_other.billboard && keep_scale == p_other.keep_scale && fixed_size == p_other.fixed_size && uses_color == p_other.uses_color && custom_shader == p_other.custom_shader && srgb_color == p_other.srgb_color && loop_frames == p_other.loop_frames && frames[0] == p_other.frames[0] && frames[1] == p_other.frames[1];
	}

	// The place in the world of a single mesh. p_fixed_scale is for a fixed size with an orthogonal camera, otherwise zero.
	Transform3D apply(const Transform3D &p_node, const Transform3D &p_camera, float p_fixed_scale) const;
};

// Copies of meshes whose places are only known to the GPU, or change too often to go through the processor. A compute shader
// writes them to an image that Atom draws them from in the next frame.
class AtomCopies {
public:
	static constexpr uint32_t NONE = UINT32_MAX;

	struct Source {
		RID buffer; // Of floats.
		uint32_t offset = 0; // Everything here is counted in floats.
		uint32_t stride = 0;
		uint32_t color_offset = NONE;
		uint32_t custom_offset = NONE;
		uint32_t count = 0;
		bool transform_2d = false;
		bool track_motion = false; // Every copy keeps its index.
		uint64_t version = 0; // Changes with the contents.
	};

	// Std140, known by atom_copies.glsl.
	struct Params {
		float node_rows[12];
		float object_rows[12];
		float camera_x[4];
		float camera_y[4];
		float camera_z[4];
		float camera_position[4];
		uint32_t count;
		uint32_t first;
		uint32_t source_offset;
		uint32_t source_stride;
		uint32_t color_offset;
		uint32_t custom_offset;
		uint32_t flags;
		uint32_t billboard;
		uint32_t frames[2];
		uint32_t pad[2];
	};

	// The copies of one mesh.
	class Group {
		friend class AtomCopies;

		uint32_t first = 0;
		uint32_t capacity = 0;
		RID history;
		RID params_buffer;
		Params params = {};
		RID source;
		uint64_t source_version = 0;
		uint32_t image_version = 0;
		uint32_t unchanged_draws = 0;
		uint32_t written_count = 0;

	public:
		// What Atom may draw in this frame: the result of an earlier one.
		uint32_t shown_first = 0;
		uint32_t shown_count = 0;
	};

private:
	struct Api;
	struct Range {
		uint32_t first = 0;
		uint32_t count = 0;
	};

	Ref<AtomBridge> bridge;
	Api *api = nullptr;
	AtomCopiesShaderRD shader;
	RID shader_version;
	PipelineDeferredRD pipeline;
	RID image;
	uint32_t image_version = 0;
	uint32_t image_height = 0;
	bool image_is_new = false; // Atom still uses the previous one.
	bool failed = false;
	LocalVector<Range> free_ranges; // Sorted.
	LocalVector<Range> released_ranges; // Atom may still draw these in this frame.
	LocalVector<const Group *> pending;

	bool _grow(uint32_t p_count);
	bool _allocate(uint32_t p_count, uint32_t &r_first);
	void _add_free_range(const Range &p_range);

public:
	// Call these for every frame in this order, begin_group and prepare for all groups before the first draw.
	void begin_frame();
	void begin_group(Group &r_group);
	// Makes room. Returns false when that is impossible.
	bool prepare(Group &r_group, uint32_t p_count);
	// `p_node` places the copies in the world and `p_object` is where Atom draws the group.
	void draw(Group &r_group, const Source &p_source, const AtomPlacement &p_placement, const Transform3D &p_node, const Transform3D &p_object, const Transform3D &p_camera, float p_fixed_scale);
	void end_frame(uint64_t p_frame);

	void free_group(Group &r_group);

	AtomCopies(const Ref<AtomBridge> &p_bridge);
	~AtomCopies();
};
