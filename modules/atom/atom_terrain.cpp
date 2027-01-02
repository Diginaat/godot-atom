/**************************************************************************/
/*  atom_terrain.cpp                                                      */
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

#include "atom_terrain.h"

#include "atom_vegetation.h"

#include "atom_material.h"

#include "core/object/callable_mp.h"
#include "core/config/engine.h"
#include "core/io/resource_loader.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "scene/3d/camera_3d.h"
#include "scene/3d/physics/collision_shape_3d.h"
#include "scene/3d/physics/static_body_3d.h"
#include "scene/main/viewport.h"
#include "scene/resources/3d/height_map_shape_3d.h"
#include "scene/resources/3d/world_3d.h"
#include "renderer/atom_terrain_source.h"
#include "servers/rendering/rendering_server.h"

#ifdef TOOLS_ENABLED
#include "editor/scene/3d/node_3d_editor_plugin.h"
#include "editor/scene/3d/node_3d_editor_viewport.h"
#endif

// The height limits that Atom gets are rounded to this, as other limits make it build all triangles again.
static constexpr float HEIGHT_RANGE_STEP = 64.0f;

// What the rendering thread has to change.
struct TerrainUpdate {
	struct Region {
		Vector2i location;
		Vector<uint8_t> heights; // Empty for a region that is gone.
		Vector<uint8_t> layers;
		RID color;
		Rect2i changed;
	};

	uint64_t id = 0;
	bool is_removed = false;
	bool is_visible = false;
	RID scenario;
	bool has_settings = false;
	bool removes_regions = false; // Before the ones below are added.
	AtomTerrainSource::Settings settings;
	LocalVector<Region> regions;
};

static void _apply_update(uint64_t p_update) {
	TerrainUpdate *update = reinterpret_cast<TerrainUpdate *>(p_update);
	if (update->is_removed) {
		AtomTerrainSource::all.erase(update->id);
		memdelete(update);
		return;
	}
	AtomTerrainSource &source = AtomTerrainSource::all[update->id];
	source.scenario = update->scenario;
	source.visible = update->is_visible;
	if (update->has_settings) {
		source.settings = update->settings;
		source.version = ++AtomTerrainSource::last_version;
	}
	if (update->removes_regions) {
		source.regions.clear();
	}
	for (const TerrainUpdate::Region &region : update->regions) {
		if (region.heights.is_empty()) {
			source.regions.erase(region.location);
			continue;
		}
		AtomTerrainSource::Region &target = source.regions[region.location];
		target.heights = region.heights;
		target.layers = region.layers;
		target.color = region.color;
		target.changed = region.changed;
		target.previous_version = target.version;
		target.version = ++AtomTerrainSource::last_version;
	}
	memdelete(update);
}

static void _send_update(TerrainUpdate *p_update) {
	RenderingServer::get_singleton()->call_on_render_thread(callable_mp_static(&_apply_update).bind(reinterpret_cast<uint64_t>(p_update)));
}

// Linear, of a texture with sRGB colors.
static Color _get_average_color(const Ref<Texture2D> &p_texture) {
	Ref<Image> image = p_texture.is_valid() ? p_texture->get_image() : Ref<Image>();
	if (image.is_null() || image->is_empty()) {
		return Color(1, 1, 1);
	}
	if (image->is_compressed()) {
		image = image->duplicate();
		if (image->decompress() != OK) {
			return Color(1, 1, 1);
		}
	}
	constexpr int SAMPLES = 64;
	const int width = MIN(image->get_width(), SAMPLES);
	const int height = MIN(image->get_height(), SAMPLES);
	Color sum = Color(0, 0, 0);
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			sum += image->get_pixel(int64_t(x) * image->get_width() / width, int64_t(y) * image->get_height() / height).srgb_to_linear();
		}
	}
	return sum / float(width * height);
}

static Color _get_average_color(const Ref<Material> &p_material) {
	Color color = Color(0.5, 0.5, 0.5);
	Ref<Texture2D> texture;
	if (const Ref<AtomMaterial> atom = p_material; atom.is_valid()) {
		color = atom->get_plain_color();
		texture = atom->get_plain_texture(AtomMaterial::PLAIN_TEXTURE_COLOR);
	} else if (const Ref<BaseMaterial3D> plain = p_material; plain.is_valid()) {
		color = plain->get_albedo().srgb_to_linear();
		texture = plain->get_texture(BaseMaterial3D::TEXTURE_ALBEDO);
	}
	return color * _get_average_color(texture);
}

static RID terrain_shader; // For the other renderers.

static RID _get_shader() {
	if (terrain_shader.is_null()) {
		terrain_shader = RenderingServer::get_singleton()->shader_create();
		RenderingServer::get_singleton()->shader_set_code(terrain_shader, R"(
shader_type spatial;

uniform sampler2D color_texture : source_color, repeat_disable, filter_linear_mipmap_anisotropic;

void fragment() {
	ALBEDO = texture(color_texture, UV).rgb;
	ROUGHNESS = 1.0;
}
)");
	}
	return terrain_shader;
}

void AtomTerrain::free_shader() {
	if (terrain_shader.is_valid()) {
		RenderingServer::get_singleton()->free_rid(terrain_shader);
		terrain_shader = RID();
	}
}

bool AtomTerrain::_is_atom() {
	return OS::get_singleton()->get_current_rendering_method() == "atom";
}

bool AtomTerrain::_has_meshes() {
	return !_is_atom() && OS::get_singleton()->get_current_rendering_method() != "dummy";
}

void AtomTerrain::_queue_update() {
	if (!is_update_queued && is_inside_tree()) {
		is_update_queued = true;
		callable_mp(this, &AtomTerrain::_update).call_deferred();
	}
}

