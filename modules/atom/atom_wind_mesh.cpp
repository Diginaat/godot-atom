/**************************************************************************/
/*  atom_wind_mesh.cpp                                                    */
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

#include "atom_wind_mesh.h"

#include "servers/rendering/rendering_server.h"

// The calculation is that of VegetationBending_Common.azsli of O3DE's Atom tutorials (Apache-2.0 OR MIT), which is based on
// "Vegetation Procedural Animation and Shading in Crysis" in GPU Gems 3. It differs in three ways: the size of the plant decides how
// slowly it sways, the distance to the trunk replaces the vertex colors that say how loose a leaf is, and leaves move the same way on
// both sides of a hard edge, so that no gaps appear.
static const char *WIND_SHADER = R"(
uniform vec3 plant_wind;
uniform float plant_bend;
uniform float plant_flutter;
uniform vec2 plant_size; // Height and radius.
uniform float plant_ground_light;
varying flat vec3 plant_up;
uniform vec3 plant_viewer;
uniform vec2 plant_end = vec2(0.0); // For the smallest and the largest plants.
uniform vec2 plant_scales;

// 1, and less close to where a plant ends. AtomVegetation leaves out the plants for which this is 0.
float get_plant_size(mat4 model) {
	if (plant_end.y <= 0.0) {
		return 1.0;
	}
	float end = mix(plant_end.x, plant_end.y, clamp((length(model[1].xyz) - plant_scales.x) / (plant_scales.y - plant_scales.x), 0.0, 1.0));
	return clamp((end - distance(plant_viewer, model[3].xyz)) / (end * 0.12), 0.0, 1.0);
}

vec3 bend_plant(vec3 position, mat4 model, float time) {
	vec3 place = model[3].xyz;
	float scale = max(length(model[1].xyz), 0.0001);
	vec2 wind = plant_wind.xz * 0.1;

	// Plants near each other move almost, but not quite, at the same time.
	vec2 amplitude = vec2(wind.x * 0.4 + wind.y * 0.2, wind.y * 0.4 - wind.x * 0.2);
	vec2 frequency = vec2(1.0, 1.125) * 3.0 / sqrt(max(plant_size.x * scale, 0.1));
	vec2 lean = (wind + sin(time * frequency - place.xz * 0.08) * amplitude) * plant_bend;
	lean /= sqrt(1.0 + dot(lean, lean));
	mat3 to_object = transpose(mat3(model)) / scale;

	// Leaves.
	float loose = clamp(length(position.xz) / plant_size.y, 0.0, 1.0);
	float phase = fract(dot(place, vec3(2.0))) + dot(position, vec3(1.7, 2.3, 1.3));
	vec2 waves = abs(fract(time * vec2(1.975, 0.793) + phase) * 2.0 - 1.0);
	waves = waves * waves * (3.0 - 2.0 * waves);
	float strength = min(length(wind), 1.0);
	vec3 result = position + to_object * vec3(wind.x, strength * 0.5, wind.y) * ((waves.x + waves.y - 1.0) * loose * plant_flutter / scale);

	// The higher, the more it bends. Keeping the distance to the foot prevents stretching.
	float height = clamp(position.y / plant_size.x, 0.0, 1.0);
	float distance_to_foot = length(result);
	result += to_object * vec3(lean.x, 0.0, lean.y) * (height * height * plant_size.x);
	return result * (distance_to_foot / max(length(result), 0.0001));
}

)";
static const char *VERTEX_START = "void vertex() {";
static const char *FRAGMENT_START = "void fragment() {";
// The normal also decides on which side the light comes through a leaf, so that works as well.
static const char *GROUND_LIGHT = "\n\tNORMAL = normalize(mix(NORMAL, (VIEW_MATRIX * vec4(plant_up, 0.0)).xyz, plant_ground_light));";
// A normal map would turn that normal away again. The pictures of some plants have normals that point down, which made them black.
static const char *GROUND_LIGHT_END = "\tNORMAL_MAP_DEPTH *= 1.0 - plant_ground_light;\n";

// The position of the bracket that closes the first one from p_from on, or -1. Brackets in comments do not count.
static int _find_closing_bracket(const String &p_code, int p_from) {
	int depth = 0;
	for (int i = p_from; i < p_code.length(); i++) {
		const char32_t character = p_code[i];
		const char32_t next = i + 1 < p_code.length() ? p_code[i + 1] : 0;
		if (character == '/' && (next == '/' || next == '*')) {
			const int end = next == '/' ? p_code.find_char('\n', i) : p_code.find("*/", i + 2);
			if (end < 0) {
				return -1;
			}
			i = next == '/' ? end : end + 1;
		} else if (character == '{') {
			depth++;
		} else if (character == '}' && --depth == 0) {
			return i;
		}
	}
	return -1;
}

