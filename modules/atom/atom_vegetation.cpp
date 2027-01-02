/**************************************************************************/
/*  atom_vegetation.cpp                                                   */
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

#include "atom_vegetation.h"

#include "renderer/atom_copy_ranges.h"

#include "core/config/engine.h"
#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/templates/hashfuncs.h"
#include "scene/resources/3d/world_3d.h"
#include "servers/physics_3d/physics_server_3d.h"
#include "servers/rendering/rendering_server.h"

static constexpr int FLOATS = 12; // Of one plant in a MultiMesh.
static constexpr uint32_t MAX_TASKS = 64;
// In each frame. Many squares have no plants, as the ground is not right for them; those take nearly no time.
static constexpr int MAX_STARTED = 8;
static constexpr int MAX_FINISHED = 6;
static constexpr int MAX_FINISHED_PLANTS = 4096; // Or one square with more.
// So many plants get or lose their objects in a frame, or one square with more. The others wait, unless that would leave a gap.
static constexpr int MAX_CHANGED_PLANTS = 768;
static constexpr uint32_t SIMPLE_TRIANGLES = 64; // Atom draws many copies of such a mesh as one object,
static constexpr int SIMPLE_WORK = 32; // which costs about as much as this many plants.
static constexpr int MAX_PER_CELL = 1 << 16;
static constexpr float MIN_CELL_SIZE = 8.0f;
// From this part of its distance on there are fewer and fewer plants of a kind.
static constexpr float FULL_DISTANCE = 0.5f;
static constexpr float FULL_DISTANCE_WITH_PICTURES = 0.8f; // As they cost little.
static constexpr int STEPS = 16; // In which the numbers change. The plants shrink one by one, so this cannot be seen.
static constexpr float MAX_CELLS = 24.0f; // On each side of the area around the camera, about.
// A screen that is 1080 pixels high, with a field of view of 75 degrees and some room for a larger one.
static constexpr float PICTURE_PIXELS = 1080.0f / (2.0f * 0.767f) * 1.5f;

static bool _has_pictures(const Ref<AtomPlant> &p_plant) {
	return p_plant->get_picture_distance() > 0.0f && p_plant->get_picture_distance() < p_plant->get_distance();
}

static int _divide_down(int p_value, int p_by) {
	return p_value >= 0 ? p_value / p_by : -((-p_value + p_by - 1) / p_by);
}

// The same numbers for the same place, whatever square it is made with.
struct PlaceRandom {
	uint32_t state;

	PlaceRandom(uint32_t p_seed, int p_x, int p_z) {
		state = hash_murmur3_one_32(uint32_t(p_z), hash_murmur3_one_32(uint32_t(p_x), hash_murmur3_one_32(p_seed)));
	}

	uint32_t next() { // PCG
		state = state * 747796405u + 2891336453u;
		const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
		return (word >> 22u) ^ word;
	}

	float get(float p_from, float p_to) { return p_from + (p_to - p_from) * (next() >> 8) / 16777216.0f; }
};