void AtomTerrain::_settings_changed() {
	settings_changed = true;
	_queue_update();
}

void AtomTerrain::_data_changed() {
	all_changed = true;
	_queue_update();
}

void AtomTerrain::_region_changed(const Vector2i &p_location, const Rect2i &p_points) {
	Rect2i *known = changed_regions.getptr(p_location);
	if (known && known->has_area()) {
		*known = known->merge(p_points);
	} else {
		changed_regions[p_location] = p_points;
	}
	if (stream_step == STREAM_UNLOADING) {
		_queue_update();
		return; // The regions before this one can keep their last triangles, as the ground itself is still the same.
	}
	// The last triangles of the regions before this one end on its first points. An empty area only renews their collision.
	for (int i = 1; i < 4; i++) {
		const Vector2i step = Vector2i(i & 1, i >> 1);
		if ((step.x && p_points.position.x != 0) || (step.y && p_points.position.y != 0)) {
			continue;
		}
		const Vector2i neighbor = p_location - step;
		if (!regions.has(neighbor) || changed_regions.has(neighbor)) {
			continue;
		}
		if (stream_step == STREAM_LOADING) {
			waiting_edges[neighbor] = Engine::get_singleton()->get_process_frames();
		} else {
			changed_regions[neighbor] = Rect2i();
		}
	}
	_queue_update();
}

void AtomTerrain::_layer_changed() {
	layers_changed = true;
	_queue_update();
}

void AtomTerrain::_connect_layers(bool p_connect) {
	const Callable changed = callable_mp(this, &AtomTerrain::_layer_changed);
	for (const Variant &layer : layers) {
		const Ref<Material> material = layer;
		if (material.is_null()) {
			continue;
		}
		if (p_connect) {
			material->connect_changed(changed, CONNECT_REFERENCE_COUNTED); // It can be in the list more than once.
		} else {
			material->disconnect_changed(changed);
		}
	}
}

#ifdef TOOLS_ENABLED
uint32_t AtomTerrain::_hash_layers() const {
	uint32_t hash = HASH_MURMUR3_SEED;
	for (const Variant &layer : layers) {
		const Ref<BaseMaterial3D> material = layer; // An AtomMaterial tells it when it changes.
		if (material.is_valid()) {
			const Color color = material->get_albedo();
			for (int i = 0; i < 3; i++) {
				hash = hash_murmur3_one_float(color[i], hash);
			}
			const Ref<Texture2D> texture = material->get_texture(BaseMaterial3D::TEXTURE_ALBEDO);
			hash = hash_murmur3_one_64(texture.is_valid() ? uint64_t(texture->get_instance_id()) : 0, hash);
		}
	}
	return hash;
}
#endif

// Atom draws a material with one of these with a shader of its own, and the terrain can only read a material without.
static bool _has_own_shader(const Ref<BaseMaterial3D> &p_material) {
	for (const BaseMaterial3D::Feature feature : { BaseMaterial3D::FEATURE_HEIGHT_MAPPING, BaseMaterial3D::FEATURE_DETAIL, BaseMaterial3D::FEATURE_CLEARCOAT, BaseMaterial3D::FEATURE_ANISOTROPY, BaseMaterial3D::FEATURE_SUBSURFACE_SCATTERING, BaseMaterial3D::FEATURE_BACKLIGHT, BaseMaterial3D::FEATURE_REFRACTION }) {
		if (p_material->get_feature(feature)) {
			return true;
		}
	}
	for (const BaseMaterial3D::Flags flag : { BaseMaterial3D::FLAG_UV1_USE_TRIPLANAR, BaseMaterial3D::FLAG_UV2_USE_TRIPLANAR, BaseMaterial3D::FLAG_ALBEDO_TEXTURE_FORCE_SRGB, BaseMaterial3D::FLAG_ALBEDO_TEXTURE_MSDF, BaseMaterial3D::FLAG_USE_Z_CLIP_SCALE, BaseMaterial3D::FLAG_USE_FOV_OVERRIDE }) {
		if (p_material->get_flag(flag)) {
			return true;
		}
	}
	const BaseMaterial3D::TextureFilter filter = p_material->get_texture_filter();
	return filter == BaseMaterial3D::TEXTURE_FILTER_NEAREST || filter == BaseMaterial3D::TEXTURE_FILTER_NEAREST_WITH_MIPMAPS || filter == BaseMaterial3D::TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC ||
			!p_material->get_flag(BaseMaterial3D::FLAG_USE_TEXTURE_REPEAT) || p_material->get_transparency() == BaseMaterial3D::TRANSPARENCY_ALPHA_HASH ||
			p_material->is_grow_enabled() || p_material->is_proximity_fade_enabled() || p_material->get_distance_fade() != BaseMaterial3D::DISTANCE_FADE_DISABLED;
}

// Returns whether they are different.
bool AtomTerrain::_update_layer_colors() {
	LocalVector<Color> colors;
	for (const Variant &layer : layers) {
		colors.push_back(_get_average_color(Ref<Material>(layer)));
	}
	bool is_same = colors.size() == layer_colors.size();
	for (uint32_t i = 0; is_same && i < colors.size(); i++) {
		is_same = colors[i].is_equal_approx(layer_colors[i]);
	}
	layer_colors = colors;
	return !is_same;
}

