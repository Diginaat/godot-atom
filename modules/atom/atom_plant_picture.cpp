/**************************************************************************/
/*  atom_plant_picture.cpp                                                */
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

#include "atom_plant_picture.h"

#include "atom_material.h"

#include "servers/rendering/rendering_server.h"

static constexpr int FRAMES = 8; // On each side of the square with all pictures. Known by the shader.
static constexpr int SAMPLES = 4; // For each pixel, in each direction.
static constexpr int MIN_FRAME_PIXELS = 32;
static constexpr int MAX_FRAME_PIXELS = 128;
static constexpr int MAX_TEXTURE_SIZE = 512;
static constexpr int SPREAD_PIXELS = 4; // How far the colors go on around the plant.

// The pictures are spread over the upper half of a sphere by folding an octahedron open ("octahedral impostors"). The three nearest
// ones are mixed, each moved to where its surface would be seen from the camera, so that a plant does not jump when going around it.
static const char *PICTURE_SHADER = R"(
shader_type spatial;
render_mode cull_disabled;

const float FRAMES = 8.0;

uniform sampler2D colors : source_color, filter_linear_mipmap, repeat_disable;
uniform sampler2D normals : hint_default_white, filter_linear_mipmap, repeat_disable;
uniform vec3 center;
uniform float extent = 1.0;
uniform vec2 thickness = vec2(1.0); // Half of it, seen from the side and from above.
uniform float frame_pixels = 64.0;
uniform vec3 viewer;
uniform vec3 mesh_center; // Atom measures the distance to a mesh from here.
uniform vec2 growth; // The distances where it starts and where it is complete.
uniform vec2 ends; // For the smallest and the largest plants.
uniform vec2 scales;

varying flat vec2 frame_a;
varying flat vec2 frame_b;
varying flat vec2 frame_c;
varying flat vec3 amounts;
varying vec2 place;
varying vec2 place_a;
varying vec2 place_b;
varying vec2 place_c;
varying vec3 outward;
varying flat vec3 to_view_x;
varying flat vec3 to_view_y;
varying flat vec3 to_view_z;

vec3 get_direction(vec2 frame) {
	vec2 folded = frame / (FRAMES - 1.0) * 2.0 - 1.0;
	folded = vec2(folded.x + folded.y, folded.x - folded.y) * 0.5;
	return normalize(vec3(folded.x, 1.0 - abs(folded.x) - abs(folded.y), folded.y));
}

vec2 get_place(vec2 frame, vec3 offset, vec3 view) {
	vec3 direction = get_direction(frame);
	vec3 right = normalize(cross(vec3(0.0, 1.0, 0.0), direction));
	vec3 up = cross(direction, right);
	offset -= view * (dot(offset, direction) / max(dot(view, direction), 0.2));
	return vec2(dot(offset, right), -dot(offset, up)) / extent;
}

