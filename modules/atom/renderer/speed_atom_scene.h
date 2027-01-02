/*
 * speed_atom_scene.h - Prototype C interface for filling an Atom scene from a host engine (Godot).
 *
 * Extends speed_atom_probe.h, which owns the instance, camera, frame ring and thread rules: same calling
 * convention, same owner thread, same SpeedAtomStatus values. The library exports both. The host calls
 * speed_atom_scene_version() first and refuses the library unless it returns SPEED_ATOM_SCENE_VERSION.
 *
 * Objects are addressed by host-chosen 64-bit ids that must not be 0 (0 = none / default). Every *_set call
 * creates the object or replaces it completely; *_remove of an unknown id is a no-op. All pointers are read
 * during the call only. Changes are visible in the next requested frame, except that a new model can appear
 * one frame later.
 *
 * Removing a texture, material or mesh that is still referenced is allowed: users keep the old data until
 * they are set again.
 *
 * Space: everything is in the host's world (Godot): metres, right-handed, Y up, looking along -Z. The library
 * converts to Atom's Z-up world. Colours are linear sRGB primaries. Triangles are clockwise seen from the front.
 */
#ifndef SPEED_ATOM_SCENE_H
#define SPEED_ATOM_SCENE_H

#include "speed_atom_probe.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SPEED_ATOM_SCENE_VERSION 30u

/*
 * Value for SpeedAtomProbeConfig::flags: the host fills the scene. mesh_count may then be 0 (meshes == NULL),
 * and no sun, lamps or sky are created from the config; use the functions below.
 */
#define SPEED_ATOM_CONFIG_HOST_SCENE 0x1u

/*
 * Value for SpeedAtomProbeConfig::flags: replaces the owner thread rule. Functions may be called from any thread,
 * but the host guarantees that no two calls overlap and that each call sees the effects of the previous one.
 */
#define SPEED_ATOM_CONFIG_HOST_SYNCHRONIZED 0x2u

enum SpeedAtomTextureFormat {
    SPEED_ATOM_TEXTURE_RGBA8 = 0,
    SPEED_ATOM_TEXTURE_RGBA8_SRGB = 1,
    SPEED_ATOM_TEXTURE_R8 = 2,
    /* Normal map: signed, G (bitangent) in the first byte and R (tangent) in the second, as Atom expects. */
    SPEED_ATOM_TEXTURE_NORMAL_GR8_SNORM = 3,
    SPEED_ATOM_TEXTURE_BC1 = 4,
    SPEED_ATOM_TEXTURE_BC1_SRGB = 5,
    SPEED_ATOM_TEXTURE_BC3 = 6,
    SPEED_ATOM_TEXTURE_BC3_SRGB = 7,
    SPEED_ATOM_TEXTURE_BC7 = 8,
    SPEED_ATOM_TEXTURE_BC7_SRGB = 9,
    SPEED_ATOM_TEXTURE_RGBA16F = 10,
    SPEED_ATOM_TEXTURE_R32F = 11,
    SPEED_ATOM_TEXTURE_RGBA32F = 12,
    /* Only for speed_atom_scene_texture_set_host. */
    SPEED_ATOM_TEXTURE_RG8 = 13,
    SPEED_ATOM_TEXTURE_BC2 = 14,
    SPEED_ATOM_TEXTURE_BC2_SRGB = 15,
    SPEED_ATOM_TEXTURE_BC4 = 16,
    SPEED_ATOM_TEXTURE_BC5 = 17,
    SPEED_ATOM_TEXTURE_BC6H_UF = 18,
    SPEED_ATOM_TEXTURE_BC6H_SF = 19,
    SPEED_ATOM_TEXTURE_R16F = 20,
    SPEED_ATOM_TEXTURE_RG16F = 21,
    SPEED_ATOM_TEXTURE_RG32F = 22,
    SPEED_ATOM_TEXTURE_R16 = 23,
    SPEED_ATOM_TEXTURE_RG16 = 24,
    SPEED_ATOM_TEXTURE_RGBA16 = 25
};

enum SpeedAtomTextureKind {
    SPEED_ATOM_TEXTURE_KIND_2D = 0,
    SPEED_ATOM_TEXTURE_KIND_ARRAY = 1,
    SPEED_ATOM_TEXTURE_KIND_3D = 2,
    SPEED_ATOM_TEXTURE_KIND_CUBE = 3 /* six square layers: +X, -X, +Y, -Y, +Z, -Z */
};

/* data holds the mips from large to small, tightly packed, and each mip has all its layers or slices. Block formats need sizes
 * divisible by 4, and cannot be 3D. */
typedef struct SpeedAtomSceneTexture {
    uint32_t struct_size;
    uint32_t format; /* SpeedAtomTextureFormat */
    uint32_t width;  /* 1..16384 */
    uint32_t height;
    uint32_t mip_count; /* 1..full chain */
    uint32_t depth;     /* layers of an array or slices of a 3D texture: 1..2048. Else 0 */
    const void* data;
    uint64_t data_size;
    uint32_t kind;     /* SpeedAtomTextureKind */
    uint32_t reserved; /* 0 */
} SpeedAtomSceneTexture;

/* What a channel of a texture reads. */
enum SpeedAtomTextureChannel {
    SPEED_ATOM_CHANNEL_R = 0,
    SPEED_ATOM_CHANNEL_G = 1,
    SPEED_ATOM_CHANNEL_B = 2,
    SPEED_ATOM_CHANNEL_A = 3,
    SPEED_ATOM_CHANNEL_ZERO = 4,
    SPEED_ATOM_CHANNEL_ONE = 5
};

/* A texture of the host itself, on the device that Atom shares with it. */
typedef struct SpeedAtomSceneHostTexture {
    uint32_t struct_size;
    uint32_t format; /* SpeedAtomTextureFormat */
    uint32_t width;  /* 1..16384 */
    uint32_t height;
    uint32_t mip_count;
    uint32_t depth; /* layers of an array or slices of a 3D texture: 1..2048. Else 0 */
    uint32_t kind;  /* SpeedAtomTextureKind */
    uint32_t channels[4]; /* SpeedAtomTextureChannel */
    uint32_t reserved;    /* 0 */
    void* resource;       /* ID3D12Resource */
    void* memory;         /* D3D12MA::Allocation */
} SpeedAtomSceneHostTexture;

