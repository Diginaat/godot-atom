#[compute]

#version 450

#VERSION_DEFINES

// Converts a radiance octmap to the cubemaps that Atom uses for ambient light and reflections.

#define GROUP_SIZE 8
#define M_PI 3.14159265359
#define DIFFUSE_SAMPLES 256u

layout(local_size_x = GROUP_SIZE, local_size_y = GROUP_SIZE, local_size_z = 1) in;

#ifdef USE_RADIANCE_OCTMAP_ARRAY
layout(set = 0, binding = 0) uniform sampler2DArray radiance;
#else
layout(set = 0, binding = 0) uniform sampler2D radiance;
#endif

layout(rgba16f, set = 1, binding = 0) uniform restrict writeonly image2DArray dest;

layout(push_constant, std430) uniform Params {
	mat3 orientation; // From the world to the sky.
	vec3 color; // Without the sky.
	float sky_mix;
	vec2 border_size;
	float max_roughness_lod;
	uint size;
	uint mip;
	float roughness; // Perceptual.
	bool diffuse;
	uint pad;
}
params;

#include "../../../../servers/rendering/renderer_rd/shaders/oct_inc.glsl"

// The layers are filtered for a roughness that rises with the square of the layer.
vec3 sample_sky(vec3 dir, float roughness, float mip) {
	vec2 uv = vec3_to_oct_with_border(dir, params.border_size);
	float lod = sqrt(roughness) * params.max_roughness_lod;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
	float layer = floor(lod);
	return mix(textureLod(radiance, vec3(uv, layer), mip).rgb, textureLod(radiance, vec3(uv, min(layer + 1.0, params.max_roughness_lod)), mip).rgb, lod - layer);
#else
	return textureLod(radiance, uv, lod).rgb;
#endif
}

vec3 get_direction(uvec3 id) {
	vec2 uv = (vec2(id.xy) + 0.5) / float(params.size) * 2.0 - 1.0;
	vec3 dir;
	switch (id.z) {
		case 0:
			dir = vec3(1.0, -uv.y, -uv.x);
			break;
		case 1:
			dir = vec3(-1.0, -uv.y, uv.x);
			break;
		case 2:
			dir = vec3(uv.x, 1.0, uv.y);
			break;
		case 3:
			dir = vec3(uv.x, -1.0, -uv.y);
			break;
		case 4:
			dir = vec3(uv.x, -uv.y, 1.0);
			break;
		default:
			dir = vec3(-uv.x, -uv.y, -1.0);
			break;
	}
	// Atom looks up its cubemaps mirrored along X.
	return normalize(vec3(-dir.x, dir.yz));
}

// Atom calculates its light with the primaries of ACEScg.
vec3 srgb_to_acescg(vec3 color) {
	return color * mat3(
			0.6130974, 0.3395231, 0.0473795,
			0.0701937, 0.9163538, 0.0134524,
			0.0206156, 0.1095698, 0.8698147);
}

float radical_inverse(uint bits) {
	return float(bitfieldReverse(bits)) * 2.3283064365386963e-10; // / 0x100000000
}

vec3 get_irradiance(vec3 normal) {
	vec3 up = abs(normal.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0);
	vec3 tangent = normalize(cross(up, normal));
	vec3 bitangent = cross(normal, tangent);
	vec3 sum = vec3(0.0);
	for (uint i = 0u; i < DIFFUSE_SAMPLES; i++) {
		float distance2 = (float(i) + 0.5) / float(DIFFUSE_SAMPLES);
		float angle = 2.0 * M_PI * radical_inverse(i);
		vec2 disk = sqrt(distance2) * vec2(cos(angle), sin(angle));
		// This roughness blurs about as much as the distance between the samples.
		sum += sample_sky(tangent * disk.x + bitangent * disk.y + normal * sqrt(1.0 - distance2), 0.25, 2.0);
	}
	return sum / float(DIFFUSE_SAMPLES);
}

void main() {
	uvec3 id = gl_GlobalInvocationID;
	if (id.x >= params.size || id.y >= params.size) {
		return;
	}
	vec3 color = params.color;
	if (params.sky_mix > 0.0) {
		vec3 dir = normalize(params.orientation * get_direction(id));
		vec3 sky = params.diffuse ? get_irradiance(dir) : sample_sky(dir, params.roughness, float(params.mip));
		color = mix(color, sky, params.sky_mix);
	}
	imageStore(dest, ivec3(id), vec4(clamp(srgb_to_acescg(color), 0.0, 65000.0), 1.0));
}