/**************************************************************************/
/*  atom_plant.cpp                                                        */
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

#include "atom_plant.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"

void AtomPlant::set_mesh(const Ref<Mesh> &p_mesh) {
	if (mesh == p_mesh) {
		return;
	}
	const Callable changed = callable_mp(this, &AtomPlant::_resource_changed);
	if (mesh.is_valid()) {
		mesh->disconnect_changed(changed);
	}
	mesh = p_mesh;
	if (mesh.is_valid()) {
		mesh->connect_changed(changed);
	}
	emit_changed();
}

void AtomPlant::set_material(const Ref<Material> &p_material) {
	material = p_material;
	emit_changed();
}

void AtomPlant::set_density(float p_density) {
	density = CLAMP(p_density, 0.00001f, 100.0f);
	emit_changed();
}

void AtomPlant::set_distance(float p_distance) {
	distance = MAX(p_distance, 1.0f);
	emit_changed();
}

void AtomPlant::set_picture_distance(float p_distance) {
	picture_distance = MAX(p_distance, 0.0f);
	emit_changed();
}

void AtomPlant::set_seed(int p_seed) {
	seed = p_seed;
	emit_changed();
}

void AtomPlant::set_cast_shadow(bool p_enabled) {
	cast_shadow = p_enabled;
	emit_changed();
}

void AtomPlant::set_paint_name(const StringName &p_name) {
	paint_name = p_name;
	emit_changed();
}

void AtomPlant::set_only_painted(bool p_enabled) {
	only_painted = p_enabled;
	emit_changed();
}

void AtomPlant::set_layers(const PackedInt32Array &p_layers) {
	layers = p_layers;
	emit_changed();
}

void AtomPlant::set_min_slope(float p_degrees) {
	min_slope = CLAMP(p_degrees, 0.0f, 90.0f);
	emit_changed();
}

void AtomPlant::set_max_slope(float p_degrees) {
	max_slope = CLAMP(p_degrees, 0.0f, 90.0f);
	emit_changed();
}

void AtomPlant::set_min_height(float p_height) {
	min_height = p_height;
	emit_changed();
}

void AtomPlant::set_max_height(float p_height) {
	max_height = p_height;
	emit_changed();
}

void AtomPlant::set_min_scale(float p_scale) {
	min_scale = MAX(p_scale, 0.001f);
	emit_changed();
}

void AtomPlant::set_max_scale(float p_scale) {
	max_scale = MAX(p_scale, 0.001f);
	emit_changed();
}

void AtomPlant::set_align_to_ground(float p_amount) {
	align_to_ground = CLAMP(p_amount, 0.0f, 1.0f);
	emit_changed();
}

void AtomPlant::set_height_offset(float p_offset) {
	height_offset = p_offset;
	emit_changed();
}

void AtomPlant::set_ground_light(float p_amount) {
	ground_light = CLAMP(p_amount, 0.0f, 1.0f);
	emit_changed();
}

void AtomPlant::set_wind_bend(float p_amount) {
	wind_bend = CLAMP(p_amount, 0.0f, 1.0f);
	emit_changed();
}

void AtomPlant::set_wind_flutter(float p_distance) {
	wind_flutter = CLAMP(p_distance, 0.0f, 1.0f);
	emit_changed();
}

void AtomPlant::set_collision_shape(const Ref<Shape3D> &p_shape) {
	collision_shape = p_shape;
	emit_changed();
}

void AtomPlant::set_collision_transform(const Transform3D &p_transform) {
	collision_transform = p_transform;
	emit_changed();
}

void AtomPlant::set_collision_distance(float p_distance) {
	collision_distance = MAX(p_distance, 0.0f);
	emit_changed();
}

