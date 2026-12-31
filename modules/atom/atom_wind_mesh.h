/**************************************************************************/
/*  atom_wind_mesh.h                                                      */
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

#include "scene/resources/material.h"
#include "scene/resources/mesh.h"

// A copy of a mesh that bends in the wind. Its materials are copies of the ones of the mesh, with a few lines more in their shaders,
// so this works with every renderer.
class AtomWindMesh {
	struct Surface {
		Ref<BaseMaterial3D> source;
		RID source_shader;
		RID shader;
		RID material;
		LocalVector<StringName> parameters;
		LocalVector<Variant> values;
	};

	RID mesh;
	AABB bounds;
	LocalVector<Surface> surfaces; // Only the ones that bend.

	void _copy_shader(Surface &r_surface, float p_bend, float p_flutter, float p_height, float p_radius);

public:
	static constexpr float MAX_WIND = 30.0f; // In m/s.

	// The material is used for all surfaces, or the ones of the mesh when there is none.
	void create(const Ref<Mesh> &p_mesh, const Ref<Material> &p_material, float p_bend, float p_flutter);
	void clear();
	bool is_valid() const { return mesh.is_valid(); }
	RID get_mesh() const { return mesh; }
	const AABB &get_bounds() const { return bounds; } // With room for the movement.

	void set_wind(const Vector3 &p_wind);
	// Takes over changes of the materials. Returns false when they need other shaders, so that the mesh has to be made again.
	bool update_materials();

	static bool can_bend(const Ref<Material> &p_material) { return p_material.is_null() || Object::cast_to<BaseMaterial3D>(p_material.ptr()); }

	~AtomWindMesh() { clear(); }
};
