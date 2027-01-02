/**************************************************************************/
/*  atom_scene.cpp                                                        */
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

#include "atom_scene.h"

#include "core/config/project_settings.h"
#include "core/io/image.h"
#include "core/io/marshalls.h"
#include "core/object/worker_thread_pool.h"
#include "core/os/os.h"
#include "atom_copy_ranges.h"
#include "atom_probes.h"
#include "atom_terrain_source.h"
#include "servers/rendering/renderer_rd/effects/copy_effects.h"
#include "servers/rendering/renderer_rd/effects/ss_effects.h"
#include "servers/rendering/renderer_rd/renderer_compositor_rd.h"
#include "servers/rendering/renderer_rd/forward_clustered/scene_shader_forward_clustered.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/rendering_server_globals.h"

#include "speed_atom_scene.h"

using RendererRD::LightStorage;
using RendererRD::MaterialStorage;
using RendererRD::MeshStorage;
using RendererRD::ParticlesStorage;
using RendererRD::TextureStorage;
using SpatialShaderData = RendererSceneRenderImplementation::SceneShaderForwardClustered::ShaderData;

static constexpr uint64_t CLEANUP_INTERVAL_FRAMES = 120;
// Before a world has been drawn in this many frames, everything in it has to be there at once: a level that starts, or a picture
// of something that is only drawn now and then.
static constexpr uint32_t COMPLETE_FRAMES = 8;
static constexpr uint64_t UNUSED_WORLD_FRAMES = 60; // Another scenario can take the place of one that was not drawn for so long.
// A MultiMesh with this many changes, each this soon after the last one, is seen as one that moves all the time.
static constexpr uint32_t MOVING_CHANGES = 4;
// A MultiMesh with at least this many instances is drawn as one, when it is small and its mesh is simple, such as grass.
static constexpr int DENSE_INSTANCES = 512;
static constexpr uint32_t DENSE_MAX_TRIANGLES = 64;
static constexpr float DENSE_MAX_SIZE = 100.0f;
// Pictures on a few triangles always cost less than finding out which of them are in sight, such as the trees far away.
static constexpr uint32_t FLAT_MAX_TRIANGLES = 8;
static constexpr int FLAT_INSTANCES = 16;
static constexpr uint64_t MOVING_INTERVAL_FRAMES = 4;
static constexpr uint32_t MOVES_PER_BATCH = 128; // Moved objects that one thread prepares at a time.

struct AtomSceneApi {
	void *instance = nullptr;
	decltype(&speed_atom_scene_version) version = nullptr;
	decltype(&speed_atom_scene_last_error) last_error = nullptr;
	decltype(&speed_atom_scene_world_select) world_select = nullptr;
	decltype(&speed_atom_scene_environment_select) environment_select = nullptr;
	decltype(&speed_atom_scene_texture_set) texture_set = nullptr;
	decltype(&speed_atom_scene_texture_set_host) texture_set_host = nullptr;
	decltype(&speed_atom_scene_texture_remove) texture_remove = nullptr;
	decltype(&speed_atom_scene_texture_create_shared) texture_create_shared = nullptr;
	decltype(&speed_atom_scene_shader_set) shader_set = nullptr;
	decltype(&speed_atom_scene_shader_globals) shader_globals = nullptr;
	decltype(&speed_atom_scene_compile_in_background) compile_in_background = nullptr;
	decltype(&speed_atom_scene_material_set) material_set = nullptr;
	decltype(&speed_atom_scene_typed_material_set) typed_material_set = nullptr;
	decltype(&speed_atom_scene_material_remove) material_remove = nullptr;
	decltype(&speed_atom_scene_mesh_set) mesh_set = nullptr;
	decltype(&speed_atom_scene_mesh_remove) mesh_remove = nullptr;
	decltype(&speed_atom_scene_instance_set) instance_set = nullptr;
	decltype(&speed_atom_scene_instance_set_transform) instance_set_transform = nullptr;
	decltype(&speed_atom_scene_instances_set_transform) instances_set_transform = nullptr;
	decltype(&speed_atom_scene_instance_set_pose) instance_set_pose = nullptr;
	decltype(&speed_atom_scene_instance_set_copies) instance_set_copies = nullptr;
	decltype(&speed_atom_scene_instance_set_gpu_copies) instance_set_gpu_copies = nullptr;
	decltype(&speed_atom_scene_instance_set_visible) instance_set_visible = nullptr;
	decltype(&speed_atom_scene_instance_remove) instance_remove = nullptr;
	decltype(&speed_atom_scene_set_lod_threshold) set_lod_threshold = nullptr;
	decltype(&speed_atom_scene_light_set) light_set = nullptr;
	decltype(&speed_atom_scene_light_remove) light_remove = nullptr;
	decltype(&speed_atom_scene_decal_set) decal_set = nullptr;
	decltype(&speed_atom_scene_decal_remove) decal_remove = nullptr;
	decltype(&speed_atom_scene_terrain_set) terrain_set = nullptr;
	decltype(&speed_atom_scene_terrain_region_set) terrain_region_set = nullptr;
	decltype(&speed_atom_scene_environment_set) environment_set = nullptr;
	decltype(&speed_atom_scene_post_effects_set) post_effects_set = nullptr;
	decltype(&speed_atom_scene_volumetric_fog_set) volumetric_fog_set = nullptr;
};

static void _store_color(const Color &p_color, float p_scale, float *r_to) {
	r_to[0] = p_color.r * p_scale;
	r_to[1] = p_color.g * p_scale;
	r_to[2] = p_color.b * p_scale;
}

static void _store_vector(const Vector3 &p_vector, float *r_to) {
	r_to[0] = p_vector.x;
	r_to[1] = p_vector.y;
	r_to[2] = p_vector.z;
}

template <typename T>
static bool _replace_if_changed(Vector<uint8_t> &r_last, const T &p_value) {
	if (r_last.size() == sizeof(T) && memcmp(r_last.ptr(), &p_value, sizeof(T)) == 0) {
		return false;
	}
	r_last.resize(sizeof(T));
	memcpy(r_last.ptrw(), &p_value, sizeof(T));
	return true;
}

template <typename T>
static bool _load(const Ref<AtomBridge> &p_bridge, T &r_function, const char *p_name) {
	r_function = reinterpret_cast<T>(p_bridge->get_symbol(p_name));
	return r_function != nullptr;
}

AtomScene *AtomScene::create(const Ref<AtomBridge> &p_bridge, bool p_sync_lighting, bool p_radiance_arrays) {
	AtomSceneApi *api = memnew(AtomSceneApi);
	api->instance = p_bridge->get_instance();
	if (!_load(p_bridge, api->version, "speed_atom_scene_version") || api->version() != SPEED_ATOM_SCENE_VERSION ||
			!_load(p_bridge, api->last_error, "speed_atom_scene_last_error") ||
			!_load(p_bridge, api->world_select, "speed_atom_scene_world_select") ||
			!_load(p_bridge, api->environment_select, "speed_atom_scene_environment_select") ||
			!_load(p_bridge, api->texture_set, "speed_atom_scene_texture_set") ||
			!_load(p_bridge, api->texture_set_host, "speed_atom_scene_texture_set_host") ||
			!_load(p_bridge, api->texture_remove, "speed_atom_scene_texture_remove") ||
			!_load(p_bridge, api->texture_create_shared, "speed_atom_scene_texture_create_shared") ||
			!_load(p_bridge, api->shader_set, "speed_atom_scene_shader_set") ||
			!_load(p_bridge, api->shader_globals, "speed_atom_scene_shader_globals") ||
			!_load(p_bridge, api->compile_in_background, "speed_atom_scene_compile_in_background") ||
			!_load(p_bridge, api->material_set, "speed_atom_scene_material_set") ||
			!_load(p_bridge, api->typed_material_set, "speed_atom_scene_typed_material_set") ||
			!_load(p_bridge, api->material_remove, "speed_atom_scene_material_remove") ||
			!_load(p_bridge, api->mesh_set, "speed_atom_scene_mesh_set") ||
			!_load(p_bridge, api->mesh_remove, "speed_atom_scene_mesh_remove") ||
			!_load(p_bridge, api->instance_set, "speed_atom_scene_instance_set") ||
			!_load(p_bridge, api->instance_set_transform, "speed_atom_scene_instance_set_transform") ||
			!_load(p_bridge, api->instances_set_transform, "speed_atom_scene_instances_set_transform") ||
			!_load(p_bridge, api->instance_set_pose, "speed_atom_scene_instance_set_pose") ||
			!_load(p_bridge, api->instance_set_copies, "speed_atom_scene_instance_set_copies") ||
			!_load(p_bridge, api->instance_set_gpu_copies, "speed_atom_scene_instance_set_gpu_copies") ||
			!_load(p_bridge, api->instance_set_visible, "speed_atom_scene_instance_set_visible") ||
			!_load(p_bridge, api->instance_remove, "speed_atom_scene_instance_remove") ||
			!_load(p_bridge, api->set_lod_threshold, "speed_atom_scene_set_lod_threshold") ||
			!_load(p_bridge, api->light_set, "speed_atom_scene_light_set") ||
			!_load(p_bridge, api->light_remove, "speed_atom_scene_light_remove") ||
			!_load(p_bridge, api->decal_set, "speed_atom_scene_decal_set") ||
			!_load(p_bridge, api->decal_remove, "speed_atom_scene_decal_remove") ||
			!_load(p_bridge, api->terrain_set, "speed_atom_scene_terrain_set") ||
			!_load(p_bridge, api->terrain_region_set, "speed_atom_scene_terrain_region_set") ||
			!_load(p_bridge, api->environment_set, "speed_atom_scene_environment_set") ||
			!_load(p_bridge, api->post_effects_set, "speed_atom_scene_post_effects_set") ||
			!_load(p_bridge, api->volumetric_fog_set, "speed_atom_scene_volumetric_fog_set")) {
		memdelete(api);
		ERR_FAIL_V_MSG(nullptr, vformat("The Atom library has no scene interface of version %d.", SPEED_ATOM_SCENE_VERSION));
	}
	AtomScene *scene = memnew(AtomScene);
	scene->bridge = p_bridge;
	scene->api = api;
	scene->sync_lighting = p_sync_lighting;
	scene->compile_in_background = GLOBAL_GET("rendering/atom/compile_in_background");
	scene->radiance_arrays = p_radiance_arrays;
	return scene;
}

bool AtomScene::_check(int32_t p_status, const char *p_what) const {
	ERR_FAIL_COND_V_MSG(p_status != SPEED_ATOM_OK, false, vformat("Atom rejected a %s (status %d): %s", p_what, p_status, String::utf8(api->last_error())));
	return true;
}

/* MESHES */

void AtomScene::_mesh_changed(Dependency::DependencyChangedNotification p_notification, DependencyTracker *p_tracker) {
	if (p_notification == Dependency::DEPENDENCY_CHANGED_MESH) {
		static_cast<MeshEntry *>(p_tracker->userdata)->dirty = true;
	}
}

void AtomScene::_mesh_deleted(const RID &p_rid, DependencyTracker *p_tracker) {
	// Instances of a deleted mesh lose their base, which removes them.
	static_cast<MeshEntry *>(p_tracker->userdata)->dirty = true;
}

// Atom calculates its light with the primaries of ACEScg. It converts all colors but those of vertices itself.
static Color _to_acescg(const Color &p_color) {
	return Color(
			p_color.r * 0.6130974f + p_color.g * 0.3395231f + p_color.b * 0.0473795f,
			p_color.r * 0.0701937f + p_color.g * 0.9163538f + p_color.b * 0.0134524f,
			p_color.r * 0.0206156f + p_color.g * 0.1095698f + p_color.b * 0.8698147f, p_color.a);
}

struct SurfaceStreams {
	LocalVector<uint32_t> indices;
	LocalVector<float> positions;
	LocalVector<float> normals;
	LocalVector<float> tangents;
	LocalVector<float> uvs;
	LocalVector<float> uvs2;
	LocalVector<float> colors;
	LocalVector<uint32_t> bones;
	LocalVector<float> weights;
	LocalVector<float> shapes;
	LocalVector<LocalVector<uint32_t>> lod_indices;
	LocalVector<SpeedAtomSceneLod> lods;
};

// Godot's LODs are other index lists for the same vertices.
static void _read_lods(const RenderingServerTypes::SurfaceData &p_data, SurfaceStreams &r_streams) {
	const uint32_t index_size = p_data.vertex_count <= 65536 ? 2 : 4; // Same rule as MeshStorage.
	const uint32_t count = MIN(uint32_t(p_data.lods.size()), SPEED_ATOM_SCENE_MAX_LODS);
	r_streams.lod_indices.resize(count);
	float previous_error = 0.0;
	for (uint32_t i = 0; i < count; i++) {
		// With more LODs than Atom supports, skip some in between and keep the simplest one.
		const uint32_t source_index = count == uint32_t(p_data.lods.size()) || count < 2 ? i : i * (p_data.lods.size() - 1) / (count - 1);
		const RenderingServerTypes::SurfaceData::LOD &source = p_data.lods[source_index];
		const uint32_t index_count = source.index_data.size() / index_size / 3 * 3;
		if (index_count == 0) {
			break;
		}
		LocalVector<uint32_t> &indices = r_streams.lod_indices[i];
		indices.resize(index_count);
		const uint8_t *bytes = source.index_data.ptr();
		for (uint32_t j = 0; j < index_count; j++) {
			indices[j] = index_size == 2 ? decode_uint16(bytes + j * 2) : decode_uint32(bytes + j * 4);
		}
		SpeedAtomSceneLod lod = {};
		lod.struct_size = sizeof(lod);
		lod.index_count = index_count;
		lod.indices = indices.ptr();
		lod.error = MAX(source.edge_length, previous_error);
		previous_error = lod.error;
		r_streams.lods.push_back(lod);
	}
}

static void _copy_vectors(const PackedVector3Array &p_from, LocalVector<float> &r_to) {
	r_to.resize(p_from.size() * 3);
	for (int64_t i = 0; i < p_from.size(); i++) {
		_store_vector(p_from[i], &r_to[i * 3]);
	}
}

static void _copy_uvs(const PackedVector2Array &p_from, LocalVector<float> &r_to) {
	r_to.resize(p_from.size() * 2);
	for (int64_t i = 0; i < p_from.size(); i++) {
		r_to[i * 2] = p_from[i].x;
		r_to[i * 2 + 1] = p_from[i].y;
	}
}

static const float *_pointer_or_null(const LocalVector<float> &p_data) {
	return p_data.is_empty() ? nullptr : p_data.ptr();
}

// Reads one surface back from the GPU. Returns false when it is not a list of 3D triangles.
static bool _read_surface(RID p_mesh, int p_surface, bool p_srgb_colors, SurfaceStreams &r_streams, SpeedAtomSceneSurface &r_description) {
	const RenderingServerTypes::SurfaceData data = RSG::mesh_storage->mesh_get_surface(p_mesh, p_surface);
	if (data.primitive != RSE::PRIMITIVE_TRIANGLES || (data.format & RSE::ARRAY_FLAG_USE_2D_VERTICES) || data.vertex_count == 0) {
		return false;
	}
	const Array arrays = RenderingServer::get_singleton()->mesh_create_arrays_from_surface_data(data);
	if (arrays.size() != RSE::ARRAY_MAX) {
		return false;
	}
	const PackedVector3Array vertices = arrays[RSE::ARRAY_VERTEX];
	const PackedFloat32Array tangents = arrays[RSE::ARRAY_TANGENT];
	const PackedColorArray colors = arrays[RSE::ARRAY_COLOR];
	const PackedInt32Array indices = arrays[RSE::ARRAY_INDEX];
	const int64_t index_count = (indices.is_empty() ? vertices.size() : indices.size()) / 3 * 3;
	if (index_count == 0) {
		return false;
	}

	_copy_vectors(vertices, r_streams.positions);
	_copy_vectors(arrays[RSE::ARRAY_NORMAL], r_streams.normals);
	_copy_uvs(arrays[RSE::ARRAY_TEX_UV], r_streams.uvs);
	_copy_uvs(arrays[RSE::ARRAY_TEX_UV2], r_streams.uvs2);
	r_streams.tangents.resize(tangents.size());
	for (int64_t i = 0; i < tangents.size(); i++) {
		r_streams.tangents[i] = tangents[i];
	}
	r_streams.colors.resize(colors.size() * 4);
	for (int64_t i = 0; i < colors.size(); i++) {
		_store_color(_to_acescg(p_srgb_colors ? colors[i].srgb_to_linear() : colors[i]), 1.0, &r_streams.colors[i * 4]);
		r_streams.colors[i * 4 + 3] = colors[i].a;
	}
	r_streams.indices.resize(index_count);
	for (int64_t i = 0; i < index_count; i++) {
		r_streams.indices[i] = indices.is_empty() ? i : indices[i];
	}

	const PackedInt32Array bones = arrays[RSE::ARRAY_BONES];
	const PackedFloat32Array weights = arrays[RSE::ARRAY_WEIGHTS];
	const bool has_bones = !bones.is_empty() && bones.size() == weights.size() && bones.size() % vertices.size() == 0;
	if (has_bones) {
		r_streams.bones.resize(bones.size());
		r_streams.weights.resize(weights.size());
		for (int64_t i = 0; i < bones.size(); i++) {
			r_streams.bones[i] = bones[i];
			r_streams.weights[i] = weights[i];
		}
	}

	const int shape_count = RSG::mesh_storage->mesh_get_blend_shape_count(p_mesh);
	if (shape_count > 0) {
		const bool relative = RSG::mesh_storage->mesh_get_blend_shape_mode(p_mesh) == RSE::BLEND_SHAPE_MODE_RELATIVE;
		const Array shape_arrays = RenderingServer::get_singleton()->mesh_surface_get_blend_shape_arrays(p_mesh, p_surface);
		ERR_FAIL_COND_V(shape_arrays.size() != shape_count, false);
		r_streams.shapes.resize(vertices.size() * shape_count * 9);
		memset(r_streams.shapes.ptr(), 0, r_streams.shapes.size() * sizeof(float));
		for (int shape = 0; shape < shape_count; shape++) {
			const Array shape_streams = shape_arrays[shape];
			const PackedVector3Array shape_vertices = shape_streams[RSE::ARRAY_VERTEX];
			const PackedVector3Array shape_normals = shape_streams[RSE::ARRAY_NORMAL];
			const PackedFloat32Array shape_tangents = shape_streams[RSE::ARRAY_TANGENT];
			float *shape_data = &r_streams.shapes[vertices.size() * shape * 9];
			// Godot stores the shape itself, Atom the difference with the mesh.
			const auto add = [&](const float *p_shape, int p_components, const float *p_base, int p_offset) {
				for (int64_t i = 0; i < vertices.size(); i++) {
					for (int axis = 0; axis < 3; axis++) {
						shape_data[i * 9 + p_offset + axis] = p_shape[i * p_components + axis] - (relative ? 0.0f : p_base[i * p_components + axis]);
					}
				}
			};
			LocalVector<float> values;
			if (shape_vertices.size() == vertices.size()) {
				_copy_vectors(shape_vertices, values);
				add(values.ptr(), 3, r_streams.positions.ptr(), 0);
			}
			if (shape_normals.size() == vertices.size() && !r_streams.normals.is_empty()) {
				_copy_vectors(shape_normals, values);
				add(values.ptr(), 3, r_streams.normals.ptr(), 3);
			}
			if (shape_tangents.size() == vertices.size() * 4 && !r_streams.tangents.is_empty()) {
				add(shape_tangents.ptr(), 4, r_streams.tangents.ptr(), 6);
			}
		}
	}

	r_description = {};
	r_description.struct_size = sizeof(r_description);
	r_description.vertex_count = vertices.size();
	r_description.shape_count = shape_count;
	r_description.shapes = _pointer_or_null(r_streams.shapes);
	if (has_bones) {
		r_description.bones_per_vertex = bones.size() / vertices.size();
		r_description.bones = r_streams.bones.ptr();
		r_description.weights = r_streams.weights.ptr();
	}
	r_description.index_count = index_count;
	r_description.indices = r_streams.indices.ptr();
	r_description.positions = r_streams.positions.ptr();
	r_description.normals = _pointer_or_null(r_streams.normals);
	r_description.tangents = _pointer_or_null(r_streams.tangents);
	r_description.uvs = _pointer_or_null(r_streams.uvs);
	r_description.uvs2 = _pointer_or_null(r_streams.uvs2);
	r_description.colors = _pointer_or_null(r_streams.colors);
	if (!indices.is_empty()) {
		_read_lods(data, r_streams);
		r_description.lod_count = r_streams.lods.size();
		r_description.lods = r_streams.lods.ptr();
	}
	return true;
}