enum SpeedAtomOpacityMode {
    SPEED_ATOM_OPACITY_OPAQUE = 0,
    SPEED_ATOM_OPACITY_CUTOUT = 1,
    SPEED_ATOM_OPACITY_BLENDED = 2,
    SPEED_ATOM_OPACITY_TINTED = 3 /* blended glass that also colors what is behind it. Not with a shader, ADD, SUBTRACT or MULTIPLY */
};

#define SPEED_ATOM_MATERIAL_DOUBLE_SIDED 0x1u
#define SPEED_ATOM_MATERIAL_UNSHADED 0x2u
#define SPEED_ATOM_MATERIAL_VERTEX_COLOR 0x4u
/* For blended materials, at most one of the first three. */
#define SPEED_ATOM_MATERIAL_ADD 0x8u
#define SPEED_ATOM_MATERIAL_SUBTRACT 0x10u
#define SPEED_ATOM_MATERIAL_MULTIPLY 0x20u
#define SPEED_ATOM_MATERIAL_NO_DEPTH_TEST 0x40u /* also visible behind other objects */
#define SPEED_ATOM_MATERIAL_READS_SCREEN 0x80u /* its shader reads the image, depth or normals of the opaque objects */
#define SPEED_ATOM_MATERIAL_NO_AMBIENT 0x100u /* not lit by the sky, ambient light and reflections */
#define SPEED_ATOM_MATERIAL_NO_RECEIVED_SHADOWS 0x200u
/* What a shader uses of Atom's lighting. */
#define SPEED_ATOM_MATERIAL_CLEAR_COAT 0x400u
/* Only for shaders of the material type HostShaderEnhanced, and at most one of the last two. */
#define SPEED_ATOM_MATERIAL_ANISOTROPY 0x800u
#define SPEED_ATOM_MATERIAL_SUBSURFACE 0x1000u
#define SPEED_ATOM_MATERIAL_BACKLIGHT 0x2000u     /* light shines through a thin surface, such as a leaf */
#define SPEED_ATOM_MATERIAL_TRANSMITTANCE 0x4000u /* light travels through an object, such as an ear */
#define SPEED_ATOM_MATERIAL_ENHANCED \
    (SPEED_ATOM_MATERIAL_ANISOTROPY | SPEED_ATOM_MATERIAL_SUBSURFACE | SPEED_ATOM_MATERIAL_BACKLIGHT | SPEED_ATOM_MATERIAL_TRANSMITTANCE)

#define SPEED_ATOM_MATERIAL_WRITES_DEPTH 0x10000u /* its shader changes the depth; only with SPEED_ATOM_OPACITY_CUTOUT */
#define SPEED_ATOM_MATERIAL_BACK_ONLY 0x8000u /* only the back of the triangles is visible; not with DOUBLE_SIDED */

/* One of the shaders of Atom's material types HostShader or HostShaderEnhanced, with the code of the host in it. DXIL; the offsets are pairs of a
 * specialization constant and its place in the code. */
typedef struct SpeedAtomSceneShaderStage {
    const void* code;
    uint64_t code_size; /* 0 = the shader does not have this stage */
    const uint32_t* offsets;
    uint32_t offset_count;
    uint32_t reserved; /* 0 */
} SpeedAtomSceneShaderStage;

typedef struct SpeedAtomSceneShader {
    uint32_t struct_size;
    uint32_t reserved; /* 0 */
    const char* name;  /* such as "hostshader_mainpipeline_depthpass" */
    SpeedAtomSceneShaderStage vertex;
    SpeedAtomSceneShaderStage fragment;
} SpeedAtomSceneShader;

/* Atom StandardPBR. Texture ids are 0 when unused. A single channel texture replaces metallic and is multiplied
 * with roughness. emission is the emitted radiance in the unit of the light values below. */
typedef struct SpeedAtomSceneMaterial {
    uint32_t struct_size;
    uint32_t flags;
    uint32_t opacity_mode;   /* SpeedAtomOpacityMode */
    float alpha_threshold;   /* cutout: alpha below this is discarded */
    float base_color[4];     /* a = opacity for blended materials */
    float emission[3];
    float metallic;
    float roughness;
    float specular;          /* 0.5 = 4 % reflectance */
    float normal_strength;
    float occlusion_strength;
    float uv_scale[2];
    float uv_offset[2];
    uint64_t base_color_texture;
    uint64_t metallic_texture;
    uint64_t roughness_texture;
    uint64_t normal_texture;
    uint64_t emission_texture;
    uint64_t occlusion_texture;
    /* With a shader from speed_atom_scene_shader_set, only flags and opacity_mode are used of the above. The shader gets a buffer with
     * values, followed by the bindless index (4 bytes) of each texture. The size of values is a multiple of 16. */
    uint64_t shader; /* 0 = StandardPBR */
    const void* values;
    const uint64_t* textures;
    uint32_t values_size;
    uint32_t texture_count;
    int32_t render_priority; /* blended surfaces with a higher priority are drawn on top, whatever their distance */
    uint32_t reserved;       /* 0 */
} SpeedAtomSceneMaterial;

/* A property of a material type of Atom. */
typedef struct SpeedAtomSceneProperty {
    const char* name;   /* with its groups: "baseColor.color" */
    const char* choice; /* for a property with named choices, else NULL */
    float value[4];     /* numbers, colors (linear) and switches (0 or 1) */
    uint64_t texture;   /* for a property with a texture, 0 = none */
} SpeedAtomSceneProperty;

/* A material of one of Atom's own types. */
typedef struct SpeedAtomSceneTypedMaterial {
    uint32_t struct_size;
    int32_t render_priority; /* see SpeedAtomSceneMaterial */
    const char* type;        /* the path of its product: "materials/types/skin_generated.azmaterialtype" */
    const SpeedAtomSceneProperty* properties; /* all others have the default of the type */
    uint32_t property_count;
    uint32_t reserved;       /* 0 */
} SpeedAtomSceneTypedMaterial;