void vertex() {
	mat3 turned = mat3(MODEL_MATRIX);
	vec3 middle = (MODEL_MATRIX * vec4(center, 1.0)).xyz;
	// From the sun, all plants are seen from the same side.
	vec3 view = PROJECTION_MATRIX[3][3] > 0.5 ? INV_VIEW_MATRIX[2].xyz : INV_VIEW_MATRIX[3].xyz - middle;
	view = normalize(view * turned);
	if (abs(view.y) > 0.999) {
		view = normalize(vec3(0.04, view.y, 0.0));
	}
	vec3 right = normalize(cross(vec3(0.0, 1.0, 0.0), view));
	vec3 up = cross(view, right);
	place = VERTEX.xy;
	vec3 offset = (right * place.x + up * place.y) * extent;

	// There are no pictures from below.
	vec3 from = normalize(vec3(view.x, max(view.y, 0.0), view.z));
	from /= abs(from.x) + from.y + abs(from.z);
	vec2 grid = (vec2(from.x + from.z, from.x - from.z) * 0.5 + 0.5) * (FRAMES - 1.0);
	frame_a = clamp(floor(grid), vec2(0.0), vec2(FRAMES - 2.0));
	vec2 part = grid - frame_a;
	frame_b = frame_a + (part.x > part.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0));
	frame_c = frame_a + vec2(1.0);
	amounts = vec3(1.0 - max(part.x, part.y), abs(part.x - part.y), min(part.x, part.y));
	place_a = get_place(frame_a, offset, view);
	place_b = get_place(frame_b, offset, view);
	place_c = get_place(frame_c, offset, view);

	mat3 to_view = mat3(VIEW_MATRIX) * turned;
	to_view_x = to_view[0];
	to_view_y = to_view[1];
	to_view_z = to_view[2];
	// A bit like the round surface of the plant. Otherwise it is half in its own shadow, which is that of a flat picture.
	vec3 bulge = view * mix(thickness.x, thickness.y, abs(view.y)) * (1.0 - max(abs(place.x), abs(place.y)));
	outward = (offset + bulge) / thickness.xyx;
	float away = distance(viewer, (MODEL_MATRIX * vec4(mesh_center, 1.0)).xyz);
	float size = smoothstep(growth.x, growth.y, away);
	float end = mix(ends.x, ends.y, clamp((length(MODEL_MATRIX[1].xyz) - scales.x) / (scales.y - scales.x), 0.0, 1.0));
	size *= clamp((end - away) / (end * 0.06), 0.0, 1.0);
	VERTEX = center + (offset + (IN_SHADOW_PASS ? vec3(0.0) : bulge)) * size;
	NORMAL = view;
}

void add(vec2 frame, vec2 at, float amount, float lod, inout vec4 color, inout vec4 normal) {
	vec2 uv = (frame + clamp(at * 0.5 + 0.5, vec2(0.5 / frame_pixels), vec2(1.0 - 0.5 / frame_pixels))) / FRAMES;
	vec4 found = textureLod(colors, uv, lod);
	found.a *= amount;
	color += vec4(found.rgb * found.a, found.a);
	normal += textureLod(normals, uv, lod) * found.a;
}

void fragment() {
	// Never so small that the pictures run into each other.
	vec2 pixels = fwidth(place) * frame_pixels * 0.5;
	float lod = clamp(log2(max(max(pixels.x, pixels.y), 0.0001)), 0.0, log2(frame_pixels) - 2.0);
	vec4 color = vec4(0.0);
	vec4 normal = vec4(0.0);
	add(frame_a, place_a, amounts.x, lod, color, normal);
	add(frame_b, place_b, amounts.y, lod, color, normal);
	add(frame_c, place_c, amounts.z, lod, color, normal);
	float whole = max(color.a, 0.0001);
	// Leaves point to all sides. The less they agree, the more the round shape of the plant decides where it is light.
	vec3 direction = normal.xyz / whole * 2.0 - 1.0;
	float leafy = max(1.0 - length(direction), 0.001);
	direction = normalize(direction + normalize(outward) * leafy);
	ALBEDO = color.rgb / whole * (1.0 - 0.4 * leafy); // They also shade each other.
	ROUGHNESS = normal.a / whole;
	NORMAL = normalize(to_view_x * direction.x + to_view_y * direction.y + to_view_z * direction.z);
	ALPHA = color.a;
	ALPHA_SCISSOR_THRESHOLD = 0.5;
}
)";

RID AtomPlantPicture::shader;
uint32_t AtomPlantPicture::shader_users = 0;

static Vector3 _get_direction(int p_column, int p_row) {
	const Vector2 folded = Vector2(p_column, p_row) / (FRAMES - 1.0f) * 2.0f - Vector2(1, 1);
	const float x = (folded.x + folded.y) * 0.5f;
	const float z = (folded.x - folded.y) * 0.5f;
	return Vector3(x, 1.0f - Math::abs(x) - Math::abs(z), z).normalized();
}

bool AtomPlantPicture::Look::operator==(const Look &p_other) const {
	return color == p_other.color && texture == p_other.texture && uv_scale == p_other.uv_scale && uv_offset == p_other.uv_offset && roughness == p_other.roughness && min_alpha == p_other.min_alpha && uses_vertex_color == p_other.uses_vertex_color && has_srgb_vertex_color == p_other.has_srgb_vertex_color && shows_front == p_other.shows_front && shows_back == p_other.shows_back;
}

