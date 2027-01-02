/**************************************************************************/
/*  atom_scene.h                                                          */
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

#include "atom_bridge.h"
#include "atom_copies.h"
#include "atom_shaders.h"
#include "atom_sky.h"
#include "speed_atom_scene.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_scene_cull.h"

class AtomProbes;
struct AtomSceneApi;
struct SpeedAtomSceneInstance;

// The shape of Atom's piecewise tonemapper. The defaults follow Atom's ACES: gray differs at most 10 of 255 steps.
struct AtomPiecewiseCurve {
	float toe_strength = 0.385; // 0 for no toe, up to 1 for black shadows.
	float toe_length = 0.766; // The part of the dark colors in the toe.
	float shoulder_strength = 4.0; // Stops of extra light before colors are white.
	float shoulder_length = 0.923; // The part of the bright colors in the shoulder.
	float shoulder_angle = 0.632; // How steep the shoulder still is at white.

	void get_parameters(float r_parameters[12]) const; // See TonemapPiecewise.azsli.
};

// The settings of an Environment and its viewport for the finished image.
struct AtomPostEffects {
	// Atom's own tonemapper, bloom and strength of ambient occlusion. The settings below scale them, but the type of tonemapper,
	// the blend mode of the glow and its levels are not used.
	bool atom_look = true;
	RSE::EnvironmentToneMapper tone_mapper = RSE::ENV_TONE_MAPPER_LINEAR;
	float curve[4] = {}; // Its parameters.
	bool piecewise = true; // Instead of ACES, for Atom's look.
	AtomPiecewiseCurve piecewise_curve;
	float exposure = 1.0;
	bool adjustments = false;
	float brightness = 1.0;
	float contrast = 1.0;
	float saturation = 1.0;
	RID color_correction; // Null without adjustments.
	bool color_correction_1d = false;
	bool debanding = false;

	bool auto_exposure = false;
	float auto_exposure_min = 0.0; // Luminance.
	float auto_exposure_max = 0.0;
	float auto_exposure_scale = 0.0;
	float auto_exposure_speed = 0.0;

	bool dof = false;
	float dof_near_begin = -1.0; // Nothing is nearer than this.
	float dof_near_end = -1.0;
	float dof_far_begin = 1e30; // Nothing is farther than this.
	float dof_far_end = 1e30;
	float dof_amount = 0.0;

	bool default_ssao = true; // Atom's own, when the environment has none.
	bool ssao = false;
	float ssao_radius = 0.0;
	float ssao_intensity = 0.0;
	float ssao_power = 0.0;

	bool ssr = false;
	bool ssr_half_size = false;
	float ssr_fade_in = 0.0;
	float ssr_fade_out = 0.0;
	float ssr_depth_tolerance = 0.0;

	bool glow = false;
	RSE::EnvironmentGlowBlendMode glow_blend_mode = RSE::ENV_GLOW_BLEND_MODE_ADDITIVE;
	Vector<float> glow_levels;
	float glow_strength = 1.0;
	float glow_intensity = 0.0; // The mix for that blend mode.
	float glow_bloom = 0.0;
	float glow_hdr_threshold = 1.0;
	float glow_hdr_scale = 2.0;
	float glow_luminance_cap = 12.0;
	float white = 1.0;

	bool fog = false;
	bool fog_by_depth = false;
	Color fog_color; // Linear, with energy.
	float fog_density = 0.0;
	float fog_begin = 0.0;
	float fog_end = 0.0;
	float fog_curve = 1.0;
	float fog_height = 0.0;
	float fog_height_density = 0.0;
	float fog_sun_scatter = 0.0;
	float fog_aerial_perspective = 0.0;
	float fog_background = 0.0; // Zero with a sky, which Godot draws with fog.
};

struct AtomFogVolume {
	RSE::FogVolumeShape shape = RSE::FOG_VOLUME_SHAPE_BOX;
	Transform3D transform;
	Vector3 size;
	float density = 1.0;
	Color albedo = Color(1, 1, 1); // Linear, like the other colors.
	Color emission = Color(0, 0, 0);
	float height_falloff = 0.0;
	float edge_fade = 0.0;
};

struct AtomVolumetricFog {
	bool enabled = false;
	bool filter = true;
	uint32_t grid_size = 64;
	uint32_t grid_depth = 64;
	float length = 64.0;
	float detail_spread = 2.0;
	float temporal_blend = 0.0; // Zero without reprojection.
	float density = 0.0;
	Color albedo;
	Color emission; // With energy.
	float anisotropy = 0.0;
	Color ambient;
	float ambient_inject = 0.0; // With the energy of the ambient light.
	float sky_contribution = 0.0;
	float sky_affect = 0.0;
	LocalVector<AtomFogVolume> volumes;
};