/* A simpler version of a surface that uses the same vertices. */
typedef struct SpeedAtomSceneLod {
    uint32_t struct_size;
    uint32_t index_count; /* multiple of 3; indices are validated */
    const uint32_t* indices;
    float error;          /* how much the surface can differ from the original, in metres of the mesh */
    uint32_t reserved;    /* 0 */
} SpeedAtomSceneLod;

#define SPEED_ATOM_SCENE_MAX_LODS 9u

/* One indexed triangle list. normals, tangents, uvs and colors may be NULL. lods go from detailed to simple with
 * errors that do not decrease. */
typedef struct SpeedAtomSceneSurface {
    uint32_t struct_size;
    uint32_t vertex_count;
    uint32_t index_count; /* multiple of 3; indices are validated */
    uint32_t lod_count;   /* 0..SPEED_ATOM_SCENE_MAX_LODS */
    const uint32_t* indices;
    const float* positions; /* xyz */
    const float* normals;   /* xyz */
    const float* tangents;  /* xyzw, bitangent = cross(normal, tangent) * w */
    const float* uvs;       /* uv, v down */
    const float* uvs2;      /* uv */
    const float* colors;    /* rgba, linear */
    const SpeedAtomSceneLod* lods;
    /* For skeletons, else 0 and NULL. Every vertex has bones_per_vertex (an even number, at most 8) indices below 65535
     * and as many weights. */
    uint32_t bones_per_vertex;
    uint32_t shape_count; /* blend shapes; the same for all surfaces of a mesh, at most SPEED_ATOM_SCENE_MAX_SHAPES */
    const uint32_t* bones;
    const float* weights;
    /* What a weight of 1 adds to the vertices: 9 floats (position, normal, tangent) per vertex, for each shape in turn. */
    const float* shapes;
} SpeedAtomSceneSurface;

#define SPEED_ATOM_SCENE_MAX_BONES 65534u
#define SPEED_ATOM_SCENE_MAX_SHAPES 1024u

/* The pose of a skeleton and the weights of the blend shapes. Each matrix holds the rows of a 3x4 matrix that moves the vertices of the mesh in its rest pose
 * to their place in the mesh of the instance. */
typedef struct SpeedAtomScenePose {
    uint32_t struct_size;
    uint32_t bone_count;   /* at most SPEED_ATOM_SCENE_MAX_BONES; 0 = no skeleton, only blend shapes */
    const float* matrices; /* 12 floats per bone */
    float bounds_min[3];   /* of the posed mesh, in the space of the mesh */
    float bounds_max[3];
    uint32_t shape_count; /* the shape_count of the mesh */
    const float* shape_weights;
} SpeedAtomScenePose;

#define SPEED_ATOM_INSTANCE_NO_SHADOW 0x1u   /* drawn, but casts no shadows */
#define SPEED_ATOM_INSTANCE_SHADOW_ONLY 0x2u /* not drawn, but casts shadows */
/* Drawn as the copies of speed_atom_scene_instance_set_gpu_copies, so not at all until that is called. Cannot be mirrored or have a
 * pose. */
#define SPEED_ATOM_INSTANCE_GPU_COPIES 0x4u
#define SPEED_ATOM_INSTANCE_ANIMATED 0x8u /* its shaders move it or cut it out by the time, so its shadows cannot be kept */

/* transform holds the rows of a 3x4 local-to-world matrix. Mirroring is supported, shear is dropped.
 * materials has one id per surface of the mesh (missing or 0 = default material). */
typedef struct SpeedAtomSceneInstance {
    uint32_t struct_size;
    uint32_t material_count;
    uint64_t mesh;
    const uint64_t* materials;
    float transform[12];
    float lod_bias;    /* multiplies the errors of the lods; above 0. Larger keeps more detail */
    uint32_t layers;   /* lit by the lights that have one of these bits too */
    const SpeedAtomScenePose* pose; /* NULL = no skeleton or blend shapes. Ignored for copies and rigid meshes */
    uint32_t flags;    /* SPEED_ATOM_INSTANCE_* */
    uint32_t shader_data; /* for the shaders of the host: HostVertex::instanceData. Below 2^24 */
    float range_end;   /* metres; not drawn when the camera is farther away. Fades out before, if it is cut out. 0 = no limit */
} SpeedAtomSceneInstance;

#define SPEED_ATOM_SCENE_MAX_COPIES 1048576u

/* Many copies of one mesh that are handled as one instance. Each copy is placed by object.transform * its own transform,
 * which has the same layout. A copy without volume or with a transform that is not finite is not drawn. */
typedef struct SpeedAtomSceneCopies {
    uint32_t struct_size;
    uint32_t count;           /* 0..SPEED_ATOM_SCENE_MAX_COPIES */
    const float* transforms;
    uint32_t stride;          /* floats from one transform to the next; at least 12 */
    uint32_t unchanged;       /* so many at the start are the same as the last time, and the object too; 0 when not known */
    SpeedAtomSceneInstance object;
} SpeedAtomSceneCopies;

#define SPEED_ATOM_SCENE_COPY_IMAGE_WIDTH 2048u
#define SPEED_ATOM_SCENE_COPY_TEXELS 8u

/* A range of the copies that the host has written on the GPU. They are culled as one and use the same lod. */
typedef struct SpeedAtomSceneGpuCopies {
    uint32_t struct_size;
    uint32_t first;
    uint32_t count;
    float bounds_min[3]; /* of all copies, in the space of the instance */
    float bounds_max[3];
} SpeedAtomSceneGpuCopies;

enum SpeedAtomLightType {
    SPEED_ATOM_LIGHT_DIRECTIONAL = 0,
    SPEED_ATOM_LIGHT_POINT = 1,
    SPEED_ATOM_LIGHT_SPOT = 2,
    SPEED_ATOM_LIGHT_AREA = 3 /* a rectangle that shines to one side. Casts no shadows */
};

#define SPEED_ATOM_LIGHT_SHADOW 0x1u
#define SPEED_ATOM_LIGHT_BLEND_CASCADES 0x2u /* directional: smooth steps between the parts of the shadow */

