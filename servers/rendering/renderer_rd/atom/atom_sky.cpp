/**************************************************************************/
/*  atom_scene.h                                                          */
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
#include "atom_sky.h"

#include "core/config/project_settings.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"

#include "speed_atom_scene.h"

using RendererRD::MaterialStorage;
using RendererRD::SkyRD;

static_assert(SPEED_ATOM_SKY_ROUGHEST_MIP + 1 == AtomCubemapFilter::SPECULAR_MIPS);

AtomCubemapFilter::PushConstant AtomCubemapFilter::create_push_constant(const Basis &p_world_to_radiance, float p_border_size) {
	PushConstant push_constant = {};
	MaterialStorage::store_transform_3x3(p_world_to_radiance, push_constant.orientation);
	push_constant.border_size[0] = p_border_size;
	push_constant.border_size[1] = 1.0 - p_border_size * 2.0;
	push_constant.max_roughness_lod = RendererSceneRenderRD::get_singleton()->get_sky()->roughness_layers - 1;
	push_constant.sky_mix = 1.0;
	return push_constant;
}

void AtomCubemapFilter::draw(RID p_radiance, RID p_target, const PushConstant &p_push_constant) {
	UniformSetCacheRD *cache = UniformSetCacheRD::get_singleton();
	const RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	const RID shader_rd = shader.version_get_shader(shader_version, 0);
	const RD::Uniform source(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, p_radiance }));
	const RD::Uniform target(RD::UNIFORM_TYPE_IMAGE, 0, p_target);

	RenderingDevice *rd = RD::get_singleton();
	RD::ComputeListID list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, pipeline.get_rid());
	rd->compute_list_bind_uniform_set(list, cache->get_cache(shader_rd, 0, source), 0);
	rd->compute_list_bind_uniform_set(list, cache->get_cache(shader_rd, 1, target), 1);
	rd->compute_list_set_push_constant(list, &p_push_constant, sizeof(PushConstant));
	rd->compute_list_dispatch_threads(list, p_push_constant.size, p_push_constant.size, FACES);
	rd->compute_list_end();
}

void AtomCubemapFilter::draw_specular(RID p_radiance, const RID *p_mips, int p_size, PushConstant p_push_constant) {
	for (int i = 0; i < SPECULAR_MIPS; i++) {
		p_push_constant.size = p_size >> i;
		p_push_constant.mip = i;
		p_push_constant.roughness = float(i) / (SPECULAR_MIPS - 1);
		draw(p_radiance, p_mips[i], p_push_constant);
	}
}

AtomCubemapFilter::AtomCubemapFilter(bool p_radiance_arrays) {
	shader.initialize({ p_radiance_arrays ? "\n#define USE_RADIANCE_OCTMAP_ARRAY\n" : "" });
	shader_version = shader.version_create();
	pipeline.create_compute_pipeline(shader.version_get_shader(shader_version, 0));
}

AtomCubemapFilter::~AtomCubemapFilter() {
	pipeline.free();
	shader.version_free(shader_version);
}

struct AtomSky::Images {
	RID background;
	RID background_faces[FACES];
	RID framebuffers[FACES];
	int background_size = 0;
	RID specular;
	RID specular_mips[SPECULAR_MIPS];
	int specular_size = 0;
	RID diffuse;
};

// The camera of every face, in the layout that Atom expects: columns are right, up and back.
static const Basis FACE_BASES[6] = {
	Basis(Vector3(0, 0, -1), Vector3(0, 1, 0), Vector3(1, 0, 0)),
	Basis(Vector3(0, 0, 1), Vector3(0, 1, 0), Vector3(-1, 0, 0)),
	Basis(Vector3(-1, 0, 0), Vector3(0, 0, -1), Vector3(0, -1, 0)),
	Basis(Vector3(-1, 0, 0), Vector3(0, 0, 1), Vector3(0, 1, 0)),
	Basis(Vector3(-1, 0, 0), Vector3(0, 1, 0), Vector3(0, 0, -1)),
	Basis(Vector3(1, 0, 0), Vector3(0, 1, 0), Vector3(0, 0, 1)),
};

// Whether all directions to the corners of one view lie outside one side of the other.
static bool _is_outside(const Basis &p_view, const Vector2 &p_view_size, const Basis &p_other, const Vector2 &p_other_size) {
	bool outside[4] = { true, true, true, true };
	for (int i = 0; i < 4; i++) {
		const Vector3 corner = p_view.xform_inv(p_other.xform(Vector3((i & 1) ? p_other_size.x : -p_other_size.x, (i & 2) ? p_other_size.y : -p_other_size.y, -1.0)));
		outside[0] &= corner.x > -corner.z * p_view_size.x;
		outside[1] &= -corner.x > -corner.z * p_view_size.x;
		outside[2] &= corner.y > -corner.z * p_view_size.y;
		outside[3] &= -corner.y > -corner.z * p_view_size.y;
	}
	return outside[0] || outside[1] || outside[2] || outside[3];
}