bool AtomPlantPicture::can_show(const Ref<Material> &p_material) {
	return p_material.is_null() || Object::cast_to<BaseMaterial3D>(p_material.ptr()) || Object::cast_to<AtomMaterial>(p_material.ptr());
}

AtomPlantPicture::Look AtomPlantPicture::_get_look(const Ref<Material> &p_material) {
	Look look;
	if (const BaseMaterial3D *base = Object::cast_to<BaseMaterial3D>(p_material.ptr())) {
		look.color = base->get_albedo().srgb_to_linear();
		look.texture = base->get_texture(BaseMaterial3D::TEXTURE_ALBEDO);
		look.uv_scale = Vector2(base->get_uv1_scale().x, base->get_uv1_scale().y);
		look.uv_offset = Vector2(base->get_uv1_offset().x, base->get_uv1_offset().y);
		look.roughness = Object::cast_to<ORMMaterial3D>(base) ? 1.0f : base->get_roughness();
		look.uses_vertex_color = base->get_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR);
		look.has_srgb_vertex_color = base->get_flag(BaseMaterial3D::FLAG_SRGB_VERTEX_COLOR);
		look.shows_front = base->get_cull_mode() != BaseMaterial3D::CULL_FRONT;
		look.shows_back = base->get_cull_mode() != BaseMaterial3D::CULL_BACK;
		if (base->get_transparency() == BaseMaterial3D::TRANSPARENCY_ALPHA_SCISSOR) {
			look.min_alpha = base->get_alpha_scissor_threshold();
		} else if (base->get_transparency() != BaseMaterial3D::TRANSPARENCY_DISABLED) {
			look.min_alpha = 0.5f;
		}
	} else if (const AtomMaterial *atom = Object::cast_to<AtomMaterial>(p_material.ptr())) {
		look.color = atom->get_plain_color();
		look.texture = atom->get_plain_texture(AtomMaterial::PLAIN_TEXTURE_COLOR);
		look.uv_scale = atom->get_plain_uv_scale();
		look.uv_offset = atom->get_plain_uv_offset();
		look.shows_back = atom->is_double_sided();
		look.min_alpha = look.color.a < 1.0f || look.texture.is_valid() ? 0.5f : 0.0f;
	} else if (p_material.is_valid()) {
		// What a shader does is not known here. The same value tells PXTGI its color.
		look.color = Color(p_material->get_meta(SNAME("pxtgi_albedo"), Color(0.5, 0.5, 0.5))).srgb_to_linear();
		look.shows_back = true;
	}
	return look;
}

Ref<Material> AtomPlantPicture::_get_material(int p_surface) const {
	return override_material.is_valid() ? override_material : mesh->surface_get_material(p_surface);
}

void AtomPlantPicture::Job::prepare() {
	for (Surface &surface : surfaces) {
		const PackedVector3Array vertices = surface.arrays[Mesh::ARRAY_VERTEX];
		const PackedVector3Array mesh_normals = surface.arrays[Mesh::ARRAY_NORMAL];
		const PackedVector2Array uvs = surface.arrays[Mesh::ARRAY_TEX_UV];
		const PackedColorArray mesh_colors = surface.arrays[Mesh::ARRAY_COLOR];
		const PackedInt32Array indices = surface.arrays[Mesh::ARRAY_INDEX];
		const bool has_colors = surface.look.uses_vertex_color && mesh_colors.size() == vertices.size();
		const int count = (indices.is_empty() ? vertices.size() : indices.size()) / 3 * 3;
		surface.vertices.resize(count);
		surface.normals.resize(count);
		surface.uvs.resize(count);
		surface.colors.resize(has_colors ? count : 0);
		for (int i = 0; i < count; i++) {
			const int index = indices.is_empty() ? i : indices[i];
			surface.vertices[i] = vertices[index];
			surface.normals[i] = index < mesh_normals.size() ? mesh_normals[index] : Vector3();
			surface.uvs[i] = index < uvs.size() ? uvs[index] * surface.look.uv_scale + surface.look.uv_offset : Vector2();
			if (has_colors) {
				surface.colors[i] = surface.look.has_srgb_vertex_color ? mesh_colors[index].srgb_to_linear() : mesh_colors[index];
			}
		}
		if (mesh_normals.is_empty()) {
			for (int i = 0; i < count; i += 3) {
				const Vector3 normal = Plane(surface.vertices[i], surface.vertices[i + 1], surface.vertices[i + 2]).normal;
				surface.normals[i] = surface.normals[i + 1] = surface.normals[i + 2] = normal;
			}
		}
		if (surface.image.is_valid()) {
			if (surface.image->is_compressed() && surface.image->decompress() != OK) {
				surface.image = Ref<Image>();
				continue;
			}
			surface.image->clear_mipmaps();
			surface.image->convert(Image::FORMAT_RGBA8);
			if (MAX(surface.image->get_width(), surface.image->get_height()) > MAX_TEXTURE_SIZE) {
				const float smaller = float(MAX_TEXTURE_SIZE) / MAX(surface.image->get_width(), surface.image->get_height());
				surface.image->resize(MAX(int(surface.image->get_width() * smaller), 1), MAX(int(surface.image->get_height() * smaller), 1), Image::INTERPOLATE_BILINEAR);
			}
		}
	}
	const int bytes = FRAMES * FRAMES * frame_pixels * frame_pixels * 4;
	color_data.resize(bytes);
	normal_data.resize(bytes);
	color_target = color_data.ptrw();
	normal_target = normal_data.ptrw();
}