// Sends the mesh if needed. Returns false when it has nothing Atom can draw.
bool AtomScene::_update_mesh(RID p_mesh) {
	MeshEntry **found = meshes.getptr(p_mesh);
	MeshEntry *entry = found ? *found : nullptr;
	if (!entry) {
		entry = memnew(MeshEntry);
		entry->tracker.userdata = entry;
		entry->tracker.changed_callback = _mesh_changed;
		entry->tracker.deleted_callback = _mesh_deleted;
		meshes[p_mesh] = entry;
	}
	if (!entry->dirty) {
		return !entry->surfaces.is_empty();
	}
	entry->dirty = false;
	read_meshes.push_back(p_mesh);
	entry->surfaces.clear();
	entry->tracker.update_begin();
	RSG::utilities->base_update_dependency(p_mesh, &entry->tracker);
	entry->tracker.update_end();

	const int surface_count = MeshStorage::get_singleton()->mesh_get_surface_count(p_mesh);
	LocalVector<SurfaceStreams> streams; // The descriptions point into these.
	streams.resize(surface_count);
	LocalVector<SpeedAtomSceneSurface> descriptions;
	for (int i = 0; i < surface_count; i++) {
		SpeedAtomSceneSurface description;
		if (_read_surface(p_mesh, i, entry->srgb_colors, streams[i], description)) {
			descriptions.push_back(description);
			entry->surfaces.push_back(i);
		}
	}
	if (descriptions.is_empty() || !_check(api->mesh_set(api->instance, p_mesh.get_id(), descriptions.ptr(), descriptions.size()), "mesh")) {
		entry->surfaces.clear();
		api->mesh_remove(api->instance, p_mesh.get_id());
		return false;
	}
	return true;
}

/* MATERIALS */

static uint8_t _to_signed(uint8_t p_value) {
	return uint8_t(int8_t(CLAMP(int(p_value) - 128, -127, 127)));
}

// Fills the description and data with a color texture. Block compressed data is passed on unchanged.
static bool _convert_color(const Ref<Image> &p_image, bool p_srgb, Vector<uint8_t> &r_data, SpeedAtomSceneTexture &r_description, bool p_allow_blocks = true) {
	const bool whole_blocks = p_allow_blocks && p_image->get_width() % 4 == 0 && p_image->get_height() % 4 == 0;
	const Image::Format format = p_image->get_format();
	if (whole_blocks && (format == Image::FORMAT_DXT1 || format == Image::FORMAT_DXT5 || format == Image::FORMAT_BPTC_RGBA)) {
		r_data = p_image->get_data();
		r_description.format = (format == Image::FORMAT_DXT1 ? SPEED_ATOM_TEXTURE_BC1 : (format == Image::FORMAT_DXT5 ? SPEED_ATOM_TEXTURE_BC3 : SPEED_ATOM_TEXTURE_BC7)) + (p_srgb ? 1 : 0); // The sRGB version comes next.
		return true;
	}
	Ref<Image> image = p_image->duplicate();
	if (image->is_compressed() && image->decompress() != OK) {
		return false;
	}
	switch (image->get_format()) {
		// These can hold anything, such as heights in meters. Godot does not see them as sRGB either.
		case Image::FORMAT_RF:
			r_description.format = SPEED_ATOM_TEXTURE_R32F;
			break;
		case Image::FORMAT_RGF:
		case Image::FORMAT_RGBF:
		case Image::FORMAT_RGBAF:
			image->convert(Image::FORMAT_RGBAF);
			r_description.format = SPEED_ATOM_TEXTURE_RGBA32F;
			break;
		case Image::FORMAT_RH:
		case Image::FORMAT_RGH:
		case Image::FORMAT_RGBH:
		case Image::FORMAT_RGBAH:
		case Image::FORMAT_RGBE9995:
			image->convert(Image::FORMAT_RGBAH);
			r_description.format = SPEED_ATOM_TEXTURE_RGBA16F;
			break;
		default:
			image->convert(Image::FORMAT_RGBA8);
			r_description.format = p_srgb ? SPEED_ATOM_TEXTURE_RGBA8_SRGB : SPEED_ATOM_TEXTURE_RGBA8;
			break;
	}
	r_data = image->get_data();
	return true;
}

// Fills the description and data with a normal map, or with one channel (4 = average) multiplied by p_scale / 255.
static bool _convert_data(const Ref<Image> &p_image, bool p_normal, uint32_t p_channel, uint32_t p_scale, Vector<uint8_t> &r_data, SpeedAtomSceneTexture &r_description) {
	Ref<Image> image = p_image->duplicate();
	if (image->is_compressed() && image->decompress() != OK) {
		return false;
	}
	image->convert(Image::FORMAT_RGBA8);
	const Vector<uint8_t> pixels = image->get_data();
	const int64_t count = pixels.size() / 4;
	const uint8_t *from = pixels.ptr();
	r_data.resize(p_normal ? count * 2 : count);
	uint8_t *to = r_data.ptrw();
	if (p_normal) {
		r_description.format = SPEED_ATOM_TEXTURE_NORMAL_GR8_SNORM;
		for (int64_t i = 0; i < count; i++) {
			to[i * 2] = _to_signed(from[i * 4 + 1]);
			to[i * 2 + 1] = _to_signed(from[i * 4]);
		}
	} else {
		r_description.format = SPEED_ATOM_TEXTURE_R8;
		for (int64_t i = 0; i < count; i++) {
			const uint8_t *pixel = &from[i * 4];
			const uint32_t value = p_channel < 4 ? pixel[p_channel] : (pixel[0] + pixel[1] + pixel[2]) / 3;
			to[i] = value * p_scale / 255;
		}
	}
	return true;
}

// A SpeedAtomTextureKind, or UINT32_MAX for one that Atom does not have.
static uint32_t _get_texture_kind(RID p_texture) {
	TextureStorage::TextureLayout texture;
	if (!TextureStorage::get_singleton()->texture_get_layout(p_texture, texture)) {
		return UINT32_MAX;
	}
	if (texture.type == TextureStorage::TYPE_3D) {
		return SPEED_ATOM_TEXTURE_KIND_3D;
	}
	if (texture.type != TextureStorage::TYPE_LAYERED) {
		return SPEED_ATOM_TEXTURE_KIND_2D;
	}
	switch (texture.layered_type) {
		case RSE::TEXTURE_LAYERED_2D_ARRAY:
			return SPEED_ATOM_TEXTURE_KIND_ARRAY;
		case RSE::TEXTURE_LAYERED_CUBEMAP:
			return SPEED_ATOM_TEXTURE_KIND_CUBE;
		default:
			return UINT32_MAX;
	}
}

// The kind that a uniform of a shader needs.
static uint32_t _get_sampler_kind(ShaderLanguage::DataType p_type) {
	switch (p_type) {
		case ShaderLanguage::TYPE_SAMPLER2DARRAY:
			return SPEED_ATOM_TEXTURE_KIND_ARRAY;
		case ShaderLanguage::TYPE_SAMPLER3D:
			return SPEED_ATOM_TEXTURE_KIND_3D;
		case ShaderLanguage::TYPE_SAMPLERCUBE:
			return SPEED_ATOM_TEXTURE_KIND_CUBE;
		default:
			return SPEED_ATOM_TEXTURE_KIND_2D;
	}
}

// Fills the description and data with an array, a cubemap or a 3D texture.
static bool _convert_layers(RID p_texture, uint32_t p_kind, bool p_srgb, Vector<uint8_t> &r_data, SpeedAtomSceneTexture &r_description) {
	const TextureStorage *storage = TextureStorage::get_singleton();
	TextureStorage::TextureLayout texture;
	if (!storage->texture_get_layout(p_texture, texture)) {
		return false;
	}
	r_description.kind = p_kind;
	r_description.width = texture.width;
	r_description.height = texture.height;
	if (p_kind == SPEED_ATOM_TEXTURE_KIND_3D) {
		// All slices of the first mip, then those of the second.
		const Vector<Ref<Image>> slices = storage->texture_3d_get(texture.texture);
		for (const Ref<Image> &slice : slices) {
			Vector<uint8_t> data;
			if (!_convert_color(slice, p_srgb, data, r_description, false)) {
				return false;
			}
			r_data.append_array(data);
		}
		r_description.depth = texture.depth;
		r_description.mip_count = texture.mipmaps;
		return !slices.is_empty();
	}

	LocalVector<Vector<uint8_t>> layers;
	layers.resize(texture.layers);
	for (uint32_t i = 0; i < layers.size(); i++) {
		const Ref<Image> image = storage->texture_2d_layer_get(texture.texture, i);
		if (image.is_null() || image->is_empty() || !_convert_color(image, p_srgb, layers[i], r_description) || layers[i].size() != layers[0].size()) {
			return false;
		}
		r_description.mip_count = image->get_mipmap_count() + 1;
	}
	if (layers.is_empty()) {
		return false;
	}
	r_description.depth = p_kind == SPEED_ATOM_TEXTURE_KIND_ARRAY ? layers.size() : 0;
	Image::Format format = Image::FORMAT_RGBA8;
	switch (r_description.format) {
		case SPEED_ATOM_TEXTURE_BC1:
		case SPEED_ATOM_TEXTURE_BC1_SRGB:
			format = Image::FORMAT_DXT1;
			break;
		case SPEED_ATOM_TEXTURE_BC3:
		case SPEED_ATOM_TEXTURE_BC3_SRGB:
			format = Image::FORMAT_DXT5;
			break;
		case SPEED_ATOM_TEXTURE_BC7:
		case SPEED_ATOM_TEXTURE_BC7_SRGB:
			format = Image::FORMAT_BPTC_RGBA;
			break;
		case SPEED_ATOM_TEXTURE_R32F:
			format = Image::FORMAT_RF;
			break;
		case SPEED_ATOM_TEXTURE_RGBA16F:
			format = Image::FORMAT_RGBAH;
			break;
		case SPEED_ATOM_TEXTURE_RGBA32F:
			format = Image::FORMAT_RGBAF;
			break;
		default:
			break;
	}
	// Godot keeps the mips of a layer together, Atom the layers of a mip.
	for (uint32_t mip = 0; mip < r_description.mip_count; mip++) {
		const int64_t begin = Image::get_image_mipmap_offset(texture.width, texture.height, format, mip);
		const int64_t end = mip + 1 < r_description.mip_count ? Image::get_image_mipmap_offset(texture.width, texture.height, format, mip + 1) : layers[0].size();
		for (const Vector<uint8_t> &layer : layers) {
			r_data.append_array(layer.slice(begin, end));
		}
	}
	return true;
}

uint64_t AtomScene::_get_texture(const Variant &p_texture, uint32_t p_use, float p_scale, LocalVector<TextureKey> &r_used) {
	const RID texture = p_texture;
	if (!TextureStorage::get_singleton()->owns_texture(texture)) {
		return 0;
	}
	TextureKey key;
	key.texture = texture;
	key.use = p_use;
	key.scale = CLAMP(int(Math::round(p_scale * 255.0f)), 0, 255);
	r_used.push_back(key);
	if (const uint64_t *found = textures.getptr(key)) {
		return *found;
	}

	if ((p_use == TEXTURE_COLOR || p_use == TEXTURE_RAW) && TextureStorage::get_singleton()->texture_is_written_by_gpu(texture)) {
		return textures[key] = _create_live_texture(key);
	}

	uint64_t id = _use_host_texture(key);
	if (id != 0) {
		return textures[key] = id;
	}
	const uint32_t kind = _get_texture_kind(texture);
	if (kind != SPEED_ATOM_TEXTURE_KIND_2D) {
		Vector<uint8_t> data;
		SpeedAtomSceneTexture description = {};
		description.struct_size = sizeof(description);
		// Only shaders can use the other kinds.
		if (kind != UINT32_MAX && (p_use == TEXTURE_COLOR || p_use == TEXTURE_RAW) && _convert_layers(texture, kind, p_use == TEXTURE_COLOR, data, description)) {
			description.data = data.ptr();
			description.data_size = data.size();
			if (_check(api->texture_set(api->instance, next_texture_id, &description), "texture")) {
				id = next_texture_id++;
			}
		}
		textures[key] = id;
		return id;
	}
	const Ref<Image> image = TextureStorage::get_singleton()->texture_2d_get(texture);
	if (image.is_valid() && !image->is_empty()) {
		Vector<uint8_t> data;
		SpeedAtomSceneTexture description = {};
		description.struct_size = sizeof(description);
		description.width = image->get_width();
		description.height = image->get_height();
		description.mip_count = image->get_mipmap_count() + 1;
		const bool converted = (p_use == TEXTURE_COLOR || p_use == TEXTURE_RAW) ? _convert_color(image, p_use == TEXTURE_COLOR, data, description) : _convert_data(image, p_use == TEXTURE_NORMAL, p_use - TEXTURE_CHANNEL_R, key.scale, data, description);
		if (converted) {
			description.data = data.ptr();
			description.data_size = data.size();
			if (_check(api->texture_set(api->instance, next_texture_id, &description), "texture")) {
				id = next_texture_id++;
			}
		}
	}
	textures[key] = id;
	return id;
}

// Returns the format in Atom, or UINT32_MAX for one that has to be converted.
static uint32_t _get_host_format(RD::DataFormat p_format) {
	switch (p_format) {
		case RD::DATA_FORMAT_R8_UNORM:
			return SPEED_ATOM_TEXTURE_R8;
		case RD::DATA_FORMAT_R8G8_UNORM:
			return SPEED_ATOM_TEXTURE_RG8;
		case RD::DATA_FORMAT_R8G8B8A8_UNORM:
			return SPEED_ATOM_TEXTURE_RGBA8;
		case RD::DATA_FORMAT_R8G8B8A8_SRGB:
			return SPEED_ATOM_TEXTURE_RGBA8_SRGB;
		case RD::DATA_FORMAT_BC1_RGB_UNORM_BLOCK:
		case RD::DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
			return SPEED_ATOM_TEXTURE_BC1;
		case RD::DATA_FORMAT_BC1_RGB_SRGB_BLOCK:
		case RD::DATA_FORMAT_BC1_RGBA_SRGB_BLOCK:
			return SPEED_ATOM_TEXTURE_BC1_SRGB;
		case RD::DATA_FORMAT_BC2_UNORM_BLOCK:
			return SPEED_ATOM_TEXTURE_BC2;
		case RD::DATA_FORMAT_BC2_SRGB_BLOCK:
			return SPEED_ATOM_TEXTURE_BC2_SRGB;
		case RD::DATA_FORMAT_BC3_UNORM_BLOCK:
			return SPEED_ATOM_TEXTURE_BC3;
		case RD::DATA_FORMAT_BC3_SRGB_BLOCK:
			return SPEED_ATOM_TEXTURE_BC3_SRGB;
		case RD::DATA_FORMAT_BC4_UNORM_BLOCK:
			return SPEED_ATOM_TEXTURE_BC4;
		case RD::DATA_FORMAT_BC5_UNORM_BLOCK:
			return SPEED_ATOM_TEXTURE_BC5;
		case RD::DATA_FORMAT_BC6H_UFLOAT_BLOCK:
			return SPEED_ATOM_TEXTURE_BC6H_UF;
		case RD::DATA_FORMAT_BC6H_SFLOAT_BLOCK:
			return SPEED_ATOM_TEXTURE_BC6H_SF;
		case RD::DATA_FORMAT_BC7_UNORM_BLOCK:
			return SPEED_ATOM_TEXTURE_BC7;
		case RD::DATA_FORMAT_BC7_SRGB_BLOCK:
			return SPEED_ATOM_TEXTURE_BC7_SRGB;
		case RD::DATA_FORMAT_R16_SFLOAT:
			return SPEED_ATOM_TEXTURE_R16F;
		case RD::DATA_FORMAT_R16G16_SFLOAT:
			return SPEED_ATOM_TEXTURE_RG16F;
		case RD::DATA_FORMAT_R16G16B16A16_SFLOAT:
			return SPEED_ATOM_TEXTURE_RGBA16F;
		case RD::DATA_FORMAT_R32_SFLOAT:
			return SPEED_ATOM_TEXTURE_R32F;
		case RD::DATA_FORMAT_R32G32_SFLOAT:
			return SPEED_ATOM_TEXTURE_RG32F;
		case RD::DATA_FORMAT_R32G32B32A32_SFLOAT:
			return SPEED_ATOM_TEXTURE_RGBA32F;
		case RD::DATA_FORMAT_R16_UNORM:
			return SPEED_ATOM_TEXTURE_R16;
		case RD::DATA_FORMAT_R16G16_UNORM:
			return SPEED_ATOM_TEXTURE_RG16;
		case RD::DATA_FORMAT_R16G16B16A16_UNORM:
			return SPEED_ATOM_TEXTURE_RGBA16;
		default:
			return UINT32_MAX;
	}
}

static bool _is_float_format(uint32_t p_format) {
	return (p_format >= SPEED_ATOM_TEXTURE_RGBA16F && p_format <= SPEED_ATOM_TEXTURE_RGBA32F) || (p_format >= SPEED_ATOM_TEXTURE_BC6H_UF && p_format <= SPEED_ATOM_TEXTURE_RG32F);
}

