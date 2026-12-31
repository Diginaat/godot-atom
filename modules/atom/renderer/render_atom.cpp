/**************************************************************************/
/*  render_atom.cpp                                                       */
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

#include "render_atom.h"

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/environment/fog.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_server_default.h"
#include "servers/rendering/rendering_server_globals.h"

using namespace RendererSceneRenderImplementation;

#define RB_SCOPE_ATOM SNAME("atom")

bool RenderAtom::_can_render(const Ref<RenderSceneBuffersRD> &p_render_buffers, RID p_reflection_probe, uint32_t p_visible_layers) const {
	if (bridge_failed || p_reflection_probe.is_valid() || p_render_buffers.is_null()) {
		return false;
	}
	if (Engine::get_singleton()->is_editor_hint()) {
		if (!render_in_editor) {
			return false;
		}
		// Atom draws the world of the 3D editor, not those of thumbnails and previews. Only the cameras of the 3D editor
		// show some of the layers above 20. Other cameras show none or all of them.
		const uint32_t editor_layers = p_visible_layers >> 20;
		if ((!atom_scene || !atom_scene->mirrors(scenario)) && (editor_layers == 0 || editor_layers == 0xFFF)) {
			return false;
		}
	}
	return get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_DISABLED && p_render_buffers->get_view_count() == 1;
}

bool RenderAtom::draws_meshes_itself(const Ref<RenderSceneBuffers> &p_render_buffers, const CameraData *p_camera_data, RID p_reflection_probe) const {
	// Atom starts with the first view that it can render. If that fails, the meshes are only one frame late.
	return (!atom_scene || atom_scene->mirrors(scenario)) && _can_render(p_render_buffers, p_reflection_probe, p_camera_data->visible_layers);
}

AtomEnvironment RenderAtom::_get_environment(RID p_environment, const Color &p_clear_color, float p_exposure, bool p_transparent) const {
	AtomEnvironment result;
	const Color clear_color = p_clear_color.srgb_to_linear();
	if (!is_environment(p_environment)) {
		result.background = result.ambient = result.reflection = clear_color;
		return result;
	}
	const RSE::EnvironmentBG mode = environment_get_background(p_environment);
	const RSE::EnvironmentAmbientSource ambient_source = environment_get_ambient_source(p_environment);
	const RSE::EnvironmentReflectionSource reflection_source = environment_get_reflection_source(p_environment);
	const RID sky_rid = environment_get_sky(p_environment);
	const Color black(0, 0, 0);

	result.sky_energy = environment_get_bg_energy_multiplier(p_environment) * environment_get_bg_intensity(p_environment) * p_exposure;
	result.sky_orientation = environment_get_sky_orientation(p_environment);
	result.sky_background = mode == RSE::ENV_BG_SKY && sky_rid.is_valid() && !p_transparent;
	if (mode == RSE::ENV_BG_SKY) {
		result.background = black;
	} else {
		result.background = (mode == RSE::ENV_BG_COLOR ? environment_get_bg_color(p_environment).srgb_to_linear() : clear_color) * result.sky_energy;
	}

	result.ambient = black;
	if (ambient_source == RSE::ENV_AMBIENT_SOURCE_BG && mode != RSE::ENV_BG_SKY) {
		result.ambient = result.background;
	} else if (ambient_source != RSE::ENV_AMBIENT_SOURCE_DISABLED) {
		result.ambient = environment_get_ambient_light(p_environment).srgb_to_linear() * (environment_get_ambient_light_energy(p_environment) * p_exposure);
		if (ambient_source != RSE::ENV_AMBIENT_SOURCE_COLOR) {
			const float sky_mix = environment_get_ambient_sky_contribution(p_environment);
			if (sky_rid.is_valid()) {
				result.ambient_sky_mix = sky_mix;
			} else {
				result.ambient = result.ambient * (1.0f - sky_mix);
			}
		}
	}

	const bool reflects_sky = reflection_source == RSE::ENV_REFLECTION_SOURCE_SKY || (reflection_source == RSE::ENV_REFLECTION_SOURCE_BG && mode == RSE::ENV_BG_SKY);
	result.reflection = reflection_source == RSE::ENV_REFLECTION_SOURCE_BG ? result.background : black;
	result.reflection_sky_mix = reflects_sky && sky_rid.is_valid() ? 1.0 : 0.0;
	if (result.sky_background || result.has_sky_light()) {
		result.sky = sky_rid;
	}
	return result;
}