// Draws the mesh from one side, with the nearest surface for each sample.
void AtomPlantPicture::Job::draw_frame(uint32_t p_frame) {
	if (is_canceled.is_set()) {
		return;
	}
	struct Sample {
		float depth = -FLT_MAX;
		float roughness = 0.0;
		Color color;
		Vector3 normal;
	};
	const int column = p_frame % FRAMES;
	const int row = p_frame / FRAMES;
	const Vector3 direction = _get_direction(column, row);
	const Vector3 right = Vector3(0, 1, 0).cross(direction).normalized();
	const Vector3 up = direction.cross(right);
	const int size = frame_pixels * SAMPLES;
	const float half = size * 0.5f;
	const float to_samples = half / extent;
	LocalVector<Sample> samples;
	samples.resize(size * size);

	for (const Surface &surface : surfaces) {
		const uint8_t *texels = surface.image.is_valid() ? surface.image->ptr() : nullptr;
		const int width = texels ? surface.image->get_width() : 0;
		const int height = texels ? surface.image->get_height() : 0;
		for (uint32_t i = 0; i < surface.vertices.size(); i += 3) {
			Vector3 corners[3]; // In samples, with the distance towards the viewer.
			for (int j = 0; j < 3; j++) {
				const Vector3 offset = surface.vertices[i + j] - center;
				corners[j] = Vector3(half + offset.dot(right) * to_samples, half - offset.dot(up) * to_samples, offset.dot(direction));
			}
			const float area = (corners[1].x - corners[0].x) * (corners[2].y - corners[0].y) - (corners[1].y - corners[0].y) * (corners[2].x - corners[0].x);
			const bool is_front = area > 0.0f; // Clockwise, as the rows go down.
			if (Math::abs(area) < 0.0000001f || !(is_front ? surface.look.shows_front : surface.look.shows_back)) {
				continue;
			}
			const int first_x = MAX(int(Math::ceil(MIN(corners[0].x, MIN(corners[1].x, corners[2].x)) - 0.5f)), 0);
			const int first_y = MAX(int(Math::ceil(MIN(corners[0].y, MIN(corners[1].y, corners[2].y)) - 0.5f)), 0);
			const int last_x = MIN(int(Math::floor(MAX(corners[0].x, MAX(corners[1].x, corners[2].x)) - 0.5f)), size - 1);
			const int last_y = MIN(int(Math::floor(MAX(corners[0].y, MAX(corners[1].y, corners[2].y)) - 0.5f)), size - 1);
			for (int y = first_y; y <= last_y; y++) {
				for (int x = first_x; x <= last_x; x++) {
					const float at_x = x + 0.5f;
					const float at_y = y + 0.5f;
					const float b = ((at_x - corners[0].x) * (corners[2].y - corners[0].y) - (at_y - corners[0].y) * (corners[2].x - corners[0].x)) / area;
					const float c = ((corners[1].x - corners[0].x) * (at_y - corners[0].y) - (corners[1].y - corners[0].y) * (at_x - corners[0].x)) / area;
					const float a = 1.0f - b - c;
					if (a < 0.0f || b < 0.0f || c < 0.0f) {
						continue;
					}
					Sample &sample = samples[y * size + x];
					const float depth = a * corners[0].z + b * corners[1].z + c * corners[2].z;
					if (depth <= sample.depth) {
						continue;
					}
					Color color = surface.look.color;
					if (!surface.colors.is_empty()) {
						color *= surface.colors[i] * a + surface.colors[i + 1] * b + surface.colors[i + 2] * c;
					}
					if (texels) {
						const Vector2 uv = surface.uvs[i] * a + surface.uvs[i + 1] * b + surface.uvs[i + 2] * c;
						const int texel_x = CLAMP(int((uv.x - Math::floor(uv.x)) * width), 0, width - 1);
						const int texel_y = CLAMP(int((uv.y - Math::floor(uv.y)) * height), 0, height - 1);
						const uint8_t *texel = texels + (texel_y * width + texel_x) * 4;
						color *= Color::from_rgba8(texel[0], texel[1], texel[2], texel[3]).srgb_to_linear();
					}
					if (color.a < surface.look.min_alpha) {
						continue;
					}
					sample.depth = depth;
					sample.color = color;
					sample.roughness = surface.look.roughness;
					sample.normal = (surface.normals[i] * a + surface.normals[i + 1] * b + surface.normals[i + 2] * c).normalized() * (is_front ? 1.0f : -1.0f);
				}
			}
		}
	}

	struct Pixel {
		Color color;
		Vector3 normal;
		float roughness = 1.0;
		float covered = 0.0;
		bool is_filled = false;
	};
	LocalVector<Pixel> pixels;
	pixels.resize(frame_pixels * frame_pixels);
	Pixel average;
	average.normal = direction;
	average.color = Color(0, 0, 0);
	float all_covered = 0.0f;
	for (int y = 0; y < frame_pixels; y++) {
		for (int x = 0; x < frame_pixels; x++) {
			Pixel &pixel = pixels[y * frame_pixels + x];
			Color color = Color(0, 0, 0, 0);
			Vector3 normal;
			float roughness = 0.0f;
			int count = 0;
			for (int i = 0; i < SAMPLES * SAMPLES; i++) {
				const Sample &sample = samples[(y * SAMPLES + i / SAMPLES) * size + x * SAMPLES + i % SAMPLES];
				if (sample.depth > -FLT_MAX) {
					color += sample.color;
					normal += sample.normal;
					roughness += sample.roughness;
					count++;
				}
			}
			if (count == 0) {
				continue;
			}
			pixel.color = color / float(count);
			pixel.normal = normal / count; // Shorter when they point to different sides.
			pixel.roughness = roughness / count;
			pixel.covered = float(count) / (SAMPLES * SAMPLES);
			pixel.is_filled = true;
			average.color += pixel.color * pixel.covered;
			all_covered += pixel.covered;
		}
	}
	average.color /= MAX(all_covered, 0.0001f);

	// The colors go on outside the plant, so that its edge does not get the color of what is not there.
	for (int pass = 0; pass < SPREAD_PIXELS; pass++) {
		const LocalVector<Pixel> before(pixels);
		for (int y = 0; y < frame_pixels; y++) {
			for (int x = 0; x < frame_pixels; x++) {
				if (before[y * frame_pixels + x].is_filled) {
					continue;
				}
				Pixel sum;
				sum.color = Color(0, 0, 0);
				sum.roughness = 0.0f;
				int count = 0;
				for (int beside_y = MAX(y - 1, 0); beside_y <= MIN(y + 1, frame_pixels - 1); beside_y++) {
					for (int beside_x = MAX(x - 1, 0); beside_x <= MIN(x + 1, frame_pixels - 1); beside_x++) {
						const Pixel &beside = before[beside_y * frame_pixels + beside_x];
						if (beside.is_filled) {
							sum.color += beside.color;
							sum.normal += beside.normal;
							sum.roughness += beside.roughness;
							count++;
						}
					}
				}
				if (count > 0) {
					Pixel &pixel = pixels[y * frame_pixels + x];
					pixel.color = sum.color / float(count);
					pixel.normal = sum.normal / count;
					pixel.roughness = sum.roughness / count;
					pixel.is_filled = true;
				}
			}
		}
	}

	const auto to_byte = [](float p_value) { return uint8_t(CLAMP(p_value * 255.0f + 0.5f, 0.0f, 255.0f)); };
	for (int y = 0; y < frame_pixels; y++) {
		for (int x = 0; x < frame_pixels; x++) {
			const Pixel &found = pixels[y * frame_pixels + x];
			const Pixel &pixel = found.is_filled ? found : average;
			const Color color = pixel.color.linear_to_srgb();
			const int index = ((row * frame_pixels + y) * FRAMES * frame_pixels + column * frame_pixels + x) * 4;
			color_target[index] = to_byte(color.r);
			color_target[index + 1] = to_byte(color.g);
			color_target[index + 2] = to_byte(color.b);
			color_target[index + 3] = to_byte(found.covered);
			for (int i = 0; i < 3; i++) {
				normal_target[index + i] = to_byte(pixel.normal[i] * 0.5f + 0.5f);
			}
			normal_target[index + 3] = to_byte(pixel.roughness);
		}
	}
	if (frames_left.decrement() == 0) {
		finish();
	}
}

