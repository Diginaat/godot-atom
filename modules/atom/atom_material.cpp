/**************************************************************************/
/*  atom_material.cpp                                                       */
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

#include "atom_material_types.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "scene/resources/texture.h"
#include "servers/rendering/rendering_server.h"

HashMap<StringName, const AtomMaterialProperty *> AtomMaterial::properties[TYPE_MAX];
HashMap<String, RID> AtomMaterial::shaders;
Mutex AtomMaterial::shaders_mutex;

static_assert(std_size(ATOM_MATERIAL_TYPES) == AtomMaterial::TYPE_MAX);

// Where other renderers find the main surface: a material with layers has one for each layer.
static const char *PLAIN_GROUPS[AtomMaterial::TYPE_MAX] = { "", "", "layer1/", "", "sclera/" };

void AtomMaterial::initialize_types() {
	for (int i = 0; i < TYPE_MAX; i++) {
		for (int j = 0; j < ATOM_MATERIAL_TYPES[i].property_count; j++) {
			const AtomMaterialProperty &property = ATOM_MATERIAL_TYPES[i].properties[j];
			properties[i][String(property.name).replace_char('.', '/')] = &property;
		}
	}
}

void AtomMaterial::free_shaders() {
	MutexLock lock(shaders_mutex);
	for (const KeyValue<String, RID> &E : shaders) {
		RS::get_singleton()->free_rid(E.value);
	}
	shaders.clear();
	for (HashMap<StringName, const AtomMaterialProperty *> &names : properties) {
		names.clear();
	}
}

Span<AtomMaterialProperty> AtomMaterial::get_properties(Type p_type) {
	return Span<AtomMaterialProperty>(ATOM_MATERIAL_TYPES[p_type].properties, ATOM_MATERIAL_TYPES[p_type].property_count);
}

String AtomMaterial::get_type_file(Type p_type) {
	return ATOM_MATERIAL_TYPES[p_type].file;
}

const AtomMaterialProperty *AtomMaterial::find_property(Type p_type, const StringName &p_name) {
	const AtomMaterialProperty *const *found = properties[p_type].getptr(p_name);
	return found ? *found : nullptr;
}

Variant AtomMaterial::_get_default(const AtomMaterialProperty &p_property) {
	const float *value = p_property.default_value;
	switch (p_property.kind) {
		case AtomMaterialProperty::BOOL:
			return value[0] != 0.0f;
		case AtomMaterialProperty::INT:
			return int(value[0]);
		case AtomMaterialProperty::FLOAT:
			return value[0];
		case AtomMaterialProperty::VECTOR2:
			return Vector2(value[0], value[1]);
		case AtomMaterialProperty::VECTOR3:
			return Vector3(value[0], value[1], value[2]);
		case AtomMaterialProperty::VECTOR4:
			return Vector4(value[0], value[1], value[2], value[3]);
		case AtomMaterialProperty::COLOR:
			return Color(value[0], value[1], value[2], value[3]).linear_to_srgb();
		case AtomMaterialProperty::IMAGE:
			return Ref<Texture2D>();
		case AtomMaterialProperty::ENUM:
		case AtomMaterialProperty::CHANNEL:
			return String(p_property.default_choice);
	}
	return Variant();
}

bool AtomMaterial::_set(const StringName &p_name, const Variant &p_value) {
	const AtomMaterialProperty *property = nullptr;
	// Values can be set before the type, for example by an animation or a script.
	for (int i = 0; i < TYPE_MAX && !property; i++) {
		property = find_property(Type((type + i) % TYPE_MAX), p_name);
	}
	if (!property) {
		return false;
	}
	Variant value;
	switch (property->kind) {
		case AtomMaterialProperty::BOOL:
			value = bool(p_value);
			break;
		case AtomMaterialProperty::INT:
			value = int(p_value);
			break;
		case AtomMaterialProperty::FLOAT:
			value = float(p_value);
			break;
		case AtomMaterialProperty::VECTOR2:
			value = Vector2(p_value);
			break;
		case AtomMaterialProperty::VECTOR3:
			value = Vector3(p_value);
			break;
		case AtomMaterialProperty::VECTOR4:
			value = Vector4(p_value);
			break;
		case AtomMaterialProperty::COLOR:
			value = Color(p_value);
			break;
		case AtomMaterialProperty::IMAGE:
			value = Ref<Texture2D>(p_value);
			break;
		case AtomMaterialProperty::ENUM:
		case AtomMaterialProperty::CHANNEL: {
			const String choice = p_value;
			ERR_FAIL_COND_V_MSG(!String(property->hint).split(",").has(choice), true, vformat("\"%s\" is not a choice of %s. The choices are: %s.", choice, p_name, property->hint));
			value = choice;
		} break;
	}
	const bool is_default = property->kind == AtomMaterialProperty::IMAGE ? Ref<Texture2D>(value).is_null() : value == _get_default(*property);
	if (is_default) {
		values.erase(p_name);
	} else {
		values[p_name] = value;
	}
	_queue_update();
	emit_changed();
	return true;
}