// Returns whether Atom needs other limits.
bool AtomTerrain::_update_height_range() {
	if (regions.is_empty()) {
		return false;
	}
	float lowest = Math::INF;
	float highest = -Math::INF;
	for (const KeyValue<Vector2i, Region> &E : regions) {
		lowest = MIN(lowest, float(E.value.height_range.x));
		highest = MAX(highest, float(E.value.height_range.y));
	}
	const Vector2 needed = Vector2(Math::floor(lowest / HEIGHT_RANGE_STEP), Math::floor(highest / HEIGHT_RANGE_STEP) + 1.0f) * HEIGHT_RANGE_STEP;
	// They only get smaller when that is worth it, so digging and filling the same hole does not rebuild everything twice.
	if (needed.x >= height_range.x && needed.y <= height_range.y && (needed.y - needed.x) * 2.0f > height_range.y - height_range.x) {
		return false;
	}
	height_range = needed;
	return true;
}

void AtomTerrain::_update_color(Region &r_region, const Ref<AtomTerrainRegion> &p_source) {
	RenderingServer *server = RenderingServer::get_singleton();
	const int size = data->get_region_size();
	const Vector<uint8_t> source = p_source->get_layers()->get_data();
	Vector<uint8_t> pixels;
	pixels.resize(source.size());
	const uint8_t *from = source.ptr();
	uint8_t *to = pixels.ptrw();
	const auto get_color = [&](uint8_t p_layer) { return p_layer < layer_colors.size() ? layer_colors[p_layer] : Color(0.5, 0.5, 0.5); };
	Color sum = Color(0, 0, 0);
	// Points next to each other mostly have the same layers.
	uint32_t last_mix = 0;
	uint8_t last_pixel[4] = {};
	Color last_color;
	for (int i = 0; i < size * size; i++, from += 4, to += 4) {
		const uint32_t mix = from[0] | (from[1] << 8) | (from[2] << 16);
		if (i == 0 || mix != last_mix) {
			last_mix = mix;
			last_color = get_color(from[0]).lerp(get_color(from[1]), from[2] / 255.0f);
			const Color shown = last_color.linear_to_srgb();
			last_pixel[0] = shown.get_r8();
			last_pixel[1] = shown.get_g8();
			last_pixel[2] = shown.get_b8();
			last_pixel[3] = 255;
		}
		memcpy(to, last_pixel, 4);
		sum += last_color;
	}
	r_region.average_color = sum / float(size * size);
	r_region.average_color.a = 1.0f;

	if (p_source->get_color().is_valid()) {
		if (r_region.color.is_valid()) {
			server->free_rid(r_region.color);
			r_region.color = RID();
		}
		return;
	}
	const Ref<Image> image = Image::create_from_data(size, size, false, Image::FORMAT_RGBA8, pixels);
	image->generate_mipmaps();
	const RID texture = server->texture_2d_create(image);
	if (r_region.color.is_valid()) {
		server->texture_replace(r_region.color, texture);
	} else {
		r_region.color = texture;
	}
}

void AtomTerrain::_update_body(Region &r_region) {
	if (!r_region.body) {
		return;
	}
	r_region.body->set_collision_layer(collision_layer);
	r_region.body->set_collision_mask(collision_mask);
	r_region.body->set_physics_material_override(physics_material);
	r_region.body->set_meta(SNAME("pxtgi_albedo"), r_region.average_color.linear_to_srgb()); // For the light that bounces off it.
}

void AtomTerrain::_update_bodies() {
	for (KeyValue<Vector2i, Region> &E : regions) {
		_update_body(E.value);
	}
}

void AtomTerrain::_update_collision(const Vector2i &p_location, Region &r_region) {
	if (!collision_enabled) {
		if (r_region.body) {
			remove_child(r_region.body);
			r_region.body->queue_free();
			r_region.body = nullptr;
			r_region.shape_node = nullptr;
			r_region.shape.unref();
		}
		return;
	}
	const int size = data->get_region_size();
	const float spacing = data->get_spacing();
	const Vector2i start = p_location * size;
	const int points = size + 1; // With the first ones of the next regions, for the last triangles.
	const Ref<AtomTerrainRegion> source = data->get_region(p_location);
	const Vector<uint8_t> height_bytes = source->get_heights()->get_data();
	const Vector<uint8_t> layer_bytes = source->get_layers()->get_data();
	const float *own_heights = reinterpret_cast<const float *>(height_bytes.ptr());
	const uint8_t *own_layers = layer_bytes.ptr();
	Vector<real_t> heights;
	heights.resize(points * points);
	real_t *target = heights.ptrw();
	for (int z = 0; z < points; z++) {
		for (int x = 0; x < points; x++) {
			float height;
			if (x < size && z < size) {
				const int index = z * size + x;
				height = (own_layers[index * 4 + 3] & AtomTerrainRegion::FLAG_HOLE) ? float(Math::NaN) : own_heights[index];
			} else {
				height = data->get_point_height(start + Vector2i(x, z));
			}
			*target++ = height / spacing; // The points of a shape are one unit apart, so it is scaled.
		}
	}
	if (!r_region.body) {
		r_region.body = memnew(StaticBody3D);
		r_region.body->set_as_top_level(true); // The terrain is always at the origin.
		r_region.shape_node = memnew(CollisionShape3D);
		r_region.body->add_child(r_region.shape_node);
	}
	r_region.shape.instantiate(); // A new one, as PXTGI keeps what it made of a shape.
	r_region.shape->set_map_width(points);
	r_region.shape->set_map_depth(points);
	r_region.shape->set_map_data(heights);
	r_region.shape_node->set_shape(r_region.shape);
	r_region.shape_node->set_scale(Vector3(spacing, spacing, spacing));
	r_region.shape_node->set_position(Vector3(start.x + size * 0.5f, 0, start.y + size * 0.5f) * spacing);
	_update_body(r_region);
	if (!r_region.body->get_parent()) {
		add_child(r_region.body, false, INTERNAL_MODE_BACK);
	}
}