void AtomPlantPicture::Job::finish() {
	const int size = FRAMES * frame_pixels;
	colors = Image::create_from_data(size, size, false, Image::FORMAT_RGBA8, color_data);
	normals = Image::create_from_data(size, size, false, Image::FORMAT_RGBA8, normal_data);
	color_data.clear();
	normal_data.clear();
	colors->generate_mipmaps(false, true, 0.5f); // A plant far away stays as dense as it is.
	normals->generate_mipmaps();
}

void AtomPlantPicture::create(const Ref<Mesh> &p_mesh, const Ref<Material> &p_material, float p_pixels) {
	clear();
	mesh = p_mesh;
	override_material = p_material;
	const AABB box = mesh->get_aabb();
	job = memnew(Job);
	job->center = box.get_center();
	job->thickness = Vector2((box.size.x + box.size.z) * 0.25f, box.size.y * 0.5f);
	for (int i = 0; i < mesh->get_surface_count(); i++) {
		looks.push_back(_get_look(_get_material(i)));
		if (mesh->surface_get_primitive_type(i) != Mesh::PRIMITIVE_TRIANGLES) {
			continue;
		}
		Surface surface;
		surface.look = looks[i];
		surface.arrays = mesh->surface_get_arrays(i);
		if (surface.look.texture.is_valid()) {
			const Ref<Image> image = surface.look.texture->get_image();
			surface.image = image.is_valid() && !image->is_empty() ? Ref<Image>(image->duplicate()) : Ref<Image>();
		}
		job->surfaces.push_back(surface);
	}
	job->frame_pixels = CLAMP(int(Math::next_power_of_2(uint32_t(CLAMP(p_pixels, 1.0f, float(MAX_FRAME_PIXELS))))), MIN_FRAME_PIXELS, MAX_FRAME_PIXELS);
	// With an empty pixel at each edge.
	job->extent = MAX(box.size.length() * 0.5f, 0.001f) * job->frame_pixels / (job->frame_pixels - 2.0f);
	job->frames_left.set(FRAMES * FRAMES);
	prepare_task = WorkerThreadPool::get_singleton()->add_native_task([](void *p_job) { static_cast<Job *>(p_job)->prepare(); }, job, false, "Atom plant pictures");
}