void AtomVegetation::Task::run() {
	struct Placed {
		Transform3D transform;
		float scale;
	};
	struct LargestFirst {
		bool operator()(const Placed &p_a, const Placed &p_b) const { return p_a.scale > p_b.scale; }
	};
	const double start_x = cell.x * cell_size;
	const double start_z = cell.y * cell_size;
	const float *height = heights.ptr();
	const uint8_t *mix = layers.ptr();
	const int last = points - 2;
	LocalVector<Placed> placed;

	// One more on each side, as every plant can be moved away from its place in the pattern.
	const int first_x = int(Math::floor(start_x / step)) - 1;
	const int first_z = int(Math::floor(start_z / step)) - 1;
	const int last_x = int(Math::ceil((start_x + cell_size) / step)) + 1;
	const int last_z = int(Math::ceil((start_z + cell_size) / step)) + 1;
	for (int pattern_z = first_z; pattern_z <= last_z; pattern_z++) {
		for (int pattern_x = first_x; pattern_x <= last_x; pattern_x++) {
			PlaceRandom random(seed, pattern_x, pattern_z);
			const double x = (pattern_x + random.get(-0.5f, 0.5f)) * step;
			const double z = (pattern_z + random.get(-0.5f, 0.5f)) * step;
			if (x < start_x || z < start_z || x >= start_x + cell_size || z >= start_z + cell_size) {
				continue;
			}
			const float point_x = float(x / spacing - first_point.x);
			const float point_z = float(z / spacing - first_point.y);
			const int column = CLAMP(int(point_x), 0, last);
			const int row = CLAMP(int(point_z), 0, last);
			const float right = CLAMP(point_x - column, 0.0f, 1.0f);
			const float down = CLAMP(point_z - row, 0.0f, 1.0f);
			const float *corner = height + row * points + column;
			const bool is_first = right + down <= 1.0f; // Of the two triangles.
			const float slope_x = is_first ? corner[1] - corner[0] : corner[points + 1] - corner[points];
			const float slope_z = is_first ? corner[points] - corner[0] : corner[points + 1] - corner[1];
			const float ground = is_first ? corner[0] + slope_x * right + slope_z * down : corner[points + 1] - slope_x * (1.0f - right) - slope_z * (1.0f - down);
			if (Math::is_nan(ground)) {
				continue;
			}
			const Vector3 normal = Vector3(-slope_x, spacing, -slope_z).normalized();
			const float chance = random.get(0.0f, 1.0f);
			bool is_allowed = !only_painted && ground >= min_height && ground <= max_height && normal.y >= min_up && normal.y <= max_up;
			if (is_allowed && !allowed_layers.is_empty()) {
				const uint8_t *point = mix + ((row + (down > 0.5f ? 1 : 0)) * points + column + (right > 0.5f ? 1 : 0)) * 3;
				float amount = 0.0f;
				for (const int layer : allowed_layers) {
					amount += (point[0] == layer ? 255 - point[2] : 0) + (point[1] == layer ? point[2] : 0);
				}
				// Fewer plants where the ground changes into another layer.
				is_allowed = chance * 255.0f < amount;
			}
			if (!paint.is_empty()) {
				const uint8_t *value = paint.ptr() + row * points + column;
				const float painted = Math::lerp(Math::lerp(float(value[0]), float(value[1]), right), Math::lerp(float(value[points]), float(value[points + 1]), right), down) - AtomTerrainRegion::PLANTS_BY_RULES;
				// Of its own, so that plants keep their places and sizes when something is painted elsewhere.
				const float paint_chance = PlaceRandom(seed + 2, pattern_x, pattern_z).get(0.0f, 1.0f);
				if (painted < 0.0f) {
					is_allowed = is_allowed && paint_chance < 1.0f + painted / AtomTerrainRegion::PLANTS_BY_RULES;
				} else if (painted > 0.0f) {
					is_allowed = is_allowed || paint_chance < painted / (255 - AtomTerrainRegion::PLANTS_BY_RULES);
				}
			}
			if (!is_allowed) {
				continue;
			}
			Basis basis = Basis(Vector3(0, 1, 0), random.get(0.0f, float(Math::TAU)));
			if (align_to_ground > 0.0f) {
				const Vector3 up = Vector3(0, 1, 0).lerp(normal, align_to_ground).normalized();
				if (up.y < 0.99999f) {
					basis = Basis(Quaternion(Vector3(0, 1, 0), up)) * basis;
				}
			}
			const float scale = random.get(min_scale, max_scale);
			placed.push_back({ Transform3D(basis.scaled(Vector3(scale, scale, scale)), Vector3(x, ground + height_offset * scale, z)), scale });
		}
	}

	// Small plants end before large ones, see AtomWindMesh and AtomPlantPicture, so the last ones can be left out in the distance.
	placed.sort_custom<LargestFirst>();

	buffer.resize(placed.size() * FLOATS);
	float *target = buffer.ptrw();
	origin = Vector3(start_x + cell_size * 0.5, placed.is_empty() ? 0.0 : placed[0].transform.origin.y, start_z + cell_size * 0.5);
	for (uint32_t i = 0; i < placed.size(); i++) {
		Transform3D &transform = placed[i].transform;
		transform.origin -= origin;
		const AABB box = transform.xform(mesh_bounds);
		if (i == 0) {
			bounds = box;
		} else {
			bounds.merge_with(box);
		}
		for (int row = 0; row < 3; row++) {
			for (int column = 0; column < 3; column++) {
				*target++ = transform.basis.rows[row][column];
			}
			*target++ = transform.origin[row];
		}
	}
}

void AtomVegetation::_connect_plants(bool p_connect) {
	const Callable changed = callable_mp(this, &AtomVegetation::_plants_changed);
	for (int i = 0; i < plants.size(); i++) {
		const Ref<AtomPlant> plant = plants[i];
		if (plant.is_null()) {
			continue;
		}
		// The same plant can be in the list more than once.
		if (p_connect && !plant->is_connected(CoreStringName(changed), changed)) {
			plant->connect_changed(changed);
		} else if (!p_connect && plant->is_connected(CoreStringName(changed), changed)) {
			plant->disconnect_changed(changed);
		}
	}
}

void AtomVegetation::_set_data(const Ref<AtomTerrainData> &p_data) {
	const Callable changed = callable_mp(this, &AtomVegetation::_plants_changed);
	const Callable region_changed = callable_mp(this, &AtomVegetation::_region_changed);
	const Callable painted = callable_mp(this, &AtomVegetation::_painted);
	if (data.is_valid()) {
		data->disconnect_changed(changed);
		data->disconnect(SNAME("region_changed"), region_changed);
		data->disconnect(SNAME("plants_changed"), painted);
	}
	data = p_data;
	if (data.is_valid()) {
		data->connect_changed(changed); // Another spacing or region size.
		data->connect(SNAME("region_changed"), region_changed);
		data->connect(SNAME("plants_changed"), painted);
	}
	plants_changed = true;
}