// Lets Atom read Godot's own texture. Returns 0 when it needs a version with other values.
uint64_t AtomScene::_use_host_texture(const TextureKey &p_key) {
	static const bool disabled = OS::get_singleton()->has_environment("SPEED_ATOM_COPY_TEXTURES"); // To compare.
	if (disabled) {
		return 0;
	}
	TextureStorage::TextureLayout layout;
	const uint32_t kind = _get_texture_kind(p_key.texture);
	if (kind == UINT32_MAX || !TextureStorage::get_singleton()->texture_get_layout(p_key.texture, layout)) {
		return 0;
	}
	SpeedAtomSceneHostTexture description = {};
	description.struct_size = sizeof(description);
	const bool has_srgb = p_key.use == TEXTURE_COLOR && layout.rd_format_srgb != RD::DATA_FORMAT_MAX;
	description.format = _get_host_format(has_srgb ? layout.rd_format_srgb : layout.rd_format);
	// Godot has no sRGB version of formats such as LA8, but their colors still are.
	if (description.format == UINT32_MAX || (p_key.use == TEXTURE_COLOR && !has_srgb && !_is_float_format(description.format))) {
		return 0;
	}

	const RD::TextureSwizzle swizzles[4] = { layout.rd_view.swizzle_r, layout.rd_view.swizzle_g, layout.rd_view.swizzle_b, layout.rd_view.swizzle_a };
	uint32_t channels[4];
	for (uint32_t i = 0; i < 4; i++) {
		switch (swizzles[i]) {
			case RD::TEXTURE_SWIZZLE_IDENTITY:
				channels[i] = i;
				break;
			case RD::TEXTURE_SWIZZLE_ZERO:
				channels[i] = SPEED_ATOM_CHANNEL_ZERO;
				break;
			case RD::TEXTURE_SWIZZLE_ONE:
				channels[i] = SPEED_ATOM_CHANNEL_ONE;
				break;
			default:
				channels[i] = SPEED_ATOM_CHANNEL_R + (swizzles[i] - RD::TEXTURE_SWIZZLE_R);
				break;
		}
	}
	if (p_key.use == TEXTURE_COLOR || p_key.use == TEXTURE_RAW) {
		memcpy(description.channels, channels, sizeof(channels));
	} else {
		if (kind != SPEED_ATOM_TEXTURE_KIND_2D) {
			return 0;
		}
		description.channels[2] = SPEED_ATOM_CHANNEL_ONE;
		description.channels[3] = SPEED_ATOM_CHANNEL_ONE;
		if (p_key.use == TEXTURE_NORMAL) {
			description.channels[0] = channels[1];
			description.channels[1] = channels[0];
		} else {
			const bool is_gray = channels[0] == channels[1] && channels[0] == channels[2];
			if (p_key.scale != 255 || (p_key.use == TEXTURE_CHANNEL_GRAY && !is_gray)) {
				return 0;
			}
			description.channels[0] = channels[p_key.use == TEXTURE_CHANNEL_GRAY ? 0 : p_key.use - TEXTURE_CHANNEL_R];
			description.channels[1] = description.channels[0];
		}
	}

	const RD::TextureFormat format = RD::get_singleton()->texture_get_format(layout.rd_texture);
	description.kind = kind;
	description.width = format.width;
	description.height = format.height;
	description.mip_count = format.mipmaps;
	if (kind == SPEED_ATOM_TEXTURE_KIND_3D) {
		description.depth = format.depth;
	} else if (kind == SPEED_ATOM_TEXTURE_KIND_ARRAY) {
		description.depth = format.array_layers;
	}
	uint64_t resource = 0;
	uint64_t memory = 0;
	if (!RD::get_singleton()->texture_use_outside(layout.rd_texture, resource, memory)) {
		return 0;
	}
	description.resource = reinterpret_cast<void *>(resource);
	description.memory = reinterpret_cast<void *>(memory);
	if (!_check(api->texture_set_host(api->instance, next_texture_id, &description), "texture of Godot")) {
		return 0;
	}
	has_new_host_textures = true;
	return next_texture_id++;
}

// Gives Atom a texture of its own, that gets the contents of Godot's in every frame. Returns 0 when that is not possible.
uint64_t AtomScene::_create_live_texture(const TextureKey &p_key) {
	const RID source = TextureStorage::get_singleton()->texture_get_rd_texture(p_key.texture);
	if (!RD::get_singleton()->texture_is_valid(source)) {
		return 0;
	}
	const RD::TextureFormat source_format = RD::get_singleton()->texture_get_format(source);
	if (source_format.texture_type != RD::TEXTURE_TYPE_2D || source_format.samples != RD::TEXTURE_SAMPLES_1) {
		return 0;
	}
	uint32_t format = SPEED_ATOM_TEXTURE_RGBA16F;
	RD::DataFormat rd_format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	switch (source_format.format) {
		case RD::DATA_FORMAT_R32_SFLOAT:
			format = SPEED_ATOM_TEXTURE_R32F;
			rd_format = RD::DATA_FORMAT_R32_SFLOAT;
			break;
		case RD::DATA_FORMAT_R32G32_SFLOAT:
		case RD::DATA_FORMAT_R32G32B32_SFLOAT:
		case RD::DATA_FORMAT_R32G32B32A32_SFLOAT:
			format = SPEED_ATOM_TEXTURE_RGBA32F;
			rd_format = RD::DATA_FORMAT_R32G32B32A32_SFLOAT;
			break;
		default:
			break;
	}

	const uint64_t id = next_texture_id++;
	LiveTexture live;
	live.size = Size2i(source_format.width, source_format.height);
	uint64_t handle = 0;
	if (!_check(api->texture_create_shared(api->instance, id, format, live.size.width, live.size.height, &handle), "shared texture")) {
		return 0;
	}
	live.image = bridge->open_texture(handle, live.size, 1, 1, RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, rd_format);
	if (live.image.is_null()) {
		api->texture_remove(api->instance, id);
		return 0;
	}
	live_textures[p_key] = live;
	return id;
}

// Atom sees the result in the next frame.
void AtomScene::_draw_live_textures() {
	if (live_textures.is_empty() || last_live_textures_frame == frame) {
		return;
	}
	last_live_textures_frame = frame;
	RENDER_TIMESTAMP("Atom Live Textures");
	const TextureStorage *storage = TextureStorage::get_singleton();
	for (const KeyValue<TextureKey, LiveTexture> &E : live_textures) {
		// The owner of the contents can free them earlier than the texture.
		const RID source = storage->owns_texture(E.key.texture) ? storage->texture_get_rd_texture(E.key.texture, E.key.use == TEXTURE_COLOR) : RID();
		if (RD::get_singleton()->texture_is_valid(source)) {
			const RID framebuffer = FramebufferCacheRD::get_singleton()->get_cache(E.value.image);
			RendererRD::CopyEffects::get_singleton()->copy_to_fb_rect(source, framebuffer, Rect2i(Point2i(), E.value.size));
		}
	}
	bridge->textures_written(frame);
}

void AtomScene::_remove_texture(const TextureKey &p_key, uint64_t p_id) {
	if (p_id == 0) {
		return;
	}
	if (const LiveTexture *live = live_textures.getptr(p_key)) {
		// Godot records the commands of a frame at the end of it, so drawing to this image may still have to begin. The driver crashes
		// when Atom frees its side before that.
		removed_live_textures.push_back({ p_id, live->image, frame });
		live_textures.erase(p_key);
		return;
	}
	api->texture_remove(api->instance, p_id);
}

void AtomScene::_free_live_textures() {
	const uint64_t used_frames = RD::get_singleton()->get_frame_delay() + 1;
	for (uint32_t i = 0; i < removed_live_textures.size();) {
		const RemovedLiveTexture removed = removed_live_textures[i];
		if (frame - removed.frame > used_frames) {
			bridge->close_texture(removed.image, true);
			api->texture_remove(api->instance, removed.id);
			removed_live_textures.remove_at_unordered(i);
		} else {
			i++;
		}
	}
}

static Vector4 _to_vector4(const Variant &p_value) {
	if (p_value.get_type() == Variant::PLANE) {
		const Plane plane = p_value;
		return Vector4(plane.normal.x, plane.normal.y, plane.normal.z, plane.d);
	}
	return p_value;
}

// How a transparent material is added to the image.
static uint32_t _get_blend_flags(const SpatialShaderData *shader) {
	uint32_t flags = 0;
	switch (shader->blend_mode) {
		case MaterialStorage::ShaderData::BLEND_MODE_ADD:
			flags |= SPEED_ATOM_MATERIAL_ADD;
			break;
		case MaterialStorage::ShaderData::BLEND_MODE_SUB:
			flags |= SPEED_ATOM_MATERIAL_SUBTRACT;
			break;
		case MaterialStorage::ShaderData::BLEND_MODE_MUL:
			flags |= SPEED_ATOM_MATERIAL_MULTIPLY;
			break;
		default:
			break;
	}
	if (shader->depth_test == SpatialShaderData::DEPTH_TEST_DISABLED) {
		flags |= SPEED_ATOM_MATERIAL_NO_DEPTH_TEST;
	}
	return flags;
}

// The texture that Godot uses for a shader parameter without one.
uint64_t AtomScene::_get_default_texture(ShaderLanguage::ShaderNode::Uniform::Hint p_hint, uint32_t p_kind) {
	Color color = Color(1, 1, 1);
	switch (p_hint) {
		case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_BLACK:
			color = Color(0, 0, 0);
			break;
		case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_TRANSPARENT:
			color = Color(0, 0, 0, 0);
			break;
		case ShaderLanguage::ShaderNode::Uniform::HINT_NORMAL:
		case ShaderLanguage::ShaderNode::Uniform::HINT_ROUGHNESS_NORMAL:
			color = Color(0.5, 0.5, 1.0);
			break;
		case ShaderLanguage::ShaderNode::Uniform::HINT_ANISOTROPY:
			color = Color(1.0, 0.5, 0.0);
			break;
		default:
			break;
	}
	const uint64_t key = uint64_t(p_kind) << 32 | color.to_rgba32();
	if (const uint64_t *found = default_textures.getptr(key)) {
		return *found;
	}
	constexpr uint32_t CUBE_LAYERS = 6;
	const uint8_t pixel[4] = { uint8_t(color.get_r8()), uint8_t(color.get_g8()), uint8_t(color.get_b8()), uint8_t(color.get_a8()) };
	uint8_t pixels[CUBE_LAYERS * 4];
	for (uint32_t i = 0; i < sizeof(pixels); i++) {
		pixels[i] = pixel[i % 4];
	}
	SpeedAtomSceneTexture description = {};
	description.struct_size = sizeof(description);
	description.format = SPEED_ATOM_TEXTURE_RGBA8;
	description.width = description.height = description.mip_count = 1;
	description.kind = p_kind;
	description.depth = p_kind == SPEED_ATOM_TEXTURE_KIND_ARRAY || p_kind == SPEED_ATOM_TEXTURE_KIND_3D ? 1 : 0;
	description.data = pixels;
	description.data_size = p_kind == SPEED_ATOM_TEXTURE_KIND_CUBE ? sizeof(pixels) : sizeof(pixel);
	const uint64_t id = _check(api->texture_set(api->instance, next_texture_id, &description), "texture") ? next_texture_id++ : 0;
	default_textures[key] = id;
	return id;
}

bool AtomScene::ShaderCode::contains(const char *p_literal) {
	for (const Pair<const char *, bool> &known : found) {
		if (known.first == p_literal) {
			return known.second;
		}
	}
	const bool result = code.contains(p_literal);
	found.push_back({ p_literal, result });
	return result;
}

AtomScene::ShaderCode &AtomScene::_get_shader_code(const String &p_code) {
	ShaderCode &code = shader_codes[p_code.ptr()];
	if (code.code.is_empty()) {
		code.code = p_code;
	}
	return code;
}

// The texture that a parameter of a shader has now, which can be a shared one or the default. Null when there is none.
RID AtomScene::_get_source_texture(const MaterialStorage::Material *p_material, const ShaderCompiler::GeneratedCode::Texture &p_texture) {
	RID source;
	if (p_texture.global) {
		const MaterialStorage::GlobalShaderUniforms::Variable *variable = MaterialStorage::get_singleton()->global_shader_uniforms.variables.getptr(p_texture.name);
		if (variable) {
			source = RID(variable->override).is_valid() ? variable->override : variable->value;
		}
	} else if (const Variant *parameter = p_material->params.getptr(p_texture.name)) {
		source = *parameter;
	}
	if (source.is_null()) {
		const HashMap<int, RID> *defaults = p_material->shader->default_texture_parameter.getptr(p_texture.name);
		const RID *texture_default = defaults ? defaults->getptr(0) : nullptr;
		source = texture_default ? *texture_default : RID();
	}
	return TextureStorage::get_singleton()->owns_texture(source) ? source : RID();
}

// Sends a material with a shader that is not Godot's own. Returns false when Atom cannot show it, or not yet.
bool AtomScene::_update_shader_material(const MaterialStorage::Material *p_material, MaterialEntry &r_entry, SpeedAtomSceneMaterial &r_description) {
	const SpatialShaderData *shader = static_cast<const SpatialShaderData *>(p_material->shader->data);
	AtomShaderUse use = ATOM_SHADER_OPAQUE;
	if (shader->uses_alpha_pass()) {
		use = ATOM_SHADER_BLENDED;
		r_description.opacity_mode = SPEED_ATOM_OPACITY_BLENDED;
		r_description.flags |= _get_blend_flags(shader);
	} else if (shader->uses_discard || shader->uses_alpha_clip || shader->writes_depth) {
		use = shader->writes_depth ? ATOM_SHADER_DEPTH : ATOM_SHADER_CUTOUT;
		r_description.opacity_mode = SPEED_ATOM_OPACITY_CUTOUT;
		r_description.flags |= shader->writes_depth ? SPEED_ATOM_MATERIAL_WRITES_DEPTH : 0;
	}
	// A transparent shader that writes DEPTH compares it with that of the opaque objects itself.
	if (shader->uses_screen_texture || shader->uses_depth_texture || shader->uses_normal_texture || (use == ATOM_SHADER_BLENDED && shader->writes_depth)) {
		r_description.flags |= SPEED_ATOM_MATERIAL_READS_SCREEN;
	}
	AtomShader *&code = _get_shader_code(p_material->shader->code).shaders[use];
	if (!code) {
		code = shaders->get_shader(p_material->shader->code, p_material->shader->path_hint, use);
	}
	r_description.flags |= code->translated.material_flags;
	r_entry.shader = code;
	if (code->state != AtomShader::READY || !p_material->data) {
		return false;
	}
	if (code->id == 0) {
		LocalVector<CharString> names;
		for (const AtomShader::Pass &pass : code->passes) {
			names.push_back(pass.name.utf8());
		}
		LocalVector<SpeedAtomSceneShader> passes;
		for (const AtomShader::Pass &pass : code->passes) {
			const auto get_stage = [](const AtomCompiledStage &p_stage) {
				return SpeedAtomSceneShaderStage{ p_stage.code.ptr(), uint64_t(p_stage.code.size()), p_stage.offsets.ptr(), uint32_t(p_stage.offsets.size() / 2), 0 };
			};
			passes.push_back({ sizeof(SpeedAtomSceneShader), 0, names[passes.size()].get_data(), get_stage(pass.vertex), get_stage(pass.fragment) });
		}
		if (!_check(api->shader_set(api->instance, next_shader_id, passes.ptr(), passes.size()), "shader")) {
			code->state = AtomShader::FAILED;
			return false;
		}
		code->id = next_shader_id++;
		code->passes.clear();
	}

	Vector<uint8_t> values = r_entry.uniform_data;
	const uint32_t values_size = code->translated.texture_table_offset;
	ERR_FAIL_COND_V(uint32_t(values.size()) > values_size, false); // Not the parameters of this shader.
	const int64_t used = values.size();
	values.resize(values_size);
	memset(values.ptrw() + used, 0, values_size - used);

	LocalVector<uint64_t> texture_ids;
	for (const ShaderCompiler::GeneratedCode::Texture &texture : code->translated.textures) {
		Variant value;
		if (texture.global) {
			const MaterialStorage::GlobalShaderUniforms::Variable *variable = MaterialStorage::get_singleton()->global_shader_uniforms.variables.getptr(texture.name);
			value = variable ? (RID(variable->override).is_valid() ? variable->override : variable->value) : Variant();
		} else if (const Variant *parameter = p_material->params.getptr(texture.name)) {
			value = *parameter;
		}
		const uint32_t kind = _get_sampler_kind(texture.type);
		if (_get_texture_kind(value) != kind) {
			const HashMap<int, RID> *defaults = p_material->shader->default_texture_parameter.getptr(texture.name);
			const RID *texture_default = defaults ? defaults->getptr(0) : nullptr;
			value = texture_default && _get_texture_kind(*texture_default) == kind ? *texture_default : RID();
		}
		uint64_t id = _get_texture(value, texture.use_color ? TEXTURE_COLOR : TEXTURE_RAW, 1.0, r_entry.textures);
		if (id == 0) {
			id = _get_default_texture(texture.hint, kind);
		}
		texture_ids.push_back(id);
	}
	r_description.shader = code->id;
	r_description.values = values.ptr();
	r_description.values_size = values_size;
	r_description.textures = texture_ids.ptr();
	r_description.texture_count = texture_ids.size();
	return _check(api->material_set(api->instance, p_material->self.get_id(), &r_description), "material");
}

// The version of a material also changes when a game sets a parameter to the value that it has already, and does not
// change with the global parameters of shaders.
String AtomScene::_get_material_type(const MaterialStorage::Material *p_material) {
	const Variant *type = p_material->params.getptr("atom_type");
	return type ? String(*type) : String();
}

Dictionary AtomScene::_get_material_properties(const MaterialStorage::Material *p_material) {
	const Variant *properties = p_material->params.getptr("atom_properties");
	return properties ? Dictionary(*properties) : Dictionary();
}

bool AtomScene::_is_unchanged(const MaterialStorage::Material *p_material, const MaterialEntry &p_entry) const {
	const String type = _get_material_type(p_material);
	if (!type.is_empty() || !p_entry.type.is_empty()) {
		return type == p_entry.type && p_material->priority == p_entry.priority && _get_material_properties(p_material) == p_entry.properties;
	}
	if (!p_material->data || !p_material->shader || !p_material->shader->data || p_material->shader_type != MaterialStorage::SHADER_TYPE_3D || p_material->uniform_dirty || p_material->texture_dirty) {
		return p_entry.version == p_material->change_version;
	}
	if (p_entry.code.ptr() != p_material->shader->code.ptr() || p_entry.priority != p_material->priority) {
		return false;
	}
	const Vector<uint8_t> &data = p_material->data->get_linear_uniform_data();
	if (data.size() != p_entry.uniform_data.size() || memcmp(data.ptr(), p_entry.uniform_data.ptr(), data.size()) != 0) {
		return false;
	}
	const Vector<ShaderCompiler::GeneratedCode::Texture> &uniforms = static_cast<const SpatialShaderData *>(p_material->shader->data)->texture_uniforms;
	if (uint32_t(uniforms.size()) != p_entry.source_textures.size()) {
		return false;
	}
	for (uint32_t i = 0; i < p_entry.source_textures.size(); i++) {
		if (_get_source_texture(p_material, uniforms[i]) != p_entry.source_textures[i]) {
			return false;
		}
	}
	return true;
}