bool AtomMaterial::_get(const StringName &p_name, Variant &r_value) const {
	const AtomMaterialProperty *property = find_property(type, p_name);
	if (!property) {
		return false;
	}
	const Variant *value = values.getptr(p_name);
	r_value = value ? *value : _get_default(*property);
	return true;
}

void AtomMaterial::_get_property_list(List<PropertyInfo> *p_list) const {
	const AtomMaterialType &description = ATOM_MATERIAL_TYPES[type];
	for (int i = 0; i < description.property_count; i++) {
		const AtomMaterialProperty &property = description.properties[i];
		PropertyInfo info;
		info.name = String(property.name).replace_char('.', '/');
		info.usage = values.has(info.name) ? PROPERTY_USAGE_DEFAULT : PROPERTY_USAGE_EDITOR;
		switch (property.kind) {
			case AtomMaterialProperty::BOOL:
				info.type = Variant::BOOL;
				break;
			case AtomMaterialProperty::INT:
			case AtomMaterialProperty::FLOAT:
				info.type = property.kind == AtomMaterialProperty::INT ? Variant::INT : Variant::FLOAT;
				if (property.hint[0] != '\0') {
					info.hint = PROPERTY_HINT_RANGE;
					info.hint_string = property.hint;
				}
				break;
			case AtomMaterialProperty::VECTOR2:
				info.type = Variant::VECTOR2;
				break;
			case AtomMaterialProperty::VECTOR3:
				info.type = Variant::VECTOR3;
				break;
			case AtomMaterialProperty::VECTOR4:
				info.type = Variant::VECTOR4;
				break;
			case AtomMaterialProperty::COLOR:
				info.type = Variant::COLOR;
				info.hint = PROPERTY_HINT_COLOR_NO_ALPHA;
				break;
			case AtomMaterialProperty::IMAGE:
				info.type = Variant::OBJECT;
				info.hint = PROPERTY_HINT_RESOURCE_TYPE;
				info.hint_string = Texture2D::get_class_static();
				break;
			case AtomMaterialProperty::ENUM:
			case AtomMaterialProperty::CHANNEL:
				info.type = Variant::STRING;
				info.hint = PROPERTY_HINT_ENUM;
				info.hint_string = property.hint;
				break;
		}
		p_list->push_back(info);
	}
}

bool AtomMaterial::_property_can_revert(const StringName &p_name) const {
	return find_property(type, p_name) != nullptr;
}

bool AtomMaterial::_property_get_revert(const StringName &p_name, Variant &r_value) const {
	const AtomMaterialProperty *property = find_property(type, p_name);
	if (!property) {
		return false;
	}
	r_value = _get_default(*property);
	return true;
}

void AtomMaterial::set_material_type(Type p_type) {
	ERR_FAIL_INDEX(p_type, TYPE_MAX);
	if (type == p_type) {
		return;
	}
	type = p_type;
	_queue_update();
	notify_property_list_changed();
	emit_changed();
}

Variant AtomMaterial::_get_value(const String &p_name) const {
	Variant value;
	if (!_get(PLAIN_GROUPS[type] + p_name, value)) {
		_get(p_name, value); // Not a part of a layer.
	}
	return value;
}

Ref<Texture2D> AtomMaterial::_get_texture(const String &p_name) const {
	// A texture without a switch for it is always used.
	const Variant use = _get_value(p_name.trim_suffix("textureMap") + "useTexture");
	const Ref<Texture2D> texture = _get_value(p_name);
	return texture.is_valid() && (use.get_type() == Variant::NIL || bool(use)) ? texture : Ref<Texture2D>();
}

Vector4 AtomMaterial::_get_channel(const String &p_name) const {
	const Variant channel = _get_value(p_name + "Channel");
	if (channel == Variant("Gray")) {
		return Vector4(1.0f, 1.0f, 1.0f, 0.0f) / 3.0f; // As in BaseMaterial3D.
	}
	return Vector4(channel.get_type() == Variant::NIL || channel == Variant("Red"), channel == Variant("Green"), channel == Variant("Blue"), channel == Variant("Alpha"));
}