void AtomVegetation::_set_dirty(Field &r_field, const Vector2i &p_location, const Rect2i &p_points) {
	const int region_size = data->get_region_size();
	// The squares before these points use them too.
	const Rect2i points = Rect2i(p_location * region_size + p_points.position, p_points.size).grow(1);
	const int cell_points = region_size / r_field.cells_per_region;
	const Vector2i last_point = points.get_end() - Vector2i(1, 1);
	for (int z = _divide_down(points.position.y, cell_points); z <= _divide_down(last_point.y, cell_points); z++) {
		for (int x = _divide_down(points.position.x, cell_points); x <= _divide_down(last_point.x, cell_points); x++) {
			if (Cell *cell = r_field.cells.getptr(Vector2i(x, z))) {
				cell->is_dirty = true;
			}
		}
	}
}

void AtomVegetation::_region_changed(const Vector2i &p_location, const Rect2i &p_points) {
	for (Field &field : fields) {
		_set_dirty(field, p_location, p_points);
	}
}

void AtomVegetation::_painted(const StringName &p_paint_name, const Vector2i &p_location, const Rect2i &p_points) {
	for (uint32_t i = 0; i < fields.size(); i++) {
		const Ref<AtomPlant> plant = plants[i];
		if (plant.is_valid() && plant->get_paint_name() == p_paint_name) {
			_set_dirty(fields[i], p_location, p_points);
		}
	}
}

void AtomVegetation::_free_drawing(Drawing &r_drawing) {
	if (r_drawing.instance.is_valid()) {
		RenderingServer::get_singleton()->free_rid(r_drawing.instance);
		RenderingServer::get_singleton()->free_rid(r_drawing.multimesh);
		AtomCopyRanges::remove(r_drawing.multimesh);
	}
	r_drawing = Drawing();
}

void AtomVegetation::_free_cell(Cell &r_cell) {
	_free_drawing(r_cell.meshes);
	_free_drawing(r_cell.pictures);
	if (r_cell.body.is_valid()) {
		PhysicsServer3D::get_singleton()->free_rid(r_cell.body);
	}
	r_cell.body = RID();
	r_cell.count = 0;
}

// How much it takes to show or hide a square, in plants.
int AtomVegetation::_get_work(int p_plant, const Cell &p_cell, bool p_pictures) const {
	return p_pictures || fields[p_plant].is_simple ? MIN(p_cell.count, SIMPLE_WORK) : p_cell.count;
}

void AtomVegetation::_show(int p_plant, Cell &r_cell, bool p_pictures, int p_shown, bool p_can_wait) {
	Drawing &drawing = p_pictures ? r_cell.pictures : r_cell.meshes;
	if (drawing.shown == p_shown) {
		return;
	}
	if (p_shown == 0 || drawing.instance.is_null()) {
		if (p_can_wait && changed_plants >= MAX_CHANGED_PLANTS) {
			return;
		}
		changed_plants += _get_work(p_plant, r_cell, p_pictures);
	}
	if (p_shown == 0) {
		_free_drawing(drawing);
		return;
	}
	RenderingServer *server = RenderingServer::get_singleton();
	if (drawing.instance.is_null()) {
		const Ref<AtomPlant> plant = plants[p_plant];
		const Field &field = fields[p_plant];
		RID mesh = field.wind_mesh.is_valid() ? field.wind_mesh.get_mesh() : plant->get_mesh()->get_rid();
		RID material = plant->get_material().is_valid() && !field.wind_mesh.is_valid() ? plant->get_material()->get_rid() : RID();
		if (p_pictures) {
			mesh = field.picture.get_mesh();
			material = field.picture.get_material();
		}
		drawing.multimesh = server->multimesh_create();
		if (!p_pictures && _has_pictures(plant)) {
			AtomCopyRanges::set(drawing.multimesh, plant->get_picture_distance());
		}
		server->multimesh_allocate_data(drawing.multimesh, r_cell.count, RSE::MULTIMESH_TRANSFORM_3D);
		server->multimesh_set_mesh(drawing.multimesh, mesh);
		server->multimesh_set_buffer(drawing.multimesh, r_cell.buffer);
		server->multimesh_set_custom_aabb(drawing.multimesh, r_cell.bounds);
		server->multimesh_set_visible_instances(drawing.multimesh, p_shown);
		drawing.instance = server->instance_create2(drawing.multimesh, get_world_3d()->get_scenario());
		server->instance_set_transform(drawing.instance, Transform3D(Basis(), r_cell.origin));
		server->instance_attach_object_instance_id(drawing.instance, get_instance_id());
		server->instance_geometry_set_cast_shadows_setting(drawing.instance, plant->is_casting_shadow() ? RSE::SHADOW_CASTING_SETTING_ON : RSE::SHADOW_CASTING_SETTING_OFF);
		if (material.is_valid()) {
			server->instance_geometry_set_material_override(drawing.instance, material);
		}
		server->instance_set_visible(drawing.instance, is_visible_in_tree());
	} else {
		server->multimesh_set_visible_instances(drawing.multimesh, p_shown);
	}
	drawing.shown = p_shown;
}