typedef struct SpeedAtomSceneLight {
    uint32_t struct_size;
    uint32_t type;  /* SpeedAtomLightType; an existing light can change type */
    uint32_t flags;
    uint32_t layers;    /* shines on the instances that have one of these bits too */
    float intensity[3]; /* lux for directional lights, nits for area lights, candela for the others */
    float position[3];
    float direction[3]; /* the direction in which the light travels */
    float up[3];        /* area; at a right angle to direction */
    float size[2];      /* metres; area: width and height, the latter along up */
    float range;        /* metres; all but directional */
    float radius;       /* metres; size of the light source */
    float cone_inner;   /* radians from the axis; spot */
    float cone_outer;
    float shadow_distance; /* metres; directional */
    uint32_t cascade_count; /* 1..4; directional: the parts of the shadow, each with its own shadow map */
    float cascade_ends[4];  /* metres from the camera, rising */
    float angular_diameter; /* degrees; directional */
    float shadow_bias;        /* scale of the default biases; directional. 1 = default */
    float shadow_normal_bias;
    float fog_energy;         /* how much the light shows in volumetric fog; 1 = as bright as it is, 0 = not */
    float contact_shadow_length;    /* pixels, 0..60; directional, with a shadow. 0 = none */
    float contact_shadow_thickness; /* of what casts it, relative to its distance from the camera */
} SpeedAtomSceneLight;

/* A picture that is projected on what is inside a box. The axes of the box are those of the host: the picture lies on its x and z,
 * and is seen from +y. 0 for a texture that it does not have; without a color only the emission is used. */
typedef struct SpeedAtomSceneDecal {
    uint32_t struct_size;
    uint32_t layers;     /* shown on the instances that have one of these bits too */
    uint32_t order;      /* 0..255, higher ones are drawn over the others */
    float position[3];
    float axes[9];       /* x, y and z of the box, of length 1 */
    float half_size[3];
    float color[4];      /* linear sRGB */
    float color_mix;     /* how much of the color of the surface is replaced */
    float emission;      /* strength */
    float upper_fade;    /* exponents of the fade towards the sides at +y and -y */
    float lower_fade;
    float normal_fade;   /* 0..1; hides it on surfaces that face away from +y */
    float max_distance;  /* metres from the camera; 0 = no limit */
    uint64_t color_texture;    /* SPEED_ATOM_TEXTURE_* with sRGB colors */
    uint64_t normal_texture;   /* OpenGL style, as in the host */
    uint64_t orm_texture;      /* occlusion, roughness and metallic */
    uint64_t emission_texture; /* sRGB colors */
} SpeedAtomSceneDecal;

enum SpeedAtomSkySource {
    SPEED_ATOM_SKY_COLOR = 0, /* plain colours */
    SPEED_ATOM_SKY_IMAGES = 1 /* the images of speed_atom_scene_sky_create, which the host has written */
};

typedef struct SpeedAtomSceneEnvironment {
    uint32_t struct_size;
    uint32_t background_source; /* SpeedAtomSkySource */
    uint32_t light_source;      /* SpeedAtomSkySource; for both ambient light and reflections */
    float background[3];        /* colours; only used with SPEED_ATOM_SKY_COLOR */
    float ambient[3];
    float reflection[3];
} SpeedAtomSceneEnvironment;

enum SpeedAtomTonemapper {
    /* The curves of Godot, with the parameters that Godot calculates for them. */
    SPEED_ATOM_TONEMAP_LINEAR = 0,
    SPEED_ATOM_TONEMAP_REINHARD = 1,
    SPEED_ATOM_TONEMAP_FILMIC = 2,
    SPEED_ATOM_TONEMAP_ACES = 3,
    SPEED_ATOM_TONEMAP_AGX = 4,
    /* Atom's own ACES */
    SPEED_ATOM_TONEMAP_ATOM_ACES = 5,
    /* A toe, a straight line and a shoulder; the parameters are explained in TonemapPiecewise.azsli */
    SPEED_ATOM_TONEMAP_PIECEWISE = 6
};

#define SPEED_ATOM_POST_ADJUSTMENTS 0x1u /* use brightness, contrast, saturation and color_correction */
#define SPEED_ATOM_POST_CORRECTION_CURVES 0x2u /* color_correction has a height of 1 and maps every channel on its own */
#define SPEED_ATOM_POST_DITHER 0x4u /* against banding */

#define SPEED_ATOM_POST_GLOW 0x8u
#define SPEED_ATOM_POST_AUTO_EXPOSURE 0x10u
#define SPEED_ATOM_POST_DEPTH_OF_FIELD 0x20u
#define SPEED_ATOM_POST_REFLECTIONS 0x40u /* screen space reflections */
#define SPEED_ATOM_POST_REFLECTIONS_HALF_SIZE 0x80u
#define SPEED_ATOM_POST_ATOM_GLOW 0x100u /* Atom's own bloom; glow_intensity is relative to its default, and it only uses glow_threshold besides */

enum SpeedAtomAmbientOcclusion {
    SPEED_ATOM_AO_OFF = 0,
    SPEED_ATOM_AO_DEFAULT = 1, /* Atom's SSAO with its own settings */
    SPEED_ATOM_AO_CUSTOM = 2   /* Atom's GTAO with ao_radius, ao_strength and ao_power */
};

enum SpeedAtomGlowBlendMode {
    SPEED_ATOM_GLOW_ADD = 0,
    SPEED_ATOM_GLOW_SCREEN = 1,
    SPEED_ATOM_GLOW_SOFTLIGHT = 2,
    SPEED_ATOM_GLOW_REPLACE = 3,
    SPEED_ATOM_GLOW_MIX = 4
};

enum SpeedAtomFogMode {
    SPEED_ATOM_FOG_OFF = 0,
    SPEED_ATOM_FOG_EXPONENTIAL = 1, /* everywhere, with fog_density per metre */
    SPEED_ATOM_FOG_DEPTH = 2        /* from fog_begin to fog_end; fog_density is the highest amount */
};

#define SPEED_ATOM_GLOW_LEVELS 7u