void AtomTerrain::_update_mesh(const Vector2i &p_location, Region &r_region) {
	RenderingServer *server = RenderingServer::get_singleton();
	const int size = data->get_region_size();
	const float spacing = data->get_spacing();
	const Vector2i start = p_location * size;
	const int points = size + 1;
	const int padded = points + 2; // With one more on each side, for the normals.
	LocalVector<float> heights;
	heights.resize(padded * padded);
	for (int z = 0; z < padded; z++) {
		for (int x = 0; x < padded; x++) {
			heights[z * padded + x] = data->get_point_height(start + Vector2i(x - 1, z - 1));
		}
	}
	const auto get_height = [&](int p_x, int p_z) { return heights[(p_z + 1) * padded + p_x + 1]; };

	PackedVector3Array vertices;
	PackedVector3Array normals;
	PackedVector2Array uvs;
	PackedInt32Array indices;
	vertices.resize(points * points);
	normals.resize(points * points);
	uvs.resize(points * points);
	Vector3 *vertex = vertices.ptrw();
	Vector3 *normal = normals.ptrw();
	Vector2 *uv = uvs.ptrw();
	for (int z = 0; z < points; z++) {
		for (int x = 0; x < points; x++) {
			const float height = get_height(x, z);
			const bool exists = !Math::is_nan(height);
			const auto get_slope = [&](float p_before, float p_after) {
				return (Math::is_nan(p_before) ? height : p_before) - (Math::is_nan(p_after) ? height : p_after);
			};
			*vertex++ = Vector3((start.x + x) * spacing, exists ? height : 0.0f, (start.y + z) * spacing);
			*normal++ = exists ? Vector3(get_slope(get_height(x - 1, z), get_height(x + 1, z)), 2.0f * spacing, get_slope(get_height(x, z - 1), get_height(x, z + 1))).normalized() : Vector3(0, 1, 0);
			*uv++ = Vector2(x, z) / float(size);
		}
	}
	indices.resize(size * size * 6);
	int32_t *index = indices.ptrw();
	int index_count = 0;
	const auto add_triangle = [&](int p_a, int p_b, int p_c) {
		for (int point : { p_a, p_b, p_c }) {
			if (Math::is_nan(get_height(point % points, point / points))) {
				return;
			}
		}
		index[index_count++] = p_a;
		index[index_count++] = p_b;
		index[index_count++] = p_c;
	};
	for (int z = 0; z < size; z++) {
		for (int x = 0; x < size; x++) {
			const int first = z * points + x;
			add_triangle(first, first + 1, first + points);
			add_triangle(first + 1, first + points + 1, first + points);
		}
	}
	indices.resize(index_count);

	if (!r_region.mesh.is_valid()) {
		r_region.mesh = server->mesh_create();
		r_region.instance = server->instance_create2(r_region.mesh, get_world_3d()->get_scenario());
		server->instance_attach_object_instance_id(r_region.instance, get_instance_id());
		server->instance_set_visible(r_region.instance, is_visible_in_tree());
	}
	server->mesh_clear(r_region.mesh);
	if (index_count == 0) {
		return;
	}
	Array arrays;
	arrays.resize(RSE::ARRAY_MAX);
	arrays[RSE::ARRAY_VERTEX] = vertices;
	arrays[RSE::ARRAY_NORMAL] = normals;
	arrays[RSE::ARRAY_TEX_UV] = uvs;
	arrays[RSE::ARRAY_INDEX] = indices;
	server->mesh_add_surface_from_arrays(r_region.mesh, RSE::PRIMITIVE_TRIANGLES, arrays);
	server->mesh_surface_set_material(r_region.mesh, 0, r_region.material);
}