void AtomVegetation::_clear() {
	for (Task *task : tasks) {
		WorkerThreadPool::get_singleton()->wait_for_task_completion(task->id);
		memdelete(task);
	}
	tasks.clear();
	for (Field &field : fields) {
		for (KeyValue<Vector2i, Cell> &E : field.cells) {
			_free_cell(E.value);
		}
	}
	fields.clear();
}

void AtomVegetation::_build_fields() {
	_clear();
	plants_changed = false;
	if (data.is_null()) {
		return;
	}
	const float region_width = data->get_region_size() * data->get_spacing();
	fields.resize(plants.size());
	for (uint32_t i = 0; i < fields.size(); i++) {
		const Ref<AtomPlant> plant = plants[i];
		if (plant.is_null()) {
			continue;
		}
		// Small enough to follow the camera, and large enough to have few of them.
		Field &field = fields[i];
		const float wanted = MAX(_has_pictures(plant) ? MAX(plant->get_picture_distance() * 0.25f, plant->get_distance() * 2.0f / MAX_CELLS) : plant->get_distance() * 0.25f, MIN_CELL_SIZE);
		while (region_width / (field.cells_per_region * 2) >= wanted && data->get_region_size() / (field.cells_per_region * 2) >= 4) {
			field.cells_per_region *= 2;
		}
		// Many plants in one square would take long to send.
		while (Math::pow(region_width / field.cells_per_region, 2.0f) * plant->get_density() > MAX_PER_CELL * 0.5f && data->get_region_size() / (field.cells_per_region * 2) >= 4) {
			field.cells_per_region *= 2;
		}
		field.cell_size = region_width / field.cells_per_region;
		if (plant->get_mesh().is_valid()) {
			uint32_t corners = 0;
			for (int j = 0; j < plant->get_mesh()->get_surface_count(); j++) {
				const int indices = plant->get_mesh()->surface_get_array_index_len(j);
				corners += indices > 0 ? indices : plant->get_mesh()->surface_get_array_len(j);
			}
			field.is_simple = corners <= SIMPLE_TRIANGLES * 3;
		}
		const bool has_pictures = _has_pictures(plant);
		if (plant->get_mesh().is_valid() && (!has_pictures || plant->get_wind_bend() > 0.0f || plant->get_wind_flutter() > 0.0f || plant->get_ground_light() > 0.0f)) {
			AtomWindMesh::Settings settings;
			settings.bend = plant->get_wind_bend();
			settings.flutter = plant->get_wind_flutter();
			settings.ground_light = plant->get_ground_light();
			settings.first_end = has_pictures ? 0.0f : plant->get_distance() * FULL_DISTANCE;
			settings.last_end = has_pictures ? 0.0f : plant->get_distance();
			settings.min_scale = plant->get_min_scale();
			settings.max_scale = plant->get_max_scale();
			field.wind_mesh.create(plant->get_mesh(), plant->get_material(), settings);
			field.wind_mesh.set_wind(wind);
		}
		if (plant->get_mesh().is_valid() && _has_pictures(plant)) {
			field.picture.create(plant->get_mesh(), plant->get_material(), plant->get_mesh()->get_aabb().size.length() * plant->get_max_scale() * PICTURE_PIXELS / plant->get_picture_distance());
		}
	}
}

