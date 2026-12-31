/**************************************************************************/
/*  atom_material_file.cpp                                                  */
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

#include "atom_material_file.h"

#include "atom_material.h"

#include "core/io/file_access.h"
#include "core/io/json.h"
#include "scene/resources/texture.h"

static constexpr int MAX_PARENTS = 16;
static const char *TYPE_FOLDER = "@gemroot:Atom_Feature_Common@/Assets/Materials/Types/";

// Names that older versions of the material types had.
static const char *RENAMED[][2] = {
	{ "opacity.doubleSided", "general.doubleSided" },
	{ "detailUV.", "detailLayerGroup.detailUV." },
	{ "layer1_", "layer1." },
	{ "layer2_", "layer2." },
	{ "layer3_", "layer3." },
};

static bool _is_atom_file(const String &p_path) {
	if (p_path.get_extension().to_lower() != "material") {
		return false;
	}
	const Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::READ);
	if (file.is_null()) {
		return false;
	}
	uint8_t start[64] = {};
	const uint64_t size = file->get_buffer(start, sizeof(start));
	uint64_t i = size >= 3 && start[0] == 0xEF && start[1] == 0xBB && start[2] == 0xBF ? 3 : 0;
	while (i < size && is_whitespace(start[i])) {
		i++;
	}
	return i < size && (start[i] == '{' || start[i] == '/'); // Godot's own start with RSRC or RSCC.
}

// The position after the string that starts here.
static int _skip_string(const String &p_text, int p_from) {
	int i = p_from + 1;
	while (i < p_text.length() && p_text[i] != '"') {
		i += p_text[i] == '\\' ? 2 : 1;
	}
	return MIN(i + 1, p_text.length());
}

static String _remove_comments(const String &p_text) {
	String result;
	int copied = 0;
	for (int i = 0; i < p_text.length();) {
		const bool is_line = p_text.substr(i, 2) == "//";
		if (p_text[i] == '"') {
			i = _skip_string(p_text, i);
		} else if (is_line || p_text.substr(i, 2) == "/*") {
			result += p_text.substr(copied, i - copied);
			const int end = p_text.find(is_line ? "\n" : "*/", i + 2);
			i = end < 0 ? p_text.length() : end + (is_line ? 0 : 2);
			copied = i;
		} else {
			i++;
		}
	}
	return result + p_text.substr(copied);
}

// O3DE allows one after the last value.
static String _remove_last_commas(const String &p_text) {
	String result;
	int copied = 0;
	for (int i = 0; i < p_text.length();) {
		if (p_text[i] == '"') {
			i = _skip_string(p_text, i);
			continue;
		}
		if (p_text[i] == ',') {
			int next = i + 1;
			while (next < p_text.length() && is_whitespace(p_text[next])) {
				next++;
			}
			if (next < p_text.length() && (p_text[next] == '}' || p_text[next] == ']')) {
				result += p_text.substr(copied, i - copied);
				copied = i + 1;
			}
		}
		i++;
	}
	return result + p_text.substr(copied);
}

static Error _read(const String &p_path, Dictionary &r_data) {
	Error error;
	const String text = FileAccess::get_file_as_string(p_path, &error);
	ERR_FAIL_COND_V_MSG(error != OK, error, vformat("Cannot read the material \"%s\".", p_path));
	Ref<JSON> json;
	json.instantiate();
	error = json->parse(_remove_last_commas(_remove_comments(text)));
	ERR_FAIL_COND_V_MSG(error != OK, ERR_PARSE_ERROR, vformat("%s:%d: %s.", p_path, json->get_error_line(), json->get_error_message()));
	ERR_FAIL_COND_V_MSG(json->get_data().get_type() != Variant::DICTIONARY, ERR_PARSE_ERROR, vformat("\"%s\" is not a material.", p_path));
	r_data = json->get_data();
	if (r_data.has("properties") && !r_data.has("propertyValues")) { // The older format has groups with properties.
		Dictionary values;
		const Dictionary groups = r_data["properties"];
		for (const KeyValue<Variant, Variant> &group : groups) {
			const Dictionary properties = group.value;
			for (const KeyValue<Variant, Variant> &E : properties) {
				values[String(group.key) + "." + String(E.key)] = E.value;
			}
		}
		r_data.erase("properties");
		r_data["propertyValues"] = values;
	}
	return OK;
}