typedef struct SpeedAtomScenePostEffects {
    uint32_t struct_size;
    uint32_t flags;      /* SPEED_ATOM_POST_* */
    uint32_t tonemapper; /* SpeedAtomTonemapper */
    float exposure;      /* the scene is multiplied with this; not negative */
    float curve[12];     /* parameters of the curve; those of Godot use the first 4 */
    float brightness;
    float contrast;
    float saturation;
    uint32_t ambient_occlusion; /* SpeedAtomAmbientOcclusion */
    uint64_t color_correction;  /* a 3D texture for sRGB encoded colors, not in an SRGB format; 0 = none */
    float ao_radius;            /* metres; above 0 */
    float ao_strength;          /* 0..1 */
    float ao_power;
    /* Auto exposure: the average luminance, kept between min and max (above 0), is shown with the brightness target. */
    float auto_exposure_min;
    float auto_exposure_max;
    float auto_exposure_target;
    float auto_exposure_speed;  /* per second */
    /* Glow. Brightness is meant after exposure. */
    uint32_t glow_blend_mode;   /* SpeedAtomGlowBlendMode */
    float glow_levels[SPEED_ATOM_GLOW_LEVELS]; /* strength of each blur; every next one is twice as wide */
    float glow_intensity;       /* for GLOW_MIX also the part of the image that is replaced */
    float glow_threshold;       /* pixels start to glow here */
    float glow_threshold_range; /* and glow completely this much higher */
    float glow_minimum;         /* the part of darker pixels that glows */
    float glow_luminance_cap;
    float glow_white;           /* the brightness that the tonemapper makes white; at least 1 */
    uint32_t fog_mode;          /* SpeedAtomFogMode */
    float fog_color[3];
    float fog_density;
    float fog_begin;            /* metres; below fog_end */
    float fog_end;
    float fog_curve;
    float fog_height;           /* metres; fog_height_density adds fog below this height, or above it when negative */
    float fog_height_density;
    float fog_sun_scatter;
    float fog_aerial_perspective; /* 0..1; the part of the fog color that comes from the reflections */
    float fog_background;       /* 0..1; the amount of fog on the background. 0 when the sky images contain it */
    /*
     * Depth of field: blurs what is nearer than dof_near_begin, completely at dof_near_end, and what is farther than
     * dof_far_begin, completely at dof_far_end. An end on the other side of its begin blurs like a lens. Metres.
     */
    float dof_near_begin;       /* negative for no near blur */
    float dof_near_end;
    float dof_far_begin;        /* very high for no far blur */
    float dof_far_end;
    float dof_radius;           /* of the complete blur, in pixels */
    /* Screen space reflections. The fades are powers for the length of the ray on the screen; 0 for no fade. */
    float reflections_fade_in;
    float reflections_fade_out;
    float reflections_depth_tolerance; /* metres; above 0 */
} SpeedAtomScenePostEffects;

enum SpeedAtomFogShape {
    SPEED_ATOM_FOG_ELLIPSOID = 0,
    SPEED_ATOM_FOG_CONE = 1,
    SPEED_ATOM_FOG_CYLINDER = 2,
    SPEED_ATOM_FOG_BOX = 3,
    SPEED_ATOM_FOG_WORLD = 4 /* everywhere */
};

#define SPEED_ATOM_SCENE_MAX_FOG_VOLUMES 4096u

/* Adds volumetric fog to a place, or removes it when the density is negative. */
typedef struct SpeedAtomSceneFogVolume {
    uint32_t struct_size;
    uint32_t shape;           /* SpeedAtomFogShape */
    float world_to_local[12]; /* the rows of a 3x4 matrix */
    float center[3];          /* in the world */
    float radius;             /* metres; of a sphere around the volume */
    float size[3];            /* in local space, > 0 */
    float density;            /* per metre */
    float albedo[3];
    float height_falloff;     /* the density halves this many times for every metre above the center */
    float emission[3];
    float edge_fade;          /* not negative; 0 for a hard edge */
} SpeedAtomSceneFogVolume;

/* Fog that is lit by the lights, calculated in a grid in front of the camera. */
typedef struct SpeedAtomSceneVolumetricFog {
    uint32_t struct_size;
    uint32_t enabled;         /* the rest is not used when this is 0 */
    uint32_t filter;          /* 1 = blur the grid */
    uint32_t grid_size;       /* 1..512; the average of its width and height in cells */
    uint32_t grid_depth;      /* 1..512 */
    float length;             /* metres; > 0 */
    float detail_spread;      /* > 0; higher gives smaller cells near the camera */
    float temporal_blend;     /* 0..1; the part of the last frame that is kept */
    float density;            /* per metre, not negative */
    float albedo[3];
    float emission[3];
    float anisotropy;         /* -1..1 */
    float ambient[3];
    float ambient_inject;     /* the strength of the ambient light in the fog; not negative */
    float sky_contribution;   /* 0..1; the part of that light that comes from the sky */
    float sky_affect;         /* 0..1; how much fog covers the background */
    uint32_t volume_count;    /* 0..SPEED_ATOM_SCENE_MAX_FOG_VOLUMES */
    const SpeedAtomSceneFogVolume* volumes;
} SpeedAtomSceneVolumetricFog;

/* Atom samples reflections with this mip for the highest roughness, 1.0; lower ones scale linearly. */
#define SPEED_ATOM_SKY_ROUGHEST_MIP 5u

/*
 * Cubemaps that the host writes on the GPU: D3D12 textures with 6 layers, R16G16B16A16_FLOAT. The background has
 * linear sRGB primaries; the images for light have those of ACEScg.
 * Texels are for the usual D3D cubemap direction (x, y, z), which is (-x, y, z) in the host's world.
 */
typedef struct SpeedAtomSceneSkyImages {
    uint32_t struct_size;
    /* Set by the host: width of a cubemap face, 32..4096. */
    uint32_t background_size;
    uint32_t specular_size;
    uint32_t diffuse_size;
    /* Set by the library, which keeps ownership of these NT handles; they are valid until the next sky_create. */
    uint64_t background_handle; /* radiance; one mip */
    uint64_t specular_handle;   /* radiance filtered by roughness; SPEED_ATOM_SKY_ROUGHEST_MIP + 1 mips */
    uint64_t diffuse_handle;    /* cosine weighted average radiance around the direction; one mip */
} SpeedAtomSceneSkyImages;