// The project settings of subsurface scattering: the distance in millimetres and the quality in Atom.
static void _get_subsurface_settings(float r_settings[4]) {
	const RendererRD::SSEffects *effects = RendererRD::SSEffects::get_singleton();
	if (!effects) {
		return;
	}
	// In Forward+ the scale is mostly a part of the screen, and in Atom a real distance. The default of Godot gives that of skin.
	constexpr float DEFAULT_SCALE = 0.05f;
	constexpr float SKIN_DISTANCE = 4.0f;
	constexpr float ATOM_PROJECTION = 2.0f; // ScreenSpaceSubsurfaceScatteringCS.azsl converts distances to twice as many pixels.
	r_settings[0] = effects->sss_get_scale() / DEFAULT_SCALE * SKIN_DISTANCE / ATOM_PROJECTION;
	switch (effects->sss_get_quality()) {
		case RSE::SUB_SURFACE_SCATTERING_QUALITY_DISABLED:
			r_settings[1] = 0.0f;
			break;
		case RSE::SUB_SURFACE_SCATTERING_QUALITY_LOW:
			r_settings[1] = 0.4f; // Atom's own value.
			break;
		case RSE::SUB_SURFACE_SCATTERING_QUALITY_MEDIUM:
			r_settings[1] = 0.7f;
			break;
		default:
			r_settings[1] = 1.0f;
			break;
	}
}

// Gives the shaders that were made of Godot's their shared values, and materials the shaders that are ready.
void AtomScene::_update_shaders() {
	if (shaders->update()) {
		for (KeyValue<RID, MaterialEntry> &E : materials) {
			if (E.value.shader) {
				E.value.version = 0;
			}
		}
	}
	if (next_shader_id == 1) {
		return; // There are none.
	}
	const MaterialStorage::GlobalShaderUniforms &globals = MaterialStorage::get_singleton()->global_shader_uniforms;
	int32_t count = 1;
	for (const KeyValue<StringName, MaterialStorage::GlobalShaderUniforms::Variable> &E : globals.variables) {
		if (E.value.buffer_index >= 0) {
			count = MAX(count, E.value.buffer_index + E.value.buffer_elements);
		}
	}
	for (const KeyValue<RID, int32_t> &E : globals.instance_buffer_pos) {
		count = MAX(count, E.value + int32_t(ShaderLanguage::MAX_INSTANCE_UNIFORM_INDICES));
	}
	// The names are those in the GLSL of AtomShaderTranslator.
	struct Header {
		float viewport[4];
		float subsurface[4];
	} header = { { float(viewport_size.x), float(viewport_size.y), 1.0f / viewport_size.x, 1.0f / viewport_size.y }, {} };
	_get_subsurface_settings(header.subsurface);
	const uint32_t values_size = count * sizeof(MaterialStorage::GlobalShaderUniforms::Value);
	shared_values.resize(sizeof(header) + values_size);
	memcpy(shared_values.ptrw(), &header, sizeof(header));
	memcpy(shared_values.ptrw() + sizeof(header), globals.buffer_values, values_size);
	_check(api->shader_globals(api->instance, RendererCompositorRD::get_singleton()->get_total_time(), shared_values.ptr(), shared_values.size()), "values of shaders");
}

static bool _is_black(const Color &p_color) {
	return p_color.r + p_color.g + p_color.b < 0.0001f;
}

// Converts Godot's StandardMaterial3D and ORMMaterial3D, which exist here only as a generated shader and its
// parameters, to Atom's StandardPBR. Other shaders are translated.
void AtomScene::_update_material(RID p_material) {
	const MaterialStorage::Material *material = MaterialStorage::get_singleton()->get_material(p_material);
	ERR_FAIL_NULL(material);
	MaterialEntry &entry = materials[p_material];
	entry.version = material->change_version;
	entry.textures.clear();
	entry.placement = AtomPlacement();
	entry.shader = nullptr;
	entry.code = String();
	entry.priority = material->priority;
	entry.uniform_data = material->data ? material->data->get_linear_uniform_data() : Vector<uint8_t>();
	entry.source_textures.clear();
	entry.type = _get_material_type(material);
	entry.properties = _get_material_properties(material);
	if (!entry.type.is_empty()) {
		_update_typed_material(material, entry);
		return;
	}

	SpeedAtomSceneMaterial description = {};
	description.struct_size = sizeof(description);
	description.base_color[0] = description.base_color[1] = description.base_color[2] = 0.5;
	description.base_color[3] = 1.0;
	description.roughness = 0.8;
	description.specular = 0.5;
	description.normal_strength = 1.0;
	description.occlusion_strength = 1.0;
	description.uv_scale[0] = description.uv_scale[1] = 1.0;
	description.render_priority = material->priority;

	if (material->shader && material->shader->data && material->shader_type == MaterialStorage::SHADER_TYPE_3D) {
		const SpatialShaderData *shader = static_cast<const SpatialShaderData *>(material->shader->data);
		ShaderCode &code = _get_shader_code(material->shader->code);
		entry.code = code.code;
		for (const ShaderCompiler::GeneratedCode::Texture &texture : shader->texture_uniforms) {
			entry.source_textures.push_back(_get_source_texture(material, texture));
		}
		const auto has = [&](const char *p_name) { return shader->uniforms.has(p_name); };
		const auto get = [&](const char *p_name) -> Variant {
			if (!shader->uniforms.has(p_name)) {
				return Variant(); // Possibly left over from a feature that is switched off.
			}
			const Variant *value = material->params.getptr(p_name);
			return value ? *value : shader->get_default_parameter(p_name);
		};
		const auto channel_of = [&](const char *p_name) -> uint32_t {
			const Vector4 mask = _to_vector4(get(p_name));
			for (int i = 0; i < 4; i++) {
				if (mask[i] > 0.9) {
					return TEXTURE_CHANNEL_R + i;
				}
			}
			return TEXTURE_CHANNEL_GRAY;
		};

		if (shader->cull_mode == RSE::CULL_MODE_DISABLED) {
			description.flags |= SPEED_ATOM_MATERIAL_DOUBLE_SIDED;
		} else if (shader->cull_mode == RSE::CULL_MODE_FRONT) {
			description.flags |= SPEED_ATOM_MATERIAL_BACK_ONLY;
		}
		if (shader->unshaded) {
			description.flags |= SPEED_ATOM_MATERIAL_UNSHADED;
		}
		// Render modes that SpatialShaderData does not keep.
		if (code.contains("ambient_light_disabled")) {
			description.flags |= SPEED_ATOM_MATERIAL_NO_AMBIENT;
		}
		if (code.contains("shadows_disabled")) {
			description.flags |= SPEED_ATOM_MATERIAL_NO_RECEIVED_SHADOWS;
		}

		const bool orm = has("texture_orm");
		const bool standard = has("albedo") && has("texture_albedo") && has("uv1_scale") && (orm || has("texture_metallic"));
		// Atom's StandardPBR cannot do these. Until the shader is ready, or when Atom cannot use it, the material is shown without them.
		const bool extended = code.contains("triplanar_texture(") || has("texture_detail_albedo") || has("texture_heightmap") || has("grow") || has("refraction") || has("proximity_fade_distance") ||
				has("clearcoat") || has("anisotropy_ratio") || has("subsurface_scattering_strength") || has("backlight") ||
				has("alpha_hash_scale") || has("distance_fade_min") || has("z_clip_scale") || has("fov_override") || has("msdf_pixel_range") || code.contains("// Albedo Texture Force sRGB: Enabled") ||
				code.contains("vec2 base_uv2 = UV2;") || code.contains("filter_nearest") || code.contains("repeat_disable") ||
				(code.contains("emission.rgb + emission_tex") && !_is_black(get("emission")) && RID(get("texture_emission")).is_valid());
		// A material that was converted to a shader can have been edited.
		const bool generated = material->shader->path_hint == "BaseMaterial3D";
		if (!standard || !generated || extended) {
			SpeedAtomSceneMaterial with_shader = description;
			if (_update_shader_material(material, entry, with_shader)) {
				entry.description = SpeedAtomSceneMaterial();
				entry.placement.uses_color = true;
				entry.placement.custom_shader = true;
				return;
			}
		}
		if (standard) {
			const Color albedo = Color(get("albedo")).srgb_to_linear();
			_store_color(albedo, 1.0, description.base_color);
			description.base_color[3] = albedo.a;
			description.base_color_texture = _get_texture(get("texture_albedo"), TEXTURE_COLOR, 1.0, entry.textures);
			if (code.contains("albedo_tex *= COLOR;")) {
				description.flags |= SPEED_ATOM_MATERIAL_VERTEX_COLOR;
			}

			if (orm) {
				const Variant texture = get("texture_orm");
				description.roughness = 1.0;
				description.roughness_texture = _get_texture(texture, TEXTURE_CHANNEL_G, 1.0, entry.textures);
				description.metallic_texture = _get_texture(texture, TEXTURE_CHANNEL_B, 1.0, entry.textures);
				if (code.contains("AO = orm_tex.r")) {
					description.occlusion_texture = _get_texture(texture, TEXTURE_CHANNEL_R, 1.0, entry.textures);
				}
			} else {
				description.metallic = get("metallic");
				description.roughness = get("roughness");
				// The reflectance is 0.16 * specular^2 in Godot, and 0.08 * specular in Atom, which has no more than that.
				const float specular = get("specular");
				description.specular = MIN(2.0f * specular * specular, 1.0f);
				if (description.metallic * 255.0f >= 0.5f) { // Otherwise the texture has no effect.
					description.metallic_texture = _get_texture(get("texture_metallic"), channel_of("metallic_texture_channel"), description.metallic, entry.textures);
				}
				uint32_t roughness_channel = TEXTURE_CHANNEL_GRAY;
				static const char *hints[] = { "texture_roughness : hint_roughness_r,", "texture_roughness : hint_roughness_g,", "texture_roughness : hint_roughness_b,", "texture_roughness : hint_roughness_a," };
				for (int i = 0; i < 4; i++) {
					if (code.contains(hints[i])) {
						roughness_channel = TEXTURE_CHANNEL_R + i;
					}
				}
				description.roughness_texture = _get_texture(get("texture_roughness"), roughness_channel, 1.0, entry.textures);
				if (has("texture_ambient_occlusion")) {
					description.occlusion_texture = _get_texture(get("texture_ambient_occlusion"), channel_of("ao_texture_channel"), 1.0, entry.textures);
				}
			}
			if (has("texture_normal")) {
				description.normal_texture = _get_texture(get("texture_normal"), TEXTURE_NORMAL, 1.0, entry.textures);
				description.normal_strength = get("normal_scale");
			}
			if (has("emission")) {
				Color emission = Color(get("emission")).srgb_to_linear();
				description.emission_texture = _get_texture(get("texture_emission"), TEXTURE_COLOR, 1.0, entry.textures);
				// Atom multiplies the color with the texture. Godot can also add them; with a black color that
				// leaves the texture alone.
				if (description.emission_texture != 0 && code.contains("emission.rgb + emission_tex") && _is_black(emission)) {
					emission = Color(1, 1, 1);
				}
				if (code.contains("emission.rgb * emission_tex") && RID(get("texture_emission")).is_null()) {
					emission = Color(0, 0, 0); // The default of the texture is black.
				}
				_store_color(emission, float(get("emission_energy")), description.emission);
			}
			const Vector3 uv_scale = get("uv1_scale");
			const Vector3 uv_offset = get("uv1_offset");
			description.uv_scale[0] = uv_scale.x;
			description.uv_scale[1] = uv_scale.y;
			description.uv_offset[0] = uv_offset.x;
			description.uv_offset[1] = uv_offset.y;

			AtomPlacement &placement = entry.placement;
			placement.uses_color = (description.flags & SPEED_ATOM_MATERIAL_VERTEX_COLOR) != 0;
			placement.srgb_color = placement.uses_color && code.contains("COLOR.rgb = mix(");
			if (code.contains("// Billboard Mode: Enabled")) {
				placement.billboard = AtomPlacement::BILLBOARD_ENABLED;
			} else if (code.contains("// Billboard Mode: Y-Billboard")) {
				placement.billboard = AtomPlacement::BILLBOARD_FIXED_Y;
			} else if (code.contains("// Billboard Mode: Particles")) {
				placement.billboard = AtomPlacement::BILLBOARD_PARTICLES;
			}
			placement.keep_scale = placement.billboard != AtomPlacement::BILLBOARD_DISABLED && code.contains("// Billboard Keep Scale: Enabled");
			placement.fixed_size = code.contains("// Fixed Size: Enabled");
			if (has("particles_anim_h_frames")) {
				placement.frames[0] = MAX(int(get("particles_anim_h_frames")), 1);
				placement.frames[1] = MAX(int(get("particles_anim_v_frames")), 1);
				placement.loop_frames = get("particles_anim_loop");
			}

			if (has("alpha_scissor_threshold")) {
				description.opacity_mode = SPEED_ATOM_OPACITY_CUTOUT;
				description.alpha_threshold = float(get("alpha_scissor_threshold")) / MAX(albedo.a, 0.001f);
			} else if (shader->uses_alpha_pass()) {
				description.opacity_mode = SPEED_ATOM_OPACITY_BLENDED;
				description.flags |= _get_blend_flags(shader);
				// Without a source of alpha in the surface this is a pane of glass, and not something that fades out.
				constexpr uint32_t NOT_GLASS = SPEED_ATOM_MATERIAL_UNSHADED | SPEED_ATOM_MATERIAL_VERTEX_COLOR | SPEED_ATOM_MATERIAL_ADD | SPEED_ATOM_MATERIAL_SUBTRACT | SPEED_ATOM_MATERIAL_MULTIPLY;
				if (description.base_color_texture == 0 && (description.flags & NOT_GLASS) == 0) {
					description.opacity_mode = SPEED_ATOM_OPACITY_TINTED;
				}
			}
		}
	}
	// Games can change a parameter in every frame that has no effect here. Materials with textures are always sent, as
	// the contents of a texture can change.
	if (entry.textures.is_empty() && memcmp(&entry.description, &description, sizeof(description)) == 0) {
		return;
	}
	entry.description = _check(api->material_set(api->instance, p_material.get_id(), &description), "material") ? description : SpeedAtomSceneMaterial();
}

void AtomScene::_update_typed_material(const MaterialStorage::Material *p_material, MaterialEntry &r_entry) {
	LocalVector<SpeedAtomSceneProperty> properties;
	LocalVector<CharString> texts; // Has to stay in place, as the properties point to it.
	properties.reserve(r_entry.properties.size());
	texts.reserve(r_entry.properties.size() * 2);
	for (const KeyValue<Variant, Variant> &E : r_entry.properties) {
		const String name = E.key;
		const Variant &value = E.value;
		if (name.ends_with("Channel")) {
			continue; // Belongs to a texture, see below.
		}
		texts.push_back(name.utf8());
		SpeedAtomSceneProperty property = {};
		property.name = texts[texts.size() - 1].get_data();
		switch (value.get_type()) {
			case Variant::STRING:
				texts.push_back(String(value).utf8());
				property.choice = texts[texts.size() - 1].get_data();
				break;
			case Variant::VECTOR2: {
				const Vector2 vector = value;
				property.value[0] = vector.x;
				property.value[1] = vector.y;
			} break;
			case Variant::VECTOR3:
				_store_vector(value, property.value);
				break;
			case Variant::VECTOR4: {
				const Vector4 vector = value;
				_store_vector(Vector3(vector.x, vector.y, vector.z), property.value);
				property.value[3] = vector.w;
			} break;
			case Variant::COLOR:
				_store_color(Color(value).srgb_to_linear(), 1.0, property.value);
				property.value[3] = 1.0f;
				break;
			case Variant::RID: {
				// Atom knows the contents of a texture from the end of its file name, Godot from what it is used for.
				const String map = name.get_slice(".", name.get_slice_count(".") - 1).to_lower();
				const bool is_color = name.contains("baseColor.") || name.contains("emissive.") || map.begins_with("basecolor");
				const bool is_normal = name.contains("normal.") || map.begins_with("normal");
				TextureUse use = is_color ? TEXTURE_COLOR : (is_normal ? TEXTURE_NORMAL : TEXTURE_RAW);
				if (const Variant *channel = r_entry.properties.getptr(name + "Channel")) { // Red when it is not there, which Atom reads by itself.
					static const char *names[] = { "Green", "Blue", "Alpha", "Gray" };
					for (uint32_t i = 0; i < std_size(names); i++) {
						use = *channel == Variant(names[i]) ? TextureUse(TEXTURE_CHANNEL_G + i) : use;
					}
				}
				property.texture = _get_texture(value, use, 1.0, r_entry.textures);
			} break;
			default:
				property.value[0] = value;
				break;
		}
		properties.push_back(property);
	}
	const Variant *vertex_color = r_entry.properties.getptr("vertexColor.enable");
	r_entry.placement.uses_color = vertex_color && bool(*vertex_color);
	r_entry.description = SpeedAtomSceneMaterial(); // So that another kind of material is always sent.

	const CharString type = r_entry.type.utf8();
	SpeedAtomSceneTypedMaterial description = {};
	description.struct_size = sizeof(description);
	description.render_priority = r_entry.priority;
	description.type = type.get_data();
	description.properties = properties.ptr();
	description.property_count = properties.size();
	_check(api->typed_material_set(api->instance, p_material->self.get_id(), &description), "material");
}

/* INSTANCES */

void AtomScene::_remove_instance(RID p_instance) {
	world->ranged_instances.erase(p_instance);
	world->multimesh_instances.erase(p_instance);
	world->billboards.erase(p_instance);
	if (CopiedInstance *copied = world->copied_instances.getptr(p_instance)) {
		for (CopiedMesh &mesh : copied->meshes) {
			_remove_copied_mesh(mesh);
		}
		world->copied_instances.erase(p_instance);
	}
	if (world->instances.erase(p_instance)) {
		api->instance_remove(api->instance, p_instance.get_id());
		has_unused = true;
	}
	if (world->lights.erase(p_instance)) {
		api->light_remove(api->instance, p_instance.get_id());
	}
	if (world->decals.erase(p_instance)) {
		api->decal_remove(api->instance, p_instance.get_id());
		has_unused = true;
	}
	if (world->probes) {
		world->probes->remove(p_instance);
	}
}

static void _store_transform(const Transform3D &p_transform, float *r_to) {
	for (int row = 0; row < 3; row++) {
		_store_vector(p_transform.basis.rows[row], &r_to[row * 4]);
		r_to[row * 4 + 3] = p_transform.origin[row];
	}
}

// For meshes, MultiMeshes and particles.
static uint32_t _get_shadow_flags(const RendererSceneCull::Instance *p_instance) {
	const uint32_t animated = static_cast<const RendererSceneCull::InstanceGeometryData *>(p_instance->base_data)->material_is_animated ? SPEED_ATOM_INSTANCE_ANIMATED : 0;
	switch (p_instance->cast_shadows) {
		case RSE::SHADOW_CASTING_SETTING_OFF:
			return SPEED_ATOM_INSTANCE_NO_SHADOW;
		case RSE::SHADOW_CASTING_SETTING_SHADOWS_ONLY:
			return animated | SPEED_ATOM_INSTANCE_SHADOW_ONLY;
		default:
			return animated;
	}
}