AtomVegetation::Task *AtomVegetation::_create_task(int p_plant, const Vector2i &p_cell) const {
	const Ref<AtomPlant> plant = plants[p_plant];
	const Field &field = fields[p_plant];
	const int region_size = data->get_region_size();
	const int cell_points = region_size / field.cells_per_region;
	Task *task = memnew(Task);
	task->plant = p_plant;
	task->cell = p_cell;
	task->first_point = p_cell * cell_points;
	task->points = cell_points + 1;
	task->spacing = data->get_spacing();
	task->cell_size = double(cell_points) * data->get_spacing();
	task->step = 1.0 / Math::sqrt(double(plant->get_density()));
	task->seed = hash_murmur3_one_32(uint32_t(p_plant), uint32_t(plant->get_seed()));
	task->allowed_layers = plant->get_layers();
	task->only_painted = plant->is_only_painted();
	task->min_up = Math::cos(Math::deg_to_rad(plant->get_max_slope())) - 0.00001f;
	task->max_up = Math::cos(Math::deg_to_rad(plant->get_min_slope())) + 0.00001f;
	task->min_height = plant->get_min_height();
	task->max_height = plant->get_max_height();
	task->min_scale = plant->get_min_scale();
	task->max_scale = plant->get_max_scale();
	task->align_to_ground = plant->get_align_to_ground();
	task->height_offset = plant->get_height_offset();
	task->mesh_bounds = field.wind_mesh.is_valid() ? field.wind_mesh.get_bounds() : plant->get_mesh()->get_aabb();

	// A worker thread must not read the regions, as they can change.
	const Vector2i location = Vector2i(_divide_down(p_cell.x, field.cells_per_region), _divide_down(p_cell.y, field.cells_per_region));
	Ref<AtomTerrainRegion> regions[2][2];
	Ref<Image> painted[2][2];
	bool is_painted = false;
	for (int z = 0; z < 2; z++) {
		for (int x = 0; x < 2; x++) {
			const Ref<AtomTerrainRegion> region = data->get_region(location + Vector2i(x, z));
			regions[z][x] = region.is_valid() && region->has_size(region_size) ? region : Ref<AtomTerrainRegion>();
			if (regions[z][x].is_valid() && !plant->get_paint_name().is_empty()) {
				painted[z][x] = region->get_plant_image(plant->get_paint_name(), region_size);
				is_painted = is_painted || painted[z][x].is_valid();
			}
		}
	}
	const Vector2i start = task->first_point - location * region_size;
	task->heights.resize(task->points * task->points);
	task->layers.resize(task->points * task->points * 3);
	float *heights = task->heights.ptrw();
	uint8_t *layers = task->layers.ptrw();
	uint8_t *paint = nullptr;
	if (is_painted) {
		task->paint.resize(task->points * task->points);
		paint = task->paint.ptrw();
	}
	for (int z = 0; z < task->points; z++) {
		for (int x = 0; x < task->points; x++) {
			Vector2i point = start + Vector2i(x, z);
			int beside_x = point.x == region_size ? 1 : 0;
			int beside_z = point.y == region_size ? 1 : 0;
			if (regions[beside_z][beside_x].is_null()) {
				// The last triangles before the end of the ground are flat.
				point.x -= beside_x;
				point.y -= beside_z;
				beside_x = beside_z = 0;
			}
			const Ref<AtomTerrainRegion> &region = regions[beside_z][beside_x];
			const int index = (point.y % region_size) * region_size + point.x % region_size;
			const uint8_t *mix = region->get_layers()->ptr() + index * 4;
			*heights++ = mix[3] & AtomTerrainRegion::FLAG_HOLE ? float(Math::NaN) : reinterpret_cast<const float *>(region->get_heights()->ptr())[index];
			*layers++ = mix[0];
			*layers++ = mix[1];
			*layers++ = mix[2];
			if (paint) {
				const Ref<Image> &image = painted[beside_z][beside_x];
				*paint++ = image.is_valid() ? image->ptr()[index] : AtomTerrainRegion::PLANTS_BY_RULES;
			}
		}
	}
	return task;
}

void AtomVegetation::_finish_task(Task *p_task) {
	Cell *cell = fields[p_task->plant].cells.getptr(p_task->cell);
	if (!cell) {
		return; // The camera is far away by now.
	}
	_free_cell(*cell);
	cell->is_loading = false;
	cell->buffer = p_task->buffer;
	cell->origin = p_task->origin;
	cell->bounds = p_task->bounds;
	cell->count = p_task->buffer.size() / FLOATS;
}

void AtomVegetation::_update_body(const Ref<AtomPlant> &p_plant, Cell &r_cell, bool p_needed) {
	PhysicsServer3D *server = PhysicsServer3D::get_singleton();
	if (!p_needed || r_cell.count == 0) {
		if (r_cell.body.is_valid()) {
			server->free_rid(r_cell.body);
			r_cell.body = RID();
		}
		return;
	}
	if (r_cell.body.is_valid()) {
		return;
	}
	r_cell.body = server->body_create();
	server->body_set_mode(r_cell.body, PS3DE::BODY_MODE_STATIC);
	server->body_set_state(r_cell.body, PS3DE::BODY_STATE_TRANSFORM, Transform3D(Basis(), r_cell.origin));
	server->body_attach_object_instance_id(r_cell.body, get_instance_id());
	server->body_set_collision_layer(r_cell.body, collision_layer);
	server->body_set_collision_mask(r_cell.body, collision_mask);
	const float *values = r_cell.buffer.ptr();
	for (int i = 0; i < r_cell.count; i++, values += FLOATS) {
		const Transform3D transform = Transform3D(Basis(values[0], values[1], values[2], values[4], values[5], values[6], values[8], values[9], values[10]), Vector3(values[3], values[7], values[11]));
		server->body_add_shape(r_cell.body, p_plant->get_collision_shape()->get_rid(), transform * p_plant->get_collision_transform());
	}
	server->body_set_space(r_cell.body, get_world_3d()->get_space()); // Last, so that it takes all shapes at once.
}