// Mirrors Godot scenarios into the worlds of Atom: meshes, materials, textures, lights and the environment.
// Only what changed is sent. Everything here must be called on the rendering thread.
class AtomScene {
	enum TextureUse {
		TEXTURE_COLOR, // sRGB
		TEXTURE_NORMAL,
		TEXTURE_CHANNEL_R, // One channel as a grayscale map, multiplied with a constant.
		TEXTURE_CHANNEL_G,
		TEXTURE_CHANNEL_B,
		TEXTURE_CHANNEL_A,
		TEXTURE_CHANNEL_GRAY,
		TEXTURE_RAW, // All channels, as they are.
	};

	struct TextureKey {
		RID texture;
		uint32_t use = TEXTURE_COLOR;
		uint32_t scale = 255; // Channel maps: the constant, 255 = 1.0.

		uint32_t hash() const {
			uint32_t h = hash_murmur3_one_64(texture.get_id());
			h = hash_murmur3_one_32(use, h);
			return hash_fmix32(hash_murmur3_one_32(scale, h));
		}
		bool operator==(const TextureKey &p_other) const {
			return texture == p_other.texture && use == p_other.use && scale == p_other.scale;
		}
	};

	// Atom's version of a texture that the GPU writes.
	struct LiveTexture {
		RID image;
		Size2i size;
	};

	struct MeshEntry {
		DependencyTracker tracker;
		bool dirty = true;
		bool srgb_colors = false; // As a material asked for that uses its colors.
		bool shader_colors = false; // A custom shader reads them, and converts them itself.
		LocalVector<int> surfaces; // Godot's index of every surface that was sent.
	};

	struct MaterialEntry {
		uint64_t version = 0;
		LocalVector<TextureKey> textures;
		AtomPlacement placement;
		SpeedAtomSceneMaterial description = {}; // What Atom has now; struct_size is 0 before the first time, and with a shader.
		AtomShader *shader = nullptr; // Only for a shader that is not Godot's own.
		// What this was made of, to see whether something has really changed.
		String code;
		int32_t priority = 0;
		Vector<uint8_t> uniform_data;
		LocalVector<RID> source_textures;
		String type; // Of an AtomMaterial, with its properties.
		Dictionary properties;
	};

	// What is known about the code of a shader, as searching and hashing it is slow.
	struct ShaderCode {
		String code; // Keeps the key valid.
		LocalVector<Pair<const char *, bool>> found;
		AtomShader *shaders[ATOM_SHADER_USE_COUNT] = {};

		bool contains(const char *p_literal);
	};
	HashMap<const char32_t *, ShaderCode> shader_codes; // By the address of the code, which all materials with it share.

	struct InstanceEntry {
		RID multimesh; // Null for a single mesh.
		RID mesh;
		LocalVector<RID> materials;
		float lod_bias = 1.0;
		uint32_t bone_count = 0; // 0 = no skeleton.
		uint32_t shape_count = 0;
		uint32_t layers = 0;
		uint32_t flags = 0;
		uint32_t shader_data = 0;
		bool only_transform = false; // Nothing but the transform has to be sent when it moves.
		// Only for a MultiMesh.
		uint64_t data_version = 0;
		Transform3D transform;
		float range_end = 0.0f;
	};

	struct LightEntry {
		Vector<uint8_t> sent; // The last description, empty when Atom does not have this light.
		bool visible = true; // For the camera of this frame.
		// What the description was made from.
		RID light;
		uint64_t version = 0;
		Transform3D transform;
		float exposure = 0.0f;
		Vector2 contact_shadow; // Length and thickness.
		bool physical = false;
	};

	struct DecalEntry {
		Vector<uint8_t> sent; // The last description, empty when Atom does not have this decal.
		LocalVector<TextureKey> textures;
		RID sources[RSE::DECAL_TEXTURE_MAX]; // Of the ids below.
		uint64_t ids[RSE::DECAL_TEXTURE_MAX] = {};
	};

	// What Atom has of an AtomTerrainSource.
	struct TerrainEntry {
		struct Region {
			uint64_t version = 0;
			RID color;
			uint64_t color_id = 0;
			LocalVector<TextureKey> textures;
		};
		uint64_t source = 0; // 0 = no terrain.
		bool is_visible = false;
		uint64_t version = 0;
		LocalVector<RID> layers;
		HashMap<Vector2i, Region> regions;
	};

	struct Moves {
		LocalVector<RID> instances;
		LocalVector<uint64_t> ids; // 0 for those that need a full update.
		LocalVector<float> transforms; // 12 each
	};

	struct MultiMeshState {
		uint64_t version = 0; // Of what was sent last.
		uint64_t data_version = 0; // The same, without how many instances are shown.
		uint64_t last_change_frame = 0;
		uint32_t changes = 0; // In a row.
		bool moves = false;
	};

