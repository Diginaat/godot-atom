/**************************************************************************/
/*  atom_copies.cpp                                                       */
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

#include "atom_copies.h"

#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

#include "speed_atom_scene.h"

static constexpr uint32_t COPIES_PER_ROW = SPEED_ATOM_SCENE_COPY_IMAGE_WIDTH / SPEED_ATOM_SCENE_COPY_TEXELS;
static constexpr uint32_t ALLOCATION_STEP = 16;
static constexpr uint32_t MIN_HEIGHT = 64; // 2 MiB.
static constexpr uint32_t MAX_HEIGHT = 16384;
static constexpr uint32_t HISTORY_BYTES = 12 * sizeof(float);
static_assert(sizeof(AtomCopies::Params) == 208);

enum {
	FLAG_2D = 1,
	FLAG_PLACE = 2,
	FLAG_KEEP_SCALE = 4,
	FLAG_FIXED_SIZE = 8,
	FLAG_SRGB_COLOR = 16,
	FLAG_LOOP_FRAMES = 32,
	FLAG_TRACK_MOTION = 64,
	FLAG_CUSTOM_SHADER = 128,
};

struct AtomCopies::Api {
	decltype(&speed_atom_scene_last_error) last_error = nullptr;
	decltype(&speed_atom_scene_copy_image_create) create_image = nullptr;
	decltype(&speed_atom_scene_copy_image_use) use_image = nullptr;
};

Transform3D AtomPlacement::apply(const Transform3D &p_node, const Transform3D &p_camera, float p_fixed_scale) const {
	Transform3D result = p_node;
	const Vector3 camera_x = p_camera.basis.get_column(0).normalized();
	const Vector3 camera_z = p_camera.basis.get_column(2).normalized();
	if (billboard != BILLBOARD_DISABLED) {
		const Vector3 up = billboard == BILLBOARD_FIXED_Y ? Vector3(0, 1, 0) : p_camera.basis.get_column(1).normalized();
		if (billboard == BILLBOARD_FIXED_Y) {
			result.basis = Basis(up.cross(camera_z).normalized(), up, camera_x.cross(up).normalized());
		} else {
			result.basis = Basis(camera_x, up, camera_z);
		}
		if (keep_scale) {
			result.basis.scale_local(p_node.basis.get_scale_abs());
		}
	}
	if (fixed_size) {
		result.basis *= p_fixed_scale > 0.0f ? p_fixed_scale : (p_camera.origin - p_node.origin).dot(camera_z);
	}
	return result;
}

static void _store_rows(const Transform3D &p_transform, float *r_to) {
	for (int row = 0; row < 3; row++) {
		for (int column = 0; column < 3; column++) {
			r_to[row * 4 + column] = p_transform.basis.rows[row][column];
		}
		r_to[row * 4 + 3] = p_transform.origin[row];
	}
}

static void _store_vector(const Vector3 &p_vector, float *r_to) {
	r_to[0] = p_vector.x;
	r_to[1] = p_vector.y;
	r_to[2] = p_vector.z;
	r_to[3] = 0.0f;
}

void AtomCopies::_add_free_range(const Range &p_range) {
	uint32_t at = 0;
	while (at < free_ranges.size() && free_ranges[at].first < p_range.first) {
		at++;
	}
	free_ranges.insert(at, p_range);
	if (at + 1 < free_ranges.size() && free_ranges[at].first + free_ranges[at].count == free_ranges[at + 1].first) {
		free_ranges[at].count += free_ranges[at + 1].count;
		free_ranges.remove_at(at + 1);
	}
	if (at > 0 && free_ranges[at - 1].first + free_ranges[at - 1].count == free_ranges[at].first) {
		free_ranges[at - 1].count += free_ranges[at].count;
		free_ranges.remove_at(at);
	}
}