void AtomTerrain::_update() {
	is_update_queued = false;
	if (!is_inside_tree()) {
		return;
	}
	RenderingServer *server = RenderingServer::get_singleton();
	const bool is_atom = _is_atom();
	const bool has_meshes = _has_meshes();
	TerrainUpdate *update = memnew(TerrainUpdate);
	update->id = get_instance_id();
	update->scenario = get_world_3d()->get_scenario();
	update->is_visible = is_visible_in_tree();

	const bool colors_changed = layers_changed && _update_layer_colors();
	settings_changed |= layers_changed;
	layers_changed = false;

	if (all_changed) {
		all_changed = false;
		settings_changed = true;
		update->removes_regions = true;
		changed_regions.clear();
		LocalVector<Vector2i> removed;
		for (const KeyValue<Vector2i, Region> &E : regions) {
			if (data.is_null() || data->get_region(E.key).is_null()) {
				removed.push_back(E.key);
			}
		}
		for (const Vector2i &location : removed) {
			_free_region(regions[location]);
			regions.erase(location);
		}
		if (data.is_valid()) {
			for (const KeyValue<Vector2i, Ref<AtomTerrainRegion>> &E : data->get_region_map()) {
				changed_regions[E.key] = Rect2i(0, 0, data->get_region_size(), data->get_region_size());
			}
		}
	}

	for (const KeyValue<Vector2i, Rect2i> &E : changed_regions) {
		const Ref<AtomTerrainRegion> source = data->get_region(E.key);
		Region *region = regions.getptr(E.key);
		if (source.is_null() || !source->has_size(data->get_region_size())) {
			if (source.is_valid()) {
				ERR_PRINT(vformat("The terrain region at %s does not have the size of the other regions.", E.key));
			}
			if (region) {
				_free_region(*region);
				regions.erase(E.key);
				TerrainUpdate::Region gone;
				gone.location = E.key;
				update->regions.push_back(gone);
			}
			continue;
		}
		if (!region) {
			region = &regions[E.key];
		}
		if (E.value.has_area()) {
			region->height_range = source->get_height_range();
			_update_color(*region, source);
			const RID color = source->get_color().is_valid() ? source->get_color()->get_rid() : region->color;
			if (is_atom) {
				TerrainUpdate::Region sent;
				sent.location = E.key;
				sent.heights = source->get_heights()->get_data();
				sent.layers = source->get_layers()->get_data();
				sent.color = color;
				sent.changed = E.value;
				update->regions.push_back(sent);
			} else if (has_meshes) {
				if (!region->material.is_valid()) {
					region->material = server->material_create();
					server->material_set_shader(region->material, _get_shader());
				}
				server->material_set_param(region->material, SNAME("color_texture"), color);
			}
		}
		_update_collision(E.key, *region);
		if (has_meshes) {
			_update_mesh(E.key, *region);
		}
	}
	if (colors_changed) {
		for (KeyValue<Vector2i, Region> &E : regions) {
			const Rect2i *changed = changed_regions.getptr(E.key);
			if (!changed || !changed->has_area()) {
				_update_color(E.value, data->get_region(E.key));
				_update_body(E.value);
			}
		}
	}
	changed_regions.clear();

	settings_changed |= _update_height_range();
	LocalVector<Ref<Material>> converted(converted_layers); // The previous ones stay until Atom has the new ones.
	if (settings_changed) {
		converted_layers.clear();
		settings_changed = false;
		update->has_settings = true;
		AtomTerrainSource::Settings &settings = update->settings;
		settings.region_size = data.is_valid() ? data->get_region_size() : 0;
		settings.spacing = data.is_valid() ? data->get_spacing() : 1.0f;
		settings.min_height = height_range.x;
		settings.max_height = height_range.y;
		settings.distance = distance;
		settings.detail_distance = detail_distance;
		settings.layer_distance = layer_distance;
		settings.layer_fade = MIN(layer_fade, layer_distance);
		settings.layer_scale = 1.0f / layer_size;
		settings.height_blending = height_blending;
		settings.tint = color_on_layers;
		for (const Variant &layer : layers) {
			const Ref<Material> material = layer;
			const Ref<BaseMaterial3D> base = material;
			if (is_atom && base.is_valid() && _has_own_shader(base)) {
				converted_layers.push_back(AtomMaterial::create_from(base));
				settings.layers.push_back(converted_layers[converted_layers.size() - 1]->get_rid());
				continue;
			}
			// A material with a shader of its own cannot be a layer: see the warnings.
			const bool can_show = Ref<AtomMaterial>(material).is_valid() || base.is_valid();
			settings.layers.push_back(can_show ? material->get_rid() : RID());
		}
	}
	if (is_atom) {
		_send_update(update);
	} else {
		memdelete(update);
	}
}

bool AtomTerrain::get_view_position(Vector3 &r_position) const {
	const Camera3D *camera = nullptr;
#ifdef TOOLS_ENABLED
	if (Engine::get_singleton()->is_editor_hint()) {
		Node3DEditor *editor = Node3DEditor::get_singleton();
		Node3DEditorViewport *view = editor ? editor->get_last_used_viewport() : nullptr;
		camera = view ? view->get_camera_3d() : nullptr;
	} else
#endif
	{
		camera = get_viewport()->get_camera_3d();
	}
	if (!camera || !camera->is_inside_tree()) {
		return false;
	}
	r_position = camera->get_global_position();
	return true;
}

// Takes a region that was loaded in the background.
void AtomTerrain::_take_region(const Vector2i &p_location) {
	const String path = data->get_region_path(p_location);
	const Ref<AtomTerrainRegion> region = ResourceLoader::load_threaded_get(path);
	if (region.is_null()) {
		ERR_PRINT(vformat("Cannot load the terrain region \"%s\".", path));
		failed_regions.insert(p_location);
		return;
	}
	if (data->get_region(p_location).is_null()) {
		stream_step = STREAM_LOADING;
		data->add_loaded_region(p_location, region);
		stream_step = STREAM_NONE;
		if (data->get_region(p_location).is_null()) {
			failed_regions.insert(p_location); // Not of this terrain.
		}
	}
}

void AtomTerrain::finish_loading() {
	ERR_FAIL_COND_MSG(!is_inside_tree(), "The terrain has to be in the scene tree.");
	Vector3 view;
	if (data.is_valid() && !data->get_region_folder().is_empty() && get_view_position(view)) {
		const float size = data->get_region_size() * data->get_spacing();
		const Vector2 center = Vector2(view.x, view.z);
		const Vector2i first = Vector2i(((center - Vector2(streaming_distance, streaming_distance)) / size).floor());
		const Vector2i last = Vector2i(((center + Vector2(streaming_distance, streaming_distance)) / size).floor());
		for (int z = first.y; z <= last.y; z++) {
			for (int x = first.x; x <= last.x; x++) {
				const Vector2i location = Vector2i(x, z);
				const float distance = center.distance_to(center.clamp(Vector2(location) * size, Vector2(location + Vector2i(1, 1)) * size));
				if (distance > streaming_distance || !data->is_region_stored(location) || data->get_region(location).is_valid() || loading_regions.has(location) || failed_regions.has(location)) {
					continue;
				}
				if (ResourceLoader::load_threaded_request(data->get_region_path(location), "AtomTerrainRegion") == OK) {
					loading_regions.insert(location);
				} else {
					failed_regions.insert(location);
				}
			}
		}
		LocalVector<Vector2i> loading;
		for (const Vector2i &location : loading_regions) {
			loading.push_back(location);
		}
		loading_regions.clear();
		for (const Vector2i &location : loading) {
			_take_region(location);
		}
	}
	force_update();
	for (int i = 0; i < get_child_count(); i++) {
		if (AtomVegetation *vegetation = Object::cast_to<AtomVegetation>(get_child(i))) {
			vegetation->force_update();
		}
	}
}