bool AtomSky::_create_images(int p_specular_size) {
	decltype(&speed_atom_scene_sky_create) sky_create = reinterpret_cast<decltype(&speed_atom_scene_sky_create)>(bridge->get_symbol("speed_atom_scene_sky_create"));
	decltype(&speed_atom_scene_last_error) last_error = reinterpret_cast<decltype(&speed_atom_scene_last_error)>(bridge->get_symbol("speed_atom_scene_last_error"));
	ERR_FAIL_COND_V(!sky_create || !last_error, false);

	images = memnew(Images);
	images->background_size = CLAMP(int(GLOBAL_GET("rendering/atom/sky_size")), 128, 4096);
	images->specular_size = p_specular_size;
	SpeedAtomSceneSkyImages shared = {};
	shared.struct_size = sizeof(shared);
	shared.background_size = images->background_size;
	shared.specular_size = images->specular_size;
	shared.diffuse_size = DIFFUSE_SIZE;
	bridge->wait_idle();
	const SpeedAtomStatus status = sky_create(bridge->get_instance(), &shared);
	ERR_FAIL_COND_V_MSG(status != SPEED_ATOM_OK, false, vformat("Atom could not create the sky images (status %d): %s", status, String::utf8(last_error())));

	images->background = bridge->open_texture(shared.background_handle, Size2i(images->background_size, images->background_size), FACES, 1, RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT);
	images->specular = bridge->open_texture(shared.specular_handle, Size2i(images->specular_size, images->specular_size), FACES, SPECULAR_MIPS, RD::TEXTURE_USAGE_STORAGE_BIT);
	images->diffuse = bridge->open_texture(shared.diffuse_handle, Size2i(DIFFUSE_SIZE, DIFFUSE_SIZE), FACES, 1, RD::TEXTURE_USAGE_STORAGE_BIT);
	ERR_FAIL_COND_V(images->background.is_null() || images->specular.is_null() || images->diffuse.is_null(), false);

	RenderingDevice *rd = RD::get_singleton();
	for (int i = 0; i < FACES; i++) {
		images->background_faces[i] = rd->texture_create_shared_from_slice(RD::TextureView(), images->background, i, 0);
		images->framebuffers[i] = rd->framebuffer_create({ images->background_faces[i] });
		ERR_FAIL_COND_V(images->framebuffers[i].is_null(), false);
	}
	for (int i = 0; i < SPECULAR_MIPS; i++) {
		images->specular_mips[i] = rd->texture_create_shared_from_slice(RD::TextureView(), images->specular, 0, i, 1, RD::TEXTURE_SLICE_2D_ARRAY);
		ERR_FAIL_COND_V(images->specular_mips[i].is_null(), false);
	}
	return true;
}

void AtomSky::begin_frame(uint64_t p_frame) {
	if (!written || written_frame == p_frame) {
		return;
	}
	written = false;
	background_ready = background_ready || (dirty_faces != ALL_FACES && images->background_size > 0);
	light_ready = light_ready || light_drawn;
}

void AtomSky::draw(SkyRD &p_sky, const RenderDataRD *p_render_data, const AtomEnvironment &p_environment, double p_time, uint64_t p_frame) {
	SkyRD::Sky *source = p_sky.get_sky(p_environment.sky);
	if (failed || !source) {
		return;
	}
	if (!images && !_create_images(MAX(MIN_SPECULAR_SIZE, source->get_radiance_size()))) {
		failed = true;
		return;
	}

	RENDER_TIMESTAMP("Atom Sky");
	RD::get_singleton()->draw_command_begin_label("Atom Sky");
	p_sky.setup_sky(p_render_data, Size2i(images->background_size, images->background_size));
	if (energy != p_environment.sky_energy) {
		energy = p_environment.sky_energy;
		source->reflection.dirty = true;
	}
	if (sky != p_environment.sky || orientation != p_environment.sky_orientation || source->reflection.dirty) {
		sky = p_environment.sky;
		orientation = p_environment.sky_orientation;
		dirty_faces = ALL_FACES;
	}

	// Fog is part of the sky, so the energy has to be applied while drawing.
	const bool was_dirty = source->reflection.dirty;
	const int previous_layer = source->processing_layer;
	p_sky.update_radiance_buffers(p_render_data->render_buffers, p_render_data->environment, p_render_data->scene_data->cam_transform.origin, p_time, 1.0, energy);
	const bool radiance_changed = was_dirty || source->processing_layer != previous_layer;

	const uint32_t previous_faces = dirty_faces;
	if (p_environment.sky_background && dirty_faces) {
		_draw_background(p_sky, p_render_data, p_environment, p_time);
	}
	const bool light_changed = p_environment.has_sky_light() && _draw_light(p_sky, p_environment, radiance_changed);
	RD::get_singleton()->draw_command_end_label();
	if (light_changed || dirty_faces != previous_faces) {
		written = true;
		written_frame = p_frame;
		bridge->textures_written(p_frame);
	}
}