AtomPostEffects RenderAtom::_get_post_effects(RID p_environment, RID p_camera_attributes, bool p_debanding, float p_z_far) const {
	AtomPostEffects result;
	// Read every frame, so that changes are visible at once.
	result.atom_look = GLOBAL_GET_CACHED(int, "rendering/atom/look") == 0;
	result.piecewise = GLOBAL_GET_CACHED(int, "rendering/atom/tonemapper") == 0;
	result.piecewise_curve.toe_strength = GLOBAL_GET_CACHED(float, "rendering/atom/piecewise_toe_strength");
	result.piecewise_curve.toe_length = GLOBAL_GET_CACHED(float, "rendering/atom/piecewise_toe_length");
	result.piecewise_curve.shoulder_strength = GLOBAL_GET_CACHED(float, "rendering/atom/piecewise_shoulder_strength");
	result.piecewise_curve.shoulder_length = GLOBAL_GET_CACHED(float, "rendering/atom/piecewise_shoulder_length");
	result.piecewise_curve.shoulder_angle = GLOBAL_GET_CACHED(float, "rendering/atom/piecewise_shoulder_angle");
	result.debanding = p_debanding;
	result.default_ssao = default_ssao;
	if (p_camera_attributes.is_valid() && RSG::camera_attributes->camera_attributes_uses_auto_exposure(p_camera_attributes)) {
		result.auto_exposure = true;
		result.auto_exposure_min = RSG::camera_attributes->camera_attributes_get_auto_exposure_min_sensitivity(p_camera_attributes);
		result.auto_exposure_max = RSG::camera_attributes->camera_attributes_get_auto_exposure_max_sensitivity(p_camera_attributes);
		result.auto_exposure_scale = RSG::camera_attributes->camera_attributes_get_auto_exposure_scale(p_camera_attributes);
		result.auto_exposure_speed = RSG::camera_attributes->camera_attributes_get_auto_exposure_adjust_speed(p_camera_attributes);
		RenderingServerDefault::redraw_request(); // The exposure keeps moving when nothing else changes.
	}
	if (p_camera_attributes.is_valid() && RSG::camera_attributes->camera_attributes_uses_dof(p_camera_attributes)) {
		result.dof = true;
		result.dof_amount = RSG::camera_attributes->camera_attributes_get_dof_blur_amount(p_camera_attributes);
		// A negative transition means a physical camera. Zero would divide by zero.
		if (RSG::camera_attributes->camera_attributes_get_dof_near_enabled(p_camera_attributes)) {
			const float transition = RSG::camera_attributes->camera_attributes_get_dof_near_transition(p_camera_attributes);
			result.dof_near_begin = RSG::camera_attributes->camera_attributes_get_dof_near_distance(p_camera_attributes);
			result.dof_near_end = result.dof_near_begin - (transition < 0.0f ? transition : MAX(transition, 0.001f));
		}
		if (RSG::camera_attributes->camera_attributes_get_dof_far_enabled(p_camera_attributes)) {
			const float transition = RSG::camera_attributes->camera_attributes_get_dof_far_transition(p_camera_attributes);
			result.dof_far_begin = RSG::camera_attributes->camera_attributes_get_dof_far_distance(p_camera_attributes);
			result.dof_far_end = result.dof_far_begin + (transition < 0.0f ? transition : MAX(transition, 0.001f));
		}
	}
	if (!is_environment(p_environment)) {
		return result;
	}
	result.tone_mapper = environment_get_tone_mapper(p_environment);
	// Atom's image has 8 bits per channel, so its brightest value is 1.
	const RendererEnvironmentStorage::TonemapParameters parameters = environment_get_tonemap_parameters(p_environment, false, 1.0);
	memcpy(result.curve, parameters.tonemapper_params, sizeof(result.curve));
	result.exposure = environment_get_exposure(p_environment);
	result.ssao = environment_get_ssao_enabled(p_environment);
	if (result.ssao) {
		result.ssao_radius = environment_get_ssao_radius(p_environment);
		result.ssao_intensity = environment_get_ssao_intensity(p_environment);
		result.ssao_power = environment_get_ssao_power(p_environment);
	}
	result.ssr = environment_get_ssr_enabled(p_environment);
	if (result.ssr) {
		// Atom has its own number of steps.
		result.ssr_half_size = get_ss_effects()->ssr_is_half_size();
		result.ssr_fade_in = environment_get_ssr_fade_in(p_environment);
		result.ssr_fade_out = environment_get_ssr_fade_out(p_environment);
		result.ssr_depth_tolerance = environment_get_ssr_depth_tolerance(p_environment);
	}
	result.glow = environment_get_glow_enabled(p_environment);
	if (result.glow) {
		if (environment_get_glow_map(p_environment).is_valid() && environment_get_glow_map_strength(p_environment) > 0.0f) {
			WARN_PRINT_ONCE("Atom does not support glow maps.");
		}
		result.glow_blend_mode = environment_get_glow_blend_mode(p_environment);
		result.glow_levels = environment_get_glow_levels(p_environment);
		result.glow_strength = environment_get_glow_strength(p_environment);
		result.glow_intensity = result.glow_blend_mode == RSE::ENV_GLOW_BLEND_MODE_MIX ? environment_get_glow_mix(p_environment) : environment_get_glow_intensity(p_environment);
		result.glow_bloom = environment_get_glow_bloom(p_environment);
		result.glow_hdr_threshold = environment_get_glow_hdr_bleed_threshold(p_environment);
		result.glow_hdr_scale = environment_get_glow_hdr_bleed_scale(p_environment);
		result.glow_luminance_cap = environment_get_glow_hdr_luminance_cap(p_environment);
		result.white = environment_get_white(p_environment, false, 1.0);
	}
	result.fog = environment_get_fog_enabled(p_environment);
	if (result.fog) {
		result.fog_by_depth = environment_get_fog_mode(p_environment) == RSE::ENV_FOG_MODE_DEPTH;
		result.fog_color = environment_get_fog_light_color(p_environment).srgb_to_linear() * environment_get_fog_light_energy(p_environment);
		result.fog_density = environment_get_fog_density(p_environment);
		// The same limits as RenderSceneDataRD.
		result.fog_end = environment_get_fog_depth_end(p_environment);
		if (result.fog_end <= 0.0f) {
			result.fog_end = p_z_far;
		}
		result.fog_begin = MIN(environment_get_fog_depth_begin(p_environment), result.fog_end - 0.001f);
		result.fog_curve = environment_get_fog_depth_curve(p_environment);
		result.fog_height = environment_get_fog_height(p_environment);
		result.fog_height_density = environment_get_fog_height_density(p_environment);
		result.fog_sun_scatter = environment_get_fog_sun_scatter(p_environment);
		result.fog_aerial_perspective = environment_get_fog_aerial_perspective(p_environment);
		if (environment_get_background(p_environment) != RSE::ENV_BG_SKY) {
			result.fog_background = environment_get_fog_sky_affect(p_environment);
		}
	}
	result.adjustments = environment_get_adjustments_enabled(p_environment);
	if (result.adjustments) {
		result.brightness = environment_get_adjustments_brightness(p_environment);
		result.contrast = environment_get_adjustments_contrast(p_environment);
		result.saturation = environment_get_adjustments_saturation(p_environment);
		result.color_correction = environment_get_color_correction(p_environment);
		result.color_correction_1d = result.color_correction.is_valid() && environment_get_use_1d_color_correction(p_environment);
	}
	return result;
}