/* Size of the image of speed_atom_scene_atmosphere_create_image. */
#define SPEED_ATOM_ATMOSPHERE_WIDTH 192u
#define SPEED_ATOM_ATMOSPHERE_HEIGHT 108u

/* The air around a planet. Colors are linear sRGB, coefficients are per kilometer. */
typedef struct SpeedAtomSceneAtmosphere {
    uint32_t struct_size;
    uint32_t enabled;           /* 0: the other values are ignored */
    float sun_direction[3];     /* towards the sun, in the host's world */
    float sun_illuminance[3];   /* above the atmosphere */
    float rayleigh[3];          /* scattering by the air */
    float mie[3];               /* scattering by dust and water in the air */
    float mie_absorption[3];
    float ozone[3];             /* absorption */
    float ground_albedo[3];
    float rayleigh_height;      /* kilometers in which the density drops to 37%, > 0 */
    float mie_height;
    float mie_anisotropy;       /* -1..1 */
    float planet_radius;        /* kilometers, > 0 */
    float atmosphere_height;    /* kilometers, > 0 */
    float ground_height;        /* of the planet in the host's world, meters */
    float aerial_strength;      /* of the haze over objects, >= 0 */
    float aerial_energy;        /* multiplies the light of that haze, >= 0 */
    float aerial_distance_scale; /* > 1 makes objects look further away */
} SpeedAtomSceneAtmosphere;

enum SpeedAtomProbeAmbient {
    SPEED_ATOM_PROBE_AMBIENT_NONE = 0,   /* does not change the ambient light */
    SPEED_ATOM_PROBE_AMBIENT_IMAGE = 1,  /* the roughest mip of the image */
    SPEED_ATOM_PROBE_AMBIENT_COLOR = 2
};

/*
 * Replaces reflections and ambient light inside a box. A smaller probe is drawn over a larger one. Everything is in world
 * space, also the directions of the image.
 */
typedef struct SpeedAtomSceneReflectionProbe {
    uint32_t struct_size;
    uint32_t box_projection;    /* 1: the image shows the sides of the box instead of things that are far away */
    float position[3];          /* center of the box */
    float axes[9];              /* the X, Y and Z axis of the box; orthonormal and right handed */
    float size[3];              /* along these axes, > 0 */
    float capture_position[3];  /* where the image was captured */
    float blend_distance;       /* the probe fades out over this distance to the sides */
    float intensity;            /* below 1 the light without this probe stays visible */
    float exposure;             /* multiplies the image, > 0 */
    uint32_t ambient_mode;      /* SpeedAtomProbeAmbient */
    float ambient[3];
    uint32_t reserved;          /* 0 */
} SpeedAtomSceneReflectionProbe;

#define SPEED_ATOM_SCENE_MAX_TERRAIN_LAYERS 254u
#define SPEED_ATOM_TERRAIN_HEIGHT_BLENDING 0x1u /* the height maps of the layers decide which one is visible between two of them */
#define SPEED_ATOM_TERRAIN_HIDDEN 0x4u /* keeps everything, to show it again at once */
#define SPEED_ATOM_TERRAIN_TINT 0x2u /* the color textures of the regions also color the layers; else they only show in the distance */

/* The ground: points on a grid with whole multiples of spacing as x and z. It consists of square regions of region_size points. Region
 * (x, z) starts at point (x * region_size, z * region_size). The last triangles of a region end at the points of its neighbors, or are
 * flat without a neighbor. */
typedef struct SpeedAtomSceneTerrain {
    uint32_t struct_size;
    uint32_t flags;        /* SPEED_ATOM_TERRAIN_* */
    uint32_t region_size;  /* a power of 2, 16..2048 */
    float spacing;         /* metres */
    float min_height;      /* no point may be lower. Changing one of the four values above and below makes all triangles again */
    float max_height;      /* above min_height */
    float distance;        /* metres; nothing is drawn beyond it */
    float detail_distance; /* metres; from here on, half of the points are drawn, and that happens again each time the distance doubles */
    float layer_distance;  /* metres; beyond it only the color texture is shown */
    float layer_fade;      /* metres before layer_distance */
    float layer_scale;     /* how many times the textures of the layers repeat per metre */
    uint32_t layer_count;  /* 0..SPEED_ATOM_SCENE_MAX_TERRAIN_LAYERS */
    const uint64_t* layers; /* materials without a shader */
} SpeedAtomSceneTerrain;

#define SPEED_ATOM_TERRAIN_HOLE 0x1u

typedef struct SpeedAtomSceneTerrainRegion {
    uint32_t struct_size;
    /* The points that differ from the last call, all of them for a new region. */
    uint32_t first_x;
    uint32_t first_z;
    uint32_t count_x;
    uint32_t count_z;
    uint32_t reserved;    /* 0 */
    const float* heights; /* of the whole region, x first; NULL = the same as before */
    /* For each point the numbers of two layers, how much of the second one is visible (0..255) and SPEED_ATOM_TERRAIN_HOLE. */
    const uint8_t* layers;
    uint64_t color_texture;  /* covers the region, with sRGB colors; 0 = none */
    uint64_t normal_texture; /* the same */
} SpeedAtomSceneTerrainRegion;

SPEED_ATOM_PROBE_API uint32_t SPEED_ATOM_PROBE_CALL speed_atom_scene_version(void);