void AtomWindMesh::_copy_shader(Surface &r_surface, const Settings &p_settings, float p_height, float p_radius) {
	RenderingServer *server = RenderingServer::get_singleton();
	r_surface.source_shader = r_surface.source->get_shader_rid();
	String code = server->shader_get_code(r_surface.source_shader);
	const int start = code.find(VERTEX_START);
	ERR_FAIL_COND_MSG(start < 0, "The shader of the plant has no vertex function to add the wind to.");
	code = code.substr(0, start) + WIND_SHADER + VERTEX_START + "\n\tVERTEX = bend_plant(VERTEX, MODEL_MATRIX, TIME) * get_plant_size(MODEL_MATRIX);\n\tplant_up = normalize(MODEL_MATRIX[1].xyz);" + code.substr(start + strlen(VERTEX_START));
	const int fragment = code.find(FRAGMENT_START);
	if (p_settings.ground_light > 0.0f && fragment >= 0) {
		const int fragment_end = _find_closing_bracket(code, fragment);
		if (fragment_end >= 0) {
			code = code.insert(fragment_end, GROUND_LIGHT_END);
		}
		code = code.insert(fragment + strlen(FRAGMENT_START), GROUND_LIGHT);
	}

	r_surface.shader = server->shader_create_from_code(code);
	r_surface.material = server->material_create_from_shader(RID(), r_surface.source->get_render_priority(), r_surface.shader);
	if (r_surface.source->get_next_pass().is_valid()) {
		server->material_set_next_pass(r_surface.material, r_surface.source->get_next_pass()->get_rid());
	}
	server->material_set_param(r_surface.material, SNAME("plant_bend"), p_settings.bend);
	server->material_set_param(r_surface.material, SNAME("plant_flutter"), p_settings.flutter);
	server->material_set_param(r_surface.material, SNAME("plant_ground_light"), p_settings.ground_light);
	server->material_set_param(r_surface.material, SNAME("plant_end"), Vector2(p_settings.first_end, p_settings.last_end));
	// Plants that are all as large as each other end at the same distance.
	const float min_scale = p_settings.max_scale - p_settings.min_scale > 0.001f ? p_settings.min_scale : p_settings.max_scale - 1.0f;
	server->material_set_param(r_surface.material, SNAME("plant_scales"), Vector2(min_scale, p_settings.max_scale));
	server->material_set_param(r_surface.material, SNAME("plant_size"), Vector2(p_height, p_radius));

	List<PropertyInfo> parameters;
	server->get_shader_parameter_list(r_surface.source_shader, &parameters);
	for (const PropertyInfo &parameter : parameters) {
		r_surface.parameters.push_back(parameter.name);
		r_surface.values.push_back(Variant());
	}
}

void AtomWindMesh::create(const Ref<Mesh> &p_mesh, const Ref<Material> &p_material, const Settings &p_settings) {
	clear();
	end = p_settings.last_end;
	const AABB box = p_mesh->get_aabb();
	const Vector3 end = box.get_end();
	const float height = MAX(end.y, 0.01f);
	const float radius = MAX(Vector2(MAX(-box.position.x, end.x), MAX(-box.position.z, end.z)).length(), 0.01f);

	RenderingServer *server = RenderingServer::get_singleton();
	Vector<RenderingServerTypes::SurfaceData> copies;
	Ref<Material> default_material;
	for (int i = 0; i < p_mesh->get_surface_count(); i++) {
		RenderingServerTypes::SurfaceData copy = server->mesh_get_surface(p_mesh->get_rid(), i);
		Ref<Material> source = p_material.is_valid() ? p_material : p_mesh->surface_get_material(i);
		if (source.is_null()) {
			if (default_material.is_null()) {
				default_material = Ref<StandardMaterial3D>(memnew(StandardMaterial3D));
			}
			source = default_material;
		}
		copy.material = source->get_rid();
		if (can_bend(source)) {
			Surface surface;
			surface.source = source;
			_copy_shader(surface, p_settings, height, radius);
			if (surface.material.is_valid()) {
				copy.material = surface.material;
				surfaces.push_back(surface);
			}
		}
		copies.push_back(copy);
	}
	mesh = server->mesh_create_from_surfaces(copies);
	update_materials();

	// Neither leaning nor swaying makes a plant larger than its distance to the foot.
	const float lean = p_settings.bend * MAX_WIND * 0.1f * 1.6f;
	const float aside = height * lean / Math::sqrt(1.0f + lean * lean) + p_settings.flutter * MAX_WIND * 0.1f;
	bounds = box.grow(p_settings.flutter);
	bounds.position -= Vector3(aside, 0, aside);
	bounds.size += Vector3(aside, 0, aside) * 2.0f;
	bounds.size.y = MAX(bounds.size.y, Vector2(radius, height).length() + p_settings.flutter - bounds.position.y);
	server->mesh_set_custom_aabb(mesh, bounds);
}

void AtomWindMesh::clear() {
	RenderingServer *server = RenderingServer::get_singleton();
	if (mesh.is_valid()) {
		server->free_rid(mesh);
		mesh = RID();
	}
	for (const Surface &surface : surfaces) {
		server->free_rid(surface.material);
		server->free_rid(surface.shader);
	}
	surfaces.clear();
	viewer = Vector3(Math::INF, 0, 0);
}

void AtomWindMesh::set_wind(const Vector3 &p_wind) {
	for (const Surface &surface : surfaces) {
		RenderingServer::get_singleton()->material_set_param(surface.material, SNAME("plant_wind"), p_wind);
	}
}

void AtomWindMesh::set_viewer(const Vector3 &p_position) {
	constexpr float STEP = 0.005f; // Too small to see at the distance where the plants shrink.
	if (end <= 0.0f || viewer.distance_to(p_position) < end * STEP) {
		return;
	}
	viewer = p_position;
	for (const Surface &surface : surfaces) {
		RenderingServer::get_singleton()->material_set_param(surface.material, SNAME("plant_viewer"), viewer);
	}
}

bool AtomWindMesh::update_materials() {
	RenderingServer *server = RenderingServer::get_singleton();
	for (Surface &surface : surfaces) {
		if (surface.source->get_shader_rid() != surface.source_shader) {
			return false;
		}
		const RID source = surface.source->get_rid();
		for (uint32_t i = 0; i < surface.parameters.size(); i++) {
			const Variant value = server->material_get_param(source, surface.parameters[i]);
			if (value != surface.values[i]) {
				surface.values[i] = value;
				server->material_set_param(surface.material, surface.parameters[i], value);
			}
		}
	}
	return true;
}