// Reads the settings of a FogMaterial. Returns false for a shader that Atom cannot run.
static bool _get_fog_material(RID p_material, AtomFogVolume &r_volume) {
	RendererRD::MaterialStorage *storage = RendererRD::MaterialStorage::get_singleton();
	if (!p_material.is_valid() || !storage->material_get_data(p_material, RendererRD::MaterialStorage::SHADER_TYPE_FOG)) {
		return true; // Godot uses plain fog without a material.
	}
	const Variant height_falloff = storage->material_get_param(p_material, SNAME("height_falloff"));
	const Variant edge_fade = storage->material_get_param(p_material, SNAME("edge_fade"));
	if (height_falloff.get_type() != Variant::FLOAT || edge_fade.get_type() != Variant::FLOAT) {
		return false;
	}
	r_volume.density = storage->material_get_param(p_material, SNAME("density"));
	r_volume.albedo = Color(storage->material_get_param(p_material, SNAME("albedo"))).srgb_to_linear();
	r_volume.emission = Color(storage->material_get_param(p_material, SNAME("emission"))).srgb_to_linear();
	r_volume.height_falloff = height_falloff;
	r_volume.edge_fade = edge_fade;
	if (RID(storage->material_get_param(p_material, SNAME("density_texture"))).is_valid()) {
		WARN_PRINT_ONCE("Atom does not support the density texture of FogMaterial yet.");
	}
	return true;
}