// The place of the values of an instance in the buffer that all shaders share.
static uint32_t _get_instance_uniforms(const RendererSceneCull::Instance *p_instance) {
	return MAX(p_instance->instance_uniforms.location(), 0); // -1 without any, or when there is no space left.
}

// With p_same only the number of copies can be another one than the last time.
bool AtomScene::_send_copies(RID p_instance, RID p_multimesh, const SpeedAtomSceneInstance &p_object, bool p_same) {
	const MeshStorage *storage = MeshStorage::get_singleton();
	if (storage->multimesh_uses_indirect(p_multimesh)) {
		WARN_PRINT_ONCE("Atom cannot draw a MultiMesh that uses indirect rendering: its instances are only known to the GPU.");
	}
	SpeedAtomSceneCopies description = {};
	description.struct_size = sizeof(description);
	description.object = p_object;
	description.transforms = storage->multimesh_get_cpu_data(p_multimesh, description.stride);
	description.count = description.transforms ? storage->multimesh_get_instances_to_draw(p_multimesh) : 0;
	description.unchanged = p_same ? description.count : 0;

	LocalVector<float> transforms;
	if (description.count > 0 && storage->multimesh_get_transform_format(p_multimesh) == RSE::MULTIMESH_TRANSFORM_2D) {
		// Only the first two rows are stored. The third one is that of an identity matrix.
		transforms.resize(description.count * 12);
		for (uint32_t i = 0; i < description.count; i++) {
			float *to = &transforms[i * 12];
			memcpy(to, description.transforms + i * description.stride, 8 * sizeof(float));
			to[8] = to[9] = to[11] = 0.0f;
			to[10] = 1.0f;
		}
		description.transforms = transforms.ptr();
		description.stride = 12;
	}
	return _check(api->instance_set_copies(api->instance, p_instance.get_id(), &description), "multimesh");
}

// Whether an object for every instance would cost more than drawing the ones that are out of sight.
static bool _is_dense(const RendererSceneCull::Instance *p_instance, RID p_multimesh, RID p_mesh) {
	MeshStorage *storage = MeshStorage::get_singleton();
	uint32_t triangles = 0;
	for (int i = 0; i < storage->mesh_get_surface_count(p_mesh); i++) {
		void *surface = storage->mesh_get_surface(p_mesh, uint32_t(i));
		if (storage->mesh_surface_has_lod(surface)) {
			return false;
		}
		triangles += storage->mesh_surface_get_vertices_drawn_count(surface) / 3;
	}
	if (triangles <= FLAT_MAX_TRIANGLES) {
		return storage->multimesh_get_instance_count(p_multimesh) >= FLAT_INSTANCES;
	}
	return triangles <= DENSE_MAX_TRIANGLES && storage->multimesh_get_instance_count(p_multimesh) >= DENSE_INSTANCES && p_instance->transform.xform(p_instance->aabb).get_longest_axis_size() <= DENSE_MAX_SIZE;
}

void AtomScene::_get_materials(const RendererSceneCull::Instance *p_instance, RID p_mesh, LocalVector<RID> &r_materials) {
	MeshEntry *mesh = meshes[p_mesh];
	bool srgb_colors = mesh->srgb_colors;
	for (const int surface : mesh->surfaces) {
		RID material = p_instance->material_override;
		if (material.is_null() && surface < p_instance->materials.size()) {
			material = p_instance->materials[surface];
		}
		if (material.is_null()) {
			material = MeshStorage::get_singleton()->mesh_surface_get_material(p_mesh, surface);
		}
		if (!MaterialStorage::get_singleton()->owns_material(material)) {
			material = RID();
		} else if (!materials.has(material)) {
			_update_material(material);
		}
		if (material.is_valid()) {
			const AtomPlacement &placement = materials[material].placement;
			srgb_colors = srgb_colors || placement.srgb_color;
			mesh->shader_colors = mesh->shader_colors || placement.custom_shader;
		}
		r_materials.push_back(material);
	}
	// The mesh has one set of colors. When both kinds of materials share it, the custom shader gets the right ones.
	srgb_colors = srgb_colors && !mesh->shader_colors;
	if (srgb_colors != mesh->srgb_colors) {
		mesh->srgb_colors = srgb_colors;
		mesh->dirty = true;
		_update_mesh(p_mesh);
	}
}

// All surfaces are placed together, so the first material that has something to say about it decides.
AtomPlacement AtomScene::_get_placement(const LocalVector<RID> &p_materials) const {
	for (const RID &material : p_materials) {
		const MaterialEntry *entry = materials.getptr(material);
		if (entry && entry->placement.needs_copies()) {
			return entry->placement;
		}
	}
	return AtomPlacement();
}

void AtomScene::_remove_copied_mesh(CopiedMesh &r_mesh) {
	if (!r_mesh.description.is_empty()) {
		api->instance_remove(api->instance, r_mesh.id);
		has_unused = true;
	}
	world->copies->free_group(r_mesh.group);
	const uint64_t id = r_mesh.id;
	r_mesh = CopiedMesh();
	r_mesh.id = id;
}

// Particles and MultiMeshes whose instances move or have something that Atom has no place for in single objects.
void AtomScene::_update_copied_instance(RID p_instance) {
	const RendererSceneCull::Instance *instance = RendererSceneCull::singleton->instance_owner.get_or_null(p_instance);
	if (!world->copies) {
		world->copies = memnew(AtomCopies(bridge));
	}
	CopiedInstance &entry = world->copied_instances[p_instance];
	const bool particles = instance->base_type == RSE::INSTANCE_PARTICLES;
	entry.node = particles && !ParticlesStorage::get_singleton()->particles_is_using_local_coords(instance->base) ? Transform3D() : instance->transform;
	// Atom's objects cannot be mirrored or skewed.
	const Basis &basis = entry.node.basis;
	entry.object = basis.is_orthogonal() && basis.determinant() > 0.0 ? entry.node : Transform3D();
	const AABB bounds = entry.object == instance->transform ? instance->aabb : entry.object.affine_inverse().xform(instance->transform.xform(instance->aabb));

	const uint32_t count = particles ? ParticlesStorage::get_singleton()->particles_get_draw_passes(instance->base) : 1;
	for (uint32_t i = count; i < entry.meshes.size(); i++) {
		_remove_copied_mesh(entry.meshes[i]);
	}
	entry.meshes.resize(count);
	for (uint32_t i = 0; i < count; i++) {
		CopiedMesh &mesh = entry.meshes[i];
		if (mesh.id == 0) {
			mesh.id = i == 0 ? p_instance.get_id() : next_copied_id++;
		}
		const RID mesh_rid = particles ? ParticlesStorage::get_singleton()->particles_get_draw_pass_mesh(instance->base, i) : MeshStorage::get_singleton()->multimesh_get_mesh(instance->base);
		if (mesh_rid.is_null() || !_update_mesh(mesh_rid)) {
			_remove_copied_mesh(mesh);
			continue;
		}
		LocalVector<RID> used_materials;
		_get_materials(instance, mesh_rid, used_materials);
		mesh.placement = _get_placement(used_materials);
		mesh.bounds = bounds;
		if (mesh.placement.follows_camera()) {
			// They can turn to any side.
			const AABB mesh_bounds = MeshStorage::get_singleton()->mesh_get_aabb(mesh_rid);
			mesh.bounds.grow_by(MAX(mesh_bounds.position.length(), mesh_bounds.get_end().length()));
		}

		LocalVector<uint64_t> material_ids;
		for (const RID &material : used_materials) {
			material_ids.push_back(material.get_id());
		}
		SpeedAtomSceneInstance description = {};
		description.struct_size = sizeof(description);
		_store_transform(entry.object, description.transform);
		description.mesh = mesh_rid.get_id();
		description.material_count = material_ids.size();
		description.lod_bias = MAX(instance->lod_bias, 0.001f);
		description.layers = instance->layer_mask;
		description.flags = SPEED_ATOM_INSTANCE_GPU_COPIES | _get_shadow_flags(instance);
		description.shader_data = _get_instance_uniforms(instance);
		bool same_materials = mesh.materials.size() == used_materials.size();
		for (uint32_t j = 0; same_materials && j < used_materials.size(); j++) {
			same_materials = mesh.materials[j] == used_materials[j];
		}
		if (!_replace_if_changed(mesh.description, description) && same_materials && mesh.mesh == mesh_rid) {
			continue;
		}
		has_unused = has_unused || !same_materials || mesh.mesh != mesh_rid;
		description.materials = material_ids.ptr();
		mesh.mesh = mesh_rid;
		mesh.materials = used_materials;
		if (!_check(api->instance_set(api->instance, mesh.id, &description), particles ? "particle system" : "multimesh")) {
			_remove_copied_mesh(mesh);
		}
	}
}

// Finds the copies on the GPU. Returns false when there is nothing to draw.
bool AtomScene::_get_copies(RID p_base, RSE::InstanceType p_type, AtomCopies::Source &r_source) {
	uint32_t offset = 0;
	uint32_t previous_offset = 0;
	if (p_type == RSE::INSTANCE_PARTICLES) {
		ParticlesStorage *storage = ParticlesStorage::get_singleton();
		if (storage->particles_is_inactive(p_base)) {
			return false;
		}
		uint32_t trail_divisor = 1;
		r_source.count = storage->particles_get_amount(p_base, trail_divisor);
		if (trail_divisor > 1) {
			WARN_PRINT_ONCE("Atom does not show the trails of particles yet, so particle systems with trails are not drawn.");
			return false;
		}
		r_source.buffer = storage->particles_get_instance_buffer(p_base);
		storage->particles_get_instance_buffer_motion_vectors_offsets(p_base, offset, previous_offset);
		r_source.stride = 20;
		r_source.color_offset = 12;
		r_source.custom_offset = 16;
		r_source.track_motion = storage->particles_has_stable_order(p_base);
		r_source.version = frame; // They always move.
	} else {
		MeshStorage *storage = MeshStorage::get_singleton();
		r_source.count = storage->multimesh_get_instances_to_draw(p_base);
		r_source.buffer = storage->_multimesh_get_buffer_rd_rid(p_base);
		storage->_multimesh_get_motion_vectors_offsets(p_base, offset, previous_offset);
		r_source.transform_2d = storage->multimesh_get_transform_format(p_base) == RSE::MULTIMESH_TRANSFORM_2D;
		r_source.stride = r_source.transform_2d ? 8 : 12;
		if (storage->multimesh_uses_colors(p_base)) {
			r_source.color_offset = r_source.stride;
			r_source.stride += 4;
		}
		if (storage->multimesh_uses_custom_data(p_base)) {
			r_source.custom_offset = r_source.stride;
			r_source.stride += 4;
		}
		r_source.track_motion = true;
		r_source.version = storage->multimesh_get_change_version(p_base);
	}
	r_source.offset = offset * r_source.stride;
	return r_source.buffer.is_valid() && r_source.count > 0;
}

// Shows what was drawn in the last frame, and draws the copies for the next one.
void AtomScene::_draw_copies() {
	if (!world->copies || world->last_copies_frame == frame) {
		return;
	}
	world->last_copies_frame = frame;
	world->copies->begin_frame();
	const RendererSceneCull *cull = RendererSceneCull::singleton;
	const auto for_each_mesh = [&](auto &&p_function) {
		for (KeyValue<RID, CopiedInstance> &E : world->copied_instances) {
			const RendererSceneCull::Instance *instance = cull->instance_owner.get_or_null(E.key);
			AtomCopies::Source source;
			if (!instance || !_get_copies(instance->base, instance->base_type, source)) {
				source = AtomCopies::Source();
			}
			for (CopiedMesh &mesh : E.value.meshes) {
				if (mesh.mesh.is_valid()) {
					p_function(E.value, mesh, source);
				}
			}
		}
	};
	for_each_mesh([&](CopiedInstance &p_instance, CopiedMesh &p_mesh, const AtomCopies::Source &p_source) {
		world->copies->begin_group(p_mesh.group);
		SpeedAtomSceneGpuCopies description = {};
		description.struct_size = sizeof(description);
		description.first = p_mesh.group.shown_first;
		description.count = p_mesh.group.shown_count;
		_store_vector(p_mesh.bounds.position, description.bounds_min);
		_store_vector(p_mesh.bounds.get_end(), description.bounds_max);
		if (_replace_if_changed(p_mesh.copies, description)) {
			_check(api->instance_set_gpu_copies(api->instance, p_mesh.id, &description), "range of copies");
		}
		world->copies->prepare(p_mesh.group, p_source.count);
	});
	for_each_mesh([&](CopiedInstance &p_instance, CopiedMesh &p_mesh, const AtomCopies::Source &p_source) {
		world->copies->draw(p_mesh.group, p_source, p_mesh.placement, p_instance.node, p_instance.object, world->camera, world->fixed_scale);
	});
	world->copies->end_frame(frame);
}

void AtomScene::_update_billboards() {
	for (KeyValue<RID, BillboardEntry> &E : world->billboards) {
		const RendererSceneCull::Instance *instance = RendererSceneCull::singleton->instance_owner.get_or_null(E.key);
		if (!instance) {
			continue;
		}
		const Transform3D transform = E.value.placement.apply(instance->transform, world->camera, world->fixed_scale);
		if (transform != E.value.sent) {
			E.value.sent = transform;
			float rows[12];
			_store_transform(transform, rows);
			_check(api->instance_set_transform(api->instance, E.key.get_id(), rows), "transform");
		}
	}
}

void AtomScene::_update_instance(RID p_instance) {
	const RendererSceneCull::Instance *instance = RendererSceneCull::singleton->instance_owner.get_or_null(p_instance);
	const bool shown = instance && instance->visible && instance->scenario && instance->scenario->self == world->scenario;
	if (shown && instance->base_type == RSE::INSTANCE_LIGHT) {
		if (sync_lighting && !world->lights.has(p_instance)) {
			world->lights[p_instance] = LightEntry(); // Sent by the light update of this frame.
		}
		return;
	}
	if (shown && instance->base_type == RSE::INSTANCE_DECAL) {
		if (!world->decals.has(p_instance)) {
			world->decals[p_instance] = DecalEntry(); // The same.
		}
		return;
	}
	if (shown && instance->base_type == RSE::INSTANCE_REFLECTION_PROBE) {
		if (world->probes) {
			world->probes->add(p_instance);
		}
		return;
	}
	if (shown && is_overlay(instance->layer_mask)) {
		_remove_instance(p_instance);
		return;
	}
	if (shown && instance->base_type == RSE::INSTANCE_PARTICLES) {
		if (world->instances.has(p_instance)) {
			_remove_instance(p_instance);
		}
		_update_copied_instance(p_instance);
		_update_range_state(p_instance, instance);
		return;
	}
	const RID multimesh = shown && instance->base_type == RSE::INSTANCE_MULTIMESH ? instance->base : RID();
	RID mesh_rid;
	if (multimesh.is_valid()) {
		mesh_rid = MeshStorage::get_singleton()->multimesh_get_mesh(multimesh);
	} else if (shown && instance->base_type == RSE::INSTANCE_MESH) {
		mesh_rid = instance->base;
	}
	if (multimesh.is_null() && world->copied_instances.has(p_instance)) {
		_remove_instance(p_instance);
	}
	if (const InstanceEntry *previous = world->instances.getptr(p_instance); previous && previous->multimesh.is_valid() != multimesh.is_valid()) {
		_remove_instance(p_instance);
	}
	const MultiMeshState *old_state = world->multimesh_instances.getptr(p_instance);
	const bool known_multimesh = old_state != nullptr;
	MultiMeshState state = old_state ? *old_state : MultiMeshState();
	const bool drawable = mesh_rid.is_valid() && _update_mesh(mesh_rid);
	if (!drawable) {
		_remove_instance(p_instance);
	}
	if (multimesh.is_valid()) {
		// Also when it cannot be shown yet: it may get a mesh later.
		const uint64_t version = MeshStorage::get_singleton()->multimesh_get_change_version(multimesh);
		state.version = version;
		// Showing more or fewer of them moves nothing.
		const uint64_t data_version = MeshStorage::get_singleton()->multimesh_get_data_version(multimesh);
		if (data_version != state.data_version) {
			state.changes = known_multimesh && frame - state.last_change_frame <= MOVING_INTERVAL_FRAMES ? state.changes + 1 : 0;
			state.moves = state.moves || state.changes >= MOVING_CHANGES;
			state.data_version = data_version;
			state.last_change_frame = frame;
		}
		world->multimesh_instances[p_instance] = state;
	}
	if (!drawable) {
		return;
	}

	LocalVector<RID> used_materials;
	_get_materials(instance, mesh_rid, used_materials);
	const AtomPlacement placement = _get_placement(used_materials);
	if (multimesh.is_valid()) {
		// Atom handles every instance as an object of its own as long as that is possible: then those out of sight are skipped, and
		// each has its own LOD.
		const MeshStorage *storage = MeshStorage::get_singleton();
		const bool as_one = !storage->multimesh_uses_indirect(multimesh) &&
				(state.moves || _is_dense(instance, multimesh, mesh_rid) || placement.follows_camera() || placement.frames[0] * placement.frames[1] > 1 || (placement.uses_color && storage->multimesh_uses_colors(multimesh)) || (placement.custom_shader && storage->multimesh_uses_custom_data(multimesh)));
		if (as_one != world->copied_instances.has(p_instance)) {
			_remove_instance(p_instance);
			world->multimesh_instances[p_instance] = state;
		}
		if (as_one) {
			_update_copied_instance(p_instance);
			_update_range_state(p_instance, instance);
			return;
		}
	}

	SpeedAtomSceneInstance description = {};
	description.struct_size = sizeof(description);
	if (multimesh.is_null() && placement.follows_camera()) {
		BillboardEntry &billboard = world->billboards[p_instance];
		billboard.placement = placement;
		billboard.sent = placement.apply(instance->transform, world->camera, world->fixed_scale);
		_store_transform(billboard.sent, description.transform);
	} else {
		world->billboards.erase(p_instance);
		_store_transform(instance->transform, description.transform);
	}
	description.layers = instance->layer_mask;
	description.flags = _get_shadow_flags(instance);
	description.shader_data = _get_instance_uniforms(instance);

	SpeedAtomScenePose pose = {};
	pose.struct_size = sizeof(pose);
	if (multimesh.is_null() && instance->skeleton.is_valid()) {
		pose.matrices = MeshStorage::get_singleton()->skeleton_get_cpu_data(instance->skeleton);
		pose.bone_count = pose.matrices ? MeshStorage::get_singleton()->skeleton_get_bone_count(instance->skeleton) : 0;
	}
	if (multimesh.is_null() && instance->mesh_instance.is_valid()) {
		const Span<float> shape_weights = MeshStorage::get_singleton()->mesh_instance_get_blend_shape_weights(instance->mesh_instance);
		pose.shape_count = shape_weights.size();
		pose.shape_weights = shape_weights.ptr();
	}
	_store_vector(instance->aabb.position, pose.bounds_min);
	_store_vector(instance->aabb.get_end(), pose.bounds_max);
	const bool posed = pose.bone_count > 0 || pose.shape_count > 0;

	_update_range_state(p_instance, instance);

	const InstanceEntry *entry = world->instances.getptr(p_instance);
	bool same_object = entry && entry->mesh == mesh_rid && entry->lod_bias == instance->lod_bias && entry->bone_count == pose.bone_count && entry->shape_count == pose.shape_count && entry->layers == description.layers && entry->flags == description.flags && entry->shader_data == description.shader_data && entry->materials.size() == used_materials.size();
	for (uint32_t i = 0; same_object && i < used_materials.size(); i++) {
		same_object = entry->materials[i] == used_materials[i];
	}
	if (same_object && multimesh.is_null()) {
		_check(api->instance_set_transform(api->instance, p_instance.get_id(), description.transform), "transform");
		if (posed) {
			_check(api->instance_set_pose(api->instance, p_instance.get_id(), &pose), "pose");
		}
		return;
	}

	LocalVector<uint64_t> material_ids;
	for (const RID &material : used_materials) {
		material_ids.push_back(material.get_id());
	}
	description.mesh = mesh_rid.get_id();
	description.material_count = material_ids.size();
	description.materials = material_ids.ptr();
	description.lod_bias = MAX(instance->lod_bias, 0.001f);
	description.pose = posed ? &pose : nullptr;
	description.range_end = multimesh.is_valid() ? AtomCopyRanges::get(multimesh) : 0.0f;
	const bool same_copies = same_object && entry->multimesh == multimesh && entry->data_version == state.data_version && entry->transform == instance->transform && entry->range_end == description.range_end;
	const bool sent = multimesh.is_valid() ? _send_copies(p_instance, multimesh, description, same_copies) : _check(api->instance_set(api->instance, p_instance.get_id(), &description), "mesh instance");
	if (!sent) {
		_remove_instance(p_instance);
		return;
	}
	has_unused = has_unused || entry != nullptr;
	InstanceEntry &stored = world->instances[p_instance];
	stored.multimesh = multimesh;
	stored.mesh = mesh_rid;
	stored.materials = used_materials;
	stored.lod_bias = instance->lod_bias;
	stored.bone_count = pose.bone_count;
	stored.shape_count = pose.shape_count;
	stored.layers = description.layers;
	stored.flags = description.flags;
	stored.shader_data = description.shader_data;
	stored.data_version = state.data_version;
	stored.transform = instance->transform;
	stored.range_end = description.range_end;
	stored.only_transform = multimesh.is_null() && !posed && instance->skeleton.is_null() && instance->mesh_instance.is_null() && !placement.follows_camera();
}

