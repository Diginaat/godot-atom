/**************************************************************************/
/*  atom_vegetation.h                                                     */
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

#include "atom_plant.h"
#include "atom_plant_picture.h"
#include "atom_terrain.h"
#include "atom_wind_mesh.h"

#include "core/object/worker_thread_pool.h"

// Lets plants grow on the AtomTerrain that is its parent, around the camera. The same place always has the same plants.
class AtomVegetation : public Node3D {
	GDCLASS(AtomVegetation, Node3D);

	// What a worker thread needs to place the plants of one square, and what it makes of it.
	struct Task {
		int plant = 0;
		Vector2i cell;
		WorkerThreadPool::TaskID id = WorkerThreadPool::INVALID_TASK_ID;

		// The points of the ground in the square, with one row and column more.
		Vector2i first_point;
		int points = 0; // On each side.
		float spacing = 1.0;
		Vector<float> heights; // NaN in a hole.
		Vector<uint8_t> layers; // The first one, the second one, how much there is of the second one.
		Vector<uint8_t> paint; // See AtomTerrainRegion::PLANTS_BY_RULES. Empty when nothing is painted.
		bool only_painted = false;

		double cell_size = 0.0;
		double step = 0.0; // The average distance between two plants.
		uint32_t seed = 0;
		PackedInt32Array allowed_layers;
		float min_up = 0.0; // Of the direction of the ground.
		float max_up = 0.0;
		float min_height = 0.0;
		float max_height = 0.0;
		float min_scale = 0.0;
		float max_scale = 0.0;
		float align_to_ground = 0.0;
		float height_offset = 0.0;
		AABB mesh_bounds;

		Vector<float> buffer; // For a MultiMesh, relative to the origin, with the largest plants first.
		Vector3 origin;
		AABB bounds;

		void run();
	};

	// What is drawn of the plants of one square. Nothing of it is there when none are shown.
	struct Drawing {
		RID multimesh;
		RID instance;
		int shown = 0;
	};

	struct Cell {
		Drawing meshes;
		Drawing pictures; // Where both are there, Atom and the shaders show one of them for each plant.
		RID body; // Only near the camera.
		AABB bounds;
		Vector<float> buffer;
		Vector3 origin;
		int count = 0;
		bool is_loading = false;
		bool is_dirty = true;
	};

	struct Field {
		HashMap<Vector2i, Cell> cells; // Also the ones without plants.
		int cells_per_region = 1; // On each side.
		float cell_size = 0.0;
		bool is_simple = false; // The mesh has so few triangles that a whole square is drawn as one.
		AtomWindMesh wind_mesh; // Not for plants with a ShaderMaterial or an AtomMaterial, and with pictures only when it is needed.
		AtomPlantPicture picture; // Only for plants with a picture distance.
	};

	TypedArray<AtomPlant> plants;
	Vector3 wind = Vector3(4, 0, 2);
	uint32_t collision_layer = 1;
	uint32_t collision_mask = 1;

	LocalVector<Field> fields; // One for each plant.
	LocalVector<Task *> tasks;
	Ref<AtomTerrainData> data; // That the fields are made from.
	bool plants_changed = true;
	int changed_plants = 0; // In this frame, see MAX_CHANGED_PLANTS.

	AtomTerrain *_get_terrain() const { return Object::cast_to<AtomTerrain>(get_parent()); }
	void _plants_changed() { plants_changed = true; }
	void _connect_plants(bool p_connect);
	void _set_data(const Ref<AtomTerrainData> &p_data);
	void _set_dirty(Field &r_field, const Vector2i &p_location, const Rect2i &p_points);
	void _region_changed(const Vector2i &p_location, const Rect2i &p_points);
	void _painted(const StringName &p_paint_name, const Vector2i &p_location, const Rect2i &p_points);

	void _clear();
	void _build_fields();
	void _update_cells(bool p_wait);
	Task *_create_task(int p_plant, const Vector2i &p_cell) const;
	void _finish_task(Task *p_task);
	static void _free_drawing(Drawing &r_drawing);
	void _free_cell(Cell &r_cell);
	int _get_work(int p_plant, const Cell &p_cell, bool p_pictures) const;
	void _show(int p_plant, Cell &r_cell, bool p_pictures, int p_shown, bool p_can_wait);
	void _update_body(const Ref<AtomPlant> &p_plant, Cell &r_cell, bool p_needed);
	void _update_visibility();
	void _update_materials();
	static void _run_task(void *p_task) { static_cast<Task *>(p_task)->run(); }

protected:
	static void _bind_methods();
	void _notification(int p_what);

public:
	void set_plants(const TypedArray<AtomPlant> &p_plants);
	TypedArray<AtomPlant> get_plants() const { return plants; }
	void set_wind(const Vector3 &p_wind);
	Vector3 get_wind() const { return wind; }
	void set_collision_layer(uint32_t p_layer);
	uint32_t get_collision_layer() const { return collision_layer; }
	void set_collision_mask(uint32_t p_mask);
	uint32_t get_collision_mask() const { return collision_mask; }

	int get_loaded_count() const;
	int get_visible_count() const;
	TypedArray<Transform3D> get_plant_transforms(int p_plant, const Rect2 &p_area) const;
	void force_update();

	virtual PackedStringArray get_configuration_warnings() const override;

	~AtomVegetation();
};