AtomVolumetricFog RenderAtom::_get_volumetric_fog(const RenderDataRD *p_render_data, const AtomEnvironment &p_atom_environment) const {
	AtomVolumetricFog result;
	const RID environment = p_render_data->environment;
	if (!is_environment(environment) || !environment_get_volumetric_fog_enabled(environment)) {
		return result;
	}
	if (p_render_data->fog_volumes) {
		const RendererRD::Fog *fog = RendererRD::Fog::get_singleton();
		for (uint64_t i = 0; i < p_render_data->fog_volumes->size(); i++) {
			const RID instance = (*p_render_data->fog_volumes)[i];
			const RID base = fog->fog_volume_instance_get_volume(instance);
			AtomFogVolume volume;
			volume.shape = fog->fog_volume_get_shape(base);
			volume.transform = fog->fog_volume_instance_get_transform(instance);
			volume.size = fog->fog_volume_get_size(base);
			if (!_get_fog_material(fog->fog_volume_get_material(base), volume)) {
				WARN_PRINT_ONCE("Atom does not support fog shaders yet. Use a FogMaterial instead.");
				continue;
			}
			if (volume.density != 0.0f) {
				result.volumes.push_back(volume);
			}
		}
	}
	result.density = environment_get_volumetric_fog_density(environment);
	// The game can leave it on all the time and only set a density when there is fog.
	if (result.density <= 0.0f && result.volumes.is_empty()) {
		return result;
	}
	result.enabled = true;
	result.filter = get_volumetric_fog_filter_active();
	result.grid_size = get_volumetric_fog_size();
	result.grid_depth = get_volumetric_fog_depth();
	result.length = environment_get_volumetric_fog_length(environment);
	result.detail_spread = environment_get_volumetric_fog_detail_spread(environment);
	if (environment_get_volumetric_fog_temporal_reprojection(environment)) {
		result.temporal_blend = environment_get_volumetric_fog_temporal_reprojection_amount(environment);
		RenderingServerDefault::redraw_request(); // The fog gets better with every frame.
	}
	result.albedo = environment_get_volumetric_fog_scattering(environment).srgb_to_linear();
	result.emission = environment_get_volumetric_fog_emission(environment).srgb_to_linear() * environment_get_volumetric_fog_emission_energy(environment);
	result.anisotropy = environment_get_volumetric_fog_anisotropy(environment);
	result.ambient_inject = environment_get_volumetric_fog_ambient_inject(environment);
	if (p_atom_environment.reflection_sky_mix > 0.0) {
		result.ambient = environment_get_ambient_light(environment).srgb_to_linear();
		result.ambient_inject *= environment_get_ambient_light_energy(environment);
		result.sky_contribution = environment_get_ambient_sky_contribution(environment);
	} else {
		// The fog takes the sky from the reflections. Without it, it gets the same ambient color as the objects.
		result.ambient = p_atom_environment.ambient;
	}
	result.sky_affect = environment_get_volumetric_fog_sky_affect(environment);
	return result;
}

