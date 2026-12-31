/**************************************************************************/
/*  gltf_material_extensions.cpp                                          */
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

#include "gltf_document.h"

#include "scene/resources/image_texture.h"

// The extensions of glTF for materials that StandardMaterial3D can show.

// Returns a value of the file inside its valid range.
static float _get_factor(const Dictionary &p_dict, const String &p_name, float p_default, float p_max = 1.0f) {
	const float value = p_dict.get(p_name, p_default);
	return Math::is_finite(value) ? CLAMP(value, 0.0f, p_max) : p_default;
}

// Returns the uncompressed pixels, or nothing when there are none.
static Ref<Image> _get_pixels(const Ref<Texture2D> &p_texture) {
	const Ref<Image> original = p_texture.is_valid() ? p_texture->get_image() : Ref<Image>();
	if (original.is_null() || original->is_empty()) {
		return Ref<Image>();
	}
	const Ref<Image> image = original->duplicate();
	if (image->is_compressed() && image->decompress() != OK) {
		return Ref<Image>();
	}
	image->clear_mipmaps();
	image->convert(Image::FORMAT_RGBA8);
	return image;
}

// Clear coat is in the red channel of one texture and its roughness in the green channel of another. Godot has one texture for both.
static Ref<Texture2D> _combine_clearcoat(const Ref<Texture2D> &p_strength, const Ref<Texture2D> &p_roughness) {
	if (p_strength == p_roughness) {
		return p_strength;
	}
	const Ref<Image> strength = _get_pixels(p_strength);
	const Ref<Image> roughness = _get_pixels(p_roughness);
	if (strength.is_null() && roughness.is_null()) {
		return Ref<Texture2D>();
	}
	const Size2i size = (strength.is_valid() ? strength->get_size() : Size2i()).max(roughness.is_valid() ? roughness->get_size() : Size2i());
	for (const Ref<Image> &image : { strength, roughness }) {
		if (image.is_valid() && image->get_size() != size) {
			image->resize(size.width, size.height, Image::INTERPOLATE_BILINEAR);
		}
	}
	const Ref<Image> result = Image::create_empty(size.width, size.height, false, Image::FORMAT_RGBA8);
	result->fill(Color(1, 1, 1));
	uint8_t *to = result->ptrw();
	const uint8_t *red = strength.is_valid() ? strength->ptr() : nullptr;
	const uint8_t *green = roughness.is_valid() ? roughness->ptr() : nullptr;
	const int64_t bytes = int64_t(size.width) * size.height * 4;
	for (int64_t i = 0; i < bytes; i += 4) {
		to[i] = red ? red[i] : 255;
		to[i + 1] = green ? green[i + 1] : 255;
	}
	result->generate_mipmaps();
	return ImageTexture::create_from_image(result);
}

// Godot has the direction in the red and green channels as well, but the strength in alpha instead of blue, and no rotation.
static Ref<Texture2D> _make_flowmap(const Ref<Texture2D> &p_texture, float p_rotation) {
	Ref<Image> image = _get_pixels(p_texture);
	if (image.is_null()) {
		constexpr int SIZE = 4; // The smallest that can be compressed.
		image = Image::create_empty(SIZE, SIZE, false, Image::FORMAT_RGBA8);
		image->fill(Color(1.0, 0.5, 1.0));
	}
	const Vector2 axis = Vector2(1, 0).rotated(p_rotation);
	uint8_t *pixels = image->ptrw();
	const int64_t bytes = int64_t(image->get_width()) * image->get_height() * 4;
	for (int64_t i = 0; i < bytes; i += 4) {
		const Vector2 direction = Vector2(pixels[i], pixels[i + 1]) / 127.5f - Vector2(1, 1);
		const Vector2 rotated = Vector2(direction.x * axis.x - direction.y * axis.y, direction.x * axis.y + direction.y * axis.x);
		pixels[i] = uint8_t(CLAMP(Math::round((rotated.x + 1.0f) * 127.5f), 0.0f, 255.0f));
		pixels[i + 1] = uint8_t(CLAMP(Math::round((rotated.y + 1.0f) * 127.5f), 0.0f, 255.0f));
		pixels[i + 3] = pixels[i + 2];
		pixels[i + 2] = 0;
	}
	image->generate_mipmaps();
	return ImageTexture::create_from_image(image);
}