// Runs on several threads. Nothing changes the scene in the meantime.
void AtomScene::_prepare_moves(uint32_t p_batch, void *p_unused) {
	const uint32_t end = MIN((p_batch + 1) * MOVES_PER_BATCH, moves.instances.size());
	for (uint32_t i = p_batch * MOVES_PER_BATCH; i < end; i++) {
		const RID rid = moves.instances[i];
		const InstanceEntry *entry = world->instances.getptr(rid);
		const RendererSceneCull::Instance *instance = entry && entry->only_transform ? RendererSceneCull::singleton->instance_owner.get_or_null(rid) : nullptr;
		moves.ids[i] = instance ? rid.get_id() : 0;
		if (instance) {
			_store_transform(instance->transform, &moves.transforms[i * 12]);
		}
	}
}

void AtomScene::_send_moves() {
	moves.instances.clear();
	for (const RID &instance : world->moved_instances) {
		if (!world->changed_instances.has(instance)) {
			moves.instances.push_back(instance);
		}
	}
	world->moved_instances.clear();
	const uint32_t count = moves.instances.size();
	if (count == 0) {
		return;
	}
	moves.ids.resize(count);
	moves.transforms.resize(count * 12);
	const uint32_t batches = Math::division_round_up(count, MOVES_PER_BATCH);
	if (batches == 1) {
		_prepare_moves(0, nullptr);
	} else {
		const WorkerThreadPool::GroupID task = WorkerThreadPool::get_singleton()->add_template_group_task(this, &AtomScene::_prepare_moves, (void *)nullptr, batches, -1, true, SNAME("AtomMoves"));
		WorkerThreadPool::get_singleton()->wait_for_group_task_completion(task);
	}

	uint32_t sent = 0;
	for (uint32_t i = 0; i < count; i++) {
		if (moves.ids[i] == 0) {
			world->changed_instances.insert(moves.instances[i]);
			continue;
		}
		if (sent != i) {
			moves.ids[sent] = moves.ids[i];
			memcpy(&moves.transforms[sent * 12], &moves.transforms[i * 12], 12 * sizeof(float));
		}
		sent++;
	}
	if (sent > 0) {
		_check(api->instances_set_transform(api->instance, sent, moves.ids.ptr(), moves.transforms.ptr()), "transforms");
	}
}

void AtomScene::_set_visible(RID p_instance, bool p_visible) {
	if (const CopiedInstance *copied = world->copied_instances.getptr(p_instance)) {
		for (const CopiedMesh &mesh : copied->meshes) {
			if (!mesh.description.is_empty()) {
				_check(api->instance_set_visible(api->instance, mesh.id, p_visible), "visibility");
			}
		}
	} else if (world->instances.has(p_instance)) {
		_check(api->instance_set_visible(api->instance, p_instance.get_id(), p_visible), "visibility");
	}
}

void AtomScene::_update_range_state(RID p_instance, const RendererSceneCull::Instance *p_source) {
	const bool ranged = p_source->visibility_range_begin > 0.0f || p_source->visibility_range_end > 0.0f || p_source->visibility_parent;
	if (ranged && !world->ranged_instances.has(p_instance)) {
		world->ranged_instances[p_instance] = true;
	} else if (!ranged) {
		const bool *was_visible = world->ranged_instances.getptr(p_instance);
		if (was_visible && !*was_visible) {
			_set_visible(p_instance, true);
		}
		world->ranged_instances.erase(p_instance);
	}
}

void AtomScene::_update_visibility_ranges(const Vector3 &p_camera_position) {
	RendererSceneCull *cull = RendererSceneCull::singleton;
	for (KeyValue<RID, bool> &E : world->ranged_instances) {
		const RendererSceneCull::Instance *instance = cull->instance_owner.get_or_null(E.key);
		const bool visible = instance && !cull->is_hidden_by_visibility_range(instance, p_camera_position);
		if (visible != E.value) {
			_set_visible(E.key, visible);
			E.value = visible;
		}
	}
}

/* LIGHTING */

void AtomScene::_update_light(RID p_light_instance, LightEntry &p_entry, const Vector3 &p_camera_position, uint32_t p_visible_layers, float p_exposure) {
	const RendererSceneCull::Instance *instance = RendererSceneCull::singleton->instance_owner.get_or_null(p_light_instance);
	ERR_FAIL_NULL(instance);
	LightStorage *storage = LightStorage::get_singleton();
	const RID light = instance->base;
	const uint64_t version = storage->light_get_change_version(light);
	const bool physical = GLOBAL_GET_CACHED(bool, "rendering/lights_and_shadows/use_physical_light_units");
	const bool visible = (instance->layer_mask & p_visible_layers) != 0;
	Vector2 contact_shadow;
	if (GLOBAL_GET_CACHED(bool, "rendering/atom/contact_shadows")) {
		contact_shadow.x = GLOBAL_GET_CACHED(float, "rendering/atom/contact_shadow_length");
		contact_shadow.y = GLOBAL_GET_CACHED(float, "rendering/atom/contact_shadow_thickness") * 0.01f;
	}
	// A light with a distance fade also depends on the camera.
	if (p_entry.visible == visible && p_entry.light == light && p_entry.version == version && p_entry.transform == instance->transform && p_entry.exposure == p_exposure &&
			p_entry.physical == physical && p_entry.contact_shadow == contact_shadow && !storage->light_is_distance_fade_enabled(light)) {
		return;
	}
	p_entry.visible = visible;
	p_entry.light = light;
	p_entry.version = version;
	p_entry.transform = instance->transform;
	p_entry.exposure = p_exposure;
	p_entry.physical = physical;
	p_entry.contact_shadow = contact_shadow;

	const RSE::LightType type = storage->light_get_type(light);
	const auto param = [&](RSE::LightParam p_param) { return storage->light_get_param(light, p_param); };

	SpeedAtomSceneLight description = {};
	description.struct_size = sizeof(description);
	description.flags = storage->light_has_shadow(light) ? SPEED_ATOM_LIGHT_SHADOW : 0;
	_store_vector(instance->transform.origin, description.position);
	_store_vector(-instance->transform.basis.get_column(Vector3::AXIS_Z).normalized(), description.direction);
	description.range = param(RSE::LIGHT_PARAM_RANGE);
	description.radius = param(RSE::LIGHT_PARAM_SIZE);
	description.shadow_distance = param(RSE::LIGHT_PARAM_SHADOW_MAX_DISTANCE);
	description.cone_outer = Math::deg_to_rad(CLAMP(param(RSE::LIGHT_PARAM_SPOT_ANGLE), 0.1f, 89.0f));
	// Atom's light fades smoothly from the inner to the outer cone. Match the angle at which Godot's has half its strength.
	const float cos_outer = Math::cos(description.cone_outer);
	const float cos_half = 1.0f - Math::pow(0.5f, MAX(param(RSE::LIGHT_PARAM_SPOT_ATTENUATION), 0.001f)) * (1.0f - cos_outer);
	description.cone_inner = Math::acos(CLAMP(2.0f * cos_half - cos_outer, cos_outer, 1.0f));
	// A light that this camera does not show stays, as another camera may show it in the same frame, but it reaches nothing.
	description.layers = visible ? storage->light_get_cull_mask(light) : 0;
	description.fog_energy = visible ? MAX(param(RSE::LIGHT_PARAM_VOLUMETRIC_FOG_ENERGY), 0.0f) : 0.0f;

	// Godot's plain energy is the light reflected by a white surface, so a light of energy 1 is pi lux.
	float energy = param(RSE::LIGHT_PARAM_ENERGY) * p_exposure * (physical ? param(RSE::LIGHT_PARAM_INTENSITY) : float(Math::PI));
	if (type != RSE::LIGHT_DIRECTIONAL && storage->light_is_distance_fade_enabled(light)) {
		// The same fades as in LightStorage::update_light_buffers.
		const float distance = p_camera_position.distance_to(instance->transform.origin);
		const float length = MAX(storage->light_get_distance_fade_length(light), 0.0001f);
		energy *= Math::smoothstep(0.0f, 1.0f, 1.0f - (distance - storage->light_get_distance_fade_begin(light)) / length);
		if (distance > storage->light_get_distance_fade_shadow(light) + length) {
			description.flags &= ~SPEED_ATOM_LIGHT_SHADOW;
		}
	}
	switch (type) {
		case RSE::LIGHT_DIRECTIONAL: {
			description.type = SPEED_ATOM_LIGHT_DIRECTIONAL;
			// Atom also uses the size for the highlights of the sun, which would disappear without one.
			description.angular_diameter = param(RSE::LIGHT_PARAM_SIZE) > 0.0f ? param(RSE::LIGHT_PARAM_SIZE) : 0.5f;
			description.shadow_bias = param(RSE::LIGHT_PARAM_SHADOW_BIAS) / 0.1f; // Relative to the defaults of DirectionalLight3D.
			description.shadow_normal_bias = param(RSE::LIGHT_PARAM_SHADOW_NORMAL_BIAS) / 2.0f;
			const RSE::LightDirectionalShadowMode mode = storage->light_directional_get_shadow_mode(light);
			description.cascade_count = mode == RSE::LIGHT_DIRECTIONAL_SHADOW_ORTHOGONAL ? 1 : (mode == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_2_SPLITS ? 2 : 4);
			description.shadow_distance = MAX(description.shadow_distance, 1.0f);
			description.contact_shadow_length = contact_shadow.x;
			description.contact_shadow_thickness = contact_shadow.y;
			float end = 0.0;
			for (uint32_t i = 0; i < description.cascade_count; i++) {
				const float part = i + 1 == description.cascade_count ? 1.0f : param(RSE::LightParam(RSE::LIGHT_PARAM_SHADOW_SPLIT_1_OFFSET + i));
				end = MAX(end + 0.001f, part * description.shadow_distance);
				description.cascade_ends[i] = end;
			}
			if (storage->light_directional_get_blend_splits(light)) {
				description.flags |= SPEED_ATOM_LIGHT_BLEND_CASCADES;
			}
			if (storage->light_directional_get_sky_mode(light) == RSE::LIGHT_DIRECTIONAL_SKY_MODE_SKY_ONLY) {
				energy = 0.0;
			}
		} break;
		case RSE::LIGHT_AREA: {
			description.type = SPEED_ATOM_LIGHT_AREA;
			const Vector2 size = storage->light_area_get_size(light);
			description.size[0] = size.x;
			description.size[1] = size.y;
			_store_vector(instance->transform.basis.get_column(Vector3::AXIS_Y).normalized(), description.up);
			if (physical) {
				energy /= float(Math::PI * 2.0); // Same as LightStorage.
			}
			if (storage->light_area_get_normalize_energy(light)) {
				energy /= MAX(size.x * size.y, 0.0001f);
			}
			energy *= MIN(Math::pow(MAX(description.range * 0.5f, 1.0f), 2.0f - param(RSE::LIGHT_PARAM_ATTENUATION)), 1.0f);
			if (size.x <= 0.0f || size.y <= 0.0f) {
				energy = 0.0;
			}
			if (storage->light_has_shadow(light)) {
				WARN_PRINT_ONCE("Atom's area lights cast no shadows.");
			}
			if (storage->light_area_get_texture(light).is_valid()) {
				WARN_PRINT_ONCE("Atom's area lights show no texture.");
			}
		} break;
		case RSE::LIGHT_OMNI:
		case RSE::LIGHT_SPOT: {
			description.type = type == RSE::LIGHT_OMNI ? SPEED_ATOM_LIGHT_POINT : SPEED_ATOM_LIGHT_SPOT;
			if (physical) {
				energy /= float(type == RSE::LIGHT_OMNI ? Math::PI * 4.0 : Math::PI); // Lumen to candela.
			} else {
				// Atom's lights fade with the square of the distance. Match Godot's falloff halfway the range.
				const float reference = MAX(description.range * 0.5f, 1.0f);
				energy *= Math::pow(reference, 2.0f - param(RSE::LIGHT_PARAM_ATTENUATION));
			}
		} break;
		default:
			return;
	}
	Vector<uint8_t> &sent = p_entry.sent;
	if (energy <= 0.0f || storage->light_is_negative(light)) {
		if (!sent.is_empty()) {
			api->light_remove(api->instance, p_light_instance.get_id());
			sent.clear();
		}
		return;
	}
	_store_color(storage->light_get_color(light).srgb_to_linear(), energy, description.intensity);

	if (_replace_if_changed(sent, description)) {
		_check(api->light_set(api->instance, p_light_instance.get_id(), &description), "light");
	}
}

void AtomScene::_update_decals(const Vector3 &p_camera_position, uint32_t p_visible_layers) {
	TextureStorage *storage = TextureStorage::get_singleton();
	struct Shown {
		RID instance;
		float depth = 0.0f;
		bool operator<(const Shown &p_other) const { return depth < p_other.depth; }
	};
	LocalVector<Shown> shown;
	for (KeyValue<RID, DecalEntry> &E : world->decals) {
		const RendererSceneCull::Instance *instance = RendererSceneCull::singleton->instance_owner.get_or_null(E.key);
		bool visible = instance && instance->base_type == RSE::INSTANCE_DECAL && (instance->layer_mask & p_visible_layers) != 0;
		if (visible) {
			const Vector3 size = storage->decal_get_size(instance->base) * instance->transform.basis.get_scale_abs();
			visible = size.x > CMP_EPSILON && size.y > CMP_EPSILON && size.z > CMP_EPSILON;
		}
		if (visible) {
			shown.push_back({ E.key, float(p_camera_position.distance_to(instance->transform.origin) - instance->sorting_offset) });
		} else if (!E.value.sent.is_empty()) {
			api->decal_remove(api->instance, E.key.get_id());
			E.value.sent.clear();
		}
	}
	shown.sort(); // The same order as in Forward+: the closest one is on top.

	for (uint32_t i = 0; i < shown.size(); i++) {
		const RID id = shown[i].instance;
		DecalEntry &entry = world->decals[id];
		const RendererSceneCull::Instance *instance = RendererSceneCull::singleton->instance_owner.get_or_null(id);
		const RID decal = instance->base;
		bool same_textures = true;
		for (int j = 0; j < RSE::DECAL_TEXTURE_MAX; j++) {
			same_textures = same_textures && entry.sources[j] == storage->decal_get_texture(decal, RSE::DecalTexture(j));
		}
		if (!same_textures) {
			entry.textures.clear();
			has_unused = true;
			for (int j = 0; j < RSE::DECAL_TEXTURE_MAX; j++) {
				const bool has_color = j == RSE::DECAL_TEXTURE_ALBEDO || j == RSE::DECAL_TEXTURE_EMISSION;
				entry.sources[j] = storage->decal_get_texture(decal, RSE::DecalTexture(j));
				entry.ids[j] = _get_texture(entry.sources[j], has_color ? TEXTURE_COLOR : TEXTURE_RAW, 1.0, entry.textures);
			}
		}

		SpeedAtomSceneDecal description = {};
		description.struct_size = sizeof(description);
		description.layers = storage->decal_get_cull_mask(decal);
		const uint32_t order = shown.size() - 1 - i;
		description.order = shown.size() <= 256 ? order : uint32_t(uint64_t(order) * 255 / (shown.size() - 1));
		const Transform3D &transform = instance->transform;
		const Vector3 half_size = storage->decal_get_size(decal) * transform.basis.get_scale_abs() * 0.5f;
		const Basis axes = transform.basis.orthonormalized();
		for (int j = 0; j < 3; j++) {
			const Vector3 axis = axes.get_column(j);
			description.position[j] = transform.origin[j];
			description.half_size[j] = half_size[j];
			for (int k = 0; k < 3; k++) {
				description.axes[j * 3 + k] = axis[k];
			}
		}
		float fade = 1.0f;
		if (storage->decal_is_distance_fade_enabled(decal)) {
			const float begin = storage->decal_get_distance_fade_begin(decal);
			const float length = storage->decal_get_distance_fade_length(decal);
			const float distance = p_camera_position.distance_to(transform.origin);
			if (distance > begin) {
				fade = Math::smoothstep(0.0f, 1.0f, 1.0f - (distance - begin) / MAX(length, 0.001f));
			}
			description.max_distance = begin + length;
		}
		const Color color = storage->decal_get_modulate(decal);
		_store_color(color.srgb_to_linear(), 1.0, description.color);
		description.color[3] = color.a * fade;
		description.color_mix = storage->decal_get_albedo_mix(decal);
		description.emission = storage->decal_get_emission_energy(decal) * fade;
		description.upper_fade = storage->decal_get_upper_fade(decal);
		description.lower_fade = storage->decal_get_lower_fade(decal);
		description.normal_fade = storage->decal_get_normal_fade(decal);
		description.color_texture = entry.ids[RSE::DECAL_TEXTURE_ALBEDO];
		description.normal_texture = entry.ids[RSE::DECAL_TEXTURE_NORMAL];
		description.orm_texture = entry.ids[RSE::DECAL_TEXTURE_ORM];
		description.emission_texture = entry.ids[RSE::DECAL_TEXTURE_EMISSION];
		if (_replace_if_changed(entry.sent, description)) {
			_check(api->decal_set(api->instance, id.get_id(), &description), "decal");
		}
	}
}

