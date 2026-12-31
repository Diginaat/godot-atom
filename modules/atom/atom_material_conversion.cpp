/**************************************************************************/
/*  atom_material_conversion.cpp                                          */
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

#include "atom_material.h"

#include "core/config/project_settings.h"
#include "scene/resources/texture.h"

// AtomScene::_update_material() and ApplyMaterialProperties() do the same for materials that are not converted.

using Base = BaseMaterial3D;

static float _get_largest(const Color &p_color) {
	return MAX(p_color.r, MAX(p_color.g, p_color.b));
}

// Atom's working color space.
static Color _to_acescg(const Color &p_linear) {
	return Color(
			p_linear.r * 0.6130974f + p_linear.g * 0.3395231f + p_linear.b * 0.0473795f,
			p_linear.r * 0.0701937f + p_linear.g * 0.9163538f + p_linear.b * 0.0134524f,
			p_linear.r * 0.0206156f + p_linear.g * 0.1095698f + p_linear.b * 0.8698147f);
}

static void _set_emission(const Ref<AtomMaterial> &p_to, const Color &p_linear, const Ref<Texture2D> &p_texture) {
	const float strength = _get_largest(p_linear);
	if (strength <= 0.0f) {
		return;
	}
	p_to->set("emissive/enable", true);
	p_to->set("emissive/color", Color(p_linear.r / strength, p_linear.g / strength, p_linear.b / strength).linear_to_srgb());
	// An exposure value: 2^EV / 8 is the radiance.
	p_to->set("emissive/intensity", CLAMP(Math::log2(strength * 8.0f), -10.0f, 20.0f));
	p_to->set("emissive/textureMap", p_texture);
}

static void _convert_surface(const Ref<BaseMaterial3D> &p_from, const Ref<AtomMaterial> &p_to, Vector<String> &r_missing) {
	const Color albedo = p_from->get_albedo().srgb_to_linear();
	const Ref<Texture2D> albedo_texture = p_from->get_texture(Base::TEXTURE_ALBEDO);
	if (p_from->get_shading_mode() == Base::SHADING_MODE_UNSHADED) {
		// Black does not reflect any light, and what it emits is not lit. The texture stays for its alpha.
		p_to->set("baseColor/color", Color(0, 0, 0));
		_set_emission(p_to, albedo, albedo_texture);
		for (const char *light : { "general/enableDirectionalLights", "general/enablePunctualLights", "general/enableAreaLights", "general/enableIBL" }) {
			p_to->set(light, false);
		}
	} else {
		p_to->set("baseColor/color", p_from->get_albedo());
	}
	p_to->set("baseColor/textureMap", albedo_texture);
	if (p_from->get_flag(Base::FLAG_ALBEDO_FROM_VERTEX_COLOR)) {
		p_to->set("vertexColor/enable", true);
		if (p_from->get_flag(Base::FLAG_SRGB_VERTEX_COLOR)) {
			r_missing.push_back("vertex colors in sRGB");
		}
	}

	const char *channels[Base::TEXTURE_CHANNEL_MAX] = { "Red", "Green", "Blue", "Alpha", "Gray" };
	const Ref<Texture2D> orm = p_from->get_texture(Base::TEXTURE_ORM);
	const bool is_orm = Ref<ORMMaterial3D>(p_from).is_valid();
	const float metallic = is_orm ? 1.0f : p_from->get_metallic();
	const Ref<Texture2D> metallic_texture = is_orm ? orm : p_from->get_texture(Base::TEXTURE_METALLIC);
	p_to->set("metallic/factor", is_orm && orm.is_null() ? 0.0f : metallic);
	if (metallic_texture.is_valid() && metallic > 0.0f) {
		p_to->set("metallic/textureMap", metallic_texture);
		p_to->set("metallic/textureMapChannel", channels[is_orm ? Base::TEXTURE_CHANNEL_BLUE : p_from->get_metallic_texture_channel()]);
		if (metallic < 0.995f) {
			r_missing.push_back("a metallic value besides its texture"); // Atom uses one of the two.
		}
	}
	const float roughness = is_orm ? 1.0f : p_from->get_roughness();
	const Ref<Texture2D> roughness_texture = is_orm ? orm : p_from->get_texture(Base::TEXTURE_ROUGHNESS);
	p_to->set("roughness/factor", roughness);
	if (roughness_texture.is_valid()) {
		p_to->set("roughness/upperBound", roughness);
		p_to->set("roughness/textureMap", roughness_texture);
		p_to->set("roughness/textureMapChannel", channels[is_orm ? Base::TEXTURE_CHANNEL_GREEN : p_from->get_roughness_texture_channel()]);
	}
	const float specular = is_orm ? 0.5f : p_from->get_specular();
	p_to->set("specularF0/factor", MIN(2.0f * specular * specular, 1.0f)); // The reflectance is 0.16 * specular^2 in Godot, and 0.08 * specular in Atom.

	if (p_from->get_feature(Base::FEATURE_NORMAL_MAPPING)) {
		p_to->set("normal/textureMap", p_from->get_texture(Base::TEXTURE_NORMAL));
		p_to->set("normal/factor", p_from->get_normal_scale());
	}
	if (p_from->get_feature(Base::FEATURE_AMBIENT_OCCLUSION)) {
		p_to->set("occlusion/diffuseTextureMap", is_orm ? orm : p_from->get_texture(Base::TEXTURE_AMBIENT_OCCLUSION));
		p_to->set("occlusion/diffuseTextureMapChannel", channels[is_orm ? Base::TEXTURE_CHANNEL_RED : p_from->get_ao_texture_channel()]);
		p_to->set("occlusion/diffuseTextureMapUv", p_from->get_flag(Base::FLAG_AO_ON_UV2) ? "Unwrapped" : "Tiled");
	}
	if (p_from->get_feature(Base::FEATURE_EMISSION) && p_from->get_shading_mode() != Base::SHADING_MODE_UNSHADED) {
		const Ref<Texture2D> texture = p_from->get_texture(Base::TEXTURE_EMISSION);
		Color emission = p_from->get_emission().srgb_to_linear();
		if (p_from->get_emission_operator() == Base::EMISSION_OP_MULTIPLY) {
			emission = texture.is_valid() ? emission : Color(0, 0, 0); // Godot multiplies with black then.
		} else if (texture.is_valid()) {
			if (_get_largest(emission) > 0.0001f) {
				r_missing.push_back("an emission color that is added to the texture");
			}
			emission = Color(1, 1, 1);
		}
		float energy = p_from->get_emission_energy_multiplier();
		if (GLOBAL_GET("rendering/lights_and_shadows/use_physical_light_units")) {
			energy *= p_from->get_emission_intensity();
		}
		_set_emission(p_to, emission * energy, texture);
		p_to->set("emissive/textureMapUv", p_from->get_flag(Base::FLAG_EMISSION_ON_UV2) ? "Unwrapped" : "Tiled");
	}
}