void GLTFDocument::_parse_material_extensions(Ref<GLTFState> p_state, const Dictionary &p_extensions, int p_primary_texture_coord, Ref<BaseMaterial3D> p_material) {
	const auto get_texture = [&](const Dictionary &p_dict, const String &p_name) -> Ref<Texture2D> {
		const Dictionary info = p_dict.get(p_name, Dictionary());
		if (!info.has("index")) {
			return Ref<Texture2D>();
		}
		if (p_primary_texture_coord != -1 && int(info.get("texCoord", 0)) != p_primary_texture_coord) {
			WARN_PRINT(vformat("glTF: The %s of material \"%s\" uses another UV map than its base color. Godot does not support this. Ignoring that texture.", p_name, p_material->get_name()));
			return Ref<Texture2D>();
		}
		return _get_texture(p_state, info["index"], TEXTURE_TYPE_GENERIC);
	};

	if (p_extensions.has("KHR_materials_clearcoat")) {
		const Dictionary coat = p_extensions["KHR_materials_clearcoat"];
		const float strength = _get_factor(coat, "clearcoatFactor", 0.0f);
		if (strength > 0.0f) {
			p_material->set_feature(BaseMaterial3D::FEATURE_CLEARCOAT, true);
			p_material->set_clearcoat(strength);
			p_material->set_clearcoat_roughness(_get_factor(coat, "clearcoatRoughnessFactor", 0.0f));
			p_material->set_texture(BaseMaterial3D::TEXTURE_CLEARCOAT, _combine_clearcoat(get_texture(coat, "clearcoatTexture"), get_texture(coat, "clearcoatRoughnessTexture")));
		}
	}

	if (p_extensions.has("KHR_materials_anisotropy")) {
		const Dictionary anisotropy = p_extensions["KHR_materials_anisotropy"];
		const float strength = _get_factor(anisotropy, "anisotropyStrength", 0.0f);
		if (strength > 0.0f) {
			const float rotation = anisotropy.get("anisotropyRotation", 0.0f);
			const bool is_rotated = Math::is_finite(rotation) && !Math::is_zero_approx(rotation);
			const Ref<Texture2D> texture = get_texture(anisotropy, "anisotropyTexture");
			p_material->set_feature(BaseMaterial3D::FEATURE_ANISOTROPY, true);
			p_material->set_anisotropy(strength);
			if (texture.is_valid() || is_rotated) {
				p_material->set_texture(BaseMaterial3D::TEXTURE_FLOWMAP, _make_flowmap(texture, is_rotated ? rotation : 0.0f));
			}
		}
	}

	if (p_extensions.has("KHR_materials_ior") || p_extensions.has("KHR_materials_specular")) {
		constexpr float DEFAULT_IOR = 1.5f;
		constexpr float MAX_IOR = 100.0f;
		constexpr float REFLECTANCE_OF_FULL_SPECULAR = 0.16f; // Godot's reflectance is 0.16 * specular^2.
		const Dictionary ior_dict = p_extensions.get("KHR_materials_ior", Dictionary());
		const Dictionary specular_dict = p_extensions.get("KHR_materials_specular", Dictionary());
		const float ior = MAX(_get_factor(ior_dict, "ior", DEFAULT_IOR, MAX_IOR), 1.0f);
		const float reflectance = Math::pow((ior - 1.0f) / (ior + 1.0f), 2.0f) * _get_factor(specular_dict, "specularFactor", 1.0f);
		p_material->set_specular(MIN(Math::sqrt(reflectance / REFLECTANCE_OF_FULL_SPECULAR), 1.0f));
	}

	if (p_extensions.has("KHR_materials_transmission") && p_material->get_transparency() == BaseMaterial3D::TRANSPARENCY_DISABLED) {
		const Dictionary transmission_dict = p_extensions["KHR_materials_transmission"];
		const float transmission = _get_factor(transmission_dict, "transmissionFactor", 0.0f);
		if (transmission_dict.has("transmissionTexture")) {
			WARN_PRINT(vformat("glTF: Material \"%s\" has a texture that makes only a part of it glass. Godot does not support this. Importing it without glass.", p_material->get_name()));
		} else if (transmission > 0.0f) {
			// What is left of glass that lets all light through, so that its color stays visible.
			constexpr float GLASS_ALPHA = 0.2f;
			p_material->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
			Color albedo = p_material->get_albedo();
			albedo.a = Math::lerp(1.0f, GLASS_ALPHA, transmission);
			p_material->set_albedo(albedo);
		}
	}
}
