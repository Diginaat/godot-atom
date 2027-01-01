/**************************************************************************/
/*  atom_material.h                                                         */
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

#include "atom_material_property.h"

#include "core/os/mutex.h"
#include "scene/resources/material.h"

// A material type of the Atom renderer with all its properties, which have the names that they have in Atom ("baseColor/textureMap").
// Other renderers show a simple version of it: the color, metallic, roughness, normals, emission and opacity.
class AtomMaterial : public Material {
	GDCLASS(AtomMaterial, Material);

public:
	enum Type {
		TYPE_STANDARD,
		TYPE_ENHANCED,
		TYPE_MULTILAYER,
		TYPE_SKIN,
		TYPE_EYE,
		TYPE_MAX,
	};

	enum PlainTexture {
		PLAIN_TEXTURE_COLOR,
		PLAIN_TEXTURE_EMISSION,
	};

private:
	Type type = TYPE_STANDARD;
	HashMap<StringName, Variant> values; // Only what differs from the default. Values of other types stay until the material is loaded again.
	mutable bool is_update_pending = false;
	mutable Mutex update_mutex;

	static HashMap<StringName, const AtomMaterialProperty *> properties[TYPE_MAX];
	static HashMap<String, RID> shaders; // For other renderers.
	static Mutex shaders_mutex;

	static Variant _get_default(const AtomMaterialProperty &p_property);
	static RID _get_shader(bool p_double_sided, const String &p_opacity_mode);

	Variant _get_value(const String &p_name) const;
	Ref<Texture2D> _get_texture(const String &p_name) const; // Null when it is switched off.
	Vector4 _get_channel(const String &p_name) const; // What to multiply the colors of a texture with to get its value.
	void _queue_update();
	void _update();

protected:
	static void _bind_methods();
	bool _set(const StringName &p_name, const Variant &p_value);
	bool _get(const StringName &p_name, Variant &r_value) const;
	void _get_property_list(List<PropertyInfo> *p_list) const;
	bool _property_can_revert(const StringName &p_name) const;
	bool _property_get_revert(const StringName &p_name, Variant &r_value) const;

	virtual bool _can_do_next_pass() const override { return true; }
	virtual bool _can_use_render_priority() const override { return true; }

public:
	static void initialize_types();
	static void free_shaders();
	// The name has a slash after each group. Null when the type has no such property.
	static const AtomMaterialProperty *find_property(Type p_type, const StringName &p_name);
	static Span<AtomMaterialProperty> get_properties(Type p_type);
	static String get_type_file(Type p_type); // In O3DE, without its extension.

	// Gives the same surface in Atom, as far as its material types can do that. Warns about what they cannot.
	static Ref<AtomMaterial> create_from(const Ref<BaseMaterial3D> &p_material);

	void set_material_type(Type p_type);
	Type get_material_type() const { return type; }

	// The color and light of the surface without its textures, for light that bounces off it. Linear.
	Color get_plain_color() const;
	Color get_plain_emission() const;
	Ref<Texture2D> get_plain_texture(PlainTexture p_texture) const;
	Vector2 get_plain_uv_scale() const;
	Vector2 get_plain_uv_offset() const;
	bool is_double_sided() const;

	virtual RID get_rid() const override;
	virtual RID get_shader_rid() const override;
	virtual Shader::Mode get_shader_mode() const override { return Shader::MODE_SPATIAL; }
};

VARIANT_ENUM_CAST(AtomMaterial::Type);