void AtomScene::_remove_terrain() {
	if (world->terrain.source != 0) {
		api->terrain_set(api->instance, nullptr);
		world->terrain = TerrainEntry();
		has_unused = true;
	}
}

void AtomScene::_update_terrain() {
	TerrainEntry &entry = world->terrain;
	const auto belongs_to = [](const World *p_world, const AtomTerrainSource *p_source) {
		return p_source && p_source->settings.region_size > 0 && p_source->scenario == p_world->scenario;
	};
	const auto is_shown = [&](const World *p_world, const AtomTerrainSource *p_source) {
		return belongs_to(p_world, p_source) && p_source->visible;
	};
	const AtomTerrainSource *source = AtomTerrainSource::all.getptr(entry.source);
	bool is_new = false;
	if (!is_shown(world, source)) {
		if (!belongs_to(world, source)) {
			source = nullptr; // Otherwise it is hidden, and stays until another one needs its place.
		}
		for (const KeyValue<uint64_t, AtomTerrainSource> &E : AtomTerrainSource::all) {
			if (is_shown(world, &E.value)) {
				_remove_terrain();
				entry.source = E.key;
				source = &E.value;
				is_new = true;
				break;
			}
		}
		if (!source) {
			_remove_terrain();
			return;
		}
	}
	if (is_new) {
		// Atom has one terrain at a time.
		World *current = world;
		for (World *other : worlds) {
			if (other == current || other->terrain.source == 0) {
				continue;
			}
			if (is_shown(other, AtomTerrainSource::all.getptr(other->terrain.source)) && frame - other->last_frame <= UNUSED_WORLD_FRAMES) {
				WARN_PRINT_ONCE("Atom shows the terrain of one 3D world at a time.");
				entry.source = 0;
				return;
			}
			if (_select_world(other)) {
				_remove_terrain();
			}
			ERR_FAIL_COND(!_select_world(current));
		}
	}

	const AtomTerrainSource::Settings &settings = source->settings;
	if (entry.version != source->version || entry.is_visible != source->visible) {
		LocalVector<uint64_t> layers;
		for (const RID &material : settings.layers) {
			if (material.is_valid() && !materials.has(material)) {
				_update_material(material);
			}
			layers.push_back(material.get_id());
		}
		SpeedAtomSceneTerrain description = {};
		description.struct_size = sizeof(description);
		description.flags = (settings.height_blending ? SPEED_ATOM_TERRAIN_HEIGHT_BLENDING : 0) | (settings.tint ? SPEED_ATOM_TERRAIN_TINT : 0) | (source->visible ? 0 : SPEED_ATOM_TERRAIN_HIDDEN);
		description.region_size = settings.region_size;
		description.spacing = settings.spacing;
		description.min_height = settings.min_height;
		description.max_height = settings.max_height;
		description.distance = settings.distance;
		description.detail_distance = settings.detail_distance;
		description.layer_distance = settings.layer_distance;
		description.layer_fade = settings.layer_fade;
		description.layer_scale = settings.layer_scale;
		description.layer_count = layers.size();
		description.layers = layers.ptr();
		entry.version = source->version;
		entry.is_visible = source->visible;
		entry.layers = settings.layers;
		has_unused = true;
		if (!_check(api->terrain_set(api->instance, &description), "terrain")) {
			return;
		}
	}

	LocalVector<Vector2i> removed;
	for (const KeyValue<Vector2i, TerrainEntry::Region> &E : entry.regions) {
		if (!source->regions.has(E.key)) {
			removed.push_back(E.key);
		}
	}
	for (const Vector2i &location : removed) {
		api->terrain_region_set(api->instance, location.x, location.y, nullptr);
		entry.regions.erase(location);
		has_unused = true;
	}
	const uint64_t point_count = uint64_t(settings.region_size) * settings.region_size;
	for (const KeyValue<Vector2i, AtomTerrainSource::Region> &E : source->regions) {
		const AtomTerrainSource::Region &region = E.value;
		TerrainEntry::Region &sent = entry.regions[E.key];
		if (sent.version == region.version && sent.color == region.color) {
			continue;
		}
		SpeedAtomSceneTerrainRegion description = {};
		description.struct_size = sizeof(description);
		if (sent.version != region.version) {
			ERR_CONTINUE(uint64_t(region.heights.size()) != point_count * sizeof(float) || uint64_t(region.layers.size()) != point_count * 4);
			const Rect2i all = Rect2i(0, 0, settings.region_size, settings.region_size);
			const Rect2i changed = sent.version != 0 && sent.version == region.previous_version ? region.changed.intersection(all) : all;
			description.first_x = changed.position.x;
			description.first_z = changed.position.y;
			description.count_x = changed.size.x;
			description.count_z = changed.size.y;
			description.heights = reinterpret_cast<const float *>(region.heights.ptr());
			description.layers = region.layers.ptr();
		}
		if (sent.color != region.color) {
			sent.textures.clear();
			sent.color_id = _get_texture(region.color, TEXTURE_COLOR, 1.0, sent.textures);
			has_unused = true;
		}
		description.color_texture = sent.color_id;
		sent.version = region.version;
		sent.color = region.color;
		_check(api->terrain_region_set(api->instance, E.key.x, E.key.y, &description), "terrain region");
	}
}

void AtomScene::_update_environment(const AtomEnvironment &p_environment) {
	SpeedAtomSceneEnvironment description = {};
	description.struct_size = sizeof(description);
	description.background_source = p_environment.sky_background && world->slot->sky->is_background_ready() ? SPEED_ATOM_SKY_IMAGES : SPEED_ATOM_SKY_COLOR;
	description.light_source = p_environment.has_sky_light() && world->slot->sky->is_light_ready() ? SPEED_ATOM_SKY_IMAGES : SPEED_ATOM_SKY_COLOR;
	// Colors that the images replace stay zero, so that changing them does not count as a change.
	if (description.background_source == SPEED_ATOM_SKY_COLOR) {
		_store_color(p_environment.background, 1.0, description.background);
	}
	if (description.light_source == SPEED_ATOM_SKY_COLOR) {
		_store_color(p_environment.ambient, 1.0, description.ambient);
		_store_color(p_environment.reflection, 1.0, description.reflection);
	}
	if (_replace_if_changed(world->environment, description)) {
		_check(api->environment_set(api->instance, &description), "environment");
	}
}

// Makes every user of a texture with new contents ask for it again.
void AtomScene::_remove_changed_textures() {
	HashSet<RID> &changed = TextureStorage::get_singleton()->changed_textures;
	if (changed.is_empty()) {
		return;
	}
	for (KeyValue<RID, MaterialEntry> &E : materials) {
		for (const TextureKey &key : E.value.textures) {
			if (!changed.has(key.texture)) {
				continue;
			}
			E.value.version = UINT64_MAX;
			const uint64_t *id = textures.getptr(key);
			if (id) { // Otherwise another material removed it already.
				_remove_texture(key, *id);
				textures.erase(key);
			}
		}
	}
	for (World *user : worlds) {
		for (KeyValue<RID, DecalEntry> &E : user->decals) {
			for (const TextureKey &key : E.value.textures) {
				if (!changed.has(key.texture)) {
					continue;
				}
				for (RID &source : E.value.sources) {
					source = RID(); // The next update asks for all of them again.
				}
				E.value.sent.clear();
				if (const uint64_t *id = textures.getptr(key)) {
					_remove_texture(key, *id);
					textures.erase(key);
				}
			}
		}
		for (KeyValue<Vector2i, TerrainEntry::Region> &E : user->terrain.regions) {
			for (const TextureKey &key : E.value.textures) {
				if (!changed.has(key.texture)) {
					continue;
				}
				E.value.color = RID(); // The next update asks for it again.
				if (const uint64_t *id = textures.getptr(key)) {
					_remove_texture(key, *id);
					textures.erase(key);
				}
			}
		}
		for (EnvironmentSlot *slot : user->slots) {
			if (changed.has(slot->color_correction)) {
				api->texture_remove(api->instance, slot->color_correction_id);
				slot->color_correction = RID(); // The next view with it converts it again.
				slot->color_correction_id = 0;
			}
		}
	}
	changed.clear();
}

// Sends the lookup table for sRGB encoded colors: a cube, or a row with a curve for every channel.
void AtomScene::_update_color_correction(RID p_texture, bool p_1d) {
	if (world->slot->color_correction == p_texture) {
		return;
	}
	world->slot->color_correction = p_texture;
	if (world->slot->color_correction_id != 0) {
		api->texture_remove(api->instance, world->slot->color_correction_id);
		world->slot->color_correction_id = 0;
	}
	if (!TextureStorage::get_singleton()->owns_texture(p_texture)) {
		return;
	}

	Vector<Ref<Image>> slices;
	if (p_1d) {
		slices.push_back(TextureStorage::get_singleton()->texture_2d_get(p_texture));
	} else {
		slices = TextureStorage::get_singleton()->texture_3d_get(p_texture);
	}
	ERR_FAIL_COND(slices.is_empty() || slices[0].is_null() || slices[0]->is_empty());
	const Size2i size = slices[0]->get_size();
	Vector<uint8_t> data;
	uint32_t depth = 0;
	for (const Ref<Image> &slice : slices) {
		if (slice.is_null() || slice->get_size() != size) {
			break; // The smaller mipmaps follow.
		}
		Ref<Image> image = slice->duplicate();
		ERR_FAIL_COND(image->is_compressed() && image->decompress() != OK);
		image->clear_mipmaps();
		image->convert(Image::FORMAT_RGBA8);
		data.append_array(image->get_data());
		depth++;
	}

	SpeedAtomSceneTexture description = {};
	description.struct_size = sizeof(description);
	description.format = SPEED_ATOM_TEXTURE_RGBA8;
	description.width = size.x;
	description.height = p_1d ? 1 : size.y; // Godot reads the first row only.
	description.kind = SPEED_ATOM_TEXTURE_KIND_3D;
	description.depth = depth;
	description.mip_count = 1;
	description.data = data.ptr();
	description.data_size = uint64_t(description.width) * description.height * depth * 4;
	if (_check(api->texture_set(api->instance, next_texture_id, &description), "color correction")) {
		world->slot->color_correction_id = next_texture_id++;
	}
}

// After "Filmic Tonemapping with Piecewise Power Curves" by John Hable (http://filmicworlds.com, CC0), without its gamma.
void AtomPiecewiseCurve::get_parameters(float r_parameters[12]) const {
	constexpr double middle_gray = 0.18;
	constexpr double middle_gray_result = 0.10972; // About the same as with ACES.
	constexpr double smallest = 1e-5; // Keeps the pieces from getting empty.
	const double toe = CLAMP(double(toe_strength), 0.0, 0.99);
	const double stops = CLAMP(double(shoulder_strength), 0.0, 8.0);
	const double angle = CLAMP(double(shoulder_angle), 0.0, 1.0);

	// The ends of the straight line, which has a slope of 1 here.
	const double x0 = MAX(0.5 * Math::pow(CLAMP(double(toe_length), 0.0, 1.0), 2.2), smallest);
	const double y0 = (1.0 - toe) * x0;
	const double line = CLAMP((1.0 - double(shoulder_length)) * (1.0 - y0), smallest, 1.0 - y0 - smallest);
	const double x1 = x0 + line;
	const double y1 = y0 + line;
	const double white = x0 + (1.0 - y0) + Math::pow(2.0, stops) - 1.0;

	// The toe is a power of x, the shoulder one upside down from a point past white. Both continue the line smoothly.
	const double toe_b = x0 / y0;
	const double end_x = white * (1.0 + 2.0 * angle * stops);
	const double end_y = 1.0 + 0.5 * angle * stops;
	const double shoulder_b = (end_x - x1) / (end_y - y1);
	const double at_white = end_y - (end_x > white ? (end_y - y1) * Math::pow((end_x - white) / (end_x - x1), shoulder_b) : 0.0);

	// White becomes 1.
	const double scale = 1.0 / at_white;

	// Middle gray keeps its brightness, whatever the shape: find where the curve has it, and scale the scene to get there.
	const double middle_y = middle_gray_result / scale;
	double middle_x = x0 + middle_y - y0;
	if (middle_y < y0) {
		middle_x = x0 * Math::pow(middle_y / y0, 1.0 / toe_b);
	} else if (middle_y > y1) {
		middle_x = end_x - (end_x - x1) * Math::pow((end_y - middle_y) / (end_y - y1), 1.0 / shoulder_b);
	}
	const double scene_scale = middle_x / middle_gray;

	r_parameters[0] = x0 / scene_scale;
	r_parameters[1] = x1 / scene_scale;
	r_parameters[2] = Math::log(y0 * scale);
	r_parameters[3] = toe_b;
	r_parameters[4] = scene_scale * scale;
	r_parameters[5] = (y0 - x0) * scale;
	r_parameters[6] = scene_scale / (end_x - x1);
	r_parameters[7] = end_y * scale;
	r_parameters[8] = Math::log((end_y - y1) * scale);
	r_parameters[9] = shoulder_b;
	r_parameters[10] = white / scene_scale;
	r_parameters[11] = 0.0f;
}

void AtomScene::set_post_effects(const AtomPostEffects &p_effects) {
	if (!sync_lighting) {
		return;
	}
	_update_color_correction(p_effects.color_correction, p_effects.color_correction_1d);

	static_assert(int(SPEED_ATOM_TONEMAP_LINEAR) == RSE::ENV_TONE_MAPPER_LINEAR && int(SPEED_ATOM_TONEMAP_AGX) == RSE::ENV_TONE_MAPPER_AGX);
	SpeedAtomScenePostEffects description = {};
	description.struct_size = sizeof(description);
	description.flags = (p_effects.adjustments ? SPEED_ATOM_POST_ADJUSTMENTS : 0) | (p_effects.debanding ? SPEED_ATOM_POST_DITHER : 0) |
			(p_effects.color_correction_1d ? SPEED_ATOM_POST_CORRECTION_CURVES : 0);
	if (!p_effects.atom_look) {
		description.tonemapper = p_effects.tone_mapper;
		memcpy(description.curve, p_effects.curve, sizeof(p_effects.curve));
	} else if (p_effects.piecewise) {
		description.tonemapper = SPEED_ATOM_TONEMAP_PIECEWISE;
		p_effects.piecewise_curve.get_parameters(description.curve);
	} else {
		description.tonemapper = SPEED_ATOM_TONEMAP_ATOM_ACES;
	}
	description.exposure = MAX(p_effects.exposure, 0.0f);
	description.brightness = p_effects.brightness;
	description.contrast = p_effects.contrast;
	description.saturation = p_effects.saturation;
	description.color_correction = world->slot->color_correction_id;

	description.ambient_occlusion = p_effects.default_ssao ? SPEED_ATOM_AO_DEFAULT : SPEED_ATOM_AO_OFF;
	if (p_effects.ssao) {
		description.ambient_occlusion = SPEED_ATOM_AO_CUSTOM;
		description.ao_radius = MAX(p_effects.ssao_radius, 0.01f);
		description.ao_strength = CLAMP(p_effects.ssao_intensity * 0.5f, 0.0f, 1.0f); // Godot's default of 2 is Atom's full strength.
		// Atom's power of 1 for the default of Godot. The other scale was measured: it makes corners about as dark as in Forward+.
		constexpr float default_ssao_power = 1.5f;
		description.ao_power = p_effects.atom_look ? p_effects.ssao_power / default_ssao_power : p_effects.ssao_power * 1.6f;
	}

	if (p_effects.auto_exposure) {
		description.flags |= SPEED_ATOM_POST_AUTO_EXPOSURE;
		description.auto_exposure_min = MAX(p_effects.auto_exposure_min, 0.0001f); // Zero is allowed in Godot.
		description.auto_exposure_max = MAX(p_effects.auto_exposure_max, description.auto_exposure_min);
		description.auto_exposure_target = MAX(p_effects.auto_exposure_scale, 0.0001f);
		description.auto_exposure_speed = MAX(p_effects.auto_exposure_speed, 0.0001f);
	}

	if (p_effects.glow) {
		static_assert(int(SPEED_ATOM_GLOW_LEVELS) == RSE::MAX_GLOW_LEVELS && int(SPEED_ATOM_GLOW_MIX) == RSE::ENV_GLOW_BLEND_MODE_MIX);
		description.flags |= SPEED_ATOM_POST_GLOW;
		description.glow_blend_mode = p_effects.glow_blend_mode;
		float strength = 1.0;
		for (int i = 0; i < MIN(int(p_effects.glow_levels.size()), int(RSE::MAX_GLOW_LEVELS)); i++) {
			strength *= p_effects.glow_strength; // Godot applies it again in every blur.
			description.glow_levels[i] = p_effects.glow_levels[i] * strength;
		}
		description.glow_intensity = p_effects.glow_intensity;
		if (p_effects.atom_look) {
			// Atom's own intensity for the defaults of an Environment.
			const float default_intensity = p_effects.glow_blend_mode == RSE::ENV_GLOW_BLEND_MODE_MIX ? 0.05f : 0.3f;
			description.flags |= SPEED_ATOM_POST_ATOM_GLOW;
			description.glow_intensity *= p_effects.glow_strength / default_intensity;
		}
		description.glow_threshold = p_effects.glow_hdr_threshold;
		description.glow_threshold_range = p_effects.glow_hdr_scale;
		description.glow_minimum = p_effects.glow_bloom;
		description.glow_luminance_cap = p_effects.glow_luminance_cap;
		description.glow_white = MAX(p_effects.white, 1.0f);
	}

	if (p_effects.ssr) {
		description.flags |= SPEED_ATOM_POST_REFLECTIONS | (p_effects.ssr_half_size ? SPEED_ATOM_POST_REFLECTIONS_HALF_SIZE : 0);
		description.reflections_fade_in = MAX(p_effects.ssr_fade_in, 0.0f);
		description.reflections_fade_out = MAX(p_effects.ssr_fade_out, 0.0f);
		description.reflections_depth_tolerance = MAX(p_effects.ssr_depth_tolerance, 0.001f);
	}

	if (p_effects.dof) {
		description.flags |= SPEED_ATOM_POST_DEPTH_OF_FIELD;
		description.dof_near_begin = p_effects.dof_near_begin;
		description.dof_near_end = p_effects.dof_near_end;
		description.dof_far_begin = p_effects.dof_far_begin;
		description.dof_far_end = p_effects.dof_far_end;
		description.dof_radius = p_effects.dof_amount * 64.0f; // Same as BokehDOF.
	}

	if (p_effects.fog) {
		description.fog_mode = p_effects.fog_by_depth ? SPEED_ATOM_FOG_DEPTH : SPEED_ATOM_FOG_EXPONENTIAL;
		_store_color(p_effects.fog_color, 1.0, description.fog_color);
		description.fog_density = p_effects.fog_density;
		description.fog_begin = p_effects.fog_begin;
		description.fog_end = p_effects.fog_end;
		description.fog_curve = p_effects.fog_curve;
		description.fog_height = p_effects.fog_height;
		description.fog_height_density = p_effects.fog_height_density;
		description.fog_sun_scatter = p_effects.fog_sun_scatter;
		description.fog_aerial_perspective = p_effects.fog_aerial_perspective;
		description.fog_background = p_effects.fog_background;
	}
	if (_replace_if_changed(world->post_effects, description)) {
		_check(api->post_effects_set(api->instance, &description), "set of post effects");
	}
}