// Keeps the regions around the camera in memory. A part of the work is done in every frame.
void AtomTerrain::_stream_regions() {
	Vector3 view;
	if (data.is_null() || data->get_region_folder().is_empty() || !get_view_position(view)) {
		return;
	}
	const float size = data->get_region_size() * data->get_spacing();
	const Vector2 center = Vector2(view.x, view.z);
	const auto get_distance = [&](const Vector2i &p_location) {
		return center.distance_to(center.clamp(Vector2(p_location) * size, Vector2(p_location + Vector2i(1, 1)) * size));
	};

	// The camera, and most likely the player, must not fall through ground that comes too late.
	const Vector2i below = Vector2i(Math::floor(center.x / size), Math::floor(center.y / size));
	if (data->is_region_stored(below) && data->get_region(below).is_null() && !failed_regions.has(below)) {
		if (data->load_region(below) != OK) {
			failed_regions.insert(below);
		}
		force_update();
	}

	bool is_busy = false;
	LocalVector<Vector2i> finished;
	for (const Vector2i &location : loading_regions) {
		const String path = data->get_region_path(location);
		const ResourceLoader::ThreadLoadStatus status = ResourceLoader::load_threaded_get_status(path);
		if (status == ResourceLoader::THREAD_LOAD_IN_PROGRESS) {
			continue;
		}
		finished.push_back(location);
		const bool is_new = data->get_region(location).is_null();
		_take_region(location);
		if (is_new && !failed_regions.has(location)) {
			is_busy = true;
			break; // One in each frame.
		}
	}
	for (const Vector2i &location : finished) {
		loading_regions.erase(location);
	}

	// Not at once, or turning around at the edge would load the same regions again and again.
	const float unload_distance = streaming_distance + size;
	if (!Engine::get_singleton()->is_editor_hint()) { // There, undoing a change needs the same region.
		for (const KeyValue<Vector2i, Region> &E : regions) {
			if (get_distance(E.key) <= unload_distance) {
				continue;
			}
			stream_step = STREAM_UNLOADING;
			const bool is_unloaded = data->unload_region(E.key);
			stream_step = STREAM_NONE;
			if (is_unloaded) {
				break;
			}
		}
	}

	// Building a collision takes a while. Most regions get several new neighbors shortly after each other, so this waits for all of
	// them, unless the camera is close.
	constexpr uint64_t EDGE_WAIT_FRAMES = 30;
	if (!is_busy) {
		const uint64_t now = Engine::get_singleton()->get_process_frames();
		for (const KeyValue<Vector2i, uint64_t> &E : waiting_edges) {
			if (now - E.value < EDGE_WAIT_FRAMES && get_distance(E.key) > size * 0.5f) {
				continue;
			}
			const Vector2i location = E.key;
			waiting_edges.erase(location);
			if (regions.has(location) && !changed_regions.has(location)) {
				changed_regions[location] = Rect2i();
				_queue_update();
			}
			break; // One in each frame.
		}
	}

	constexpr uint32_t MAX_LOADING = 4;
	while (loading_regions.size() < MAX_LOADING) {
		Vector2i closest;
		float closest_distance = Math::INF;
		const Vector2i reach = Vector2i(1, 1) * int(Math::ceil(streaming_distance / size));
		for (int z = below.y - reach.y; z <= below.y + reach.y; z++) {
			for (int x = below.x - reach.x; x <= below.x + reach.x; x++) {
				const Vector2i location = Vector2i(x, z);
				const float location_distance = get_distance(location);
				if (location_distance < closest_distance && location_distance <= streaming_distance && data->is_region_stored(location) && data->get_region(location).is_null() && !loading_regions.has(location) && !failed_regions.has(location)) {
					closest = location;
					closest_distance = location_distance;
				}
			}
		}
		if (closest_distance > streaming_distance) {
			break;
		}
		if (ResourceLoader::load_threaded_request(data->get_region_path(closest), "AtomTerrainRegion") != OK) {
			failed_regions.insert(closest);
			continue;
		}
		loading_regions.insert(closest);
	}
}

void AtomTerrain::_drop_loading_regions() {
	for (const Vector2i &location : loading_regions) {
		ResourceLoader::load_threaded_get(data->get_region_path(location)); // Otherwise it stays in memory.
	}
	loading_regions.clear();
	failed_regions.clear();
	waiting_edges.clear();
}

void AtomTerrain::force_update() {
	ERR_FAIL_COND_MSG(!is_inside_tree(), "The terrain has to be in the scene tree.");
	const bool was_queued = is_update_queued;
	for (const KeyValue<Vector2i, uint64_t> &E : waiting_edges) {
		if (regions.has(E.key) && !changed_regions.has(E.key)) {
			changed_regions[E.key] = Rect2i();
		}
	}
	waiting_edges.clear();
	layers_changed = true;
	_update();
	is_update_queued = was_queued; // The queued one still comes, and finds nothing to do.
}

void AtomTerrain::_update_visibility() {
	if (!is_inside_tree()) {
		return;
	}
	for (const KeyValue<Vector2i, Region> &E : regions) {
		if (E.value.instance.is_valid()) {
			RenderingServer::get_singleton()->instance_set_visible(E.value.instance, is_visible_in_tree());
		}
	}
	_queue_update();
}