// Paths are relative to the file, to the project, or to the assets of a gem. Those are looked for in the folders above the file, so
// that the folder of a gem or a project can be copied as a whole.
static String _find(const String &p_file, const String &p_path) {
	String path = p_path.replace_char('\\', '/');
	if (path.begins_with("@")) {
		path = path.get_slice("@/", 1).trim_prefix("Assets/");
	}
	if (path.is_empty()) {
		return String();
	}
	for (String folder = p_file.get_base_dir();; folder = folder.get_base_dir()) {
		for (const char *assets : { "", "Assets" }) {
			const String candidate = folder.path_join(assets).path_join(path).simplify_path();
			if (ResourceLoader::exists(candidate)) {
				return candidate;
			}
		}
		if (folder.get_base_dir() == folder || folder.ends_with("://")) {
			return String();
		}
	}
}

static const AtomMaterialProperty *_find_property(AtomMaterial::Type p_type, String &r_name) {
	const AtomMaterialProperty *property = AtomMaterial::find_property(p_type, r_name.replace_char('.', '/'));
	for (const char *const(&renamed)[2] : RENAMED) {
		if (property) {
			break;
		}
		if (r_name.begins_with(renamed[0])) {
			r_name = renamed[1] + r_name.trim_prefix(renamed[0]);
			property = AtomMaterial::find_property(p_type, r_name.replace_char('.', '/'));
		}
	}
	return property;
}

static Error _find_type(const String &p_file, const Dictionary &p_data, AtomMaterial::Type &r_type) {
	const String name = String(p_data.get("materialType", "")).replace_char('\\', '/').get_file().get_basename().to_lower();
	for (int i = 0; i < AtomMaterial::TYPE_MAX; i++) {
		if (name == AtomMaterial::get_type_file(AtomMaterial::Type(i)).to_lower()) {
			r_type = AtomMaterial::Type(i);
			return OK;
		}
	}
	if (name == "basepbr") { // Has a part of the properties of StandardPBR.
		r_type = AtomMaterial::TYPE_STANDARD;
		return OK;
	}
	ERR_FAIL_V_MSG(ERR_UNAVAILABLE, vformat("%s: the material type \"%s\" is not supported. StandardPBR, BasePBR, EnhancedPBR, StandardMultilayerPBR, Skin and Eye are.", p_file, name));
}