// A bit for every AtomEffectMoment at which the compositor has effects.
uint32_t RenderAtom::_get_effect_moments(const RenderDataRD *p_render_data) {
	if (p_render_data->compositor.is_null()) {
		return 0;
	}
	if (_has_compositor_effect(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_OPAQUE, p_render_data)) {
		WARN_PRINT_ONCE("Atom does not run a CompositorEffect with the callback type Pre Opaque.");
	}
	if (_compositor_effects_has_flag(p_render_data, RSE::COMPOSITOR_EFFECT_FLAG_NEEDS_MOTION_VECTORS)) {
		WARN_PRINT_ONCE("Atom has no motion vectors for a CompositorEffect.");
	}
	uint32_t moments = 0;
	// Atom draws opaque objects, sky and fog as one part. Effects between them come right after it.
	if (_has_compositor_effect(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_OPAQUE, p_render_data) ||
			_has_compositor_effect(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_SKY, p_render_data) ||
			_has_compositor_effect(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT, p_render_data)) {
		moments |= 1u << ATOM_EFFECT_BEFORE_TRANSPARENT;
	}
	if (_has_compositor_effect(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_TRANSPARENT, p_render_data)) {
		moments |= 1u << ATOM_EFFECT_AFTER_TRANSPARENT;
	}
	return moments;
}

// Runs the effects in the middle of the frame that Atom just started. The scene data must have the camera of its image.
void RenderAtom::_run_compositor_effects(RenderDataRD *p_render_data, AtomViewport *p_viewport, const Color &p_default_bg_color) {
	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	bool has_scene_data = false;
	for (const AtomEffectMoment moment : { ATOM_EFFECT_BEFORE_TRANSPARENT, ATOM_EFFECT_AFTER_TRANSPARENT }) {
		AtomEffectImages images;
		if (!p_viewport->begin_effect(moment, images)) {
			continue;
		}
		if (!has_scene_data) {
			has_scene_data = true;
			RenderSceneDataRD *scene_data = p_render_data->scene_data;
			scene_data->taa_jitter = Vector2(); // Godot's. Atom has its own.
			if (effect_uniform_buffer.is_null()) {
				effect_uniform_buffer = scene_data->create_uniform_buffer();
			}
			const RID environment = is_environment(p_render_data->environment) ? p_render_data->environment : RID();
			scene_data->update_ubo(effect_uniform_buffer, get_debug_draw_mode(), environment, RID(), p_render_data->camera_attributes, false,
					images.size, images.size, p_default_bg_color, rb->get_luminance_multiplier(), false, false);
		}
		rb->replace_internal_size(images.size);
		rb->replace_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR, images.color);
		rb->replace_texture(RB_SCOPE_BUFFERS, RB_TEX_DEPTH, images.depth);
		if (images.normal_roughness.is_valid()) {
			rb->replace_texture(RB_SCOPE_FORWARD_CLUSTERED, RB_TEX_NORMAL_ROUGHNESS, images.normal_roughness);
		}
		if (moment == ATOM_EFFECT_BEFORE_TRANSPARENT) {
			_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_OPAQUE, p_render_data);
			_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_SKY, p_render_data);
			_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT, p_render_data);
		} else {
			_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_TRANSPARENT, p_render_data);
		}
		rb->restore_textures();
		p_viewport->end_effect(moment);
	}
}

