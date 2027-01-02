/**************************************************************************/
/*  atom_plant_picture.h                                                  */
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

#include "core/object/worker_thread_pool.h"
#include "core/templates/safe_refcount.h"
#include "scene/resources/3d/primitive_meshes.h"
#include "scene/resources/image_texture.h"
#include "scene/resources/material.h"
#include "scene/resources/mesh.h"

// Pictures of a mesh from all sides, for drawing it far away with only a few triangles. They hold the color and the direction of the
// surface, so that light falls on them as on the mesh itself. They are made on worker threads, without the renderer, so this works with
// every one.
class AtomPlantPicture {
public:
	// What there is to know about the material of a surface.
	struct Look {
		Color color = Color(1, 1, 1); // Linear.
		Ref<Texture2D> texture;
		Vector2 uv_scale = Vector2(1, 1);
		Vector2 uv_offset;
		float roughness = 1.0;
		float min_alpha = 0.0; // Parts of the surface below it are not there.
		bool uses_vertex_color = false;
		bool has_srgb_vertex_color = false;
		bool shows_front = true;
		bool shows_back = false;

		bool operator==(const Look &p_other) const;
	};

private:
	struct Surface {
		Look look;
		Array arrays;
		Ref<Image> image;

		// Three for each triangle.
		LocalVector<Vector3> vertices;
		LocalVector<Vector3> normals;
		LocalVector<Vector2> uvs;
		LocalVector<Color> colors; // Linear. Empty without them.
	};

	// What the worker threads use. Nothing else may touch it until they are done.
	struct Job {
		LocalVector<Surface> surfaces;
		Vector3 center;
		float extent = 0.0;
		Vector2 thickness;
		int frame_pixels = 0;
		SafeNumeric<uint32_t> frames_left;
		SafeFlag is_canceled; // Nobody needs the result any more.
		uint8_t *color_target = nullptr;
		uint8_t *normal_target = nullptr;
		Vector<uint8_t> color_data;
		Vector<uint8_t> normal_data;
		Ref<Image> colors;
		Ref<Image> normals;

		void prepare();
		void draw_frame(uint32_t p_frame);
		void finish();
	};

	Job *job = nullptr;
	WorkerThreadPool::TaskID prepare_task = WorkerThreadPool::INVALID_TASK_ID;
	WorkerThreadPool::GroupID draw_task = WorkerThreadPool::INVALID_TASK_ID;

	Ref<Mesh> mesh;
	Ref<Material> override_material;
	LocalVector<Look> looks;

	Ref<QuadMesh> quad;
	Ref<ImageTexture> color_texture;
	Ref<ImageTexture> normal_texture;
	RID material;
	float start = 0.0;
	Vector3 viewer = Vector3(Math::INF, 0, 0);

	static RID shader; // The same for all.
	static uint32_t shader_users;

	static Look _get_look(const Ref<Material> &p_material);
	Ref<Material> _get_material(int p_surface) const;

public:
	// The material is used for all surfaces, or the ones of the mesh when there is none. The pixels are how large the mesh is on the
	// screen at the shortest distance from which the pictures are used.
	void create(const Ref<Mesh> &p_mesh, const Ref<Material> &p_material, float p_pixels);
	// Once there are pictures. A picture grows inside of the mesh, and is complete before the mesh ends at p_mesh_end. The smallest plants
	// are gone at p_first_end and the largest ones at p_last_end.
	void set_distances(float p_mesh_end, float p_first_end, float p_last_end, float p_min_scale, float p_max_scale, const AABB &p_mesh_bounds);
	void set_viewer(const Vector3 &p_position); // Where the camera is.
	void clear();
	// Takes the pictures over from the worker threads when they are done. Returns whether they can be used.
	bool update(bool p_wait);
	// Whether a material looks different from when the pictures were made.
	bool is_outdated() const;

	RID get_mesh() const { return quad.is_valid() ? quad->get_rid() : RID(); }
	RID get_material() const { return material; }

	static constexpr float START = 0.78f; // The part of the distance at which the mesh ends.
	static bool can_show(const Ref<Material> &p_material);

	~AtomPlantPicture() { clear(); }
};