// Replaces the image by one with room for so many more copies. All groups have to be drawn again.
bool AtomCopies::_grow(uint32_t p_count) {
	if (failed) {
		return false;
	}
	const uint64_t rows = uint64_t(image_height) + (uint64_t(p_count) + COPIES_PER_ROW - 1) / COPIES_PER_ROW;
	ERR_FAIL_COND_V_MSG(rows > MAX_HEIGHT, false, vformat("Atom can draw %d particles and instances of MultiMeshes at the same time. The others are not shown.", uint64_t(MAX_HEIGHT) * COPIES_PER_ROW));
	const uint32_t height = MAX(MIN_HEIGHT, Math::next_power_of_2(uint32_t(rows)));

	failed = true; // Until everything worked, so that it is not tried again in every frame.
	uint64_t handle = 0;
	bridge->wait_idle();
	const SpeedAtomStatus status = api->create_image(bridge->get_instance(), height, &handle);
	ERR_FAIL_COND_V_MSG(status != SPEED_ATOM_OK, false, vformat("Atom could not create the image for copies (status %d): %s", status, String::utf8(api->last_error())));
	const RID new_image = bridge->open_texture(handle, Size2i(SPEED_ATOM_SCENE_COPY_IMAGE_WIDTH, height), 1, 1, RD::TEXTURE_USAGE_STORAGE_BIT, RD::DATA_FORMAT_R32G32B32A32_SFLOAT);
	ERR_FAIL_COND_V(new_image.is_null(), false);
	failed = false;

	bridge->close_texture(image);
	image = new_image;
	image_version++;
	image_is_new = true;
	_add_free_range({ image_height * COPIES_PER_ROW, (height - image_height) * COPIES_PER_ROW });
	image_height = height;
	return true;
}

bool AtomCopies::_allocate(uint32_t p_count, uint32_t &r_first) {
	for (int attempt = 0; attempt < 2; attempt++) {
		for (uint32_t i = 0; i < free_ranges.size(); i++) {
			Range &range = free_ranges[i];
			if (range.count >= p_count) {
				r_first = range.first;
				range.first += p_count;
				range.count -= p_count;
				if (range.count == 0) {
					free_ranges.remove_at(i);
				}
				return true;
			}
		}
		if (!_grow(p_count)) {
			return false;
		}
	}
	return false;
}

void AtomCopies::begin_frame() {
	if (image_is_new) {
		image_is_new = false;
		bridge->wait_idle();
		const SpeedAtomStatus status = api->use_image(bridge->get_instance());
		if (status != SPEED_ATOM_OK) {
			failed = true;
			ERR_PRINT(vformat("Atom could not use the image for copies (status %d): %s", status, String::utf8(api->last_error())));
		}
	}
	for (const Range &range : released_ranges) {
		_add_free_range(range);
	}
	released_ranges.clear();
}

void AtomCopies::begin_group(Group &r_group) {
	r_group.shown_first = r_group.first;
	r_group.shown_count = r_group.written_count;
}

bool AtomCopies::prepare(Group &r_group, uint32_t p_count) {
	if (p_count <= r_group.capacity) {
		return true;
	}
	uint32_t capacity = (p_count + ALLOCATION_STEP - 1) / ALLOCATION_STEP * ALLOCATION_STEP;
	uint32_t first = 0;
	if (!_allocate(capacity, first)) {
		r_group.written_count = 0;
		return false;
	}
	free_group(r_group);
	r_group.first = first;
	r_group.capacity = capacity;
	Vector<uint8_t> zeros;
	zeros.resize_initialized(capacity * HISTORY_BYTES);
	r_group.history = RD::get_singleton()->storage_buffer_create(zeros.size(), zeros);
	r_group.params_buffer = RD::get_singleton()->uniform_buffer_create(sizeof(Params));
	return true;
}

