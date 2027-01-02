/**************************************************************************/
/*  atom_terrain.h                                                        */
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

#include "atom_terrain_data.h"

#include "core/variant/typed_array.h"
#include "scene/3d/node_3d.h"
#include "scene/resources/material.h"
#include "scene/resources/physics_material.h"

class CollisionShape3D;
class HeightMapShape3D;
class StaticBody3D;

// Shows an AtomTerrainData with Atom's own terrain renderer, and as plain meshes in the other renderers.
// It always lies at the origin of the world.
class AtomTerrain : public Node3D {
	GDCLASS(AtomTerrain, Node3D);

	struct Region {
		Vector2 height_range;
		Color average_color; // Linear.
		RID color; // Made from the layers. Not used when the region has a color texture of its own.
		StaticBody3D *body = nullptr;
		CollisionShape3D *shape_node = nullptr;
		Ref<HeightMapShape3D> shape;
		// Only for other renderers.
		RID mesh;
		RID instance;
		RID material;
	};

	Ref<AtomTerrainData> data;
	TypedArray<Material> layers;
	float layer_size = 4.0;
	bool height_blending = true;
	bool color_on_layers = false;
	float distance = 4096.0;
	float detail_distance = 128.0;
	float layer_distance = 512.0;
	float layer_fade = 64.0;
	float streaming_distance = 1024.0;
	bool collision_enabled = true;
	uint32_t collision_layer = 1;
	uint32_t collision_mask = 1;
	Ref<PhysicsMaterial> physics_material;

	HashMap<Vector2i, Region> regions;
	HashMap<Vector2i, Rect2i> changed_regions; // Since the last update.
	LocalVector<Color> layer_colors; // Linear.
	LocalVector<Ref<Material>> converted_layers; // Atom shows these instead of the layers that it cannot read.
#ifdef TOOLS_ENABLED
	uint32_t layers_hash = 0;
	uint32_t _hash_layers() const;
#endif
	Vector2 height_range = Vector2(0.0, 64.0); // What Atom has now. Never empty, also without regions.
	bool all_changed = true;
	bool settings_changed = true;
	bool layers_changed = true;
	bool is_update_queued = false;

	HashSet<Vector2i> loading_regions;
	HashSet<Vector2i> failed_regions;
	// Regions of which the last triangles still have to be joined to a region that was loaded after them, and since when.
	HashMap<Vector2i, uint64_t> waiting_edges;
	enum StreamStep {
		STREAM_NONE,
		STREAM_LOADING,
		STREAM_UNLOADING,
	};
	StreamStep stream_step = STREAM_NONE;
	void _take_region(const Vector2i &p_location);
	void _stream_regions();
	void _drop_loading_regions();

	void _queue_update();
	void _settings_changed();
	void _data_changed();
	void _region_changed(const Vector2i &p_location, const Rect2i &p_points);
	void _layer_changed();
	void _connect_layers(bool p_connect);

	void _update();
	bool _update_layer_colors();
	bool _update_height_range();
	void _update_color(Region &r_region, const Ref<AtomTerrainRegion> &p_source);
	void _update_collision(const Vector2i &p_location, Region &r_region);
	void _update_body(Region &r_region);
	void _update_bodies();
	void _update_mesh(const Vector2i &p_location, Region &r_region);
	void _update_visibility();
	void _free_region(Region &r_region);

	static bool _is_atom();
	static bool _has_meshes();

protected:
	static void _bind_methods();
	void _notification(int p_what);
	void _validate_property(PropertyInfo &p_property) const;

public:
	void set_data(const Ref<AtomTerrainData> &p_data);
	Ref<AtomTerrainData> get_data() const { return data; }
	void set_layers(const TypedArray<Material> &p_layers);
	TypedArray<Material> get_layers() const { return layers; }
	void set_layer_size(float p_size);
	float get_layer_size() const { return layer_size; }
	void set_height_blending(bool p_enabled);
	bool is_height_blending() const { return height_blending; }
	void set_color_on_layers(bool p_enabled);
	bool is_color_on_layers() const { return color_on_layers; }
	void set_distance(float p_distance);
	float get_distance() const { return distance; }
	void set_detail_distance(float p_distance);
	float get_detail_distance() const { return detail_distance; }
	void set_layer_distance(float p_distance);
	float get_layer_distance() const { return layer_distance; }
	void set_layer_fade(float p_fade);
	float get_layer_fade() const { return layer_fade; }
	void set_streaming_distance(float p_distance);
	float get_streaming_distance() const { return streaming_distance; }
	void set_collision_enabled(bool p_enabled);
	bool is_collision_enabled() const { return collision_enabled; }
	void set_collision_layer(uint32_t p_layer);
	uint32_t get_collision_layer() const { return collision_layer; }
	void set_collision_mask(uint32_t p_mask);
	uint32_t get_collision_mask() const { return collision_mask; }
	void set_physics_material(const Ref<PhysicsMaterial> &p_material);
	Ref<PhysicsMaterial> get_physics_material() const { return physics_material; }

	// Of the camera that the terrain is loaded around. In the editor that is the one of the 3D view.
	bool get_view_position(Vector3 &r_position) const;

	// Changes of the data show up by themselves in the next frame. This does it now, for example for a ray cast.
	// It also reads the colors of the layers again, as not every material tells that it changed.
	void force_update();
	void finish_loading();

	virtual PackedStringArray get_configuration_warnings() const override;

	static void free_shader();

	~AtomTerrain();
};