Color AtomMaterial::get_plain_color() const {
	Color color = Color(_get_value("baseColor/color")).srgb_to_linear() * float(_get_value("baseColor/factor"));
	const String mode = _get_value("opacity/mode");
	color.a = mode == "Blended" || mode == "TintedTransparent" ? float(_get_value("opacity/factor")) : 1.0f;
	return color;
}

Color AtomMaterial::get_plain_emission() const {
	if (!bool(_get_value("emissive/enable"))) {
		return Color(0.0f, 0.0f, 0.0f);
	}
	// An exposure value: 2^EV / 8 is the radiance.
	return Color(_get_value("emissive/color")).srgb_to_linear() * (Math::pow(2.0f, float(_get_value("emissive/intensity"))) / 8.0f);
}

Ref<Texture2D> AtomMaterial::get_plain_texture(PlainTexture p_texture) const {
	return _get_texture(p_texture == PLAIN_TEXTURE_COLOR ? "baseColor/textureMap" : "emissive/textureMap");
}

Vector2 AtomMaterial::get_plain_uv_scale() const {
	const Variant scale = _get_value("uv/scale");
	return scale.get_type() == Variant::NIL ? Vector2(1, 1) : Vector2(_get_value("uv/tileU"), _get_value("uv/tileV")) * float(scale);
}

Vector2 AtomMaterial::get_plain_uv_offset() const {
	return Vector2(_get_value("uv/offsetU"), _get_value("uv/offsetV"));
}

bool AtomMaterial::is_double_sided() const {
	return _get_value("general/doubleSided");
}

RID AtomMaterial::_get_shader(bool p_double_sided, const String &p_opacity_mode) {
	String opacity;
	if (p_opacity_mode == "Cutout") {
		opacity = "\tALPHA = texture(color_map, uv).a;\n\tALPHA_SCISSOR_THRESHOLD = 1.0 - opacity;\n";
	} else if (p_opacity_mode != "Opaque") {
		opacity = "\tALPHA = texture(color_map, uv).a * opacity;\n";
	}
	const String code = String("// The simple version of an AtomMaterial.\nshader_type spatial;\n") + (p_double_sided ? "render_mode cull_disabled;\n" : "") +
			"uniform vec3 color;\n"
			"uniform sampler2D color_map : source_color, hint_default_white, filter_linear_mipmap_anisotropic;\n"
			"uniform float metallic;\n"
			"uniform sampler2D metallic_map : hint_default_white, filter_linear_mipmap_anisotropic;\n"
			"uniform vec4 metallic_channel;\n"
			"uniform vec2 roughness;\n"
			"uniform vec4 roughness_channel;\n"
			"uniform sampler2D roughness_map : hint_default_white, filter_linear_mipmap_anisotropic;\n"
			"uniform float normal_strength;\n"
			"uniform sampler2D normal_map : hint_normal, filter_linear_mipmap_anisotropic;\n"
			"uniform vec3 emission;\n"
			"uniform sampler2D emission_map : source_color, hint_default_white, filter_linear_mipmap_anisotropic;\n"
			"uniform vec2 uv_scale;\n"
			"uniform vec2 uv_offset;\n"
			"uniform float opacity;\n"
			"\n"
			"void fragment() {\n"
			"\tvec2 uv = UV * uv_scale + uv_offset;\n"
			"\tALBEDO = color * texture(color_map, uv).rgb;\n"
			"\tMETALLIC = metallic * dot(texture(metallic_map, uv), metallic_channel);\n"
			"\tROUGHNESS = mix(roughness.x, roughness.y, dot(texture(roughness_map, uv), roughness_channel));\n"
			"\tNORMAL_MAP = texture(normal_map, uv).rgb;\n"
			"\tNORMAL_MAP_DEPTH = normal_strength;\n"
			"\tEMISSION = emission * texture(emission_map, uv).rgb;\n" +
			opacity + "}\n";
	MutexLock lock(shaders_mutex);
	RID &shader = shaders[code];
	if (shader.is_null()) {
		shader = RS::get_singleton()->shader_create_from_code(code);
	}
	return shader;
}

void AtomMaterial::_queue_update() {
	MutexLock lock(update_mutex);
	if (!is_update_pending && _get_material().is_valid()) {
		is_update_pending = true;
		callable_mp(this, &AtomMaterial::_update).call_deferred();
	}
}

