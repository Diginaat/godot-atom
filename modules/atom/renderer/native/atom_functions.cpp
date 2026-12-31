#include "../speed_atom_scene.h"

#include <cstring>

// The functions of Atom by name. Godot's side looks them up here, so that it also compiles for platforms without Atom.
extern "C" void* speed_atom_find_function(const char* name)
{
#define ATOM_FUNCTION(function) { #function, reinterpret_cast<void*>(&function) }
    static const struct
    {
        const char* name;
        void* function;
    } functions[] = {
        ATOM_FUNCTION(speed_atom_probe_abi_version),
        ATOM_FUNCTION(speed_atom_probe_create_ex),
        ATOM_FUNCTION(speed_atom_probe_destroy),
        ATOM_FUNCTION(speed_atom_probe_viewport_create),
        ATOM_FUNCTION(speed_atom_probe_viewport_destroy),
        ATOM_FUNCTION(speed_atom_probe_viewport_set_visible),
        ATOM_FUNCTION(speed_atom_probe_viewport_set_camera),
        ATOM_FUNCTION(speed_atom_probe_viewport_request_frame),
        ATOM_FUNCTION(speed_atom_probe_viewport_acquire_ready),
        ATOM_FUNCTION(speed_atom_probe_viewport_recycle),
        ATOM_FUNCTION(speed_atom_probe_viewport_stats),
        ATOM_FUNCTION(speed_atom_scene_version),
        ATOM_FUNCTION(speed_atom_scene_use_device),
        ATOM_FUNCTION(speed_atom_scene_world_select),
        ATOM_FUNCTION(speed_atom_scene_environment_select),
        ATOM_FUNCTION(speed_atom_scene_texture_set),
        ATOM_FUNCTION(speed_atom_scene_texture_set_host),
        ATOM_FUNCTION(speed_atom_scene_texture_remove),
        ATOM_FUNCTION(speed_atom_scene_texture_create_shared),
        ATOM_FUNCTION(speed_atom_scene_shader_set),
        ATOM_FUNCTION(speed_atom_scene_shader_remove),
        ATOM_FUNCTION(speed_atom_scene_shader_globals),
        ATOM_FUNCTION(speed_atom_scene_compile_in_background),
        ATOM_FUNCTION(speed_atom_scene_material_set),
        ATOM_FUNCTION(speed_atom_scene_typed_material_set),
        ATOM_FUNCTION(speed_atom_scene_material_remove),
        ATOM_FUNCTION(speed_atom_scene_mesh_set),
        ATOM_FUNCTION(speed_atom_scene_mesh_remove),
        ATOM_FUNCTION(speed_atom_scene_instance_set),
        ATOM_FUNCTION(speed_atom_scene_instance_set_transform),
        ATOM_FUNCTION(speed_atom_scene_instances_set_transform),
        ATOM_FUNCTION(speed_atom_scene_instance_set_pose),
        ATOM_FUNCTION(speed_atom_scene_instance_set_copies),
        ATOM_FUNCTION(speed_atom_scene_copy_image_create),
        ATOM_FUNCTION(speed_atom_scene_copy_image_use),
        ATOM_FUNCTION(speed_atom_scene_instance_set_gpu_copies),
        ATOM_FUNCTION(speed_atom_scene_instance_set_visible),
        ATOM_FUNCTION(speed_atom_scene_instance_remove),
        ATOM_FUNCTION(speed_atom_scene_set_lod_threshold),
        ATOM_FUNCTION(speed_atom_scene_light_set),
        ATOM_FUNCTION(speed_atom_scene_light_remove),
        ATOM_FUNCTION(speed_atom_scene_decal_set),
        ATOM_FUNCTION(speed_atom_scene_decal_remove),
        ATOM_FUNCTION(speed_atom_scene_terrain_set),
        ATOM_FUNCTION(speed_atom_scene_terrain_region_set),
        ATOM_FUNCTION(speed_atom_scene_environment_set),
        ATOM_FUNCTION(speed_atom_scene_post_effects_set),
        ATOM_FUNCTION(speed_atom_scene_volumetric_fog_set),
        ATOM_FUNCTION(speed_atom_scene_atmosphere_set),
        ATOM_FUNCTION(speed_atom_scene_atmosphere_create_image),
        ATOM_FUNCTION(speed_atom_scene_viewport_set_antialiasing),
        ATOM_FUNCTION(speed_atom_scene_viewport_set_transparent),
        ATOM_FUNCTION(speed_atom_scene_viewport_set_projection),
        ATOM_FUNCTION(speed_atom_scene_viewport_set_layers),
        ATOM_FUNCTION(speed_atom_scene_viewport_share_depth),
        ATOM_FUNCTION(speed_atom_scene_viewport_share_light),
        ATOM_FUNCTION(speed_atom_scene_viewport_use_light),
        ATOM_FUNCTION(speed_atom_scene_viewport_share_effect),
        ATOM_FUNCTION(speed_atom_scene_viewport_use_effects),
        ATOM_FUNCTION(speed_atom_scene_viewport_effect_values),
        ATOM_FUNCTION(speed_atom_scene_viewport_reserve_frame),
        ATOM_FUNCTION(speed_atom_scene_sky_create),
        ATOM_FUNCTION(speed_atom_scene_reflection_probe_create_image),
        ATOM_FUNCTION(speed_atom_scene_reflection_probe_set),
        ATOM_FUNCTION(speed_atom_scene_reflection_probe_remove),
        ATOM_FUNCTION(speed_atom_scene_image_fence),
        ATOM_FUNCTION(speed_atom_scene_images_written),
        ATOM_FUNCTION(speed_atom_scene_last_error),
    };
#undef ATOM_FUNCTION
    for (const auto& entry : functions)
    {
        if (std::strcmp(entry.name, name) == 0)
        {
            return entry.function;
        }
    }
    return nullptr;
}