#define SPEED_ATOM_SCENE_MAX_WORLDS 4u
/* Selects the world, below SPEED_ATOM_SCENE_MAX_WORLDS, that the following calls apply to; it is created when it does not exist yet.
 * World 0 is selected at the start. A new viewport shows the selected world, and keeps it. Instances, lights, probes, copies, the sky and
 * all settings belong to one world. Textures, shaders, materials and meshes are shared by all of them. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_world_select(void* instance, uint32_t world);

#define SPEED_ATOM_SCENE_MAX_ENVIRONMENTS 4u
/* Views of one world can have different environments. Each of these, below SPEED_ATOM_SCENE_MAX_ENVIRONMENTS, has its own images of
 * speed_atom_scene_sky_create and speed_atom_scene_atmosphere_create_image, and its own auto exposure. This selects the one of the
 * selected world for the next frame and the following calls. All settings have to be made again after it. 0 is selected at the start. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_environment_select(void* instance, uint32_t environment);

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_texture_set(
    void* instance, uint64_t id, const SpeedAtomSceneTexture* texture);
/* Atom reads the texture of the host without a copy, and keeps its memory alive for as long as it needs that. Every frame that can use it
 * has to find it readable for shaders: see speed_atom_scene_images_written. Normal maps are unsigned here, and have G, R, ONE, ONE as channels. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_texture_set_host(
    void* instance, uint64_t id, const SpeedAtomSceneHostTexture* texture);
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_texture_remove(void* instance, uint64_t id);
/* Creates a 2D texture with one mip that the host writes itself, in one of the formats with an F. The handle stays valid
 * until the next call of this function. See speed_atom_scene_image_fence for when the host may write. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_texture_create_shared(
    void* instance, uint64_t id, uint32_t format, uint32_t width, uint32_t height, uint64_t* handle);

/* Shaders that are not given keep the code of Atom, which shows nothing useful. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_shader_set(
    void* instance, uint64_t id, const SpeedAtomSceneShader* shaders, uint32_t shader_count);
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_shader_remove(void* instance, uint64_t id);
/* What all shaders of the host can read in the next frame: its clock in seconds, and a buffer with values. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_shader_globals(
    void* instance, float time, const void* values, uint32_t values_size);

/* With enabled other than 0, objects of this world are not drawn until the graphics driver has compiled their shaders in the
 * background. Otherwise the frame waits for that, which can take a second. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_compile_in_background(void* instance, uint32_t enabled);

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_material_set(
    void* instance, uint64_t id, const SpeedAtomSceneMaterial* material);
/* Shares its ids with speed_atom_scene_material_set, and can replace such a material. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_typed_material_set(
    void* instance, uint64_t id, const SpeedAtomSceneTypedMaterial* material);
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_material_remove(void* instance, uint64_t id);

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_mesh_set(
    void* instance, uint64_t id, const SpeedAtomSceneSurface* surfaces, uint32_t surface_count);
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_mesh_remove(void* instance, uint64_t id);

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set(
    void* instance, uint64_t id, const SpeedAtomSceneInstance* object);
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set_transform(
    void* instance, uint64_t id, const float transform[12]);
// The same for several different objects at once, which uses several threads. transforms has 12 numbers for each id.
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instances_set_transform(
    void* instance, uint32_t count, const uint64_t* ids, const float* transforms);
/* Changes the pose of an instance that was set with a pose of as many bones and shapes. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set_pose(
    void* instance, uint64_t id, const SpeedAtomScenePose* pose);
/* Sets all copies; only those that differ from the last call cost time. The id must not be used by a single instance.
 * instance_set_visible and instance_remove work on it too. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set_copies(
    void* instance, uint64_t id, const SpeedAtomSceneCopies* copies);
/* Creates the image for all copies that the host writes on the GPU, as wide as SPEED_ATOM_SCENE_COPY_IMAGE_WIDTH,
 * R32G32B32A32_FLOAT. Copy n has SPEED_ATOM_SCENE_COPY_TEXELS texels from texel n * SPEED_ATOM_SCENE_COPY_TEXELS on, counted row by
 * row: the rows of its 3x4 transform to the space of the instance, a color (ACEScg) for materials with VERTEX_COLOR, the rows of the
 * transform in the previous frame, and what is added to (xy) and first multiplied with (zw) its first texture coordinates.
 * The library keeps ownership of the NT handle, and uses the image from the call of copy_image_use on. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_copy_image_create(
    void* instance, uint32_t height, uint64_t* handle);
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_copy_image_use(void* instance);
/* For an instance with SPEED_ATOM_INSTANCE_GPU_COPIES. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set_gpu_copies(
    void* instance, uint64_t id, const SpeedAtomSceneGpuCopies* copies);
/* A hidden instance is not drawn by any view and casts no shadows. New instances are visible. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set_visible(
    void* instance, uint64_t id, uint32_t visible);
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_remove(void* instance, uint64_t id);

/* How large the error of a lod may be on screen, as a part of the viewport width: 1 / width allows one pixel.
 * 0 always draws the full mesh. Applies to the camera of the following frames of every viewport of the world. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_set_lod_threshold(void* instance, float threshold);

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_light_set(
    void* instance, uint64_t id, const SpeedAtomSceneLight* light);
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_light_remove(void* instance, uint64_t id);

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_decal_set(
    void* instance, uint64_t id, const SpeedAtomSceneDecal* decal);
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_decal_remove(void* instance, uint64_t id);

/* One of the worlds can have a terrain. NULL removes it with its regions. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_terrain_set(
    void* instance, const SpeedAtomSceneTerrain* terrain);
/* NULL removes the region. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_terrain_region_set(
    void* instance, int32_t x, int32_t z, const SpeedAtomSceneTerrainRegion* region);

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_environment_set(
    void* instance, const SpeedAtomSceneEnvironment* environment);
/* Applies to all viewports of the world. Until the first call Atom's ACES is used with an exposure of 1. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_post_effects_set(
    void* instance, const SpeedAtomScenePostEffects* effects);
/* Applies to all viewports of the world. There is no volumetric fog until the first call. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_volumetric_fog_set(
    void* instance, const SpeedAtomSceneVolumetricFog* fog);
/* There is no atmosphere until the first call. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_atmosphere_set(
    void* instance, const SpeedAtomSceneAtmosphere* atmosphere);
/* Creates or replaces the R16G16B16A16_FLOAT image that every frame with an atmosphere fills with the light of the sky, before the
 * ready fence of that frame. The host only reads it. The horizontal axis is the angle to the sun around the vertical axis, the vertical
 * one goes from straight up through the horizon (in the middle) to straight down. The library keeps ownership of the handle. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_atmosphere_create_image(void* instance, uint64_t* handle);
#define SPEED_ATOM_AA_TAA 0x1u  /* with sharpening */
#define SPEED_ATOM_AA_SMAA 0x2u
/* Applies to the following frames of one viewport. msaa_samples is 1, 2, 4 or 8; Atom has one number of samples for all
 * viewports and uses the highest one. Changing that number rebuilds the render passes. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_set_antialiasing(
    void* instance, void* viewport, uint32_t flags, uint32_t msaa_samples);
/* Applies to the following frames of one viewport. With 1 the alpha of its image is the part that objects cover, otherwise it is 1.
 * The color stays blended with the background color. TAA must be off, as it does not change the alpha. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_set_transparent(
    void* instance, void* viewport, uint32_t transparent);
/* Applies from the next speed_atom_probe_viewport_set_camera of the viewport. sides are left, right, bottom and top of the view: in
 * metres when it is orthogonal, otherwise at a distance of 1. A perspective view with the same distance on opposite sides only uses
 * the field of view of the camera and the size of the image. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_set_projection(
    void* instance, void* viewport, uint32_t orthogonal, const float sides[4]);
/* Applies to the following frames of one viewport: it does not show instances without any of these bits in SpeedAtomSceneInstance::layers,
 * and they have no shadow in it. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_set_layers(
    void* instance, void* viewport, uint32_t layers);
/* From the next frame on, every slot of the viewport also gets the depth of the opaque objects: one R32_FLOAT image per
 * slot, 1 at the near plane and 0 at the far plane. The fences of the slots cover them. out_handles has room for
 * SPEED_ATOM_PROBE_MAX_SLOTS NT handles, which stay owned by the library. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_share_depth(
    void* instance, void* viewport, uint64_t* out_handles);

/* Images for indirect light that the host calculates from one frame and the library uses in the next one. All have the size of the
 * viewport. The handles stay owned by the library. The host reads and writes them after the ready fence of a frame, and
 * announces that it is done with speed_atom_scene_images_written before it asks for another frame. Or it writes them while the next
 * frame is already being drawn: then that frame waits for written_fence, just before the first pass that needs the light. */