void AtomMaterial::_update() {
	{
		MutexLock lock(update_mutex);
		is_update_pending = false;
	}
	const RID rid = _get_material();
	RenderingServer *rs = RS::get_singleton();
	rs->material_set_shader(rid, get_shader_rid());
	const auto set_texture = [&](const char *p_parameter, const String &p_property) {
		const Ref<Texture2D> texture = _get_texture(p_property);
		rs->material_set_param(rid, p_parameter, texture.is_valid() ? Variant(texture->get_rid()) : Variant());
		return texture.is_valid();
	};
	const Color color = get_plain_color();
	rs->material_set_param(rid, "color", Vector3(color.r, color.g, color.b));
	rs->material_set_param(rid, "opacity", _get_value("opacity/factor"));
	set_texture("color_map", "baseColor/textureMap");
	rs->material_set_param(rid, "metallic", float(_get_value("metallic/factor")));
	set_texture("metallic_map", "metallic/textureMap");
	rs->material_set_param(rid, "metallic_channel", _get_channel("metallic/textureMap"));
	rs->material_set_param(rid, "roughness_channel", _get_channel("roughness/textureMap"));
	const float roughness = _get_value("roughness/factor");
	const Vector2 bounds(_get_value("roughness/lowerBound"), _get_value("roughness/upperBound"));
	rs->material_set_param(rid, "roughness", set_texture("roughness_map", "roughness/textureMap") ? bounds : Vector2(roughness, roughness));
	rs->material_set_param(rid, "normal_strength", _get_value("normal/factor"));
	set_texture("normal_map", "normal/textureMap");
	const Color emission = get_plain_emission();
	rs->material_set_param(rid, "emission", Vector3(emission.r, emission.g, emission.b));
	set_texture("emission_map", "emissive/textureMap");
	rs->material_set_param(rid, "uv_scale", get_plain_uv_scale());
	rs->material_set_param(rid, "uv_offset", get_plain_uv_offset());

	// For Atom, which does not use the shader. See AtomScene::_update_typed_material().
	Dictionary sent;
	for (const KeyValue<StringName, Variant> &E : values) {
		if (const AtomMaterialProperty *property = find_property(type, E.key)) {
			if (property->kind == AtomMaterialProperty::IMAGE) {
				sent[property->name] = Ref<Texture2D>(E.value)->get_rid();
			} else {
				sent[property->name] = E.value;
			}
		}
	}
	// Atom takes the opacity from the alpha of the color texture, and shows nothing of the surface when there is no such texture.
	const Variant alpha_source = _get_value("opacity/alphaSource");
	if ((alpha_source == Variant("Packed") && _get_texture("baseColor/textureMap").is_null()) || (alpha_source == Variant("Split") && _get_texture("opacity/textureMap").is_null())) {
		sent["opacity.alphaSource"] = "None";
	}
	rs->material_set_param(rid, "atom_type", "materials/types/" + get_type_file(type).to_lower() + "_generated.azmaterialtype");
	rs->material_set_param(rid, "atom_properties", sent);
}

RID AtomMaterial::get_rid() const {
	{
		MutexLock lock(update_mutex);
		if (_get_material().is_valid()) {
			return _get_material();
		}
		_set_material(RS::get_singleton()->material_create());
	}
	RS::get_singleton()->material_set_render_priority(_get_material(), get_render_priority());
	if (get_next_pass().is_valid()) {
		RS::get_singleton()->material_set_next_pass(_get_material(), get_next_pass()->get_rid());
	}
	const_cast<AtomMaterial *>(this)->_update();
	return _get_material();
}

RID AtomMaterial::get_shader_rid() const {
	const Variant opacity_mode = _get_value("opacity/mode");
	return _get_shader(is_double_sided(), opacity_mode.get_type() == Variant::NIL ? String("Opaque") : String(opacity_mode));
}

void AtomMaterial::_bind_methods() {
	ClassDB::bind_static_method("AtomMaterial", D_METHOD("create_from", "material"), &AtomMaterial::create_from);
	ClassDB::bind_method(D_METHOD("set_material_type", "type"), &AtomMaterial::set_material_type);
	ClassDB::bind_method(D_METHOD("get_material_type"), &AtomMaterial::get_material_type);
	ClassDB::bind_method(D_METHOD("get_plain_color"), &AtomMaterial::get_plain_color);
	ClassDB::bind_method(D_METHOD("get_plain_emission"), &AtomMaterial::get_plain_emission);

	ADD_PROPERTY(PropertyInfo(Variant::INT, "material_type", PROPERTY_HINT_ENUM, "Standard,Enhanced,Multilayer,Skin,Eye"), "set_material_type", "get_material_type");

	BIND_ENUM_CONSTANT(TYPE_STANDARD);
	BIND_ENUM_CONSTANT(TYPE_ENHANCED);
	BIND_ENUM_CONSTANT(TYPE_MULTILAYER);
	BIND_ENUM_CONSTANT(TYPE_SKIN);
	BIND_ENUM_CONSTANT(TYPE_EYE);
}