	// One mesh that is drawn as many times as there are particles or instances, all in one draw.
	struct CopiedMesh {
		uint64_t id = 0; // For Atom.
		RID mesh; // Null for a draw pass that shows nothing.
		LocalVector<RID> materials;
		Vector<uint8_t> description; // What was sent last.
		Vector<uint8_t> copies;
		AtomPlacement placement;
		AtomCopies::Group group;
		AABB bounds; // In the space of the object.
	};

	struct CopiedInstance {
		Transform3D node; // From the space of the copies to the world.
		Transform3D object; // Atom's part of that, the rest is applied to the copies.
		LocalVector<CopiedMesh> meshes; // A particle system can have more than one.
	};

	struct BillboardEntry {
		AtomPlacement placement;
		Transform3D sent;
	};

	Ref<AtomBridge> bridge;
	AtomSceneApi *api = nullptr;
	bool sync_lighting = true;
	bool compile_in_background = true;
	bool radiance_arrays = false;

	// What the views with one Environment need. Two of these can be in use in the same frame.
	struct EnvironmentSlot {
		uint32_t index = 0; // For Atom.
		uint64_t last_frame = 0; // In which it was used.
		uint64_t last_viewer = 0; // The view that used it.
		RID environment;
		AtomSky *sky = nullptr; // Null without sync_lighting: a fixed model comes with its own sky.
		RID color_correction;
		uint64_t color_correction_id = 0; // 0 = none, or it could not be converted.
	};

	// Everything of one scenario. A world stays when its scenario is gone, for the next one.
	struct World {
		uint32_t index = 0; // For Atom.
		uint64_t last_frame = 0; // In which it was drawn.
		uint32_t steady_frames = 0; // One after the other.
		AtomProbes *probes = nullptr; // Null without sync_lighting.
		LocalVector<EnvironmentSlot *> slots;
		EnvironmentSlot *slot = nullptr; // Of the view that was drawn last, and selected in Atom.

		RID scenario; // Null when it is free.
		HashSet<RID> changed_instances;
		HashSet<RID> moved_instances; // Only their transform changed.
		HashMap<RID, InstanceEntry> instances;
		HashMap<RID, MultiMeshState> multimesh_instances;
		HashMap<RID, CopiedInstance> copied_instances; // Particles and some MultiMeshes. These are not in `instances`.
		HashMap<RID, BillboardEntry> billboards; // Single meshes that turn with the camera.
		AtomCopies *copies = nullptr; // Null until something needs it.
		Transform3D camera;
		float fixed_scale = 0.0; // See AtomPlacement::apply.
		uint64_t last_copies_frame = UINT64_MAX;
		HashMap<RID, bool> ranged_instances; // Those with a visibility range or parent, and whether Atom shows them.
		HashMap<RID, LightEntry> lights;
		HashMap<RID, DecalEntry> decals;
		TerrainEntry terrain;
		Vector<uint8_t> environment;
		Vector<uint8_t> post_effects;
		Vector<uint8_t> volumetric_fog;
	};

	LocalVector<World *> worlds;
	World *world = nullptr; // Of the view that is drawn, and selected in Atom.

	Moves moves;
	LocalVector<RID> read_meshes; // In this frame.
	uint64_t next_copied_id = uint64_t(1) << 63; // RIDs do not have this bit.
	uint64_t frame = 0;
	HashMap<RID, MeshEntry *> meshes;
	HashMap<RID, MaterialEntry> materials;
	HashMap<TextureKey, uint64_t> textures; // 0 = could not be converted.
	HashMap<TextureKey, LiveTexture> live_textures; // Of some of `textures`.
	struct RemovedLiveTexture {
		uint64_t id = 0;
		RID image;
		uint64_t frame = 0;
	};
	LocalVector<RemovedLiveTexture> removed_live_textures; // Still used by Godot's last frames.
	uint64_t last_live_textures_frame = UINT64_MAX;
	uint64_t next_texture_id = 1;
	bool has_new_host_textures = false; // Godot's work on them has not been submitted yet.
	bool has_unused = false;
	bool has_kept = false; // Unused, but still there for when it is shown again.
	uint64_t last_cleanup_frame = 0;

	static void _mesh_changed(Dependency::DependencyChangedNotification p_notification, DependencyTracker *p_tracker);
	static void _mesh_deleted(const RID &p_rid, DependencyTracker *p_tracker);