void AtomTerrain::_free_region(Region &r_region) {
	for (RID *rid : { &r_region.instance, &r_region.mesh, &r_region.material, &r_region.color }) {
		if (rid->is_valid()) {
			RenderingServer::get_singleton()->free_rid(*rid);
			*rid = RID();
		}
	}
	if (r_region.body) {
		remove_child(r_region.body);
		r_region.body->queue_free();
		r_region.body = nullptr;
		r_region.shape_node = nullptr;
	}
}

void AtomTerrain::_notification(int p_what) {
	switch (p_what) {
		case NOTIFICATION_INTERNAL_PROCESS: {
			_stream_regions();
#ifdef TOOLS_ENABLED
			if (Engine::get_singleton()->is_editor_hint()) {
				const uint32_t hash = _hash_layers();
				if (hash != layers_hash) {
					layers_hash = hash;
					_layer_changed();
				}
			}
#endif
		} break;
		case NOTIFICATION_ENTER_WORLD: {
			set_process_internal(true);
			_data_changed();
			update_configuration_warnings();
		} break;
		case NOTIFICATION_EXIT_WORLD: {
			_drop_loading_regions();
			if (_is_atom()) {
				TerrainUpdate *update = memnew(TerrainUpdate);
				update->id = get_instance_id();
				update->is_removed = true;
				_send_update(update);
			}
			// The next world gets new ones.
			for (KeyValue<Vector2i, Region> &E : regions) {
				for (RID *rid : { &E.value.instance, &E.value.mesh }) {
					if (rid->is_valid()) {
						RenderingServer::get_singleton()->free_rid(*rid);
						*rid = RID();
					}
				}
			}
		} break;
		case NOTIFICATION_VISIBILITY_CHANGED: {
			_update_visibility();
		} break;
	}
}

void AtomTerrain::_validate_property(PropertyInfo &p_property) const {
	// It has no place of its own.
	static const char *const HIDDEN[] = { "transform", "position", "rotation", "rotation_degrees", "quaternion", "basis", "scale", "rotation_edit_mode", "rotation_order", "top_level" };
	for (const char *name : HIDDEN) {
		if (p_property.name == name) {
			p_property.usage = PROPERTY_USAGE_NONE;
		}
	}
}

void AtomTerrain::set_data(const Ref<AtomTerrainData> &p_data) {
	if (data == p_data) {
		return;
	}
	const Callable data_changed = callable_mp(this, &AtomTerrain::_data_changed);
	const Callable region_changed = callable_mp(this, &AtomTerrain::_region_changed);
	_drop_loading_regions();
	if (data.is_valid()) {
		data->disconnect_changed(data_changed);
		data->disconnect(SNAME("region_changed"), region_changed);
	}
	data = p_data;
	if (data.is_valid()) {
		data->connect_changed(data_changed);
		data->connect(SNAME("region_changed"), region_changed);
	}
	_data_changed();
	update_configuration_warnings();
}

void AtomTerrain::set_layers(const TypedArray<Material> &p_layers) {
	_connect_layers(false);
	layers = p_layers.duplicate(); // Its own copy, so that the signals stay with the right materials.
	_connect_layers(true);
	_layer_changed();
	update_configuration_warnings();
}

void AtomTerrain::set_layer_size(float p_size) {
	layer_size = MAX(p_size, 0.01f);
	_settings_changed();
}

void AtomTerrain::set_height_blending(bool p_enabled) {
	height_blending = p_enabled;
	_settings_changed();
}

void AtomTerrain::set_color_on_layers(bool p_enabled) {
	color_on_layers = p_enabled;
	_settings_changed();
}

void AtomTerrain::set_distance(float p_distance) {
	distance = MAX(p_distance, 1.0f);
	_settings_changed();
}

void AtomTerrain::set_detail_distance(float p_distance) {
	detail_distance = MAX(p_distance, 1.0f);
	_settings_changed();
}

void AtomTerrain::set_layer_distance(float p_distance) {
	layer_distance = MAX(p_distance, 1.0f);
	_settings_changed();
}

void AtomTerrain::set_layer_fade(float p_fade) {
	layer_fade = MAX(p_fade, 0.0f);
	_settings_changed();
}

void AtomTerrain::set_streaming_distance(float p_distance) {
	streaming_distance = MAX(p_distance, 0.0f);
}

void AtomTerrain::set_collision_enabled(bool p_enabled) {
	if (collision_enabled == p_enabled) {
		return;
	}
	collision_enabled = p_enabled;
	for (const KeyValue<Vector2i, Region> &E : regions) {
		if (!changed_regions.has(E.key)) {
			changed_regions[E.key] = Rect2i(); // Only the collision.
		}
	}
	_queue_update();
}

void AtomTerrain::set_collision_layer(uint32_t p_layer) {
	collision_layer = p_layer;
	_update_bodies();
}

void AtomTerrain::set_collision_mask(uint32_t p_mask) {
	collision_mask = p_mask;
	_update_bodies();
}

void AtomTerrain::set_physics_material(const Ref<PhysicsMaterial> &p_material) {
	physics_material = p_material;
	_update_bodies();
}

PackedStringArray AtomTerrain::get_configuration_warnings() const {
	PackedStringArray warnings = Node3D::get_configuration_warnings();
	if (data.is_null()) {
		warnings.push_back(RTR("The terrain needs an AtomTerrainData resource."));
	}
	for (int i = 0; i < layers.size(); i++) {
		const Ref<Material> material = layers[i];
		if (material.is_valid() && Ref<AtomMaterial>(material).is_null() && Ref<BaseMaterial3D>(material).is_null()) {
			warnings.push_back(vformat(RTR("Layer %d has a material with a shader. A terrain can only show an AtomMaterial or a StandardMaterial3D."), i));
		}
	}
	return warnings;
}

