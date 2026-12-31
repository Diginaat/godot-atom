/**************************************************************************/
/*  atom_probes.cpp                                                       */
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

#include "atom_probes.h"

#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"

#include "speed_atom_scene.h"

using RendererRD::LightStorage;

static constexpr uint32_t ALL_LAYERS = (1 << 20) - 1;

struct AtomProbes::Api {
	decltype(&speed_atom_scene_last_error) last_error = nullptr;
	decltype(&speed_atom_scene_reflection_probe_create_image) create_image = nullptr;
	decltype(&speed_atom_scene_reflection_probe_set) set = nullptr;
	decltype(&speed_atom_scene_reflection_probe_remove) remove = nullptr;
};

bool AtomProbes::_check(int32_t p_status, const char *p_what) const {
	ERR_FAIL_COND_V_MSG(p_status != SPEED_ATOM_OK, false, vformat("Atom rejected a %s (status %d): %s", p_what, p_status, String::utf8(api->last_error())));
	return true;
}

void AtomProbes::add(RID p_instance) {
	if (!probes.has(p_instance)) {
		probes.insert(p_instance, Probe());
	}
}

void AtomProbes::remove(RID p_instance) {
	if (Probe *probe = probes.getptr(p_instance)) {
		_free(p_instance, *probe);
		probes.erase(p_instance);
	}
}

void AtomProbes::clear() {
	for (KeyValue<RID, Probe> &E : probes) {
		_free(E.key, E.value);
	}
	probes.clear();
}

void AtomProbes::_free(RID p_instance, Probe &r_probe) {
	bridge->close_texture(r_probe.image); // Also frees the mipmaps.
	bridge->wait_idle();
	api->remove(bridge->get_instance(), p_instance.get_id());
	r_probe = Probe();
}

bool AtomProbes::_create_image(RID p_instance, Probe &r_probe, int p_size) {
	_free(p_instance, r_probe);
	uint64_t handle = 0;
	bridge->wait_idle();
	if (!_check(api->create_image(bridge->get_instance(), p_instance.get_id(), p_size, &handle), "reflection probe image")) {
		return false;
	}
	r_probe.image = bridge->open_texture(handle, Size2i(p_size, p_size), AtomCubemapFilter::FACES, AtomCubemapFilter::SPECULAR_MIPS, RD::TEXTURE_USAGE_STORAGE_BIT);
	ERR_FAIL_COND_V(r_probe.image.is_null(), false);
	r_probe.image_size = p_size;
	for (int i = 0; i < AtomCubemapFilter::SPECULAR_MIPS; i++) {
		r_probe.mips[i] = RD::get_singleton()->texture_create_shared_from_slice(RD::TextureView(), r_probe.image, 0, i, 1, RD::TEXTURE_SLICE_2D_ARRAY);
		ERR_FAIL_COND_V(r_probe.mips[i].is_null(), false);
	}
	return true;
}

// The render graph forgets the layout of a view that is freed, so the views are kept.
RID AtomProbes::_get_atlas_view(RID p_reflections, uint32_t p_index) {
	RenderingDevice *rd = RD::get_singleton();
	if (!atlas_views.has(p_reflections)) {
		LocalVector<RID> freed;
		for (const KeyValue<RID, LocalVector<RID>> &E : atlas_views) {
			if (!rd->texture_is_valid(E.key)) {
				freed.push_back(E.key);
			}
		}
		for (const RID &texture : freed) {
			atlas_views.erase(texture);
		}
	}
	LocalVector<RID> &views = atlas_views[p_reflections];
	if (views.size() <= p_index) {
		views.resize(p_index + 1);
	}
	if (views[p_index].is_null()) {
		views[p_index] = rd->texture_create_shared_from_slice(RD::TextureView(), p_reflections, p_index, 0, rd->texture_get_format(p_reflections).mipmaps, RD::TEXTURE_SLICE_2D);
	}
	return views[p_index];
}

void AtomProbes::_draw(RID p_instance, Probe &r_probe, RID p_probe_instance, const Basis &p_orientation, uint64_t p_frame) {
	LightStorage *storage = LightStorage::get_singleton();
	RID atlas;
	int index = 0;
	const uint64_t version = storage->reflection_probe_instance_get_version(p_probe_instance, atlas, index);
	if (version == 0 || (version == r_probe.version && p_orientation == r_probe.orientation)) {
		return;
	}
	const RID reflections = storage->reflection_atlas_get_texture(atlas);
	if (reflections.is_null()) {
		return; // The atlas was reset. Godot is going to draw the probe again.
	}
	// Remembered even if something fails below, so that it is not tried again in every frame.
	r_probe.version = version;
	r_probe.orientation = p_orientation;
	const int size = CLAMP(storage->reflection_atlas_get_size(atlas), 32, 4096);
	if (size != r_probe.image_size) {
		const uint64_t drawn_version = r_probe.version;
		const bool created = _create_image(p_instance, r_probe, size);
		r_probe.version = drawn_version;
		r_probe.orientation = p_orientation;
		if (!created) {
			return;
		}
	}

	RENDER_TIMESTAMP("Atom Reflection Probe");
	RenderingDevice *rd = RD::get_singleton();
	rd->draw_command_begin_label("Atom Reflection Probe");
	filter.draw_specular(_get_atlas_view(reflections, index), r_probe.mips, size, AtomCubemapFilter::create_push_constant(p_orientation, storage->reflection_atlas_get_border_size(atlas)));
	rd->draw_command_end_label();
	r_probe.drawn_frame = p_frame;
	bridge->textures_written(p_frame);
}

