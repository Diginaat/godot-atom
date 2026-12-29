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
#include "servers/rendering/rendering_server_default.h"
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

// The part of a cubemap face that a view sees, in pixels. Empty when it sees nothing of it.
static Rect2i _get_visible_region(const Basis &p_view, const Vector2 &p_view_size, const Vector2 &p_view_center, const Basis &p_face, int p_face_pixels) {
	// The directions to the corners of the view, seen from the face. Cutting off what is outside each side of the face leaves a polygon.
	constexpr int MAX_POINTS = 8; // Every cut adds at most one to the four corners.
	Vector3 points[MAX_POINTS];
	const Vector2 corners[4] = { Vector2(-1, -1), Vector2(1, -1), Vector2(1, 1), Vector2(-1, 1) };
	int count = 4;
	for (int i = 0; i < count; i++) {
		points[i] = p_face.xform_inv(p_view.xform(Vector3(p_view_center.x + corners[i].x * p_view_size.x, p_view_center.y + corners[i].y * p_view_size.y, -1.0)));
	}
	const Vector3 sides[4] = { Vector3(1, 0, -1), Vector3(-1, 0, -1), Vector3(0, 1, -1), Vector3(0, -1, -1) };
	for (const Vector3 &side : sides) {
		Vector3 cut[MAX_POINTS];
		int cut_count = 0;
		for (int i = 0; i < count; i++) {
			const Vector3 &from = points[i];
			const Vector3 &to = points[(i + 1) % count];
			const real_t from_inside = from.dot(side);
			const real_t to_inside = to.dot(side);
			if (from_inside >= 0.0 && cut_count < MAX_POINTS) {
				cut[cut_count++] = from;
			}
			if ((from_inside >= 0.0) != (to_inside >= 0.0) && cut_count < MAX_POINTS) {
				cut[cut_count++] = from.lerp(to, from_inside / (from_inside - to_inside));
			}
		}
		count = cut_count;
		for (int i = 0; i < count; i++) {
			points[i] = cut[i];
		}
	}

	Vector2 low(1, 1);
	Vector2 high(-1, -1);
	for (int i = 0; i < count; i++) {
		if (points[i].z < -CMP_EPSILON) {
			const Vector2 point = Vector2(points[i].x, -points[i].y) / -points[i].z; // The first row of the image is up.
			low = low.min(point);
			high = high.max(point);
		}
	}
	if (low.x >= high.x || low.y >= high.y) {
		return Rect2i();
	}
	// Whole blocks of 4 pixels, because a sky shader can draw a part of the sky at a quarter of the size.
	const Vector2i first = Vector2i(((low + Vector2(1, 1)) * 0.5 * p_face_pixels / 4.0).floor()) * 4;
	const Vector2i last = Vector2i(((high + Vector2(1, 1)) * 0.5 * p_face_pixels / 4.0).ceil()) * 4;
	return Rect2i(first, last - first).intersection(Rect2i(0, 0, p_face_pixels, p_face_pixels));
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

bool AtomSky::_create_atmosphere_image() {
	if (atmosphere_image.is_valid() || atmosphere_failed) {
		return !atmosphere_failed;
	}
	atmosphere_failed = true;
	decltype(&speed_atom_scene_atmosphere_create_image) create_image = reinterpret_cast<decltype(&speed_atom_scene_atmosphere_create_image)>(bridge->get_symbol("speed_atom_scene_atmosphere_create_image"));
	ERR_FAIL_NULL_V(create_image, false);
	bridge->wait_idle();
	uint64_t handle = 0;
	const SpeedAtomStatus status = create_image(bridge->get_instance(), &handle);
	ERR_FAIL_COND_V_MSG(status != SPEED_ATOM_OK, false, vformat("Atom could not create the image of the atmosphere (status %d).", status));
	atmosphere_image = bridge->open_texture(handle, Size2i(SPEED_ATOM_ATMOSPHERE_WIDTH, SPEED_ATOM_ATMOSPHERE_HEIGHT), 1, 1, 0);
	ERR_FAIL_COND_V(atmosphere_image.is_null(), false);
	atmosphere_failed = false;
	return true;
}

bool AtomSky::_set_atmosphere(const SpeedAtomSceneAtmosphere &p_description) {
	if (atmosphere_settings.is_empty() && !p_description.enabled) {
		return false; // It never had one.
	}
	if (atmosphere_settings.size() == sizeof(p_description) && memcmp(atmosphere_settings.ptr(), &p_description, sizeof(p_description)) == 0) {
		return false;
	}
	atmosphere_settings.resize(sizeof(p_description));
	memcpy(atmosphere_settings.ptrw(), &p_description, sizeof(p_description));
	decltype(&speed_atom_scene_atmosphere_set) atmosphere_set = reinterpret_cast<decltype(&speed_atom_scene_atmosphere_set)>(bridge->get_symbol("speed_atom_scene_atmosphere_set"));
	ERR_FAIL_NULL_V(atmosphere_set, false);
	const SpeedAtomStatus status = atmosphere_set(bridge->get_instance(), &p_description);
	ERR_FAIL_COND_V_MSG(status != SPEED_ATOM_OK, false, vformat("Atom rejected the atmosphere (status %d).", status));
	return true;
}

void AtomSky::remove_atmosphere() {
	SpeedAtomSceneAtmosphere description = {};
	description.struct_size = sizeof(description);
	_set_atmosphere(description);
}

void AtomSky::send_atmosphere() {
	Vector<uint8_t> settings = atmosphere_settings;
	atmosphere_settings.clear();
	SpeedAtomSceneAtmosphere description = {};
	description.struct_size = sizeof(description);
	if (settings.size() == sizeof(description)) {
		memcpy(&description, settings.ptr(), sizeof(description));
	}
	decltype(&speed_atom_scene_atmosphere_set) atmosphere_set = reinterpret_cast<decltype(&speed_atom_scene_atmosphere_set)>(bridge->get_symbol("speed_atom_scene_atmosphere_set"));
	ERR_FAIL_NULL(atmosphere_set);
	ERR_FAIL_COND(atmosphere_set(bridge->get_instance(), &description) != SPEED_ATOM_OK);
	atmosphere_settings = settings;
}

// The part of the light that is left after the way from the camera to the sun.
static Color _get_sun_transmittance(const SpeedAtomSceneAtmosphere &p_atmosphere, float p_altitude) {
	constexpr int STEPS = 40;
	const float radius = p_atmosphere.planet_radius + p_altitude;
	const float top = p_atmosphere.planet_radius + p_atmosphere.atmosphere_height;
	const float up = Vector3(p_atmosphere.sun_direction[0], p_atmosphere.sun_direction[1], p_atmosphere.sun_direction[2]).normalized().y;
	const float to_ground = p_atmosphere.planet_radius * p_atmosphere.planet_radius - radius * radius * (1.0f - up * up);
	if (radius >= top) {
		return Color(1, 1, 1);
	}
	if (up < 0.0f && to_ground > 0.0f) {
		return Color(0, 0, 0); // The planet is in front of the sun.
	}
	const float distance = -radius * up + Math::sqrt(radius * radius * (up * up - 1.0f) + top * top);
	float depth[3] = {};
	for (int i = 0; i < STEPS; i++) {
		// Shorter steps near the camera, where the air is dense.
		const float start = float(i) / STEPS;
		const float end = float(i + 1) / STEPS;
		const float along = distance * (start * start + end * end) * 0.5f;
		const float step = distance * (end * end - start * start);
		const float height = MAX(Math::sqrt(radius * radius + along * along + 2.0f * radius * along * up) - p_atmosphere.planet_radius, 0.0f);
		const float rayleigh = Math::exp(-height / p_atmosphere.rayleigh_height);
		const float mie = Math::exp(-height / p_atmosphere.mie_height);
		const float ozone = MAX(1.0f - Math::abs(height - 25.0f) / 15.0f, 0.0f); // As in SkyAtmosphereFeatureProcessor.cpp.
		for (int channel = 0; channel < 3; channel++) {
			depth[channel] += step * (rayleigh * p_atmosphere.rayleigh[channel] + mie * (p_atmosphere.mie[channel] + p_atmosphere.mie_absorption[channel]) + ozone * p_atmosphere.ozone[channel]);
		}
	}
	return Color(Math::exp(-depth[0]), Math::exp(-depth[1]), Math::exp(-depth[2]));
}

void AtomSky::_update_atmosphere(SkyRD &p_sky, const RenderDataRD *p_render_data, const AtomEnvironment &p_environment, SkyRD::Sky *p_source) {
	// The uniforms of PhysicalSkyMaterial. Every sky shader that uses the atmosphere can have them.
	const auto get_float = [&](const char *p_name, float p_default) -> float {
		const Variant value = p_sky.sky_get_material_param(p_environment.sky, p_name);
		return value.is_num() && Math::is_finite(float(value)) ? float(value) : p_default;
	};
	const auto get_color = [&](const char *p_name, const Color &p_default) -> Color {
		const Variant value = p_sky.sky_get_material_param(p_environment.sky, p_name);
		return (value.get_type() == Variant::COLOR ? Color(value) : p_default).srgb_to_linear();
	};
	const auto store = [](const Color &p_color, float p_scale, float *r_to) {
		for (int i = 0; i < 3; i++) {
			r_to[i] = MAX(p_color[i] * p_scale, 0.0f);
		}
	};

	SpeedAtomSceneAtmosphere description = {};
	description.struct_size = sizeof(description);
	const SkyRD::SkyDirectionalLightData *sun = p_sky.sky_uses_atmosphere(p_environment.sky) ? p_sky.get_first_light() : nullptr;
	float altitude = 0.0;
	if (sun && _create_atmosphere_image()) {
		description.enabled = 1;
		for (int i = 0; i < 3; i++) {
			description.sun_direction[i] = sun->direction[i];
			// A white surface that faces a light with an energy of 1 has a radiance of 1.
			description.sun_illuminance[i] = MAX(sun->color[i] * sun->energy * float(Math::PI), 0.0f);
		}
		// The defaults of PhysicalSkyMaterial give the air of the Earth.
		store(get_color("rayleigh_color", Color(0.3, 0.405, 0.6)), get_float("rayleigh", 2.0) * 0.05, description.rayleigh);
		const float mie = get_float("mie", 0.005) * get_float("turbidity", 10.0) * 0.155;
		const Color mie_color = get_color("mie_color", Color(0.69, 0.729, 0.812));
		store(mie_color, mie, description.mie);
		store(mie_color, mie * 0.11, description.mie_absorption);
		const float ozone[3] = { 0.00065f, 0.001881f, 0.000085f };
		memcpy(description.ozone, ozone, sizeof(ozone));
		store(get_color("ground_color", Color(0.1, 0.07, 0.034)), 1.0, description.ground_albedo);
		description.rayleigh_height = 8.0;
		description.mie_height = 1.2;
		description.mie_anisotropy = CLAMP(get_float("mie_eccentricity", 0.8), -0.99f, 0.99f);
		description.planet_radius = 6360.0;
		description.atmosphere_height = 100.0;
		// A camera below the ground would see nothing. In steps, because every change draws the sky again.
		const float camera_height = p_render_data->scene_data->cam_transform.origin.y;
		description.ground_height = MIN(0.0f, Math::floor((camera_height - 10.0f) / 100.0f) * 100.0f);
		description.aerial_strength = MAX(get_float("aerial_perspective", 1.0), 0.0f);
		description.aerial_energy = MAX(get_float("exposure", 1.0) * p_environment.sky_energy, 0.0f);
		description.aerial_distance_scale = MAX(get_float("aerial_distance_scale", 1.0), 0.0f);
		// The shaders of Atom do not get closer to the ground either.
		altitude = MAX((camera_height - description.ground_height) * 0.001f, 0.05f);
	}

	if (_set_atmosphere(description)) {
		// Atom draws its image in the same frame, but can skip a frame while it builds its passes.
		atmosphere_redraws = 3;
	}
	if (description.enabled && Math::abs(altitude - atmosphere_altitude) > 0.02f + 0.02f * atmosphere_altitude) {
		atmosphere_redraws = MAX(atmosphere_redraws, 1);
	}
	if (atmosphere_redraws > 0) {
		atmosphere_redraws--;
		atmosphere_altitude = altitude;
		p_source->reflection.dirty = true;
		RenderingServerDefault::redraw_request();
	}

	SkyRD::Atmosphere atmosphere;
	if (description.enabled) {
		atmosphere.sky = p_environment.sky;
		atmosphere.texture = atmosphere_image;
		atmosphere.horizon_angle = Math::PI - Math::acos(Math::sqrt(altitude * (altitude + 2.0f * description.planet_radius)) / (altitude + description.planet_radius));
		atmosphere.sun_transmittance = _get_sun_transmittance(description, altitude);
	}
	p_sky.set_atmosphere(atmosphere, p_environment.sky);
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
	_update_atmosphere(p_sky, p_render_data, p_environment, source);
	if (energy != p_environment.sky_energy) {
		energy = p_environment.sky_energy;
		source->reflection.dirty = true;
	}
	source->content_version += source->reflection.dirty;
	const bool sky_changed = sky != p_environment.sky || orientation != p_environment.sky_orientation || source->content_version != content_version;
	content_version = source->content_version;
	if (sky_changed) {
		sky = p_environment.sky;
		orientation = p_environment.sky_orientation;
		dirty_faces = ALL_FACES;
	}

	// Fog is part of the sky, so the energy has to be applied while drawing.
	const bool was_dirty = source->reflection.dirty;
	const int previous_layer = source->processing_layer;
	p_sky.update_radiance_buffers(p_render_data->render_buffers, p_render_data->environment, p_render_data->scene_data->cam_transform.origin, p_time, 1.0, energy);
	source->radiance_version += was_dirty || source->processing_layer != previous_layer;
	const bool radiance_changed = source->radiance_version != radiance_version;
	radiance_version = source->radiance_version;

	const bool background_changed = p_environment.sky_background && dirty_faces && _draw_background(p_sky, p_render_data, p_environment, p_time, sky_changed);
	const bool light_changed = p_environment.has_sky_light() && _draw_light(p_sky, p_environment, radiance_changed);
	RD::get_singleton()->draw_command_end_label();
	if (light_changed || background_changed) {
		written = true;
		written_frame = p_frame;
		bridge->textures_written(p_frame);
	}
}

bool AtomSky::_draw_background(SkyRD &p_sky, const RenderDataRD *p_render_data, const AtomEnvironment &p_environment, double p_time, bool p_changed) {
	const RenderSceneDataRD *scene_data = p_render_data->scene_data;
	// Somewhat larger than the view, because Atom shows the images one frame later.
	const Vector2 view_size = Vector2(1.0 / Math::abs(scene_data->cam_projection.columns[0][0]), 1.0 / Math::abs(scene_data->cam_projection.columns[1][1])) * 1.2;
	const Projection &view_projection = scene_data->cam_projection;
	const Vector2 view_center = Vector2(view_projection.columns[2][0] / view_projection.columns[0][0], view_projection.columns[2][1] / view_projection.columns[1][1]);
	const Basis view = scene_data->cam_transform.basis.orthonormalized();

	Projection correction;
	correction.set_depth_correction(true, true);
	Projection projection;
	projection.set_perspective(90.0, 1.0, 0.01, 10.0);
	p_sky.sky_scene_state.cam_projection = correction * projection;

	const int size = images->background_size;
	const auto draw_face = [&](int p_face, const Rect2i &p_region) {
		RenderingDevice *rd = RD::get_singleton();
		const bool whole = p_region.size == Size2i(size, size);
		p_sky.sky_scene_state.cam_transform.basis = FACE_BASES[p_face];
		p_sky.update_res_buffers(p_render_data->render_buffers, p_render_data->environment, p_time, 1.0, energy, whole ? Rect2i() : p_region);
		const RD::DrawListID draw_list = rd->draw_list_begin(images->framebuffers[p_face], whole ? RD::DRAW_IGNORE_COLOR_ALL : RD::DRAW_DEFAULT_ALL);
		if (!whole) {
			rd->draw_list_enable_scissor(draw_list, p_region);
		}
		p_sky.draw_sky(draw_list, p_render_data->render_buffers, p_render_data->environment, images->framebuffers[p_face], p_time, 1.0, energy);
		rd->draw_list_end();
	};

	const Rect2i whole_face(0, 0, size, size);
	bool drew = false;
	bool drew_hidden = !background_ready; // The first time all of them are needed.
	for (int i = 0; i < FACES; i++) {
		if (!(dirty_faces & (1 << i))) {
			continue;
		}
		const Rect2i visible = background_ready ? _get_visible_region(view, view_size, view_center, FACE_BASES[i], size) : whole_face;
		if (p_changed && background_ready) {
			// The sky probably changes in the next frame too, so the rest of the face waits until it stops.
			if (visible.has_area()) {
				draw_face(i, visible);
				drew = true;
			}
			continue;
		}
		if (!visible.has_area()) {
			if (drew_hidden) {
				continue;
			}
			drew_hidden = true;
		}
		draw_face(i, whole_face);
		dirty_faces &= ~(1u << i);
		drew = true;
	}

	if (p_changed && background_ready) {
		// Keeps the parts that are out of view recent, for a camera that suddenly looks elsewhere.
		const int tile_size = Math::division_round_up(size, HIDDEN_TILES * 4) * 4;
		const int column = hidden_tile % HIDDEN_TILES;
		const int row = hidden_tile / HIDDEN_TILES % HIDDEN_TILES;
		const Rect2i tile = Rect2i(column * tile_size, row * tile_size, tile_size, tile_size).intersection(whole_face);
		if (tile.has_area()) {
			draw_face(hidden_tile / (HIDDEN_TILES * HIDDEN_TILES), tile);
			drew = true;
		}
		hidden_tile = (hidden_tile + 1) % (FACES * HIDDEN_TILES * HIDDEN_TILES);
	}
	return drew;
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
	bridge->close_texture(atmosphere_image);
	if (images) {
		// Freeing a texture also frees its slices and framebuffers.
		bridge->close_texture(images->background);
		bridge->close_texture(images->specular);
		bridge->close_texture(images->diffuse);
		memdelete(images);
	}
}