typedef struct SpeedAtomSceneLightImages {
    uint64_t normal_roughness; /* R8G8B8A8_UNORM: normal in view space as n * 0.5 + 0.5, roughness * 127 / 255 */
    uint64_t color;            /* R16G16B16A16_FLOAT: opaque objects and sky before post effects, linear sRGB */
    uint64_t light;            /* R16G16B16A16_FLOAT, 4 layers, written by the host: ambient light and reflection (linear sRGB,
                                * alpha = the part of the environment that it replaces), then normal in the host's world and
                                * distance along the view of the surface that this light belongs to, 0 for none, then in the corner
                                * 16 x 9 texels with the blurred ambient light of the image (multiplied by alpha), and
                                * next to them a second place for the same */
    uint64_t written_fence;    /* signaled by the host */
} SpeedAtomSceneLightImages;
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_share_light(
    void* instance, void* viewport, SpeedAtomSceneLightImages* out_images);
/* For the next frame. draw_inputs: also draw normal_roughness and color. use_light: light has been written for the last frame.
 * blurred_slot: 0 or 1, the place of its blurred light. written_value: 0, or the value of written_fence to wait for. In that case the
 * passes before the wait use the light in the other place, of the frame before it. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_use_light(
    void* instance, void* viewport, int draw_inputs, int use_light, uint32_t blurred_slot, uint64_t written_value);

/* Moments in a frame at which the host can change the image. */
#define SPEED_ATOM_EFFECT_BEFORE_TRANSPARENT 0u
#define SPEED_ATOM_EFFECT_AFTER_TRANSPARENT 1u /* before all post effects */
#define SPEED_ATOM_EFFECT_COUNT 2u
/* The handles stay owned by the library. The GPU works in this order: the frame signals reached_fence and waits, the host waits for
 * reached_fence, reads and writes the image and signals done_fence, and the frame goes on with the changed image. */
typedef struct SpeedAtomSceneEffectImage {
    uint64_t color;         /* R16G16B16A16_FLOAT: linear sRGB before post effects */
    uint64_t reached_fence;
    uint64_t done_fence;
} SpeedAtomSceneEffectImage;
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_share_effect(
    void* instance, void* viewport, uint32_t moment, SpeedAtomSceneEffectImage* out_image);
/* For the next frame: a bit for every moment at which it pauses. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_use_effects(
    void* instance, void* viewport, uint32_t moments);
/* Atom creates its queues and memory on this ID3D12Device, if it belongs to the required adapter. Has to be called before
 * speed_atom_probe_create_ex. */
SPEED_ATOM_PROBE_API void SPEED_ATOM_PROBE_CALL speed_atom_scene_use_device(void* d3d12_device);

/* Chooses the image of the next speed_atom_probe_viewport_request_frame and gives it to the host at once, so that another
 * thread can make that call. That one always signals the ready fence, also when it fails; there is no acquire_ready for it.
 * NO_FRAME when there is no free image. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_reserve_frame(
    void* instance, void* viewport, SpeedAtomFrame* out_frame);

/* The value of both fences for every moment of the last requested frame, 0 where it does not pause. The host has to signal
 * done_fence with every other value, also when it does not change the image. Otherwise the GPU waits forever. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_effect_values(
    void* instance, void* viewport, uint64_t out_values[SPEED_ATOM_EFFECT_COUNT]);

/* Replaces the images. An environment that uses the previous ones keeps them until it is set again. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_sky_create(
    void* instance, SpeedAtomSceneSkyImages* images);

/* Creates or replaces the image of a probe for light, like specular_handle of SpeedAtomSceneSkyImages. The handle is valid until the
 * probe is removed or gets another image. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_reflection_probe_create_image(
    void* instance, uint64_t id, uint32_t size, uint64_t* handle);
/* Needs an image that the host has written. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_reflection_probe_set(
    void* instance, uint64_t id, const SpeedAtomSceneReflectionProbe* probe);
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_reflection_probe_remove(void* instance, uint64_t id);

/* The D3D12 fence that the host signals after writing images of the sky or of probes. The library keeps ownership. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_image_fence(void* instance, uint64_t* handle);
/* The GPU does not start the following frames before the fence reaches this value. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_images_written(void* instance, uint64_t fence_value);

/* Describes the last failed speed_atom_scene_* call. Never NULL; valid until the next call. */
SPEED_ATOM_PROBE_API const char* SPEED_ATOM_PROBE_CALL speed_atom_scene_last_error(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* SPEED_ATOM_SCENE_H */