static bool _from_json(const String &p_file, const AtomMaterialProperty &p_property, const Variant &p_value, Variant &r_value) {
	float numbers[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	if (p_value.get_type() == Variant::ARRAY) {
		const Array list = p_value;
		for (int i = 0; i < MIN(list.size(), 4); i++) {
			numbers[i] = list[i];
		}
	}
	switch (p_property.kind) {
		case AtomMaterialProperty::BOOL:
		case AtomMaterialProperty::INT:
		case AtomMaterialProperty::FLOAT:
			r_value = p_value;
			return p_value.is_num() || p_value.get_type() == Variant::BOOL;
		case AtomMaterialProperty::VECTOR2:
			r_value = Vector2(numbers[0], numbers[1]);
			return p_value.get_type() == Variant::ARRAY;
		case AtomMaterialProperty::VECTOR3:
			r_value = Vector3(numbers[0], numbers[1], numbers[2]);
			return p_value.get_type() == Variant::ARRAY;
		case AtomMaterialProperty::VECTOR4:
			r_value = Vector4(numbers[0], numbers[1], numbers[2], numbers[3]);
			return p_value.get_type() == Variant::ARRAY;
		case AtomMaterialProperty::COLOR:
			r_value = Color(numbers[0], numbers[1], numbers[2]).linear_to_srgb();
			return p_value.get_type() == Variant::ARRAY;
		case AtomMaterialProperty::ENUM: {
			const Vector<String> choices = String(p_property.hint).split(",");
			if (p_value.is_num() && int(p_value) >= 0 && int(p_value) < choices.size()) {
				r_value = choices[int(p_value)];
				return true;
			}
			r_value = p_value;
			return choices.has(p_value);
		}
		case AtomMaterialProperty::CHANNEL:
			break; // The files of O3DE do not have these.
		case AtomMaterialProperty::IMAGE: {
			const String path = p_value;
			if (path.is_empty()) {
				r_value = Variant();
				return true;
			}
			const String found = _find(p_file, path);
			r_value = found.is_empty() ? Variant() : Variant(ResourceLoader::load(found, "Texture2D"));
			return Ref<Texture2D>(r_value).is_valid();
		}
	}
	return false;
}

static Variant _to_json(const String &p_file, const AtomMaterialProperty &p_property, const Variant &p_value) {
	switch (p_property.kind) {
		case AtomMaterialProperty::VECTOR2: {
			const Vector2 vector = p_value;
			return Array{ vector.x, vector.y };
		}
		case AtomMaterialProperty::VECTOR3: {
			const Vector3 vector = p_value;
			return Array{ vector.x, vector.y, vector.z };
		}
		case AtomMaterialProperty::VECTOR4: {
			const Vector4 vector = p_value;
			return Array{ vector.x, vector.y, vector.z, vector.w };
		}
		case AtomMaterialProperty::COLOR: {
			const Color color = Color(p_value).srgb_to_linear();
			return Array{ color.r, color.g, color.b, 1.0 };
		}
		case AtomMaterialProperty::IMAGE: {
			const Ref<Texture2D> texture = p_value;
			if (texture.is_null()) {
				return "";
			}
			if (!texture->get_path().is_resource_file()) {
				WARN_PRINT(vformat("%s: %s is not a file, so the material is saved without it.", p_file, p_property.name));
				return "";
			}
			return p_file.get_base_dir().path_to_file(texture->get_path());
		}
		default:
			return p_value;
	}
}

static Error _load(const String &p_file, const Ref<AtomMaterial> &p_material, int p_depth) {
	ERR_FAIL_COND_V_MSG(p_depth > MAX_PARENTS, ERR_CYCLIC_LINK, vformat("%s: too many parent materials.", p_file));
	Dictionary data;
	Error error = _read(p_file, data);
	if (error != OK) {
		return error;
	}
	AtomMaterial::Type type;
	error = _find_type(p_file, data, type);
	if (error != OK) {
		return error;
	}
	const String parent = data.get("parentMaterial", "");
	if (!parent.is_empty()) {
		const String found = _find(p_file, parent);
		if (found.is_empty() || !_is_atom_file(found)) {
			WARN_PRINT(vformat("%s: the parent material \"%s\" was not found, so its values are missing.", p_file, parent));
		} else {
			error = _load(found, p_material, p_depth + 1);
			if (error != OK) {
				return error;
			}
		}
	}
	p_material->set_material_type(type);
	const Dictionary values = data.get("propertyValues", Dictionary());
	for (const KeyValue<Variant, Variant> &E : values) {
		String name = E.key;
		const AtomMaterialProperty *property = _find_property(type, name);
		Variant value;
		if (!property) {
			// AtomMaterial leaves these out on purpose.
			if (!name.begins_with("irradiance.") && !name.to_lower().contains("sampler")) {
				WARN_PRINT(vformat("%s: %s is not a property of this material type.", p_file, name));
			}
		} else if (_from_json(p_file, *property, E.value, value)) {
			p_material->set(name.replace_char('.', '/'), value);
		} else if (property->kind == AtomMaterialProperty::IMAGE) {
			WARN_PRINT(vformat("%s: the texture \"%s\" of %s was not found, or Godot cannot open it.", p_file, E.value, name));
		} else {
			WARN_PRINT(vformat("%s: %s cannot be \"%s\".", p_file, name, E.value));
		}
	}
	return OK;
}

/* LOADER */

Ref<Resource> ResourceFormatLoaderAtomMaterial::load(const String &p_path, const String &p_original_path, Error *r_error, bool p_use_sub_threads, float *r_progress, CacheMode p_cache_mode) {
	Ref<AtomMaterial> material;
	material.instantiate();
	const Error error = _load(p_path, material, 0);
	if (r_error) {
		*r_error = error;
	}
	return error == OK ? material : Ref<AtomMaterial>();
}

void ResourceFormatLoaderAtomMaterial::get_recognized_extensions(List<String> *r_extensions) const {
	r_extensions->push_back("material");
}

bool ResourceFormatLoaderAtomMaterial::recognize_path(const String &p_path, const String &p_for_type) const {
	return (p_for_type.is_empty() || handles_type(p_for_type)) && _is_atom_file(p_path);
}

bool ResourceFormatLoaderAtomMaterial::handles_type(const String &p_type) const {
	return p_type == "AtomMaterial" || p_type == "Material" || p_type == "Resource";
}

String ResourceFormatLoaderAtomMaterial::get_resource_type(const String &p_path) const {
	return _is_atom_file(p_path) ? "AtomMaterial" : "";
}

void ResourceFormatLoaderAtomMaterial::get_dependencies(const String &p_path, List<String> *r_dependencies, bool p_add_types) {
	Dictionary data;
	if (!_is_atom_file(p_path) || _read(p_path, data) != OK) {
		return;
	}
	const auto add = [&](const String &p_dependency, const char *p_type) {
		const String found = _find(p_path, p_dependency);
		if (!found.is_empty()) {
			r_dependencies->push_back(p_add_types ? found + "::" + p_type : found);
		}
	};
	add(data.get("parentMaterial", ""), "AtomMaterial");
	const Dictionary values = data.get("propertyValues", Dictionary());
	for (const KeyValue<Variant, Variant> &E : values) {
		if (E.value.get_type() == Variant::STRING && String(E.key).to_lower().contains("map")) {
			add(E.value, "Texture2D");
		}
	}
}

static Error _write(const String &p_path, const Dictionary &p_data) {
	Error error;
	const Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::WRITE, &error);
	ERR_FAIL_COND_V_MSG(file.is_null(), error, vformat("Cannot write the material \"%s\".", p_path));
	file->store_string(JSON::stringify(p_data, "    ", false) + "\n");
	return file->get_error() == OK || file->get_error() == ERR_FILE_EOF ? OK : ERR_FILE_CANT_WRITE;
}