	bool _check(int32_t p_status, const char *p_what) const;
	bool _update_mesh(RID p_mesh);
	void _update_material(RID p_material);
	// What AtomMaterial sends to the server besides the values of its simple version.
	static String _get_material_type(const RendererRD::MaterialStorage::Material *p_material);
	static Dictionary _get_material_properties(const RendererRD::MaterialStorage::Material *p_material);
	void _update_typed_material(const RendererRD::MaterialStorage::Material *p_material, MaterialEntry &r_entry);
	bool _update_shader_material(const RendererRD::MaterialStorage::Material *p_material, MaterialEntry &r_entry, SpeedAtomSceneMaterial &r_description);
	ShaderCode &_get_shader_code(const String &p_code);
	static RID _get_source_texture(const RendererRD::MaterialStorage::Material *p_material, const ShaderCompiler::GeneratedCode::Texture &p_texture);
	bool _is_unchanged(const RendererRD::MaterialStorage::Material *p_material, const MaterialEntry &p_entry) const;
	void _update_shaders();
	uint64_t _get_default_texture(ShaderLanguage::ShaderNode::Uniform::Hint p_hint, uint32_t p_kind);

	AtomShaders *shaders = memnew(AtomShaders);
	Size2 viewport_size = Size2(1, 1);
	Vector<uint8_t> shared_values;
	uint64_t next_shader_id = 1;
	HashMap<uint64_t, uint64_t> default_textures; // By color and SpeedAtomTextureKind.
	uint64_t _get_texture(const Variant &p_texture, uint32_t p_use, float p_scale, LocalVector<TextureKey> &r_used);
	void _update_instance(RID p_instance);
	void _prepare_moves(uint32_t p_batch, void *p_unused);
	void _send_moves();
	void _get_materials(const RendererSceneCull::Instance *p_instance, RID p_mesh, LocalVector<RID> &r_materials);
	AtomPlacement _get_placement(const LocalVector<RID> &p_materials) const;
	void _update_copied_instance(RID p_instance);
	void _remove_copied_mesh(CopiedMesh &r_mesh);
	bool _get_copies(RID p_base, RSE::InstanceType p_type, AtomCopies::Source &r_source);
	void _draw_copies();
	uint64_t _create_live_texture(const TextureKey &p_key);
	uint64_t _use_host_texture(const TextureKey &p_key);
	void _draw_live_textures();
	void _free_live_textures();
	void _remove_texture(const TextureKey &p_key, uint64_t p_id);
	void _update_billboards();
	bool _send_copies(RID p_instance, RID p_multimesh, const SpeedAtomSceneInstance &p_object, bool p_same);
	void _remove_instance(RID p_instance);
	void _set_visible(RID p_instance, bool p_visible);
	void _update_range_state(RID p_instance, const RendererSceneCull::Instance *p_source);
	void _update_visibility_ranges(const Vector3 &p_camera_position);
	void _update_users(RID p_material);
	void _update_light(RID p_light_instance, LightEntry &p_entry, const Vector3 &p_camera_position, uint32_t p_visible_layers, float p_exposure);
	void _update_decals(const Vector3 &p_camera_position, uint32_t p_visible_layers);
	void _update_terrain();
	void _remove_terrain();
	void _update_environment(const AtomEnvironment &p_environment);
	void _update_color_correction(RID p_texture, bool p_1d);
	void _remove_changed_textures();
	bool _has_outdated() const;
	void _remove_unused();
	bool _select_world(World *p_world);
	bool _find_world(RID p_scenario);
	bool _find_slot(RID p_environment, uint64_t p_viewer);
	void _clear_world(World *p_world);

public:
	// Returns null after printing the reason when the library has no matching scene interface.
	// Scenes use layers 1 to 20. The editor has its gizmos, grid and selection on higher ones; Godot draws those over
	// Atom's image.
	static bool is_overlay(uint32_t p_layers) { return p_layers != 0 && (p_layers & ((1 << 20) - 1)) == 0; }

	static AtomScene *create(const Ref<AtomBridge> &p_bridge, bool p_sync_lighting, bool p_radiance_arrays);

	void instance_changed(RID p_instance);
	void instance_moved(RID p_instance);
	bool mirrors(RID p_scenario) const;

	// Of the view that is drawn next.
	void set_viewport_size(const Size2i &p_size) { viewport_size = p_size; }
	// Brings Atom up to date with the scenario, and selects its world. Returns false when there are too many worlds.
	// p_viewer is the same number for every frame of one view.
	bool sync(RID p_scenario, uint64_t p_viewer, const Transform3D &p_camera, float p_fixed_scale, uint32_t p_visible_layers, RID p_environment_rid, const AtomEnvironment &p_environment, float p_exposure, float p_lod_threshold, uint64_t p_frame);

	// Call these after sync, for the same scenario.
	uint32_t get_world_index() const { return world->index; }
	AtomSky *get_sky() const { return world->slot->sky; } // Null with a fixed model.
	void set_post_effects(const AtomPostEffects &p_effects);
	void set_volumetric_fog(const AtomVolumetricFog &p_fog);

	~AtomScene();
};