void AtomScene::set_volumetric_fog(const AtomVolumetricFog &p_fog) {
	if (!sync_lighting) {
		return;
	}
	SpeedAtomSceneVolumetricFog description = {};
	description.struct_size = sizeof(description);
	LocalVector<SpeedAtomSceneFogVolume> volumes;
	if (p_fog.enabled) {
		description.enabled = 1;
		description.filter = p_fog.filter ? 1 : 0;
		description.grid_size = CLAMP(p_fog.grid_size, 1u, 512u);
		description.grid_depth = CLAMP(p_fog.grid_depth, 1u, 512u);
		description.length = MAX(p_fog.length, 0.01f);
		description.detail_spread = MAX(p_fog.detail_spread, 0.01f);
		description.temporal_blend = p_fog.temporal_blend;
		description.density = MAX(p_fog.density, 0.0f);
		_store_color(p_fog.albedo, 1.0, description.albedo);
		_store_color(p_fog.emission, 1.0, description.emission);
		description.anisotropy = p_fog.anisotropy;
		_store_color(p_fog.ambient, 1.0, description.ambient);
		description.ambient_inject = MAX(p_fog.ambient_inject, 0.0f);
		description.sky_contribution = p_fog.sky_contribution;
		description.sky_affect = p_fog.sky_affect;
		for (const AtomFogVolume &volume : p_fog.volumes) {
			if (volumes.size() == SPEED_ATOM_SCENE_MAX_FOG_VOLUMES) {
				WARN_PRINT_ONCE("Atom shows only a part of the fog volumes.");
				break;
			}
			const Vector3 size = volume.size.maxf(0.001);
			if (Math::is_zero_approx(volume.transform.basis.determinant())) {
				continue; // It has no volume.
			}
			static_assert(int(SPEED_ATOM_FOG_ELLIPSOID) == RSE::FOG_VOLUME_SHAPE_ELLIPSOID && int(SPEED_ATOM_FOG_CONE) == RSE::FOG_VOLUME_SHAPE_CONE && int(SPEED_ATOM_FOG_CYLINDER) == RSE::FOG_VOLUME_SHAPE_CYLINDER && int(SPEED_ATOM_FOG_BOX) == RSE::FOG_VOLUME_SHAPE_BOX && int(SPEED_ATOM_FOG_WORLD) == RSE::FOG_VOLUME_SHAPE_WORLD);
			SpeedAtomSceneFogVolume target = {};
			target.struct_size = sizeof(target);
			target.shape = volume.shape;
			const Transform3D inverse = volume.transform.affine_inverse();
			for (int row = 0; row < 3; row++) {
				for (int column = 0; column < 3; column++) {
					target.world_to_local[row * 4 + column] = inverse.basis.rows[row][column];
				}
				target.world_to_local[row * 4 + 3] = inverse.origin[row];
			}
			_store_vector(volume.transform.origin, target.center);
			const AABB bounds = Transform3D(volume.transform.basis, Vector3()).xform(AABB(-size * 0.5, size));
			target.radius = bounds.size.length() * 0.5;
			_store_vector(size, target.size);
			target.density = volume.density;
			_store_color(volume.albedo, 1.0, target.albedo);
			target.height_falloff = volume.height_falloff;
			_store_color(volume.emission, 1.0, target.emission);
			target.edge_fade = MAX(volume.edge_fade, 0.0f);
			volumes.push_back(target);
		}
		description.volume_count = volumes.size();
	}

	// The pointer to the volumes differs every time, so it is not part of what is compared.
	const int64_t volumes_size = int64_t(volumes.size()) * sizeof(SpeedAtomSceneFogVolume);
	Vector<uint8_t> state;
	state.resize(sizeof(description) + volumes_size);
	memcpy(state.ptrw(), &description, sizeof(description));
	if (volumes_size > 0) {
		memcpy(state.ptrw() + sizeof(description), volumes.ptr(), volumes_size);
	}
	if (state != world->volumetric_fog) {
		world->volumetric_fog = state;
		description.volumes = volumes.ptr();
		_check(api->volumetric_fog_set(api->instance, &description), "volumetric fog");
	}
}

/* SYNCHRONIZATION */

void AtomScene::_update_users(RID p_material) {
	for (World *user : worlds) {
		for (const KeyValue<RID, InstanceEntry> &E : user->instances) {
			if (E.value.materials.has(p_material)) {
				user->changed_instances.insert(E.key);
			}
		}
		for (const KeyValue<RID, CopiedInstance> &E : user->copied_instances) {
			for (const CopiedMesh &mesh : E.value.meshes) {
				if (mesh.materials.has(p_material)) {
					user->changed_instances.insert(E.key);
				}
			}
		}
	}
}

void AtomScene::instance_moved(RID p_instance) {
	if (worlds.size() == 1) {
		if (worlds[0]->scenario.is_valid()) {
			worlds[0]->moved_instances.insert(p_instance);
		}
		return;
	}
	const RendererSceneCull::Instance *instance = RendererSceneCull::singleton->instance_owner.get_or_null(p_instance);
	const RID scenario = instance && instance->scenario ? instance->scenario->self : RID();
	for (World *user : worlds) {
		if (scenario.is_valid() && user->scenario == scenario) {
			user->moved_instances.insert(p_instance);
			return;
		}
	}
}

void AtomScene::instance_changed(RID p_instance) {
	// It can move from one world to another, so all of them have a look.
	for (World *user : worlds) {
		if (user->scenario.is_valid()) {
			user->changed_instances.insert(p_instance);
		}
	}
}

bool AtomScene::mirrors(RID p_scenario) const {
	for (const World *user : worlds) {
		if (p_scenario.is_valid() && user->scenario == p_scenario) {
			return true;
		}
	}
	return false;
}

// Whether something that is only kept has to go: Godot has freed it, or its memory is needed.
bool AtomScene::_has_outdated() const {
	if (!has_kept) {
		return false;
	}
	for (const KeyValue<RID, MeshEntry *> &E : meshes) {
		if (!MeshStorage::get_singleton()->owns_mesh(E.key)) {
			return true;
		}
	}
	for (const KeyValue<RID, MaterialEntry> &E : materials) {
		if (!MaterialStorage::get_singleton()->owns_material(E.key)) {
			return true;
		}
	}
	return bridge->is_video_memory_low();
}

// Meshes and materials stay as long as Godot has them, as making them again takes too long for one frame: in a large world the same
// plants and houses come and go all the time.
void AtomScene::_remove_unused() {
	const bool can_keep = !bridge->is_video_memory_low();
	has_kept = false;
	HashSet<RID> used_meshes;
	HashSet<RID> used_materials;
	HashSet<TextureKey> used_textures;
	for (const World *user : worlds) {
		for (const KeyValue<RID, InstanceEntry> &E : user->instances) {
			used_meshes.insert(E.value.mesh);
			for (const RID &material : E.value.materials) {
				used_materials.insert(material);
			}
		}
		for (const KeyValue<RID, CopiedInstance> &E : user->copied_instances) {
			for (const CopiedMesh &mesh : E.value.meshes) {
				used_meshes.insert(mesh.mesh);
				for (const RID &material : mesh.materials) {
					used_materials.insert(material);
				}
			}
		}
		for (const KeyValue<RID, DecalEntry> &E : user->decals) {
			for (const TextureKey &texture : E.value.textures) {
				used_textures.insert(texture);
			}
		}
		for (const RID &material : user->terrain.layers) {
			used_materials.insert(material);
		}
		for (const KeyValue<Vector2i, TerrainEntry::Region> &E : user->terrain.regions) {
			for (const TextureKey &texture : E.value.textures) {
				used_textures.insert(texture);
			}
		}
	}

	LocalVector<RID> removed;
	for (const KeyValue<RID, MeshEntry *> &E : meshes) {
		if (used_meshes.has(E.key)) {
			continue;
		}
		if (can_keep && !E.value->dirty && MeshStorage::get_singleton()->owns_mesh(E.key)) {
			has_kept = true;
		} else {
			removed.push_back(E.key);
		}
	}
	for (const RID &mesh : removed) {
		api->mesh_remove(api->instance, mesh.get_id());
		memdelete(meshes[mesh]);
		meshes.erase(mesh);
	}

	removed.clear();
	for (const KeyValue<RID, MaterialEntry> &E : materials) {
		if (!used_materials.has(E.key)) {
			bool is_kept = can_keep && MaterialStorage::get_singleton()->owns_material(E.key);
			for (const TextureKey &texture : E.value.textures) {
				is_kept = is_kept && !live_textures.has(texture); // Those are drawn in every frame.
			}
			if (!is_kept) {
				removed.push_back(E.key);
				continue;
			}
			has_kept = true;
		}
		for (const TextureKey &texture : E.value.textures) {
			used_textures.insert(texture);
		}
	}
	for (const RID &material : removed) {
		api->material_remove(api->instance, material.get_id());
		materials.erase(material);
	}

	LocalVector<TextureKey> removed_textures;
	for (const KeyValue<TextureKey, uint64_t> &E : textures) {
		if (!used_textures.has(E.key)) {
			removed_textures.push_back(E.key);
			_remove_texture(E.key, E.value);
		}
	}
	for (const TextureKey &texture : removed_textures) {
		textures.erase(texture);
	}
	has_unused = false;
}

bool AtomScene::_select_world(World *p_world) {
	if (world == p_world) {
		return true;
	}
	if (!_check(api->world_select(api->instance, p_world->index), "world")) {
		return false;
	}
	world = p_world;
	return true;
}

// Selects the world of a scenario, or gives it one.
bool AtomScene::_find_world(RID p_scenario) {
	RendererSceneCull *cull = RendererSceneCull::singleton;
	World *found = nullptr;
	World *free_world = nullptr;
	World *oldest = nullptr;
	for (World *candidate : worlds) {
		if (candidate->scenario.is_valid() && !cull->scenario_owner.owns(candidate->scenario)) {
			_clear_world(candidate);
		}
		if (p_scenario.is_valid() && candidate->scenario == p_scenario) {
			found = candidate;
		} else if (candidate->scenario.is_null()) {
			free_world = free_world ? free_world : candidate;
		} else if (!oldest || candidate->last_frame < oldest->last_frame) {
			oldest = candidate;
		}
	}
	if (found) {
		return _select_world(found);
	}
	const RendererSceneCull::Scenario *source = cull->scenario_owner.get_or_null(p_scenario);
	if (!source) {
		return false;
	}
	if (!free_world && worlds.size() < SPEED_ATOM_SCENE_MAX_WORLDS) {
		free_world = memnew(World);
		free_world->index = worlds.size();
		if (!_select_world(free_world)) {
			memdelete(free_world);
			return false;
		}
		worlds.push_back(free_world);
		if (sync_lighting) {
			free_world->probes = memnew(AtomProbes(bridge));
		}
	} else if (!free_world && frame - oldest->last_frame > UNUSED_WORLD_FRAMES) {
		_clear_world(oldest);
		free_world = oldest;
	}
	if (!free_world || !_select_world(free_world)) {
		return false;
	}
	world->scenario = p_scenario;
	for (const SelfList<RendererSceneCull::Instance> *E = source->instances.first(); E; E = E->next()) {
		world->changed_instances.insert(E->self()->self);
	}
	return true;
}

// Selects what the views of the current world with this Environment use.
bool AtomScene::_find_slot(RID p_environment, uint64_t p_viewer) {
	EnvironmentSlot *found = nullptr;
	EnvironmentSlot *reusable = nullptr;
	EnvironmentSlot *oldest = nullptr;
	for (EnvironmentSlot *slot : world->slots) {
		if (slot->last_frame != 0 && slot->environment == p_environment) {
			found = slot;
			break;
		}
		// When a view gets another Environment, it goes on with its old slot. One of another view would show the wrong sky there.
		if (slot->last_frame != frame && (slot->last_viewer == p_viewer || frame - slot->last_frame > UNUSED_WORLD_FRAMES)) {
			reusable = slot;
		}
		if (!oldest || slot->last_frame < oldest->last_frame) {
			oldest = slot;
		}
	}
	if (!found) {
		found = reusable || world->slots.size() < SPEED_ATOM_SCENE_MAX_ENVIRONMENTS ? reusable : oldest;
	}
	if (!found) {
		found = memnew(EnvironmentSlot);
		found->index = world->slots.size();
		if (sync_lighting) {
			found->sky = memnew(AtomSky(bridge, radiance_arrays));
		}
		world->slots.push_back(found);
	}
	found->environment = p_environment;
	found->last_frame = frame;
	found->last_viewer = p_viewer;
	if (found == world->slot) {
		return true;
	}
	if (!_check(api->environment_select(api->instance, found->index), "environment")) {
		return false;
	}
	world->slot = found;
	world->environment.clear();
	world->post_effects.clear();
	if (found->sky) {
		found->sky->send_atmosphere();
	}
	return true;
}

void AtomScene::_clear_world(World *p_world) {
	bridge->wait_idle();
	ERR_FAIL_COND(!_select_world(p_world));
	for (const KeyValue<RID, InstanceEntry> &E : world->instances) {
		api->instance_remove(api->instance, E.key.get_id());
	}
	world->instances.clear();
	for (KeyValue<RID, CopiedInstance> &E : world->copied_instances) {
		for (CopiedMesh &mesh : E.value.meshes) {
			_remove_copied_mesh(mesh);
		}
	}
	world->copied_instances.clear();
	world->billboards.clear();
	world->ranged_instances.clear();
	world->multimesh_instances.clear();
	world->moved_instances.clear();
	for (KeyValue<RID, LightEntry> &E : world->lights) {
		api->light_remove(api->instance, E.key.get_id());
	}
	world->lights.clear();
	for (const KeyValue<RID, DecalEntry> &E : world->decals) {
		api->decal_remove(api->instance, E.key.get_id());
	}
	world->decals.clear();
	_remove_terrain();
	if (world->probes) {
		world->probes->clear();
	}
	_remove_unused();
	world->changed_instances.clear();
	world->scenario = RID();
}

bool AtomScene::sync(RID p_scenario, uint64_t p_viewer, const Transform3D &p_camera, float p_fixed_scale, uint32_t p_visible_layers, RID p_environment_rid, const AtomEnvironment &p_environment, float p_exposure, float p_lod_threshold, uint64_t p_frame) {
	const bool published = bridge->publish_textures(p_frame);
	bridge->wait_idle();
	frame = p_frame;
	_free_live_textures();
	if (!_find_world(p_scenario) || !_find_slot(p_environment_rid, p_viewer)) {
		return false;
	}
	if (world->last_frame != p_frame) {
		world->steady_frames = p_frame - world->last_frame <= 2 ? world->steady_frames + 1 : 0;
	}
	world->last_frame = p_frame;
	// The editor makes previews with only a few frames, and in a recorded movie the time stands still while a frame waits.
	const Engine *engine = Engine::get_singleton();
	_check(api->compile_in_background(api->instance, compile_in_background && world->steady_frames >= COMPLETE_FRAMES && !engine->is_editor_hint() && engine->get_write_movie_path().is_empty()), "compiling in the background");
	if (published && world->slot->sky) {
		world->slot->sky->begin_frame(p_frame);
	}

	world->camera = p_camera;
	world->fixed_scale = p_fixed_scale;
	_check(api->set_lod_threshold(api->instance, p_lod_threshold), "LOD threshold");
	// Godot does not report every change of a multimesh, for example not with a custom AABB.
	for (const KeyValue<RID, MultiMeshState> &E : world->multimesh_instances) {
		const RendererSceneCull::Instance *instance = RendererSceneCull::singleton->instance_owner.get_or_null(E.key);
		if (!instance || instance->base_type != RSE::INSTANCE_MULTIMESH || MeshStorage::get_singleton()->multimesh_get_change_version(instance->base) != E.value.version) {
			world->changed_instances.insert(E.key);
		}
	}
	_send_moves();
	for (const RID &instance : world->changed_instances) {
		_update_instance(instance);
	}
	world->changed_instances.clear();
	for (const RID &mesh : read_meshes) {
		MeshStorage::get_singleton()->mesh_release_data(mesh); // Not earlier, as a material can ask for other colors.
	}
	read_meshes.clear();
	_update_visibility_ranges(p_camera.origin);
	_update_billboards();
	_remove_changed_textures();
	_update_terrain(); // Before the materials, as it can add some.

	_update_shaders();
	for (KeyValue<RID, MaterialEntry> &E : materials) {
		const MaterialStorage::Material *material = MaterialStorage::get_singleton()->get_material(E.key);
		if (!material || (material->change_version == E.value.version && !E.value.shader)) {
			continue;
		}
		const bool forced = E.value.version == 0 || E.value.version == UINT64_MAX;
		if (!forced && _is_unchanged(material, E.value)) {
			E.value.version = material->change_version;
		} else {
			const AtomPlacement previous = E.value.placement;
			_update_material(E.key);
			has_unused = true; // It may have dropped a texture.
			if (!(E.value.placement == previous)) {
				_update_users(E.key); // In the next frame.
			}
		}
	}
	_draw_copies();
	_draw_live_textures();

	if (sync_lighting) {
		for (KeyValue<RID, LightEntry> &E : world->lights) {
			_update_light(E.key, E.value, p_camera.origin, p_visible_layers, p_exposure);
		}
		_update_decals(p_camera.origin, p_visible_layers);
		_update_environment(p_environment);
		world->probes->update(p_exposure, p_frame);
	}

	if (p_frame - last_cleanup_frame >= CLEANUP_INTERVAL_FRAMES) {
		last_cleanup_frame = p_frame;
		if (has_unused || _has_outdated()) {
			_remove_unused();
		}
	}
	if (has_new_host_textures) {
		has_new_host_textures = false;
		bridge->submit_textures();
	}
	return true;
}

AtomScene::~AtomScene() {
	if (api) {
		for (World *user : worlds) {
			_clear_world(user);
			for (EnvironmentSlot *slot : user->slots) {
				if (slot->sky) {
					memdelete(slot->sky);
				}
				memdelete(slot);
			}
			if (user->probes) {
				memdelete(user->probes);
			}
			if (user->copies) {
				memdelete(user->copies);
			}
			memdelete(user);
		}
		for (const RemovedLiveTexture &removed : removed_live_textures) {
			bridge->close_texture(removed.image);
			api->texture_remove(api->instance, removed.id);
		}
		memdelete(api);
	}
	memdelete(shaders);
}