bool AtomPlantPicture::update(bool p_wait) {
	WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
	if (prepare_task != WorkerThreadPool::INVALID_TASK_ID && (p_wait || pool->is_task_completed(prepare_task))) {
		pool->wait_for_task_completion(prepare_task);
		prepare_task = WorkerThreadPool::INVALID_TASK_ID;
		draw_task = pool->add_native_group_task([](void *p_job, uint32_t p_frame) { static_cast<Job *>(p_job)->draw_frame(p_frame); }, job, FRAMES * FRAMES, -1, false, "Atom plant pictures");
	}
	if (draw_task != WorkerThreadPool::INVALID_TASK_ID && (p_wait || pool->is_group_task_completed(draw_task))) {
		pool->wait_for_group_task_completion(draw_task);
		draw_task = WorkerThreadPool::INVALID_TASK_ID;

		RenderingServer *server = RenderingServer::get_singleton();
		if (shader_users++ == 0) {
			shader = server->shader_create_from_code(PICTURE_SHADER);
		}
		color_texture = ImageTexture::create_from_image(job->colors);
		normal_texture = ImageTexture::create_from_image(job->normals);
		material = server->material_create_from_shader(RID(), 0, shader);
		server->material_set_param(material, SNAME("colors"), color_texture->get_rid());
		server->material_set_param(material, SNAME("normals"), normal_texture->get_rid());
		server->material_set_param(material, SNAME("center"), job->center);
		server->material_set_param(material, SNAME("extent"), job->extent);
		server->material_set_param(material, SNAME("thickness"), job->thickness);
		server->material_set_param(material, SNAME("frame_pixels"), float(job->frame_pixels));
		quad.instantiate();
		quad->set_size(Vector2(2, 2));
		quad->set_subdivide_width(1);
		quad->set_subdivide_depth(1);
		memdelete(job);
		job = nullptr;
	}
	return material.is_valid();
}