void AtomTerrain::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_data", "data"), &AtomTerrain::set_data);
	ClassDB::bind_method(D_METHOD("get_data"), &AtomTerrain::get_data);
	ClassDB::bind_method(D_METHOD("set_layers", "layers"), &AtomTerrain::set_layers);
	ClassDB::bind_method(D_METHOD("get_layers"), &AtomTerrain::get_layers);
	ClassDB::bind_method(D_METHOD("set_layer_size", "size"), &AtomTerrain::set_layer_size);
	ClassDB::bind_method(D_METHOD("get_layer_size"), &AtomTerrain::get_layer_size);
	ClassDB::bind_method(D_METHOD("set_height_blending", "enabled"), &AtomTerrain::set_height_blending);
	ClassDB::bind_method(D_METHOD("is_height_blending"), &AtomTerrain::is_height_blending);
	ClassDB::bind_method(D_METHOD("set_color_on_layers", "enabled"), &AtomTerrain::set_color_on_layers);
	ClassDB::bind_method(D_METHOD("is_color_on_layers"), &AtomTerrain::is_color_on_layers);
	ClassDB::bind_method(D_METHOD("set_distance", "distance"), &AtomTerrain::set_distance);
	ClassDB::bind_method(D_METHOD("get_distance"), &AtomTerrain::get_distance);
	ClassDB::bind_method(D_METHOD("set_detail_distance", "distance"), &AtomTerrain::set_detail_distance);
	ClassDB::bind_method(D_METHOD("get_detail_distance"), &AtomTerrain::get_detail_distance);
	ClassDB::bind_method(D_METHOD("set_layer_distance", "distance"), &AtomTerrain::set_layer_distance);
	ClassDB::bind_method(D_METHOD("get_layer_distance"), &AtomTerrain::get_layer_distance);
	ClassDB::bind_method(D_METHOD("set_layer_fade", "distance"), &AtomTerrain::set_layer_fade);
	ClassDB::bind_method(D_METHOD("get_layer_fade"), &AtomTerrain::get_layer_fade);
	ClassDB::bind_method(D_METHOD("set_streaming_distance", "distance"), &AtomTerrain::set_streaming_distance);
	ClassDB::bind_method(D_METHOD("get_streaming_distance"), &AtomTerrain::get_streaming_distance);
	ClassDB::bind_method(D_METHOD("set_collision_enabled", "enabled"), &AtomTerrain::set_collision_enabled);
	ClassDB::bind_method(D_METHOD("is_collision_enabled"), &AtomTerrain::is_collision_enabled);
	ClassDB::bind_method(D_METHOD("set_collision_layer", "layer"), &AtomTerrain::set_collision_layer);
	ClassDB::bind_method(D_METHOD("get_collision_layer"), &AtomTerrain::get_collision_layer);
	ClassDB::bind_method(D_METHOD("set_collision_mask", "mask"), &AtomTerrain::set_collision_mask);
	ClassDB::bind_method(D_METHOD("get_collision_mask"), &AtomTerrain::get_collision_mask);
	ClassDB::bind_method(D_METHOD("set_physics_material", "material"), &AtomTerrain::set_physics_material);
	ClassDB::bind_method(D_METHOD("get_physics_material"), &AtomTerrain::get_physics_material);
	ClassDB::bind_method(D_METHOD("force_update"), &AtomTerrain::force_update);
	ClassDB::bind_method(D_METHOD("finish_loading"), &AtomTerrain::finish_loading);

	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "data", PROPERTY_HINT_RESOURCE_TYPE, "AtomTerrainData"), "set_data", "get_data");
	ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "layers", PROPERTY_HINT_ARRAY_TYPE, MAKE_RESOURCE_TYPE_HINT("Material")), "set_layers", "get_layers");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "layer_size", PROPERTY_HINT_RANGE, "0.1,64,0.01,or_greater,suffix:m"), "set_layer_size", "get_layer_size");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "height_blending"), "set_height_blending", "is_height_blending");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "color_on_layers"), "set_color_on_layers", "is_color_on_layers");
	ADD_GROUP("Distances", "");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "distance", PROPERTY_HINT_RANGE, "64,16384,1,or_greater,suffix:m"), "set_distance", "get_distance");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "detail_distance", PROPERTY_HINT_RANGE, "16,1024,1,or_greater,suffix:m"), "set_detail_distance", "get_detail_distance");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "layer_distance", PROPERTY_HINT_RANGE, "16,2048,1,or_greater,suffix:m"), "set_layer_distance", "get_layer_distance");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "layer_fade", PROPERTY_HINT_RANGE, "0,512,1,or_greater,suffix:m"), "set_layer_fade", "get_layer_fade");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "streaming_distance", PROPERTY_HINT_RANGE, "64,8192,1,or_greater,suffix:m"), "set_streaming_distance", "get_streaming_distance");
	ADD_GROUP("Collision", "collision_");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "collision_enabled"), "set_collision_enabled", "is_collision_enabled");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "collision_layer", PROPERTY_HINT_LAYERS_3D_PHYSICS), "set_collision_layer", "get_collision_layer");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "collision_mask", PROPERTY_HINT_LAYERS_3D_PHYSICS), "set_collision_mask", "get_collision_mask");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "physics_material", PROPERTY_HINT_RESOURCE_TYPE, "PhysicsMaterial"), "set_physics_material", "get_physics_material");
}

AtomTerrain::~AtomTerrain() {
	_connect_layers(false);
	for (KeyValue<Vector2i, Region> &E : regions) {
		E.value.body = nullptr; // The children are gone already.
		_free_region(E.value);
	}
}