void AtomVegetation::_update_cells(bool p_wait) {
	const AtomTerrain *terrain = is_inside_tree() ? _get_terrain() : nullptr;
	const Ref<AtomTerrainData> terrain_data = terrain ? terrain->get_data() : Ref<AtomTerrainData>();
	if (terrain_data != data) {
		_set_data(terrain_data);
	}
	if (plants_changed) {
		_build_fields();
	}
	Vector3 view;
	if (data.is_null() || !terrain->get_view_position(view)) {
		return;
	}
	WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
	int finished = 0;
	int finished_plants = 0;
	for (uint32_t i = 0; i < tasks.size();) {
		if (!p_wait && (finished == MAX_FINISHED || finished_plants >= MAX_FINISHED_PLANTS || !pool->is_task_completed(tasks[i]->id))) {
			i++;
			continue;
		}
		pool->wait_for_task_completion(tasks[i]->id);
		finished += tasks[i]->buffer.is_empty() ? 0 : 1;
		finished_plants += tasks[i]->buffer.size() / FLOATS;
		_finish_task(tasks[i]);
		memdelete(tasks[i]);
		tasks.remove_at(i);
	}

	changed_plants = 0;
	const Vector2 center = Vector2(view.x, view.z);
	struct Wanted {
		float distance;
		int plant;
		Vector2i cell;
		bool operator<(const Wanted &p_other) const { return distance < p_other.distance; }
	};
	LocalVector<Wanted> wanted;
	for (uint32_t i = 0; i < fields.size(); i++) {
		const Ref<AtomPlant> plant = plants[i];
		if (plant.is_null() || plant->get_mesh().is_null()) {
			continue;
		}
		Field &field = fields[i];
		const float size = field.cell_size;
		const float distance = plant->get_distance();
		const bool has_pictures = _has_pictures(plant);
		const bool were_pictures_ready = field.picture.get_material().is_valid();
		const bool are_pictures_ready = has_pictures && field.picture.update(p_wait);
		const float picture_distance = plant->get_picture_distance();
		const float full_distance = distance * (has_pictures ? FULL_DISTANCE_WITH_PICTURES : FULL_DISTANCE);
		if (are_pictures_ready && !were_pictures_ready) {
			field.picture.set_distances(picture_distance, full_distance, distance, plant->get_min_scale(), plant->get_max_scale(), field.wind_mesh.is_valid() ? field.wind_mesh.get_bounds() : plant->get_mesh()->get_aabb());
		}
		field.wind_mesh.set_viewer(view);
		field.picture.set_viewer(view);
		// How many plants have not ended yet. They are sorted by their size.
		const auto get_number = [&](const Cell &p_cell, float p_distance) {
			if (p_distance <= full_distance) {
				return p_cell.count;
			}
			if (p_distance >= distance) {
				return 0;
			}
			const float min_size = Math::lerp(plant->get_min_scale(), plant->get_max_scale(), (p_distance - full_distance) / (distance - full_distance)) * 0.9999f;
			int first = 0;
			int last = p_cell.count;
			while (first < last) {
				const int middle = (first + last) / 2;
				const float *values = p_cell.buffer.ptr() + middle * FLOATS;
				if (Vector3(values[1], values[5], values[9]).length() >= min_size) {
					first = middle + 1;
				} else {
					last = middle;
				}
			}
			return int(Math::ceil(float(first) / p_cell.count * STEPS) / STEPS * p_cell.count);
		};
		const auto get_distance = [&](const Vector2i &p_cell) {
			return center.distance_to(center.clamp(Vector2(p_cell) * size, Vector2(p_cell + Vector2i(1, 1)) * size));
		};

		LocalVector<Vector2i> gone;
		for (KeyValue<Vector2i, Cell> &E : field.cells) {
			const float cell_distance = get_distance(E.key);
			const Vector2i location = Vector2i(_divide_down(E.key.x, field.cells_per_region), _divide_down(E.key.y, field.cells_per_region));
			const bool is_ground_gone = data->get_region(location).is_null();
			if (cell_distance > distance + size * 0.5f || is_ground_gone) {
				if (!p_wait && !is_ground_gone && changed_plants >= MAX_CHANGED_PLANTS) {
					continue;
				}
				changed_plants += (E.value.meshes.instance.is_valid() ? _get_work(i, E.value, false) : 0) + (E.value.pictures.instance.is_valid() ? _get_work(i, E.value, true) : 0);
				_free_cell(E.value);
				gone.push_back(E.key);
				continue;
			}
			Cell &cell = E.value;
			if (cell.count == 0) {
				continue;
			}
			const int shown = get_number(cell, cell_distance);
			// A little earlier than needed, so that there is time to spread them over several frames. Atom does not draw them yet.
			const float mesh_distance = cell_distance - size * (cell.meshes.instance.is_valid() ? 0.5f : 0.25f);
			_show(i, cell, false, !has_pictures || mesh_distance < picture_distance ? shown : 0, !p_wait && !(has_pictures && cell_distance < picture_distance));
			const Vector2 farthest = (center - (Vector2(E.key) + Vector2(0.5, 0.5)) * size).abs() + Vector2(0.5, 0.5) * size;
			const float height = view.y - cell.origin.y;
			const bool has_far_plants = farthest.length_squared() + height * height > picture_distance * picture_distance * AtomPlantPicture::START * AtomPlantPicture::START * 0.9f;
			_show(i, cell, true, are_pictures_ready && has_far_plants ? shown : 0, !p_wait);
			if (plant->get_collision_shape().is_valid()) {
				// Never where some of the plants are left out.
				const float reach = MIN(plant->get_collision_distance(), full_distance);
				_update_body(plant, cell, cell_distance <= (cell.body.is_valid() ? reach + size * 0.25f : reach));
			}
		}
		for (const Vector2i &cell : gone) {
			field.cells.erase(cell);
		}

		const Vector2i first = Vector2i(((center - Vector2(distance, distance)) / size).floor());
		const Vector2i last = Vector2i(((center + Vector2(distance, distance)) / size).floor());
		for (int z = first.y; z <= last.y; z++) {
			for (int x = first.x; x <= last.x; x++) {
				const Vector2i location = Vector2i(x, z);
				const Cell *cell = field.cells.getptr(location);
				if (cell && (cell->is_loading || !cell->is_dirty)) {
					continue;
				}
				const float cell_distance = get_distance(location);
				if (cell_distance <= distance) {
					wanted.push_back({ cell_distance / distance, int(i), location });
				}
			}
		}
	}

	wanted.sort();
	int started = 0;
	for (const Wanted &next : wanted) {
		if (!p_wait && (started == MAX_STARTED || tasks.size() >= MAX_TASKS)) {
			break;
		}
		Field &field = fields[next.plant];
		const Ref<AtomTerrainRegion> region = data->get_region(Vector2i(_divide_down(next.cell.x, field.cells_per_region), _divide_down(next.cell.y, field.cells_per_region)));
		if (region.is_null() || !region->has_size(data->get_region_size())) {
			continue;
		}
		Cell &cell = field.cells[next.cell];
		cell.is_loading = true;
		cell.is_dirty = false;
		started++;
		Task *task = _create_task(next.plant, next.cell);
		tasks.push_back(task);
		task->id = pool->add_native_task(&AtomVegetation::_run_task, task, false, "Atom vegetation");
	}
}