static void _convert_opacity(const Ref<BaseMaterial3D> &p_from, const Ref<AtomMaterial> &p_to, Vector<String> &r_missing) {
	const float alpha = p_from->get_albedo().a;
	const bool has_texture = p_from->get_texture(Base::TEXTURE_ALBEDO).is_valid();
	switch (p_from->get_transparency()) {
		case Base::TRANSPARENCY_ALPHA_SCISSOR:
			p_to->set("opacity/mode", "Cutout");
			p_to->set("opacity/factor", CLAMP(1.0f - p_from->get_alpha_scissor_threshold() / MAX(alpha, 0.001f), 0.0f, 1.0f));
			return;
		case Base::TRANSPARENCY_ALPHA_HASH:
			r_missing.push_back("alpha hash (it became blended)");
			break;
		case Base::TRANSPARENCY_DISABLED:
			if (p_from->get_blend_mode() != Base::BLEND_MODE_MIX) {
				r_missing.push_back("the blend mode");
			}
			return;
		default:
			break;
	}
	if (p_from->get_blend_mode() != Base::BLEND_MODE_MIX) {
		r_missing.push_back("the blend mode");
	}
	// Without a source of alpha in the surface it is a pane of glass, and not something that fades out.
	const bool fades = has_texture || p_from->get_shading_mode() == Base::SHADING_MODE_UNSHADED || p_from->get_flag(Base::FLAG_ALBEDO_FROM_VERTEX_COLOR);
	p_to->set("opacity/mode", fades ? "Blended" : "TintedTransparent");
	p_to->set("opacity/factor", alpha);
	p_to->set("opacity/alphaAffectsSpecular", fades ? 1.0f : 0.0f);
	p_to->set("emissive/affectedByAlpha", 1.0f);
}