void AtomPlant::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_mesh", "mesh"), &AtomPlant::set_mesh);
	ClassDB::bind_method(D_METHOD("get_mesh"), &AtomPlant::get_mesh);
	ClassDB::bind_method(D_METHOD("set_material", "material"), &AtomPlant::set_material);
	ClassDB::bind_method(D_METHOD("get_material"), &AtomPlant::get_material);
	ClassDB::bind_method(D_METHOD("set_density", "density"), &AtomPlant::set_density);
	ClassDB::bind_method(D_METHOD("get_density"), &AtomPlant::get_density);
	ClassDB::bind_method(D_METHOD("set_distance", "distance"), &AtomPlant::set_distance);
	ClassDB::bind_method(D_METHOD("get_distance"), &AtomPlant::get_distance);
	ClassDB::bind_method(D_METHOD("set_picture_distance", "distance"), &AtomPlant::set_picture_distance);
	ClassDB::bind_method(D_METHOD("get_picture_distance"), &AtomPlant::get_picture_distance);
	ClassDB::bind_method(D_METHOD("set_seed", "seed"), &AtomPlant::set_seed);
	ClassDB::bind_method(D_METHOD("get_seed"), &AtomPlant::get_seed);
	ClassDB::bind_method(D_METHOD("set_cast_shadow", "enabled"), &AtomPlant::set_cast_shadow);
	ClassDB::bind_method(D_METHOD("is_casting_shadow"), &AtomPlant::is_casting_shadow);
	ClassDB::bind_method(D_METHOD("set_paint_name", "name"), &AtomPlant::set_paint_name);
	ClassDB::bind_method(D_METHOD("get_paint_name"), &AtomPlant::get_paint_name);
	ClassDB::bind_method(D_METHOD("set_only_painted", "enabled"), &AtomPlant::set_only_painted);
	ClassDB::bind_method(D_METHOD("is_only_painted"), &AtomPlant::is_only_painted);
	ClassDB::bind_method(D_METHOD("set_layers", "layers"), &AtomPlant::set_layers);
	ClassDB::bind_method(D_METHOD("get_layers"), &AtomPlant::get_layers);
	ClassDB::bind_method(D_METHOD("set_min_slope", "degrees"), &AtomPlant::set_min_slope);
	ClassDB::bind_method(D_METHOD("get_min_slope"), &AtomPlant::get_min_slope);
	ClassDB::bind_method(D_METHOD("set_max_slope", "degrees"), &AtomPlant::set_max_slope);
	ClassDB::bind_method(D_METHOD("get_max_slope"), &AtomPlant::get_max_slope);
	ClassDB::bind_method(D_METHOD("set_min_height", "height"), &AtomPlant::set_min_height);
	ClassDB::bind_method(D_METHOD("get_min_height"), &AtomPlant::get_min_height);
	ClassDB::bind_method(D_METHOD("set_max_height", "height"), &AtomPlant::set_max_height);
	ClassDB::bind_method(D_METHOD("get_max_height"), &AtomPlant::get_max_height);
	ClassDB::bind_method(D_METHOD("set_min_scale", "scale"), &AtomPlant::set_min_scale);
	ClassDB::bind_method(D_METHOD("get_min_scale"), &AtomPlant::get_min_scale);
	ClassDB::bind_method(D_METHOD("set_max_scale", "scale"), &AtomPlant::set_max_scale);
	ClassDB::bind_method(D_METHOD("get_max_scale"), &AtomPlant::get_max_scale);
	ClassDB::bind_method(D_METHOD("set_align_to_ground", "amount"), &AtomPlant::set_align_to_ground);
	ClassDB::bind_method(D_METHOD("get_align_to_ground"), &AtomPlant::get_align_to_ground);
	ClassDB::bind_method(D_METHOD("set_height_offset", "offset"), &AtomPlant::set_height_offset);
	ClassDB::bind_method(D_METHOD("get_height_offset"), &AtomPlant::get_height_offset);
	ClassDB::bind_method(D_METHOD("set_ground_light", "amount"), &AtomPlant::set_ground_light);
	ClassDB::bind_method(D_METHOD("get_ground_light"), &AtomPlant::get_ground_light);
	ClassDB::bind_method(D_METHOD("set_wind_bend", "amount"), &AtomPlant::set_wind_bend);
	ClassDB::bind_method(D_METHOD("get_wind_bend"), &AtomPlant::get_wind_bend);
	ClassDB::bind_method(D_METHOD("set_wind_flutter", "distance"), &AtomPlant::set_wind_flutter);
	ClassDB::bind_method(D_METHOD("get_wind_flutter"), &AtomPlant::get_wind_flutter);
	ClassDB::bind_method(D_METHOD("set_collision_shape", "shape"), &AtomPlant::set_collision_shape);
	ClassDB::bind_method(D_METHOD("get_collision_shape"), &AtomPlant::get_collision_shape);
	ClassDB::bind_method(D_METHOD("set_collision_transform", "transform"), &AtomPlant::set_collision_transform);
	ClassDB::bind_method(D_METHOD("get_collision_transform"), &AtomPlant::get_collision_transform);
	ClassDB::bind_method(D_METHOD("set_collision_distance", "distance"), &AtomPlant::set_collision_distance);
	ClassDB::bind_method(D_METHOD("get_collision_distance"), &AtomPlant::get_collision_distance);

	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "mesh", PROPERTY_HINT_RESOURCE_TYPE, "Mesh"), "set_mesh", "get_mesh");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "material", PROPERTY_HINT_RESOURCE_TYPE, "BaseMaterial3D,ShaderMaterial,AtomMaterial"), "set_material", "get_material");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "density", PROPERTY_HINT_RANGE, "0.0001,20,0.0001,or_greater,exp"), "set_density", "get_density");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "distance", PROPERTY_HINT_RANGE, "8,4096,1,or_greater,exp,suffix:m"), "set_distance", "get_distance");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "picture_distance", PROPERTY_HINT_RANGE, "0,1024,1,or_greater,suffix:m"), "set_picture_distance", "get_picture_distance");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "seed"), "set_seed", "get_seed");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "cast_shadow"), "set_cast_shadow", "is_casting_shadow");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "ground_light", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_ground_light", "get_ground_light");
	ADD_GROUP("Place", "");
	ADD_PROPERTY(PropertyInfo(Variant::STRING_NAME, "paint_name"), "set_paint_name", "get_paint_name");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "only_painted"), "set_only_painted", "is_only_painted");
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_INT32_ARRAY, "layers"), "set_layers", "get_layers");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "min_slope", PROPERTY_HINT_RANGE, "0,90,0.1,degrees"), "set_min_slope", "get_min_slope");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "max_slope", PROPERTY_HINT_RANGE, "0,90,0.1,degrees"), "set_max_slope", "get_max_slope");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "min_height", PROPERTY_HINT_RANGE, "-10000,10000,0.1,suffix:m"), "set_min_height", "get_min_height");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "max_height", PROPERTY_HINT_RANGE, "-10000,10000,0.1,suffix:m"), "set_max_height", "get_max_height");
	ADD_GROUP("Variation", "");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "min_scale", PROPERTY_HINT_RANGE, "0.01,10,0.01,or_greater"), "set_min_scale", "get_min_scale");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "max_scale", PROPERTY_HINT_RANGE, "0.01,10,0.01,or_greater"), "set_max_scale", "get_max_scale");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "align_to_ground", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_align_to_ground", "get_align_to_ground");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "height_offset", PROPERTY_HINT_RANGE, "-5,5,0.01,or_less,or_greater,suffix:m"), "set_height_offset", "get_height_offset");
	ADD_GROUP("Wind", "wind_");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "wind_bend", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_wind_bend", "get_wind_bend");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "wind_flutter", PROPERTY_HINT_RANGE, "0,1,0.001,suffix:m"), "set_wind_flutter", "get_wind_flutter");
	ADD_GROUP("Collision", "collision_");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "collision_shape", PROPERTY_HINT_RESOURCE_TYPE, "Shape3D"), "set_collision_shape", "get_collision_shape");
	ADD_PROPERTY(PropertyInfo(Variant::TRANSFORM3D, "collision_transform", PROPERTY_HINT_NONE, "suffix:m"), "set_collision_transform", "get_collision_transform");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "collision_distance", PROPERTY_HINT_RANGE, "4,512,1,or_greater,suffix:m"), "set_collision_distance", "get_collision_distance");
}