void AtomVegetation::_update_visibility() {
	const bool is_visible = is_visible_in_tree();
	for (Field &field : fields) {
		for (KeyValue<Vector2i, Cell> &E : field.cells) {
			for (const Drawing *drawing : { &E.value.meshes, &E.value.pictures }) {
				if (drawing->instance.is_valid()) {
					RenderingServer::get_singleton()->instance_set_visible(drawing->instance, is_visible);
				}
			}
		}
	}
}

// Materials do not tell when only a color or another number changes.
void AtomVegetation::_update_materials() {
	for (Field &field : fields) {
		if (!field.wind_mesh.update_materials() || field.picture.is_outdated()) {
			plants_changed = true;
		}
	}
}

void AtomVegetation::force_update() {
	ERR_FAIL_COND(!is_inside_tree());
	_update_materials();
	_update_cells(true); // Starts everything that is needed,
	_update_cells(true); // waits for it,
	_update_cells(true); // and shows it.
}

int AtomVegetation::get_loaded_count() const {
	int count = 0;
	for (const Field &field : fields) {
		for (const KeyValue<Vector2i, Cell> &E : field.cells) {
			count += E.value.count;
		}
	}
	return count;
}

int AtomVegetation::get_visible_count() const {
	int count = 0;
	for (const Field &field : fields) {
		for (const KeyValue<Vector2i, Cell> &E : field.cells) {
			count += MAX(E.value.meshes.shown, E.value.pictures.shown); // Where both are there, a plant shows one of them.
		}
	}
	return count;
}

TypedArray<Transform3D> AtomVegetation::get_plant_transforms(int p_plant, const Rect2 &p_area) const {
	TypedArray<Transform3D> result;
	ERR_FAIL_INDEX_V(p_plant, plants.size(), result);
	if (uint32_t(p_plant) >= fields.size()) {
		return result;
	}
	const Field &field = fields[p_plant];
	for (const KeyValue<Vector2i, Cell> &E : field.cells) {
		if (!Rect2(Vector2(E.key) * field.cell_size, Vector2(field.cell_size, field.cell_size)).intersects(p_area, true)) {
			continue;
		}
		const float *values = E.value.buffer.ptr();
		for (int i = 0; i < E.value.count; i++, values += FLOATS) {
			const Vector3 position = Vector3(values[3], values[7], values[11]) + E.value.origin;
			if (p_area.has_point(Vector2(position.x, position.z))) {
				result.push_back(Transform3D(Basis(values[0], values[1], values[2], values[4], values[5], values[6], values[8], values[9], values[10]), position));
			}
		}
	}
	return result;
}

void AtomVegetation::_notification(int p_what) {
	switch (p_what) {
		case NOTIFICATION_ENTER_WORLD: {
			plants_changed = true;
			set_process_internal(true);
		} break;
		case NOTIFICATION_INTERNAL_PROCESS: {
			constexpr uint64_t MATERIAL_INTERVAL = 30;
			if (Engine::get_singleton()->is_editor_hint() && Engine::get_singleton()->get_process_frames() % MATERIAL_INTERVAL == 0) {
				_update_materials();
			}
			_update_cells(false);
		} break;
		case NOTIFICATION_EXIT_WORLD: {
			set_process_internal(false);
			_clear();
			_set_data(Ref<AtomTerrainData>());
		} break;
		case NOTIFICATION_VISIBILITY_CHANGED: {
			if (is_inside_tree()) {
				_update_visibility();
			}
		} break;
		case NOTIFICATION_PARENTED:
		case NOTIFICATION_UNPARENTED: {
			update_configuration_warnings();
		} break;
	}
}