static void _convert_features(const Ref<BaseMaterial3D> &p_from, const Ref<AtomMaterial> &p_to, Vector<String> &r_missing) {
	if (p_from->get_feature(Base::FEATURE_CLEARCOAT)) {
		p_to->set("clearCoat/enable", true);
		p_to->set("clearCoat/factor", p_from->get_clearcoat());
		p_to->set("clearCoat/influenceMap", p_from->get_texture(Base::TEXTURE_CLEARCOAT));
		p_to->set("clearCoat/roughness", Math::sqrt(Math::lerp(0.001f, 0.1f, p_from->get_clearcoat_roughness()))); // The range of Forward+.
	}
	if (p_from->get_feature(Base::FEATURE_ANISOTROPY)) {
		p_to->set("anisotropy/enableAnisotropy", true);
		p_to->set("anisotropy/factor", CLAMP(p_from->get_anisotropy(), -0.95f, 0.95f));
		if (p_from->get_texture(Base::TEXTURE_FLOWMAP).is_valid()) {
			r_missing.push_back("the anisotropy flowmap");
		}
	}
	if (p_from->get_feature(Base::FEATURE_HEIGHT_MAPPING)) {
		const Ref<Texture2D> texture = p_from->get_texture(Base::TEXTURE_HEIGHTMAP);
		p_to->set("parallax/textureMap", texture);
		p_to->set("parallax/factor", p_from->get_heightmap_scale() * 0.01f); // Godot's unit is a centimetre.
		p_to->set("parallax/algorithm", p_from->is_heightmap_deep_parallax_enabled() ? "POM" : "Basic");
		if (p_from->get_flag(Base::FLAG_INVERT_HEIGHTMAP)) {
			r_missing.push_back("an inverted heightmap");
		}
	}
	if (p_from->get_feature(Base::FEATURE_SUBSURFACE_SCATTERING)) {
		// In Forward+ the scale is a part of the screen, and in Atom a distance in millimetres. See _get_subsurface_settings() in AtomScene.
		const float distance = float(GLOBAL_GET("rendering/environment/subsurface_scattering/subsurface_scattering_scale")) / 0.05f * 2.0f;
		p_to->set("subsurfaceScattering/enableSubsurfaceScattering", true);
		p_to->set("subsurfaceScattering/influenceMap", p_from->get_texture(Base::TEXTURE_SUBSURFACE_SCATTERING));
		p_to->set("subsurfaceScattering/scatterDistance", p_from->get_subsurface_scattering_strength() * distance);
		p_to->set("subsurfaceScattering/scatterColor", (p_from->get_flag(Base::FLAG_SUBSURFACE_MODE_SKIN) ? Color(1.0f, 0.27f, 0.13f) : Color(1, 1, 1)).linear_to_srgb());
		if (p_from->get_feature(Base::FEATURE_SUBSURFACE_TRANSMITTANCE)) {
			r_missing.push_back("transmittance");
		}
	}
	if (p_from->get_feature(Base::FEATURE_BACKLIGHT)) {
		// The same values as in HostShader.azsli, but a texture cannot change the color of the light here.
		// Atom uses this one color as it is, without converting it.
		const Color tint = _to_acescg(p_from->get_backlight().srgb_to_linear()) * _to_acescg(p_from->get_albedo().srgb_to_linear());
		p_to->set("subsurfaceScattering/transmissionMode", "ThickObject");
		p_to->set("subsurfaceScattering/transmissionTint", Color(tint.r, tint.g, tint.b).linear_to_srgb());
		p_to->set("subsurfaceScattering/thickness", 0.0f);
		p_to->set("subsurfaceScattering/transmissionAttenuation", 4.0f);
		p_to->set("subsurfaceScattering/transmissionPower", 1.0f);
		p_to->set("subsurfaceScattering/transmissionDistortion", 0.5f);
		p_to->set("subsurfaceScattering/transmissionScale", float(1.0 / Math::PI));
		if (p_from->get_texture(Base::TEXTURE_BACKLIGHT).is_valid() || p_from->get_texture(Base::TEXTURE_ALBEDO).is_valid()) {
			r_missing.push_back("textures in the backlight");
		}
	}
}