void AtomProbes::_send(RID p_instance, Probe &r_probe, const RendererSceneCull::Instance &p_source, float p_exposure) {
	const LightStorage *storage = LightStorage::get_singleton();
	const RID base = p_source.base;
	const Transform3D &transform = p_source.transform;
	const Vector3 scale = transform.basis.get_scale_abs();
	Basis axes = transform.basis.orthonormalized();
	if (axes.determinant() < 0.0) {
		axes = Basis(-axes.get_column(0), -axes.get_column(1), -axes.get_column(2)); // The box is the same when it is mirrored.
	}

	SpeedAtomSceneReflectionProbe description = {};
	description.struct_size = sizeof(description);
	description.box_projection = storage->reflection_probe_is_box_projection(base);
	const Vector3 size = storage->reflection_probe_get_size(base) * scale;
	const Vector3 capture_position = transform.xform(storage->reflection_probe_get_origin_offset(base));
	for (int i = 0; i < 3; i++) {
		description.position[i] = transform.origin[i];
		description.size[i] = MAX(size[i], 0.001f);
		description.capture_position[i] = capture_position[i];
		for (int j = 0; j < 3; j++) {
			description.axes[i * 3 + j] = axes.rows[j][i];
		}
	}
	description.blend_distance = storage->reflection_probe_get_blend_distance(base) * (scale.x + scale.y + scale.z) / 3.0;
	description.intensity = storage->reflection_probe_get_intensity(base);
	description.exposure = p_exposure / storage->reflection_probe_get_baked_exposure(base);
	switch (storage->reflection_probe_get_ambient_mode(base)) {
		case RSE::REFLECTION_PROBE_AMBIENT_DISABLED:
			description.ambient_mode = SPEED_ATOM_PROBE_AMBIENT_NONE;
			break;
		case RSE::REFLECTION_PROBE_AMBIENT_ENVIRONMENT:
			description.ambient_mode = SPEED_ATOM_PROBE_AMBIENT_IMAGE;
			break;
		case RSE::REFLECTION_PROBE_AMBIENT_COLOR: {
			description.ambient_mode = SPEED_ATOM_PROBE_AMBIENT_COLOR;
			const Color color = storage->reflection_probe_get_ambient_color(base).srgb_to_linear() * storage->reflection_probe_get_ambient_color_energy(base);
			description.ambient[0] = color.r;
			description.ambient[1] = color.g;
			description.ambient[2] = color.b;
		} break;
	}
	if ((storage->reflection_probe_get_reflection_mask(base) & ALL_LAYERS) != ALL_LAYERS) {
		WARN_PRINT_ONCE("Atom's reflection probes work on all objects. The reflection mask is ignored.");
	}

	if (r_probe.sent.size() == sizeof(description) && memcmp(r_probe.sent.ptr(), &description, sizeof(description)) == 0) {
		return;
	}
	r_probe.sent.resize(sizeof(description));
	memcpy(r_probe.sent.ptrw(), &description, sizeof(description));
	_check(api->set(bridge->get_instance(), p_instance.get_id(), &description), "reflection probe");
}

void AtomProbes::update(float p_exposure, uint64_t p_frame) {
	for (KeyValue<RID, Probe> &E : probes) {
		const RendererSceneCull::Instance *source = RendererSceneCull::singleton->instance_owner.get_or_null(E.key);
		if (!source || source->base_type != RSE::INSTANCE_REFLECTION_PROBE || !source->base_data) {
			continue;
		}
		Probe &probe = E.value;
		probe.ready = probe.ready || (probe.drawn_frame != 0 && probe.drawn_frame != p_frame);
		if (probe.ready) {
			_send(E.key, probe, *source, p_exposure);
		}
		const RID probe_instance = static_cast<const RendererSceneCull::InstanceReflectionProbeData *>(source->base_data)->instance;
		_draw(E.key, probe, probe_instance, source->transform.basis.orthonormalized().inverse(), p_frame);
	}
}

AtomProbes::AtomProbes(const Ref<AtomBridge> &p_bridge) :
		filter(false) {
	bridge = p_bridge;
	api = memnew(Api);
	const auto load = [&](auto &r_function, const char *p_name) {
		r_function = reinterpret_cast<std::remove_reference_t<decltype(r_function)>>(bridge->get_symbol(p_name));
		CRASH_COND_MSG(!r_function, vformat("The Atom library has no function %s.", p_name)); // The interface version was checked.
	};
	load(api->last_error, "speed_atom_scene_last_error");
	load(api->create_image, "speed_atom_scene_reflection_probe_create_image");
	load(api->set, "speed_atom_scene_reflection_probe_set");
	load(api->remove, "speed_atom_scene_reflection_probe_remove");
}

AtomProbes::~AtomProbes() {
	clear();
	memdelete(api);
}