bool RenderAtom::_render_with_atom(RenderDataRD *p_render_data, const Color &p_default_bg_color) {
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	const RID render_target = rb->get_render_target();
	const Size2i size = texture_storage->render_target_get_size(render_target);
	const bool transparent = texture_storage->render_target_get_transparent(render_target);

	AtomCamera camera;
	camera.transform = p_render_data->scene_data->cam_transform;
	camera.projection = p_render_data->scene_data->cam_projection;
	camera.orthogonal = p_render_data->scene_data->cam_orthogonal;
	camera.visible_layers = p_render_data->scene_data->camera_visible_layers;
	const float half_height = 1.0 / Math::abs(camera.projection.columns[1][1]);
	if (!camera.orthogonal) {
		camera.fov_y_degrees = Math::rad_to_deg(2.0 * Math::atan(half_height));
	}
	camera.z_near = p_render_data->scene_data->z_near;
	camera.z_far = p_render_data->scene_data->z_far;

	if (bridge.is_null()) {
		bridge = AtomBridge::create(size, camera);
		if (bridge.is_valid()) {
			// A fixed model comes with its own lights and sky.
			const bool mirror_lighting = String(GLOBAL_GET("rendering/atom/model")).is_empty();
			atom_scene = AtomScene::create(bridge, mirror_lighting, is_using_radiance_octmap_array());
		}
		if (!atom_scene) {
			bridge.unref();
			bridge_failed = true;
			set_compile_when_drawn(false);
			WARN_PRINT("Atom is not available. Rendering with Forward+ instead.");
			return false;
		}
	}

	const uint64_t frame = RSG::rasterizer->get_frame_number();
	const float exposure = p_render_data->camera_attributes.is_valid() ? RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(p_render_data->camera_attributes) : 1.0f;
	const AtomEnvironment environment = _get_environment(p_render_data->environment, p_default_bg_color, exposure, transparent);
	atom_scene->set_viewport_size(rb->get_internal_size());
	if (!atom_scene->sync(scenario, rb->get_instance_id(), p_render_data->scene_data->cam_transform, camera.orthogonal ? half_height : 0.0f, camera.visible_layers, p_render_data->environment, environment, exposure, p_render_data->scene_data->screen_mesh_lod_threshold, frame)) {
		WARN_PRINT_ONCE(vformat("Atom draws at most %d 3D worlds at a time. Viewports with another world are rendered with Forward+.", SPEED_ATOM_SCENE_MAX_WORLDS));
		return false;
	}
	AtomPostEffects post_effects = _get_post_effects(p_render_data->environment, p_render_data->camera_attributes, rb->get_use_debanding(), camera.z_far);
	AtomVolumetricFog volumetric_fog = _get_volumetric_fog(p_render_data, environment);
	if (transparent) {
		// The same as in Forward+: no fog on the background, and no effects that need what is behind the objects.
		post_effects.fog_background = 0.0f;
		post_effects.dof = false;
		post_effects.ssr = false;
		volumetric_fog.sky_affect = 0.0f;
	}
	if (camera.orthogonal) {
		// These calculate with the angle between pixels.
		post_effects.ssao = false;
		post_effects.default_ssao = false;
		post_effects.ssr = false;
	} else if (volumetric_fog.enabled && (!Math::is_zero_approx(camera.projection.columns[2][0]) || !Math::is_zero_approx(camera.projection.columns[2][1]))) {
		WARN_PRINT_ONCE("Atom has no volumetric fog for cameras with a frustum offset.");
		volumetric_fog.enabled = false;
	}
	atom_scene->set_post_effects(post_effects);
	atom_scene->set_volumetric_fog(volumetric_fog);
	AtomSky *atom_sky = atom_scene->get_sky();
	if (atom_sky && environment.sky.is_valid()) {
		atom_sky->draw(sky, p_render_data, environment, time, frame);
	} else if (atom_sky) {
		atom_sky->remove_atmosphere();
	}

	Ref<AtomViewport> viewport;
	if (rb->has_custom_data(RB_SCOPE_ATOM)) {
		viewport = rb->get_custom_data(RB_SCOPE_ATOM);
	} else {
		viewport.instantiate();
		viewport->set_bridge(bridge);
		rb->set_custom_data(RB_SCOPE_ATOM, viewport);
	}
	viewport->set_world(atom_scene->get_world_index());

	RENDER_TIMESTAMP("Atom");
	AtomAntialiasing antialiasing;
	antialiasing.taa = rb->get_use_taa() && !transparent; // It does not change the alpha. That of Godot makes the background opaque.
	antialiasing.smaa = rb->get_screen_space_aa() != RSE::VIEWPORT_SCREEN_SPACE_AA_DISABLED; // Atom has no FXAA.
	static_assert(int(RSE::VIEWPORT_MSAA_8X) == 3);
	antialiasing.msaa_samples = 1u << int(rb->get_msaa_3d());
	overlay_instances.clear();
	for (uint64_t i = 0; i < p_render_data->instances->size(); i++) {
		RenderGeometryInstance *instance = (*p_render_data->instances)[i];
		if (AtomScene::is_overlay(static_cast<RenderGeometryInstanceBase *>(instance)->layer_mask)) {
			overlay_instances.push_back(instance);
		}
	}
	const bool has_overlay = overlay_instances.size() > 0;
	const AtomLightProvider &light = AtomLightProvider::singleton;
	if (light.use_for_sdfgi) {
		const RID env = p_render_data->environment;
		const bool has_sdfgi = env.is_valid() && environment_get_sdfgi_enabled(env);
		light.use_for_sdfgi(scenario, has_sdfgi, has_sdfgi ? environment_get_sdfgi_energy(env) : 0.0f);
	}
	const bool has_light = light.render && light.is_active(scenario) && !camera.orthogonal; // PXTGI needs a perspective.
	const uint32_t effects = _get_effect_moments(p_render_data);
	const bool effects_need_normals = effects != 0 && _compositor_effects_has_flag(p_render_data, RSE::COMPOSITOR_EFFECT_FLAG_NEEDS_ROUGHNESS);
	if (!viewport->render(size, camera, antialiasing, transparent, has_overlay || has_light || effects != 0, has_light, effects_need_normals, effects, frame)) {
		return false;
	}
	if (effects != 0) {
		_run_compositor_effects(p_render_data, viewport.ptr(), p_default_bg_color);
	}
	const RID texture = viewport->finish();
	if (texture.is_null()) {
		return false;
	}
	if (has_light) {
		const RID env = p_render_data->environment;
		const RID env_sky = env.is_valid() && environment_get_background(env) == RSE::ENV_BG_SKY ? environment_get_sky(env) : RID();
		const RendererRD::SkyRD::Sky *sky_data = env_sky.is_valid() ? sky.get_sky(env_sky) : nullptr;
		// The profiler only knows the main device, so it gets the light there.
		const bool beside = light.needs_main_device && !light.needs_main_device(scenario) && !RSG::utilities->capturing_timestamps;
		const AtomLightImages images = viewport->begin_light(beside, sky_data ? sky_data->radiance : RID(), sky_data ? sky_data->radiance_version : 0, frame);
		if (images.is_valid()) {
			viewport->end_light(images, light.render(p_render_data, scenario, images), frame);
		}
	}

	// Atom's image is already tonemapped and sRGB encoded, like a regular render target. HDR 2D targets are linear.
	const bool to_linear = texture_storage->render_target_is_using_hdr(render_target);
	if (const RID depth = has_overlay ? viewport->get_depth_texture() : RID(); depth.is_valid()) {
		if (!overlay) {
			overlay = memnew(AtomOverlay);
		}
		const AtomOverlay::Target target = overlay->begin(rb, size, texture, depth);
		_render_overlay(p_render_data, overlay_instances, target.color, target.depth);
		copy_effects->copy_to_fb_rect(overlay->end(rb), texture_storage->render_target_get_rd_framebuffer(render_target), Rect2i(Point2i(), size),
				false, false, false, !to_linear, RID(), false, !transparent);
		_disable_clear_request(p_render_data);
		return true;
	}
	copy_effects->copy_to_fb_rect(texture, texture_storage->render_target_get_rd_framebuffer(render_target), Rect2i(Point2i(), size),
			false, false, false, false, RID(), false, !transparent, to_linear);
	_disable_clear_request(p_render_data);
	return true;
}