static void _find_missing(const Ref<BaseMaterial3D> &p_from, Vector<String> &r_missing) {
	const auto check = [&](bool p_is_used, const char *p_name) {
		if (p_is_used) {
			r_missing.push_back(p_name);
		}
	};
	const Base::TextureFilter filter = p_from->get_texture_filter();
	check(filter == Base::TEXTURE_FILTER_NEAREST || filter == Base::TEXTURE_FILTER_NEAREST_WITH_MIPMAPS || filter == Base::TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC, "the nearest texture filter");
	check(!p_from->get_flag(Base::FLAG_USE_TEXTURE_REPEAT), "textures without repeat");
	check(p_from->get_cull_mode() == Base::CULL_FRONT, "culling of the front");
	check(p_from->get_flag(Base::FLAG_UV1_USE_TRIPLANAR) || p_from->get_flag(Base::FLAG_UV2_USE_TRIPLANAR), "triplanar mapping");
	check((p_from->get_flag(Base::FLAG_AO_ON_UV2) || p_from->get_flag(Base::FLAG_EMISSION_ON_UV2)) && (p_from->get_uv2_scale() != Vector3(1, 1, 1) || p_from->get_uv2_offset() != Vector3()), "the scale and offset of UV2");
	check(p_from->get_feature(Base::FEATURE_RIM), "rim");
	check(p_from->get_feature(Base::FEATURE_DETAIL), "the detail layer");
	check(p_from->get_feature(Base::FEATURE_REFRACTION), "refraction");
	check(p_from->get_feature(Base::FEATURE_BENT_NORMAL_MAPPING), "bent normals");
	check(p_from->get_billboard_mode() != Base::BILLBOARD_DISABLED, "billboards");
	check(p_from->is_grow_enabled(), "grow");
	check(p_from->is_proximity_fade_enabled(), "proximity fade");
	check(p_from->get_distance_fade() != Base::DISTANCE_FADE_DISABLED, "distance fade");
	check(p_from->get_stencil_mode() != Base::STENCIL_MODE_DISABLED, "stencil");
	const Pair<Base::Flags, const char *> flags[] = {
		{ Base::FLAG_DISABLE_DEPTH_TEST, "no depth test" },
		{ Base::FLAG_USE_POINT_SIZE, "point size" },
		{ Base::FLAG_FIXED_SIZE, "fixed size" },
		{ Base::FLAG_USE_SHADOW_TO_OPACITY, "shadow to opacity" },
		{ Base::FLAG_ALBEDO_TEXTURE_FORCE_SRGB, "forcing sRGB" },
		{ Base::FLAG_ALBEDO_TEXTURE_MSDF, "MSDF textures" },
		{ Base::FLAG_USE_Z_CLIP_SCALE, "the Z clip scale" },
		{ Base::FLAG_USE_FOV_OVERRIDE, "the field of view" },
	};
	for (const Pair<Base::Flags, const char *> &flag : flags) {
		check(p_from->get_flag(flag.first), flag.second);
	}
}

Ref<AtomMaterial> AtomMaterial::create_from(const Ref<BaseMaterial3D> &p_material) {
	ERR_FAIL_COND_V(p_material.is_null(), Ref<AtomMaterial>());
	Ref<AtomMaterial> material;
	material.instantiate();
	const bool enhanced = p_material->get_feature(Base::FEATURE_ANISOTROPY) || p_material->get_feature(Base::FEATURE_SUBSURFACE_SCATTERING) || p_material->get_feature(Base::FEATURE_BACKLIGHT);
	material->set_material_type(enhanced ? TYPE_ENHANCED : TYPE_STANDARD);

	Vector<String> missing;
	_convert_surface(p_material, material, missing);
	_convert_opacity(p_material, material, missing);
	_convert_features(p_material, material, missing);
	_find_missing(p_material, missing);

	const Vector3 scale = p_material->get_uv1_scale();
	const Vector3 offset = p_material->get_uv1_offset();
	material->set("uv/center", Vector2());
	material->set("uv/tileU", scale.x);
	material->set("uv/tileV", scale.y);
	material->set("uv/offsetU", offset.x);
	material->set("uv/offsetV", offset.y);
	material->set("general/doubleSided", p_material->get_cull_mode() == Base::CULL_DISABLED);
	if (p_material->get_flag(Base::FLAG_DONT_RECEIVE_SHADOWS)) {
		material->set("general/enableShadows", false);
	}
	if (p_material->get_flag(Base::FLAG_DISABLE_AMBIENT_LIGHT)) {
		material->set("general/enableIBL", false);
	}

	material->set_name(p_material->get_name());
	material->set_render_priority(p_material->get_render_priority());
	material->set_next_pass(p_material->get_next_pass());
	List<StringName> metadata;
	p_material->get_meta_list(&metadata);
	for (const StringName &name : metadata) {
		material->set_meta(name, p_material->get_meta(name));
	}
	if (!missing.is_empty()) {
		const String name = p_material->get_path().is_empty() ? p_material->get_name() : p_material->get_path();
		WARN_PRINT(vformat("The AtomMaterial of \"%s\" is not complete, as Atom's material types do not have: %s. A StandardMaterial3D keeps these in Atom as well.", name, String(", ").join(missing)));
	}
	return material;
}