Error ResourceFormatLoaderAtomMaterial::rename_dependencies(const String &p_path, const HashMap<String, String> &p_map) {
	if (!_is_atom_file(p_path)) {
		return ERR_FILE_UNRECOGNIZED;
	}
	Dictionary data;
	const Error error = _read(p_path, data);
	if (error != OK) {
		return error;
	}
	bool changed = false;
	const auto rename = [&](Dictionary &r_values, const Variant &p_key) {
		// The old file may be gone already, so compare what the path means instead of looking for the file.
		const String path = String(r_values[p_key]).replace_char('\\', '/');
		for (const KeyValue<String, String> &E : p_map) {
			if (E.key == p_path.get_base_dir().path_join(path).simplify_path() || E.key == _find(p_path, path)) {
				r_values[p_key] = p_path.get_base_dir().path_to_file(E.value);
				changed = true;
				return;
			}
		}
	};
	if (data.has("parentMaterial")) {
		rename(data, "parentMaterial");
	}
	Dictionary values = data.get("propertyValues", Dictionary());
	for (const Variant &key : values.keys()) {
		if (values[key].get_type() == Variant::STRING && String(key).to_lower().contains("map")) {
			rename(values, key);
		}
	}
	return changed ? _write(p_path, data) : OK;
}

/* SAVER */

Error ResourceFormatSaverAtomMaterial::save(const Ref<Resource> &p_resource, const String &p_path, uint32_t p_flags) {
	const Ref<AtomMaterial> material = p_resource;
	ERR_FAIL_COND_V(material.is_null(), ERR_INVALID_PARAMETER);
	Dictionary data;
	const Error error = _read(p_path, data);
	if (error != OK) {
		return error;
	}
	const AtomMaterial::Type type = material->get_material_type();
	AtomMaterial::Type old_type = AtomMaterial::TYPE_MAX;
	if (_find_type(p_path, data, old_type) != OK || old_type != type) {
		data["materialType"] = TYPE_FOLDER + AtomMaterial::get_type_file(type) + ".materialtype";
		data.erase("parentMaterial"); // It belongs to the other type.
		data.erase("materialTypeVersion");
	}
	// The file only has what differs from the parent, or without one from the defaults.
	Ref<AtomMaterial> base;
	base.instantiate();
	const String parent = _find(p_path, data.get("parentMaterial", ""));
	if (!parent.is_empty() && _load(parent, base, 1) != OK) {
		return ERR_FILE_MISSING_DEPENDENCIES;
	}
	base->set_material_type(type);

	Dictionary values;
	const Dictionary old_values = data.get("propertyValues", Dictionary());
	for (const KeyValue<Variant, Variant> &E : old_values) {
		String name = E.key;
		if (!_find_property(type, name)) {
			values[E.key] = E.value; // Only O3DE uses it.
		}
	}
	for (const AtomMaterialProperty &property : AtomMaterial::get_properties(type)) {
		const StringName name = String(property.name).replace_char('.', '/');
		const Variant value = material->get(name);
		if (property.kind == AtomMaterialProperty::CHANNEL) {
			if (value != Variant(property.default_choice)) {
				WARN_PRINT(vformat("%s: %s is not saved, as O3DE always uses red. Save the material as a .tres file to keep it.", p_path, property.name));
			}
		} else if (value != base->get(name)) {
			values[property.name] = _to_json(p_path, property, value);
		}
	}
	data["propertyValues"] = values;
	if (material->get_next_pass().is_valid() || material->get_render_priority() != 0) {
		WARN_PRINT(vformat("%s: the next pass and render priority are not saved, as the material files of O3DE have no place for them. Save the material as a .tres file to keep them.", p_path));
	}
	return _write(p_path, data);
}

bool ResourceFormatSaverAtomMaterial::recognize(const Ref<Resource> &p_resource) const {
	return Ref<AtomMaterial>(p_resource).is_valid();
}

void ResourceFormatSaverAtomMaterial::get_recognized_extensions(const Ref<Resource> &p_resource, List<String> *r_extensions) const {
	if (recognize(p_resource)) {
		r_extensions->push_back("material");
	}
}

bool ResourceFormatSaverAtomMaterial::recognize_path(const Ref<Resource> &p_resource, const String &p_path) const {
	return _is_atom_file(p_path);
}