void AtomCopies::draw(Group &r_group, const Source &p_source, const AtomPlacement &p_placement, const Transform3D &p_node, const Transform3D &p_object, const Transform3D &p_camera, float p_fixed_scale) {
	if (p_source.buffer.is_null() || p_source.count == 0 || p_source.count > r_group.capacity) {
		r_group.written_count = 0;
		return;
	}
	Params params = {};
	params.count = p_source.count;
	params.first = r_group.first;
	params.source_offset = p_source.offset;
	params.source_stride = p_source.stride;
	params.color_offset = p_placement.uses_color ? p_source.color_offset : NONE;
	params.custom_offset = p_source.custom_offset;
	params.flags = (p_source.transform_2d ? FLAG_2D : 0) | (p_source.track_motion ? FLAG_TRACK_MOTION : 0) |
			(p_placement.keep_scale ? FLAG_KEEP_SCALE : 0) | (p_placement.fixed_size ? FLAG_FIXED_SIZE : 0) |
			(p_placement.custom_shader ? FLAG_CUSTOM_SHADER : 0) | (p_placement.srgb_color ? FLAG_SRGB_COLOR : 0) | (p_placement.loop_frames ? FLAG_LOOP_FRAMES : 0);
	params.billboard = p_placement.billboard;
	params.frames[0] = p_placement.frames[0];
	params.frames[1] = p_placement.frames[1];
	if (p_placement.follows_camera() || p_node != p_object) {
		params.flags |= FLAG_PLACE;
		_store_rows(p_node, params.node_rows);
		_store_rows(p_object.affine_inverse(), params.object_rows);
	}
	if (p_placement.follows_camera()) {
		_store_vector(p_camera.basis.get_column(0).normalized(), params.camera_x);
		_store_vector(p_camera.basis.get_column(1).normalized(), params.camera_y);
		_store_vector(p_camera.basis.get_column(2).normalized(), params.camera_z);
		_store_vector(p_camera.origin, params.camera_position);
		params.camera_position[3] = p_fixed_scale;
	}

	r_group.written_count = p_source.count;
	const bool changed = memcmp(&params, &r_group.params, sizeof(Params)) != 0;
	if (changed || r_group.source != p_source.buffer || r_group.source_version != p_source.version || r_group.image_version != image_version) {
		r_group.unchanged_draws = 0;
	} else if (++r_group.unchanged_draws > 1) {
		return; // The second time makes the previous place equal to the current one.
	}
	if (changed) {
		RD::get_singleton()->buffer_update(r_group.params_buffer, 0, sizeof(Params), &params);
		r_group.params = params;
	}
	r_group.source = p_source.buffer;
	r_group.source_version = p_source.version;
	r_group.image_version = image_version;
	pending.push_back(&r_group);
}

void AtomCopies::end_frame(uint64_t p_frame) {
	if (pending.is_empty()) {
		return;
	}
	RenderingDevice *rd = RD::get_singleton();
	const RID shader_rd = shader.version_get_shader(shader_version, 0);
	const RD::Uniform target(RD::UNIFORM_TYPE_IMAGE, 2, image);
	RD::ComputeListID list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, pipeline.get_rid());
	for (const Group *group : pending) {
		const RD::Uniform source(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, group->source);
		const RD::Uniform history(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, group->history);
		const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 3, group->params_buffer);
		rd->compute_list_bind_uniform_set(list, UniformSetCacheRD::get_singleton()->get_cache(shader_rd, 0, source, history, target, params), 0);
		rd->compute_list_dispatch_threads(list, group->params.count, 1, 1);
	}
	rd->compute_list_end();
	pending.clear();
	bridge->textures_written(p_frame);
}

void AtomCopies::free_group(Group &r_group) {
	if (r_group.capacity == 0) {
		return;
	}
	released_ranges.push_back({ r_group.first, r_group.capacity });
	RD::get_singleton()->free_rid(r_group.history);
	RD::get_singleton()->free_rid(r_group.params_buffer);
	const uint32_t shown_first = r_group.shown_first;
	const uint32_t shown_count = r_group.shown_count;
	r_group = Group();
	r_group.shown_first = shown_first;
	r_group.shown_count = shown_count;
}

AtomCopies::AtomCopies(const Ref<AtomBridge> &p_bridge) {
	bridge = p_bridge;
	api = memnew(Api);
	api->last_error = reinterpret_cast<decltype(api->last_error)>(bridge->get_symbol("speed_atom_scene_last_error"));
	api->create_image = reinterpret_cast<decltype(api->create_image)>(bridge->get_symbol("speed_atom_scene_copy_image_create"));
	api->use_image = reinterpret_cast<decltype(api->use_image)>(bridge->get_symbol("speed_atom_scene_copy_image_use"));
	failed = !api->last_error || !api->create_image || !api->use_image;
	shader.initialize({ "" });
	shader_version = shader.version_create();
	pipeline.create_compute_pipeline(shader.version_get_shader(shader_version, 0));
}

AtomCopies::~AtomCopies() {
	bridge->close_texture(image);
	pipeline.free();
	shader.version_free(shader_version);
	memdelete(api);
}