void RenderAtom::_render_scene(RenderDataRD *p_render_data, const Color &p_default_bg_color) {
	const RenderSceneDataRD *scene_data = p_render_data->scene_data;
	if (_can_render(p_render_data->render_buffers, p_render_data->reflection_probe, scene_data->camera_visible_layers) && _render_with_atom(p_render_data, p_default_bg_color)) {
		return;
	}
	RenderForwardClustered::_render_scene(p_render_data, p_default_bg_color);
}

void RenderAtom::instance_changed(RID p_instance) {
	if (atom_scene) {
		atom_scene->instance_changed(p_instance);
	}
}

void RenderAtom::instance_moved(RID p_instance) {
	if (atom_scene) {
		atom_scene->instance_moved(p_instance);
	}
}

RenderAtom::RenderAtom() {
	render_in_editor = GLOBAL_GET("rendering/atom/render_in_editor");
	default_ssao = GLOBAL_GET("rendering/atom/default_ambient_occlusion");
	RendererRD::MeshStorage::get_singleton()->keep_multimesh_buffers = true;
	RendererRD::MeshStorage::get_singleton()->keep_surface_data = true;
	RendererRD::TextureStorage::get_singleton()->track_changed_textures = true;
	set_compile_when_drawn(true);
	overlay_instances.set_page_pool(&overlay_pool);
}

RenderAtom::~RenderAtom() {
	if (effect_uniform_buffer.is_valid()) {
		RD::get_singleton()->free_rid(effect_uniform_buffer);
	}
	overlay_instances.reset();
	if (overlay) {
		memdelete(overlay);
	}
	if (atom_scene) {
		memdelete(atom_scene);
	}
}