void AtomSky::_draw_background(SkyRD &p_sky, const RenderDataRD *p_render_data, const AtomEnvironment &p_environment, double p_time) {
	const RenderSceneDataRD *scene_data = p_render_data->scene_data;
	// Somewhat larger than the view, because Atom shows the images one frame later.
	const Vector2 view_size = Vector2(1.0 / Math::abs(scene_data->cam_projection.columns[0][0]), 1.0 / Math::abs(scene_data->cam_projection.columns[1][1])) * 1.2;
	const Basis view = scene_data->cam_transform.basis.orthonormalized();

	Projection correction;
	correction.set_depth_correction(true, true);
	Projection projection;
	projection.set_perspective(90.0, 1.0, 0.01, 10.0);
	p_sky.sky_scene_state.cam_projection = correction * projection;

	RenderingDevice *rd = RD::get_singleton();
	bool drew_hidden = !background_ready; // The first time all of them are needed.
	for (int i = 0; i < FACES; i++) {
		if (!(dirty_faces & (1 << i))) {
			continue;
		}
		const Vector2 face_size(1.0, 1.0);
		if (background_ready && (_is_outside(view, view_size, FACE_BASES[i], face_size) || _is_outside(FACE_BASES[i], face_size, view, view_size))) {
			// A sky that changes all the time costs less when only one hidden face is drawn per frame.
			if (drew_hidden) {
				continue;
			}
			drew_hidden = true;
		}
		p_sky.sky_scene_state.cam_transform.basis = FACE_BASES[i];
		p_sky.update_res_buffers(p_render_data->render_buffers, p_render_data->environment, p_time, 1.0, energy);
		RD::DrawListID draw_list = rd->draw_list_begin(images->framebuffers[i], RD::DRAW_IGNORE_COLOR_ALL);
		p_sky.draw_sky(draw_list, p_render_data->render_buffers, p_render_data->environment, images->framebuffers[i], p_time, 1.0, energy);
		rd->draw_list_end();
		dirty_faces &= ~(1u << i);
	}
}

bool AtomSky::_draw_light(SkyRD &p_sky, const AtomEnvironment &p_environment, bool p_radiance_changed) {
	AtomCubemapFilter::PushConstant push_constant = AtomCubemapFilter::create_push_constant(p_environment.sky_orientation.inverse(), p_sky.sky_get_uv_border_size(p_environment.sky));

	struct Settings {
		AtomCubemapFilter::PushConstant common;
		Color ambient;
		Color reflection;
		float ambient_sky_mix;
		float reflection_sky_mix;
		uint64_t radiance;
	} settings;
	memset((void *)&settings, 0, sizeof(settings)); // Padding is compared too.
	const RID radiance = p_sky.sky_get_radiance_texture_rd(p_environment.sky);
	settings.common = push_constant;
	settings.ambient = p_environment.ambient;
	settings.reflection = p_environment.reflection;
	settings.ambient_sky_mix = p_environment.ambient_sky_mix;
	settings.reflection_sky_mix = p_environment.reflection_sky_mix;
	settings.radiance = radiance.get_id();
	if (!p_radiance_changed && light_settings.size() == sizeof(settings) && memcmp(light_settings.ptr(), &settings, sizeof(settings)) == 0) {
		return false;
	}
	ERR_FAIL_COND_V(radiance.is_null(), false);
	light_settings.resize(sizeof(settings));
	memcpy(light_settings.ptrw(), &settings, sizeof(settings));

	const auto set_color = [&](const Color &p_color, float p_sky_mix) {
		push_constant.color[0] = p_color.r;
		push_constant.color[1] = p_color.g;
		push_constant.color[2] = p_color.b;
		push_constant.sky_mix = p_sky_mix;
	};
	set_color(p_environment.reflection, p_environment.reflection_sky_mix);
	filter.draw_specular(radiance, images->specular_mips, images->specular_size, push_constant);
	set_color(p_environment.ambient, p_environment.ambient_sky_mix);
	push_constant.size = DIFFUSE_SIZE;
	push_constant.diffuse = true;
	filter.draw(radiance, images->diffuse, push_constant);
	light_drawn = true;
	return true;
}

AtomSky::AtomSky(const Ref<AtomBridge> &p_bridge, bool p_radiance_arrays) :
		filter(p_radiance_arrays) {
	bridge = p_bridge;
}

AtomSky::~AtomSky() {
	if (images) {
		// Freeing a texture also frees its slices and framebuffers.
		bridge->close_texture(images->background);
		bridge->close_texture(images->specular);
		bridge->close_texture(images->diffuse);
		memdelete(images);
	}
}