void AtomVegetation::set_plants(const TypedArray<AtomPlant> &p_plants) {
	_connect_plants(false);
	plants = p_plants;
	_connect_plants(true);
	_clear(); // The fields belong to the former list.
	plants_changed = true;
	update_configuration_warnings();
}

void AtomVegetation::set_wind(const Vector3 &p_wind) {
	ERR_FAIL_COND(!p_wind.is_finite());
	wind = p_wind.limit_length(AtomWindMesh::MAX_WIND);
	for (Field &field : fields) {
		field.wind_mesh.set_wind(wind);
	}
}

void AtomVegetation::set_collision_layer(uint32_t p_layer) {
	collision_layer = p_layer;
	plants_changed = true;
}

void AtomVegetation::set_collision_mask(uint32_t p_mask) {
	collision_mask = p_mask;
	plants_changed = true;
}

PackedStringArray AtomVegetation::get_configuration_warnings() const {
	PackedStringArray warnings = Node3D::get_configuration_warnings();
	if (!_get_terrain()) {
		warnings.push_back(RTR("Plants grow on an AtomTerrain. Make this node a child of one."));
	}
	for (int i = 0; i < plants.size(); i++) {
		const Ref<AtomPlant> plant = plants[i];
		if (plant.is_null() || plant->get_mesh().is_null()) {
			warnings.push_back(vformat(RTR("Plant %d has no mesh."), i));
			continue;
		}
		for (int j = 0; _has_pictures(plant) && j < plant->get_mesh()->get_surface_count(); j++) {
			const Ref<Material> material = plant->get_material().is_valid() ? plant->get_material() : plant->get_mesh()->surface_get_material(j);
			if (!AtomPlantPicture::can_show(material) && !material->has_meta("pxtgi_albedo")) {
				warnings.push_back(vformat(RTR("Plant %d is gray far away, as the color of its ShaderMaterial is not known. Give the material a color as metadata named \"pxtgi_albedo\"."), i));
				break;
			}
		}
		if (plant->get_wind_bend() == 0.0f && plant->get_wind_flutter() == 0.0f && plant->get_ground_light() == 0.0f) {
			continue;
		}
		for (int j = 0; j < plant->get_mesh()->get_surface_count(); j++) {
			if (!AtomWindMesh::can_bend(plant->get_material().is_valid() ? plant->get_material() : plant->get_mesh()->surface_get_material(j))) {
				warnings.push_back(vformat(RTR("Plant %d does not use its wind and ground light everywhere, as only a StandardMaterial3D and an ORMMaterial3D can do so."), i));
				break;
			}
		}
	}
	return warnings;
}

void AtomVegetation::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_plants", "plants"), &AtomVegetation::set_plants);
	ClassDB::bind_method(D_METHOD("get_plants"), &AtomVegetation::get_plants);
	ClassDB::bind_method(D_METHOD("set_wind", "wind"), &AtomVegetation::set_wind);
	ClassDB::bind_method(D_METHOD("get_wind"), &AtomVegetation::get_wind);
	ClassDB::bind_method(D_METHOD("set_collision_layer", "layer"), &AtomVegetation::set_collision_layer);
	ClassDB::bind_method(D_METHOD("get_collision_layer"), &AtomVegetation::get_collision_layer);
	ClassDB::bind_method(D_METHOD("set_collision_mask", "mask"), &AtomVegetation::set_collision_mask);
	ClassDB::bind_method(D_METHOD("get_collision_mask"), &AtomVegetation::get_collision_mask);
	ClassDB::bind_method(D_METHOD("get_loaded_count"), &AtomVegetation::get_loaded_count);
	ClassDB::bind_method(D_METHOD("get_visible_count"), &AtomVegetation::get_visible_count);
	ClassDB::bind_method(D_METHOD("get_plant_transforms", "plant", "area"), &AtomVegetation::get_plant_transforms);
	ClassDB::bind_method(D_METHOD("force_update"), &AtomVegetation::force_update);

	ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "plants", PROPERTY_HINT_ARRAY_TYPE, MAKE_RESOURCE_TYPE_HINT("AtomPlant")), "set_plants", "get_plants");
	ADD_PROPERTY(PropertyInfo(Variant::VECTOR3, "wind", PROPERTY_HINT_NONE, "suffix:m/s"), "set_wind", "get_wind");
	ADD_GROUP("Collision", "collision_");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "collision_layer", PROPERTY_HINT_LAYERS_3D_PHYSICS), "set_collision_layer", "get_collision_layer");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "collision_mask", PROPERTY_HINT_LAYERS_3D_PHYSICS), "set_collision_mask", "get_collision_mask");
}

AtomVegetation::~AtomVegetation() {
	_clear();
	_connect_plants(false);
}
