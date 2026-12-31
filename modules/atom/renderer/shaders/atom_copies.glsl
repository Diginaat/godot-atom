#[compute]

#version 450

#VERSION_DEFINES

// Places the copies of one mesh for Atom: the particles of a GPUParticles3D or the instances of a MultiMesh.
// The layout of the image is described at speed_atom_scene_copy_image_create.

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

#define IMAGE_WIDTH 2048u
#define COPY_TEXELS 8u
#define NONE 0xFFFFFFFFu

#define FLAG_2D 1u
#define FLAG_PLACE 2u // Apply the transform of the node here.
#define FLAG_KEEP_SCALE 4u
#define FLAG_FIXED_SIZE 8u
#define FLAG_SRGB_COLOR 16u
#define FLAG_LOOP_FRAMES 32u
#define FLAG_TRACK_MOTION 64u
#define FLAG_CUSTOM_SHADER 128u // Takes the color as it is, and custom values instead of texture coordinates.

#define BILLBOARD_DISABLED 0u
#define BILLBOARD_ENABLED 1u
#define BILLBOARD_FIXED_Y 2u
#define BILLBOARD_PARTICLES 3u

layout(set = 0, binding = 0, std430) restrict readonly buffer Source {
	float data[];
}
source;

layout(set = 0, binding = 1, std430) restrict buffer History {
	float data[];
}
history;

layout(rgba32f, set = 0, binding = 2) uniform restrict writeonly image2D dest;

layout(set = 0, binding = 3, std140) uniform Params {
	vec4 node_rows[3]; // From the space of the copies to the world.
	vec4 object_rows[3]; // From the world to the space of Atom's object.
	vec4 camera_x;
	vec4 camera_y;
	vec4 camera_z;
	vec4 camera_position; // w: the scale for a fixed size with an orthogonal camera, otherwise zero.
	uint count;
	uint first;
	uint source_offset;
	uint source_stride;
	uint color_offset;
	uint custom_offset;
	uint flags;
	uint billboard;
	uvec2 frames;
	uvec2 pad;
}
params;

vec4 read(uint p_offset) {
	return vec4(source.data[p_offset], source.data[p_offset + 1u], source.data[p_offset + 2u], source.data[p_offset + 3u]);
}

void write(uint p_copy, uint p_texel, vec4 p_value) {
	uint index = p_copy * COPY_TEXELS + p_texel;
	imageStore(dest, ivec2(index % IMAGE_WIDTH, index / IMAGE_WIDTH), p_value);
}

bool is_usable(vec4 p_row) {
	return all(lessThan(abs(p_row), vec4(1e30))); // Not for infinities and NaN.
}

vec3 srgb_to_linear(vec3 p_color) {
	return mix(pow((p_color + vec3(0.055)) * (1.0 / 1.055), vec3(2.4)), p_color * (1.0 / 12.92), lessThan(p_color, vec3(0.04045)));
}

vec3 srgb_to_acescg(vec3 color) {
	return color * mat3(
						   0.6130974, 0.3395231, 0.0473795,
						   0.0701937, 0.9163538, 0.0134524,
						   0.0206156, 0.1095698, 0.8698147);
}

