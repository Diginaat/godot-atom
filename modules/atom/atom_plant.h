/**************************************************************************/
/*  atom_plant.h                                                          */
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

#include "core/io/resource.h"
#include "scene/resources/3d/shape_3d.h"
#include "scene/resources/material.h"
#include "scene/resources/mesh.h"

// One kind of plant (or stone) for an AtomVegetation, with rules for where it grows. The rules are those of O3DE's
// Vegetation gem.
class AtomPlant : public Resource {
	GDCLASS(AtomPlant, Resource);

	Ref<Mesh> mesh;
	Ref<Material> material;
	float density = 0.1;
	float distance = 128.0;
	float picture_distance = 0.0;
	int seed = 0;
	bool cast_shadow = true;

	StringName paint_name;
	bool only_painted = false;
	PackedInt32Array layers;
	float min_slope = 0.0;
	float max_slope = 35.0;
	float min_height = -10000.0;
	float max_height = 10000.0;

	float min_scale = 0.8;
	float max_scale = 1.2;
	float align_to_ground = 0.0;
	float height_offset = 0.0;

	float ground_light = 0.0;
	float wind_bend = 0.0;
	float wind_flutter = 0.0;

	Ref<Shape3D> collision_shape;
	Transform3D collision_transform;
	float collision_distance = 48.0;

	void _resource_changed() { emit_changed(); }

protected:
	static void _bind_methods();

public:
	void set_mesh(const Ref<Mesh> &p_mesh);
	Ref<Mesh> get_mesh() const { return mesh; }
	void set_material(const Ref<Material> &p_material);
	Ref<Material> get_material() const { return material; }
	void set_density(float p_density);
	float get_density() const { return density; }
	void set_picture_distance(float p_distance);
	float get_picture_distance() const { return picture_distance; }
	void set_distance(float p_distance);
	float get_distance() const { return distance; }
	void set_seed(int p_seed);
	int get_seed() const { return seed; }
	void set_cast_shadow(bool p_enabled);
	bool is_casting_shadow() const { return cast_shadow; }
	// For AtomTerrainData::paint_plants(). Plants with the same name are painted together.
	void set_paint_name(const StringName &p_name);
	StringName get_paint_name() const { return paint_name; }
	void set_only_painted(bool p_enabled);
	bool is_only_painted() const { return only_painted; }
	void set_layers(const PackedInt32Array &p_layers);
	PackedInt32Array get_layers() const { return layers; }
	void set_min_slope(float p_degrees);
	float get_min_slope() const { return min_slope; }
	void set_max_slope(float p_degrees);
	float get_max_slope() const { return max_slope; }
	void set_min_height(float p_height);
	float get_min_height() const { return min_height; }
	void set_max_height(float p_height);
	float get_max_height() const { return max_height; }
	void set_min_scale(float p_scale);
	float get_min_scale() const { return min_scale; }
	void set_max_scale(float p_scale);
	float get_max_scale() const { return max_scale; }
	void set_align_to_ground(float p_amount);
	float get_align_to_ground() const { return align_to_ground; }
	void set_height_offset(float p_offset);
	float get_height_offset() const { return height_offset; }
	void set_ground_light(float p_amount);
	float get_ground_light() const { return ground_light; }
	void set_wind_bend(float p_amount);
	float get_wind_bend() const { return wind_bend; }
	void set_wind_flutter(float p_distance);
	float get_wind_flutter() const { return wind_flutter; }
	void set_collision_shape(const Ref<Shape3D> &p_shape);
	Ref<Shape3D> get_collision_shape() const { return collision_shape; }
	void set_collision_transform(const Transform3D &p_transform);
	Transform3D get_collision_transform() const { return collision_transform; }
	void set_collision_distance(float p_distance);
	float get_collision_distance() const { return collision_distance; }
};