void AtomPlantPicture::set_distances(float p_mesh_end, float p_first_end, float p_last_end, float p_min_scale, float p_max_scale, const AABB &p_mesh_bounds) {
	RenderingServer *server = RenderingServer::get_singleton();
	start = p_mesh_end * START;
	// Atom fades a mesh out in the last tenth of its distance.
	server->material_set_param(material, SNAME("growth"), Vector2(start, p_mesh_end * 0.9f));
	server->material_set_param(material, SNAME("mesh_center"), p_mesh_bounds.get_center());
	server->material_set_param(material, SNAME("ends"), Vector2(p_first_end, p_last_end));
	server->material_set_param(material, SNAME("scales"), Vector2(p_max_scale - p_min_scale > 0.001f ? p_min_scale : p_max_scale - 1.0f, p_max_scale));
}

void AtomPlantPicture::set_viewer(const Vector3 &p_position) {
	constexpr float STEP = 0.003f; // Too small to see.
	if (material.is_null() || viewer.distance_to(p_position) < start * STEP) {
		return;
	}
	viewer = p_position;
	RenderingServer::get_singleton()->material_set_param(material, SNAME("viewer"), viewer);
}

bool AtomPlantPicture::is_outdated() const {
	if (mesh.is_null()) {
		return false;
	}
	if (looks.size() != uint32_t(mesh->get_surface_count())) {
		return true;
	}
	for (uint32_t i = 0; i < looks.size(); i++) {
		if (!(looks[i] == _get_look(_get_material(i)))) {
			return true;
		}
	}
	return false;
}

void AtomPlantPicture::clear() {
	WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
	if (job) {
		job->is_canceled.set();
	}
	if (prepare_task != WorkerThreadPool::INVALID_TASK_ID) {
		pool->wait_for_task_completion(prepare_task);
		prepare_task = WorkerThreadPool::INVALID_TASK_ID;
	}
	if (draw_task != WorkerThreadPool::INVALID_TASK_ID) {
		pool->wait_for_group_task_completion(draw_task);
		draw_task = WorkerThreadPool::INVALID_TASK_ID;
	}
	if (job) {
		memdelete(job);
		job = nullptr;
	}
	if (material.is_valid()) {
		RenderingServer::get_singleton()->free_rid(material);
		material = RID();
		if (--shader_users == 0) {
			RenderingServer::get_singleton()->free_rid(shader);
			shader = RID();
		}
	}
	viewer = Vector3(Math::INF, 0, 0);
	quad.unref();
	color_texture.unref();
	normal_texture.unref();
	mesh.unref();
	override_material.unref();
	looks.clear();
}