void main() {
	uint index = gl_GlobalInvocationID.x;
	if (index >= params.count) {
		return;
	}
	uint from = params.source_offset + index * params.source_stride;
	vec4 rows[3];
	rows[0] = read(from);
	rows[1] = read(from + 4u);
	rows[2] = bool(params.flags & FLAG_2D) ? vec4(0.0, 0.0, 1.0, 0.0) : read(from + 8u);
	bool usable = is_usable(rows[0]) && is_usable(rows[1]) && is_usable(rows[2]); // Particles that are not alive are at infinity.

	vec4 color = vec4(1.0);
	if (params.color_offset != NONE) {
		color = read(from + params.color_offset);
		if (bool(params.flags & FLAG_SRGB_COLOR)) {
			color.rgb = srgb_to_linear(color.rgb);
		}
		if (!bool(params.flags & FLAG_CUSTOM_SHADER)) {
			color.rgb = srgb_to_acescg(color.rgb);
		}
	}
	vec4 custom = params.custom_offset != NONE ? read(from + params.custom_offset) : vec4(0.0);

	vec4 uv = vec4(0.0, 0.0, 1.0, 1.0);
	if (bool(params.flags & FLAG_CUSTOM_SHADER)) {
		uv = custom;
	} else if (params.frames.x * params.frames.y > 1u) {
		vec2 frames = vec2(params.frames);
		float total = frames.x * frames.y;
		float frame = floor(custom.z * total);
		frame = bool(params.flags & FLAG_LOOP_FRAMES) ? mod(frame, total) : clamp(frame, 0.0, total - 1.0);
		uv = vec4(mod(frame, frames.x) / frames.x, floor((frame + 0.5) / frames.x) / frames.y, 1.0 / frames);
	}

	if (usable && bool(params.flags & FLAG_PLACE)) {
		mat4 copy = transpose(mat4(rows[0], rows[1], rows[2], vec4(0.0, 0.0, 0.0, 1.0)));
		mat4 world = transpose(mat4(params.node_rows[0], params.node_rows[1], params.node_rows[2], vec4(0.0, 0.0, 0.0, 1.0))) * copy;
		if (params.billboard != BILLBOARD_DISABLED) {
			vec3 scale = bool(params.flags & FLAG_KEEP_SCALE) ? vec3(length(world[0].xyz), length(world[1].xyz), length(world[2].xyz)) : vec3(1.0);
			vec3 x = params.camera_x.xyz;
			vec3 y = params.camera_y.xyz;
			vec3 z = params.camera_z.xyz;
			if (params.billboard == BILLBOARD_FIXED_Y) {
				y = vec3(0.0, 1.0, 0.0);
				x = normalize(cross(y, params.camera_z.xyz));
				z = normalize(cross(params.camera_x.xyz, y));
			} else if (params.billboard == BILLBOARD_PARTICLES) {
				float s = sin(custom.x);
				float c = cos(custom.x);
				x = params.camera_x.xyz * c - params.camera_y.xyz * s;
				y = params.camera_x.xyz * s + params.camera_y.xyz * c;
			}
			world[0].xyz = x * scale.x;
			world[1].xyz = y * scale.y;
			world[2].xyz = z * scale.z;
		}
		if (bool(params.flags & FLAG_FIXED_SIZE)) {
			float depth = params.camera_position.w > 0.0 ? params.camera_position.w : dot(params.camera_position.xyz - world[3].xyz, params.camera_z.xyz);
			world[0].xyz *= depth;
			world[1].xyz *= depth;
			world[2].xyz *= depth;
		}
		mat4 object = transpose(transpose(mat4(params.object_rows[0], params.object_rows[1], params.object_rows[2], vec4(0.0, 0.0, 0.0, 1.0))) * world);
		rows[0] = object[0];
		rows[1] = object[1];
		rows[2] = object[2];
	}
	if (!usable) {
		rows[0] = rows[1] = rows[2] = vec4(0.0); // Without a volume nothing is drawn.
	}

	vec4 previous[3];
	bool was_usable = false;
	for (uint row = 0u; row < 3u; row++) {
		uint at = index * 12u + row * 4u;
		previous[row] = vec4(history.data[at], history.data[at + 1u], history.data[at + 2u], history.data[at + 3u]);
		was_usable = was_usable || any(notEqual(previous[row].xyz, vec3(0.0)));
		for (uint i = 0u; i < 4u; i++) {
			history.data[at + i] = rows[row][i];
		}
	}
	bool has_previous = was_usable && bool(params.flags & FLAG_TRACK_MOTION);

	uint copy = params.first + index;
	for (uint row = 0u; row < 3u; row++) {
		write(copy, row, rows[row]);
		write(copy, 4u + row, has_previous ? previous[row] : rows[row]);
	}
	write(copy, 3u, color);
	write(copy, 7u, uv);
}
