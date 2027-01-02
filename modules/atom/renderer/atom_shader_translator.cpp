/**************************************************************************/
/*  atom_shader_translator.cpp                                            */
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

#include "atom_shader_translator.h"

#include "speed_atom_scene.h"

#include "servers/rendering/rendering_device.h"

#ifndef ATOM_ENABLED
bool atom_spirv_to_hlsl(const Vector<uint8_t> &p_spirv, String &r_hlsl, HashSet<String> &r_flat_varyings, String &r_error, uint32_t p_shader_model) {
	r_error = "this build does not have Atom";
	return false;
}
#endif

// The order of ShaderCompiler, and the names in Atom's SceneSrg.
static const char *SAMPLERS[][2] = {
	{ "SAMPLER_NEAREST_CLAMP", "NearestClamp" },
	{ "SAMPLER_LINEAR_CLAMP", "LinearClamp" },
	{ "SAMPLER_NEAREST_WITH_MIPMAPS_CLAMP", "NearestMipmapClamp" },
	{ "SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP", "LinearMipmapClamp" },
	{ "SAMPLER_NEAREST_WITH_MIPMAPS_ANISOTROPIC_CLAMP", "NearestMipmapAnisotropicClamp" },
	{ "SAMPLER_LINEAR_WITH_MIPMAPS_ANISOTROPIC_CLAMP", "LinearMipmapAnisotropicClamp" },
	{ "SAMPLER_NEAREST_REPEAT", "NearestRepeat" },
	{ "SAMPLER_LINEAR_REPEAT", "LinearRepeat" },
	{ "SAMPLER_NEAREST_WITH_MIPMAPS_REPEAT", "NearestMipmapRepeat" },
	{ "SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT", "LinearMipmapRepeat" },
	{ "SAMPLER_NEAREST_WITH_MIPMAPS_ANISOTROPIC_REPEAT", "NearestMipmapAnisotropicRepeat" },
	{ "SAMPLER_LINEAR_WITH_MIPMAPS_ANISOTROPIC_REPEAT", "LinearMipmapAnisotropicRepeat" },
};

// The image, depth and normals of the opaque objects: the names of ShaderCompiler, and those in Atom's PassSrg.
static const char *SCREEN_TEXTURES[][2] = {
	{ "color_buffer", "m_hostScreenColor" },
	{ "depth_buffer", "m_hostScreenDepth" },
	{ "normal_roughness_buffer", "m_hostScreenNormalRoughness" },
};

static constexpr int VARYING_LOCATION = 16;

// Godot's projection has Y down. Shaders that calculate positions from the depth depend on it.
static const char *PROJECTION = R"(
	mat4 projection_matrix = host_projection;
	projection_matrix[0].y = -projection_matrix[0].y;
	projection_matrix[1].y = -projection_matrix[1].y;
	projection_matrix[2].y = -projection_matrix[2].y;
	projection_matrix[3].y = -projection_matrix[3].y;
	mat4 inv_projection_matrix = inverse(projection_matrix);
)";

// What Atom passes to the code and takes from it. Ordinary global variables in GLSL, which stay that in HLSL.
struct HostValue {
	const char *type;
	const char *name; // In GLSL.
	const char *host; // The HLSL expression in HostVertexShader or HostFragmentShader.
};

// Matrices are transposed, as SPIRV-Cross swaps rows and columns in HLSL.
static const HostValue VERTEX_INPUTS[] = {
	{ "vec3", "host_position", "v.position" },
	{ "vec3", "host_normal", "v.normal" },
	{ "vec4", "host_tangent", "v.tangent" },
	{ "vec2", "host_uv", "v.uv" },
	{ "vec2", "host_uv2", "v.uv2" },
	{ "vec4", "host_color", "v.color" },
	{ "vec4", "host_instance_custom", "v.instanceCustom" },
	{ "int", "host_vertex_id", "int(v.vertexId)" },
	{ "int", "host_instance_id", "int(v.instanceId)" },
	{ "uint", "host_instance_data", "v.instanceData" },
	{ "float", "global_time", "v.time" },
	{ "bool", "host_is_shadow", "HOST_IS_SHADOW" }, // see insert()
	{ "mat4", "read_model_matrix", "transpose(v.model)" },
	{ "mat4", "read_view_matrix", "transpose(v.view)" },
	{ "mat4", "host_projection", "transpose(v.projection)" },
	{ "mat4", "inv_view_matrix", "transpose(v.inverseView)" },
};

static const HostValue VERTEX_OUTPUTS[] = {
	{ "vec3", "host_out_position", "v.worldPosition" },
	{ "vec3", "host_out_normal", "v.worldNormal" },
	{ "vec4", "host_out_tangent", "v.worldTangent" },
	{ "vec2", "host_out_uv", "v.uv" },
	{ "vec2", "host_out_uv2", "v.uv2" },
	{ "vec4", "host_out_color", "v.color" },
	{ "vec4", "host_out_clip", "v.clipPosition" },
	{ "bool", "host_out_has_clip", "v.hasClipPosition" },
};

static const HostValue FRAGMENT_INPUTS[] = {
	{ "vec3", "host_position", "f.worldPosition" },
	{ "vec3", "host_normal", "f.worldNormal" },
	{ "vec4", "host_tangent", "f.worldTangent" },
	{ "vec2", "host_uv", "f.uv" },
	{ "vec2", "host_uv2", "f.uv2" },
	{ "vec4", "host_color", "f.color" },
	{ "vec4", "host_frag_coord", "f.fragCoord" },
	{ "bool", "host_front_facing", "f.isFrontFace" },
	{ "uint", "host_instance_data", "f.instanceData" },
	{ "float", "global_time", "f.time" },
	{ "bool", "host_is_shadow", "HOST_IS_SHADOW" },
	{ "mat4", "read_model_matrix", "transpose(f.model)" },
	{ "mat4", "read_view_matrix", "transpose(f.view)" },
	{ "mat4", "host_projection", "transpose(f.projection)" },
	{ "mat4", "inv_view_matrix", "transpose(f.inverseView)" },
};

static const HostValue FRAGMENT_OUTPUTS[] = {
	{ "vec3", "host_out_albedo", "f.albedo" },
	{ "vec3", "host_out_emission", "f.emission" },
	{ "vec3", "host_out_normal", "f.normal" },
	{ "float", "host_out_metallic", "f.metallic" },
	{ "float", "host_out_roughness", "f.roughness" },
	{ "float", "host_out_specular", "f.specular" },
	{ "float", "host_out_ao", "f.ambientOcclusion" },
	{ "float", "host_out_alpha", "f.alpha" },
	{ "vec3", "host_out_tangent", "f.tangent" },
	{ "float", "host_out_anisotropy", "f.anisotropy" },
	{ "float", "host_out_clearcoat", "f.clearCoat" },
	{ "float", "host_out_clearcoat_roughness", "f.clearCoatRoughness" },
	{ "vec3", "host_out_backlight", "f.backlight" },
	{ "vec4", "host_out_transmittance", "f.transmittance" },
	{ "float", "host_out_transmittance_depth", "f.transmittanceDepth" },
	{ "float", "host_out_transmittance_bias", "f.transmittanceBias" },
	{ "vec3", "host_out_scatter_distance", "f.scatterDistance" },
	{ "float", "host_out_scatter_quality", "f.scatterQuality" },
	{ "float", "host_out_cutout", "f.cutout" },
};

// For light(), which is a second way through the code of the fragment shader: the variables of the first one are still there then.
static const HostValue LIGHT_INPUTS[] = {
	{ "bool", "host_is_light", "true" },
	{ "vec3", "host_light_direction", "light.direction" },
	{ "vec3", "host_light_color", "light.color" },
	{ "float", "host_light_attenuation", "light.attenuation" },
	{ "bool", "host_light_is_directional", "light.isDirectional" },
	{ "vec3", "host_light_diffuse", "light.diffuse" },
	{ "vec3", "host_light_specular", "light.specular" },
};

static const HostValue LIGHT_OUTPUTS[] = {
	{ "vec3", "host_light_diffuse", "light.diffuse" },
	{ "vec3", "host_light_specular", "light.specular" },
};

// The same steps as in scene_forward_clustered.glsl. Results are in world space; without changes by the shader, the position does
// not go through view space, which would lose precision far from the origin.
static const char *NORMAL_ROUGHNESS = R"(
vec4 normal_roughness_compatibility(vec4 p_normal_roughness) {
	return vec4(normalize(p_normal_roughness.xyz * 2.0 - 1.0) * 0.5 + 0.5, p_normal_roughness.w / (127.0 / 255.0));
}
)";

static const char *VERTEX_MAIN = R"(
void main() {
	vec4 instance_custom = host_instance_custom;
	vec3 vertex = host_position;
	vec3 normal_highp = host_normal;
	vec3 tangent = host_tangent.xyz;
	vec3 binormal = cross(host_normal, host_tangent.xyz) * host_tangent.w;
	vec2 uv_interp = host_uv;
	vec2 uv2_interp = host_uv2;
	vec4 color_interp = host_color;
#PROJECTION
	mat3 model_normal_matrix = transpose(inverse(mat3(read_model_matrix)));
	mat4 modelview = read_view_matrix * read_model_matrix;
	mat3 modelview_normal = mat3(read_view_matrix) * model_normal_matrix;
	vec4 position = vec4(1.0);
	float point_size = 1.0;
	float z_clip_scale = 1.0;
	float roughness_highp = 1.0;
	vec3 eye_offset = vec3(0.0);
#ifdef VERTEX_WORLD_COORDS_USED
	vertex = (read_model_matrix * vec4(vertex, 1.0)).xyz;
	normal_highp = model_normal_matrix * normal_highp;
	tangent = mat3(read_model_matrix) * tangent;
	binormal = mat3(read_model_matrix) * binormal;
#endif
	{
#CODE
	}
#if defined(SKIP_TRANSFORM_USED) || defined(HOST_WRITES_MODELVIEW)
#ifndef SKIP_TRANSFORM_USED
	vertex = (modelview * vec4(vertex, 1.0)).xyz;
	normal_highp = modelview_normal * normal_highp;
	tangent = modelview_normal * tangent;
	binormal = modelview_normal * binormal;
#endif
	host_out_position = (inv_view_matrix * vec4(vertex, 1.0)).xyz;
	mat3 to_world = mat3(inv_view_matrix);
#else
#ifdef VERTEX_WORLD_COORDS_USED
	host_out_position = vertex;
	mat3 to_world = mat3(1.0);
#else
	host_out_position = (read_model_matrix * vec4(vertex, 1.0)).xyz;
	normal_highp = model_normal_matrix * normal_highp;
	mat3 to_world = mat3(1.0);
	tangent = mat3(read_model_matrix) * tangent;
	binormal = mat3(read_model_matrix) * binormal;
#endif
#endif
	host_out_normal = to_world * normal_highp;
	host_out_tangent.xyz = to_world * tangent;
	host_out_tangent.w = dot(cross(normal_highp, tangent), binormal) < 0.0 ? -1.0 : 1.0;
	host_out_uv = uv_interp;
	host_out_uv2 = uv2_interp;
	host_out_color = color_interp;
	host_out_clip = vec4(0.0);
	host_out_has_clip = false;
#if defined(OVERRIDE_POSITION) || defined(HOST_WRITES_PROJECTION) || defined(Z_CLIP_SCALE_USED)
#ifndef OVERRIDE_POSITION
	position = projection_matrix * read_view_matrix * vec4(host_out_position, 1.0);
#endif
#ifdef Z_CLIP_SCALE_USED
	if (!host_is_shadow) {
		position.z = mix(position.w, position.z, z_clip_scale); // Closer to the near plane, which is at 1.
	}
#endif
	host_out_clip = vec4(position.x, -position.y, position.zw);
	host_out_has_clip = true;
#endif
}
)";

static const char *LIGHT_MAIN = R"(
	if (host_is_light) {
		vec3 vertex = (read_view_matrix * vec4(host_position, 1.0)).xyz;
		vec3 view_highp = -normalize(vertex);
		vec3 normal_highp = normalize(mat3(read_view_matrix) * host_out_normal);
		vec3 light_highp = normalize(mat3(read_view_matrix) * host_light_direction);
		vec3 light_color_highp = host_light_color;
		float attenuation_highp = host_light_attenuation;
		bool is_directional = host_light_is_directional;
		// Atom lights area lights itself, as Forward+ does for shaders that do not ask for them.
		bool is_area = false;
		vec3 area_diffuse = vec3(1.0);
		vec3 area_specular = vec3(1.0);
		float specular_amount_highp = 1.0;
		vec2 uv_interp = host_uv;
		vec2 uv2_interp = host_uv2;
		vec3 albedo_highp = host_out_albedo;
		float alpha_highp = host_out_alpha;
		float metallic_highp = host_out_metallic;
		float roughness_highp = host_out_roughness;
		vec3 backlight = host_backlight;
		vec3 diffuse_light_highp = host_light_diffuse;
		vec3 specular_light_highp = host_light_specular;
		{
#LIGHT
		}
		host_light_diffuse = diffuse_light_highp;
		host_light_specular = specular_light_highp;
		return;
	}
)";

static const char *FRAGMENT_MAIN = R"(
void main() {
#PROJECTION
#LIGHT_MAIN
	mat3 model_normal_matrix = transpose(inverse(mat3(read_model_matrix)));
	vec3 vertex = (read_view_matrix * vec4(host_position, 1.0)).xyz;
	vec3 view_highp = -normalize(vertex);
	vec3 light_vertex = vertex;
	vec3 eye_offset = vec3(0.0);
	vec3 normal_highp = normalize(mat3(read_view_matrix) * host_normal);
	vec3 tangent = mat3(read_view_matrix) * host_tangent.xyz;
	vec3 binormal = cross(normal_highp, tangent) * (host_front_facing ? host_tangent.w : -host_tangent.w);
	vec2 uv_interp = host_uv;
	vec2 uv2_interp = host_uv2;
	vec4 color_interp = host_color;
	vec2 point_coord = vec2(0.0);
	float streaming_lod = 32.0; // Only for texture streaming, which Atom does by itself.
	vec3 albedo_highp = vec3(1.0);
	vec3 backlight = vec3(0.0);
	vec4 transmittance_color = vec4(0.0, 0.0, 0.0, 1.0);
	float transmittance_depth = 0.0;
	float transmittance_boost = 0.0;
	float metallic_highp = 0.0;
	float specular = 0.5;
	vec3 emission = vec3(0.0);
	float roughness_highp = 1.0;
	float rim = 0.0;
	float rim_tint = 0.0;
	float clearcoat = 0.0;
	float clearcoat_roughness = 0.0;
	float anisotropy = 0.0;
	vec2 anisotropy_flow = vec2(1.0, 0.0);
	vec4 fog = vec4(0.0);
	vec4 custom_radiance = vec4(0.0);
	vec4 custom_irradiance = vec4(0.0);
	float ao = 1.0;
	float ao_light_affect = 0.0;
	float alpha_highp = 1.0;
	float premul_alpha = 1.0;
	float alpha_scissor_threshold = 1.0;
	float alpha_hash_scale = 1.0;
	float alpha_antialiasing_edge = 0.0;
	host_out_cutout = 1.0;
	vec2 alpha_texture_coordinate = vec2(0.0);
	float sss_strength = 0.0;
	vec3 normal_map = vec3(0.5);
	vec3 bent_normal_map = vec3(0.5);
	float normal_map_depth = 1.0;
#ifdef HOST_WRITES_DEPTH
	host_out_depth = host_frag_coord.z;
#endif
	{
#CODE
	}
#ifdef HOST_WRITES_DEPTH
	// Atom's transparent pass only tests the depth of the mesh. In the other passes this image is empty.
	if (host_out_depth < texelFetch(depth_buffer, ivec2(host_frag_coord.xy), 0).r) {
		discard;
	}
#endif
#ifdef ALPHA_SCISSOR_USED
	host_out_cutout = alpha_highp - max(alpha_scissor_threshold, 0.001); // Atom makes the holes, with smooth edges.
	alpha_highp = 1.0;
#endif
#ifdef ALPHA_HASH_USED
	vec3 hash_position = floor(((inverse(read_model_matrix) * vec4(host_position, 1.0)).xyz) * 256.0 * alpha_hash_scale);
	if (alpha_highp < fract(sin(dot(hash_position, vec3(12.9898, 78.233, 37.719))) * 43758.5453)) {
		discard;
	}
	alpha_highp = 1.0;
#endif
#ifdef NORMAL_MAP_USED
	normal_map.xy = normal_map.xy * 2.0 - 1.0;
	normal_map.z = sqrt(max(0.0, 1.0 - dot(normal_map.xy, normal_map.xy)));
	normal_highp = normalize(mix(normal_highp, tangent * normal_map.x + binormal * normal_map.y + normal_highp * normal_map.z, normal_map_depth));
#endif
	host_out_albedo = albedo_highp;
#ifdef HOST_HAS_LIGHT
	host_backlight = backlight;
#endif
#ifdef MODE_UNSHADED
	host_out_emission = vec3(0.0); // As in Forward+.
#else
	host_out_emission = emission;
#endif
	host_out_normal = mat3(inv_view_matrix) * normal_highp;
	host_out_metallic = metallic_highp;
	host_out_roughness = roughness_highp;
	host_out_specular = min(2.0 * specular * specular, 1.0); // The reflectance is 0.16 * specular^2 in Godot, and 0.08 * specular in Atom.
	host_out_ao = ao;
	host_out_alpha = alpha_highp;
	host_out_tangent = mat3(inv_view_matrix) * (tangent * anisotropy_flow.x + binormal * anisotropy_flow.y);
	host_out_anisotropy = anisotropy;
	host_out_clearcoat = clearcoat;
	host_out_clearcoat_roughness = sqrt(mix(0.001, 0.1, clearcoat_roughness)); // The range of Forward+.
	host_out_backlight = backlight;
	host_out_transmittance = vec4(transmittance_color.rgb, transmittance_color.a * sss_strength);
	host_out_transmittance_depth = transmittance_depth;
	host_out_transmittance_bias = transmittance_boost;
#ifdef SSS_MODE_SKIN
	const vec3 scatter_color = vec3(1.0, 0.27, 0.13); // Atom's skin: red light gets the furthest.
	host_out_transmittance.rgb = vec3(1.0); // As in Forward+, which has a fixed color for skin.
#else
	const vec3 scatter_color = vec3(1.0);
#endif
	host_out_scatter_distance = scatter_color * (sss_strength * global_shader_uniforms.host_subsurface.x);
	host_out_scatter_quality = global_shader_uniforms.host_subsurface.y;
}
)";

template <size_t N>
static String _declare(const HostValue (&p_values)[N]) {
	String text;
	for (const HostValue &value : p_values) {
		text += String(value.type) + " " + value.name + ";\n";
	}
	return text;
}

String AtomShaderTranslator::_make_glsl(const ShaderCompiler::GeneratedCode &p_code, ShaderCompiler::Stage p_stage) const {
	const bool vertex = p_stage == ShaderCompiler::STAGE_VERTEX;
	String text = "#version 450\n#extension GL_EXT_samplerless_texture_functions : enable\n";
	for (const String &define : p_code.defines) {
		text += define;
	}
	if (p_code.uniform_total_size > 0) {
		text += "layout(set = 0, binding = 0, std140) readonly buffer MaterialUniforms {\n" + p_code.uniforms + "} material;\n";
	}
	text += "layout(set = 0, binding = 1, std430) readonly buffer GlobalShaderUniformData {\nvec4 host_viewport;\nvec4 host_subsurface;\nvec4 data[];\n} global_shader_uniforms;\n";
	for (uint32_t i = 0; i < std_size(SAMPLERS); i++) {
		text += vformat("layout(set = 0, binding = %d) uniform sampler %s;\n", 2 + i, SAMPLERS[i][0]);
	}
	for (uint32_t i = 0; i < std_size(SCREEN_TEXTURES); i++) {
		text += vformat("layout(set = 0, binding = %d) uniform texture2D %s;\n", 2 + std_size(SAMPLERS) + i, SCREEN_TEXTURES[i][0]);
	}
	text += NORMAL_ROUGHNESS;
	text += vertex ? _declare(VERTEX_INPUTS) + _declare(VERTEX_OUTPUTS) : _declare(FRAGMENT_INPUTS) + _declare(FRAGMENT_OUTPUTS);
	const HashMap<String, String>::ConstIterator light = p_code.code.find("light");
	const bool has_light = !vertex && light;
	if (!vertex) {
		text += "float host_out_depth;\n"; // Only passed on by shaders that write it, see translate().
	}
	if (has_light) {
		text += "#define HOST_HAS_LIGHT\nvec3 host_backlight;\n" + _declare(LIGHT_INPUTS);
	}
	text += p_code.stage_globals[p_stage];
	const HashMap<String, String>::ConstIterator code = p_code.code.find(vertex ? "vertex" : "fragment");
	return text + String(vertex ? VERTEX_MAIN : FRAGMENT_MAIN).replace("#LIGHT_MAIN", has_light ? String(LIGHT_MAIN).replace("#LIGHT", light->value) : String()).replace("#PROJECTION", PROJECTION).replace("#CODE", code ? code->value : String());
}

struct Varying {
	String name;
	String type;
	String array; // Such as "[2]".
};

// The code of one stage in a namespace, with everything that belongs to Atom replaced by names in Atom's shader.
static String _wrap_stage(const String &p_hlsl, const String &p_name, const AtomTranslatedShader &p_shader, LocalVector<Varying> &r_varyings, HashSet<String> &r_variables) {
	String code = p_hlsl;
	// The function that connects the variables with a stage. Atom's shader does that.
	int end = code.find("\nSPIRV_Cross_Output main(");
	if (end < 0) {
		end = code.find("\nvoid main(");
	}
	code = end < 0 ? code : code.substr(0, end + 1);

	HashMap<String, String> replaced;
	replaced["material"] = "::Bindless_m_ByteAddressBuffer[NonUniformResourceIndex(host_buffer)]";
	replaced["global_shader_uniforms"] = "::Bindless_m_ByteAddressBuffer[::SceneSrg_SRGConstantBuffer.SceneSrg_m_hostGlobals]";
	for (const char *const(&sampler)[2] : SAMPLERS) {
		replaced[sampler[0]] = String("::SceneSrg_m_hostSampler") + sampler[1];
	}
	for (const char *const(&texture)[2] : SCREEN_TEXTURES) {
		replaced[texture[0]] = String("HOST_") + texture[1]; // see insert()
	}
	for (int i = 0; i < p_shader.textures.size(); i++) {
		const ShaderCompiler::GeneratedCode::Texture &texture = p_shader.textures[i];
		const char *array = "Texture2D";
		switch (texture.type) {
			case ShaderLanguage::TYPE_SAMPLERCUBE:
				array = "TextureCube";
				break;
			case ShaderLanguage::TYPE_SAMPLER2DARRAY:
				array = "HostTextureArray";
				break;
			case ShaderLanguage::TYPE_SAMPLER3D:
				array = "HostTexture3D";
				break;
			default:
				break;
		}
		replaced["m_" + String(texture.name)] = vformat("::Bindless_m_%s[NonUniformResourceIndex(::Bindless_m_ByteAddressBuffer[NonUniformResourceIndex(host_buffer)].Load(%d))]",
				array, p_shader.texture_table_offset + i * 4);
	}

	String defines;
	String undefines;
	String result;
	bool in_interface = false;
	const Vector<String> lines = code.split("\n");
	for (const String &line : lines) {
		if (line.begins_with("struct SPIRV_Cross_Input") || line.begins_with("struct SPIRV_Cross_Output")) {
			in_interface = true;
		}
		if (in_interface) {
			in_interface = !line.begins_with("};");
			continue;
		}
		if (line.contains(" : register(")) {
			// Such as "Texture2D<float4> m_albedo : register(t0, space1);".
			const String name = line.get_slice(" : register(", 0).get_slice(" ", line.get_slice(" : register(", 0).get_slice_count(" ") - 1);
			if (const String *replacement = replaced.getptr(name)) {
				defines += "#define " + name + " " + *replacement + "\n";
				undefines += "#undef " + name + "\n";
				continue;
			}
		}
		if (line.begins_with("static ") && !line.begins_with("static const ")) {
			const String declaration = line.trim_prefix("static ").get_slice(";", 0).get_slice(" = ", 0);
			Varying varying;
			varying.type = declaration.get_slice(" ", 0);
			varying.name = declaration.get_slice(" ", 1);
			const int bracket = varying.name.find_char('[');
			if (bracket >= 0) {
				varying.array = varying.name.substr(bracket);
				varying.name = varying.name.substr(0, bracket);
			}
			r_variables.insert(varying.name);
			if (varying.name.begins_with("m_")) {
				r_varyings.push_back(varying);
			}
		}
		result += line + "\n";
	}
	return "namespace " + p_name + "\n{\nstatic uint host_buffer;\n" + defines + result + undefines + "}\n";
}

template <size_t N>
static String _assign(const HostValue (&p_values)[N], const String &p_namespace, const HashSet<String> &p_variables, bool p_from_host) {
	String text;
	for (const HostValue &value : p_values) {
		if (p_variables.has(value.name)) { // SPIRV-Cross leaves out what is not used.
			const String variable = p_namespace + "::" + value.name;
			text += p_from_host ? variable + " = " + value.host + ";\n" : String(value.host) + " = " + variable + ";\n";
		}
	}
	return text;
}

// Interpolators that a value takes.
static int _get_varying_size(const Varying &p_varying) {
	const int rows = p_varying.type.contains("x") ? p_varying.type.get_slice("x", 0).right(1).to_int() : 1;
	return rows * (p_varying.array.is_empty() ? 1 : p_varying.array.trim_prefix("[").to_int());
}

// Which parts of Atom's lighting the results of the fragment shader need.
struct UsedFeatures {
	bool clearcoat = false;
	bool anisotropy = false;
	bool subsurface = false;
	bool backlight = false;
	bool transmittance = false;

	void connect(ShaderCompiler::IdentifierActions &r_actions) {
		r_actions.usage_flag_pointers["CLEARCOAT"] = &clearcoat;
		r_actions.usage_flag_pointers["ANISOTROPY"] = &anisotropy;
		r_actions.usage_flag_pointers["SSS_STRENGTH"] = &subsurface;
		r_actions.usage_flag_pointers["BACKLIGHT"] = &backlight;
		r_actions.usage_flag_pointers["SSS_TRANSMITTANCE_DEPTH"] = &transmittance;
	}

	uint32_t get_material_flags(bool p_has_light) const {
		uint32_t flags = subsurface ? SPEED_ATOM_MATERIAL_SUBSURFACE : 0;
		if (p_has_light) {
			return flags; // Its light() decides about the rest.
		}
		flags |= clearcoat ? SPEED_ATOM_MATERIAL_CLEAR_COAT : 0;
		flags |= anisotropy ? SPEED_ATOM_MATERIAL_ANISOTROPY : 0;
		// Atom does one of the two. As in Forward+, transmittance is a part of subsurface scattering.
		if (transmittance && subsurface) {
			flags |= SPEED_ATOM_MATERIAL_TRANSMITTANCE;
		} else if (backlight) {
			flags |= SPEED_ATOM_MATERIAL_BACKLIGHT;
		}
		return flags;
	}
};

bool AtomShaderTranslator::translate(const String &p_code, const String &p_path, AtomTranslatedShader &r_shader, String &r_error) {
	bool writes_modelview = false;
	bool writes_depth = false;
	bool writes_projection = false;
	ShaderCompiler::IdentifierActions actions;
	actions.entry_point_stages["vertex"] = ShaderCompiler::STAGE_VERTEX;
	actions.entry_point_stages["fragment"] = ShaderCompiler::STAGE_FRAGMENT;
	actions.entry_point_stages["light"] = ShaderCompiler::STAGE_FRAGMENT;
	actions.write_flag_pointers["MODELVIEW_MATRIX"] = &writes_modelview;
	actions.write_flag_pointers["DEPTH"] = &writes_depth;
	actions.write_flag_pointers["PROJECTION_MATRIX"] = &writes_projection;
	actions.uniforms = &r_shader.uniforms;
	UsedFeatures features;
	features.connect(actions);

	ShaderCompiler::GeneratedCode code;
	if (compiler.compile(RSE::SHADER_SPATIAL, p_code, &actions, p_path, code) != OK) {
		r_error = "it has errors";
		return false;
	}
	for (const ShaderCompiler::GeneratedCode::Texture &texture : code.texture_uniforms) {
		const bool is_supported = texture.type == ShaderLanguage::TYPE_SAMPLER2D || texture.type == ShaderLanguage::TYPE_SAMPLERCUBE || texture.type == ShaderLanguage::TYPE_SAMPLER2DARRAY || texture.type == ShaderLanguage::TYPE_SAMPLER3D;
		if (!is_supported || texture.array_size > 0) {
			r_error = "it has an array of uniforms, cubemaps or whole numbers as a texture: " + String(texture.name);
		}
	}
	if (!r_error.is_empty()) {
		return false;
	}
	if (writes_modelview) {
		code.defines.push_back("#define HOST_WRITES_MODELVIEW\n");
	}
	if (writes_depth) {
		code.defines.push_back("#define HOST_WRITES_DEPTH\n");
	}
	if (writes_projection) {
		code.defines.push_back("#define HOST_WRITES_PROJECTION\n");
	}
	r_shader.material_flags = features.get_material_flags(code.code.has("light"));
	r_shader.uniform_offsets = code.uniform_offsets;
	r_shader.textures = code.texture_uniforms;
	r_shader.texture_table_offset = (code.uniform_total_size + 15) & ~15U;

	String hlsl[2];
	HashSet<String> flat;
	for (int i = 0; i < 2; i++) {
		const ShaderCompiler::Stage stage = i == 0 ? ShaderCompiler::STAGE_VERTEX : ShaderCompiler::STAGE_FRAGMENT;
		const String glsl = _make_glsl(code, stage);
		const Vector<uint8_t> spirv = RD::get_singleton()->shader_compile_spirv_from_source(i == 0 ? RD::SHADER_STAGE_VERTEX : RD::SHADER_STAGE_FRAGMENT, glsl, RD::SHADER_LANGUAGE_GLSL, &r_error, false);
		if (spirv.is_empty()) {
			r_error = "GLSL: " + r_error;
			print_verbose(glsl);
			return false;
		}
		if (!atom_spirv_to_hlsl(spirv, hlsl[i], flat, r_error)) {
			return false;
		}
	}

	LocalVector<Varying> varyings[2];
	HashSet<String> variables[2];
	r_shader.functions = _wrap_stage(hlsl[0], "HostVertexCode", r_shader, varyings[0], variables[0]);
	r_shader.functions += _wrap_stage(hlsl[1], "HostFragmentCode", r_shader, varyings[1], variables[1]);

	r_shader.vertex_body = "HostVertexCode::host_buffer = buffer;\n" + _assign(VERTEX_INPUTS, "HostVertexCode", variables[0], true);
	r_shader.vertex_body += "HostVertexCode::vert_main();\n" + _assign(VERTEX_OUTPUTS, "HostVertexCode", variables[0], false);
	r_shader.fragment_body = "HostFragmentCode::host_buffer = buffer;\n" + _assign(FRAGMENT_INPUTS, "HostFragmentCode", variables[1], true);
	int location = 0;
	for (const Varying &varying : varyings[1]) { // Those that only the vertex shader has are not needed.
		const String interpolation = flat.has(varying.name) ? "nointerpolation " : "";
		r_shader.varyings += vformat("%s%s %s%s : HOST%d;\n", interpolation, varying.type, varying.name, varying.array, location);
		location += _get_varying_size(varying);
		if (variables[0].has(varying.name)) {
			r_shader.vertex_body += "varyings." + varying.name + " = HostVertexCode::" + varying.name + ";\n";
		}
		r_shader.fragment_body += "HostFragmentCode::" + varying.name + " = varyings." + varying.name + ";\n";
	}
	r_shader.fragment_body += "HostFragmentCode::frag_main();\n" + _assign(FRAGMENT_OUTPUTS, "HostFragmentCode", variables[1], false);
	if (writes_depth) {
		r_shader.fragment_body += "f.depth = HostFragmentCode::host_out_depth;\n";
	}
	if (code.code.has("light")) {
		r_shader.light_body = _assign(LIGHT_INPUTS, "HostFragmentCode", variables[1], true) + "HostFragmentCode::frag_main();\n" + _assign(LIGHT_OUTPUTS, "HostFragmentCode", variables[1], false) + "light.isDone = true;\n";
	}
	return true;
}

// Only the transparent pass has an image of the opaque objects. In shadows and depth it is black.
static const char *NO_TEXTURE = R"(
struct HostNoTexture
{
	float4 Load(int3 location) { return 0.0; }
	float4 Sample(SamplerState s, float2 uv) { return 0.0; }
	float4 Sample(SamplerState s, float2 uv, int2 offset) { return 0.0; }
	float4 SampleBias(SamplerState s, float2 uv, float bias) { return 0.0; }
	float4 SampleLevel(SamplerState s, float2 uv, float lod) { return 0.0; }
	float4 SampleGrad(SamplerState s, float2 uv, float2 x, float2 y) { return 0.0; }
	float4 GatherRed(SamplerState s, float2 uv) { return 0.0; }
	void GetDimensions(uint mip, out uint width, out uint height, out uint levels) { width = height = levels = 1; }
	void GetDimensions(out uint width, out uint height) { width = height = 1; }
};
static HostNoTexture host_no_texture;
)";

static bool _replace_body(String &r_text, const String &p_function, const String &p_body) {
	const int start = r_text.find("void " + p_function + "(");
	const int open = start < 0 ? -1 : r_text.find("\n{", start);
	const int close = open < 0 ? -1 : r_text.find("\n}", open);
	if (close < 0) {
		return false;
	}
	r_text = r_text.substr(0, open + 3) + p_body + r_text.substr(close + 1);
	return true;
}

String AtomShaderTranslator::insert(const String &p_template, const AtomTranslatedShader &p_shader, bool p_is_shadow) {
	String text = p_template.replace("\r\n", "\n");
	const String placeholder = "float4 placeholder :HOST0;";
	if (!text.contains("void HostVertexShader(") || !text.contains(placeholder)) {
		return String();
	}
	String screen;
	bool needs_stand_in = false;
	for (const char *const(&texture)[2] : SCREEN_TEXTURES) {
		const String name = String("PassSrg_") + texture[1];
		const int found = text.find(" " + name + " : register(");
		if (found < 0) {
			needs_stand_in = true;
			screen += String("#define HOST_") + texture[1] + " ::host_no_texture\n";
			continue;
		}
		// Atom declares its images after the functions of the host, which need them earlier.
		const int start = text.rfind("\n", found) + 1;
		const int end = text.find("\n", found) + 1;
		if (end == 0) {
			return String();
		}
		screen += text.substr(start, end - start) + "#define HOST_" + texture[1] + " ::" + name + "\n";
		text = text.erase(start, end - start);
	}
	const int functions = text.find("void HostVertexShader(");
	screen += String("#define HOST_IS_SHADOW ") + (p_is_shadow ? "true\n" : "false\n");
	text = text.insert(functions, (needs_stand_in ? NO_TEXTURE : "") + screen + p_shader.functions);
	if (!_replace_body(text, "HostVertexShader", p_shader.vertex_body) || !_replace_body(text, "HostFragmentShader", p_shader.fragment_body)) {
		return String();
	}
	if (!p_shader.light_body.is_empty() && !_replace_body(text, "HostLightShader", p_shader.light_body)) {
		return String();
	}
	return p_shader.varyings.is_empty() ? text : text.replace(placeholder, p_shader.varyings);
}

AtomShaderTranslator::AtomShaderTranslator() {
	ShaderCompiler::DefaultIdentifierActions actions;
	actions.render_mode_defines["unshaded"] = "#define MODE_UNSHADED\n";
	actions.render_mode_defines["sss_mode_skin"] = "#define SSS_MODE_SKIN\n";
	actions.renames["MODEL_MATRIX"] = "read_model_matrix";
	actions.renames["MODEL_NORMAL_MATRIX"] = "model_normal_matrix";
	actions.renames["VIEW_MATRIX"] = "read_view_matrix";
	actions.renames["INV_VIEW_MATRIX"] = "inv_view_matrix";
	actions.renames["PROJECTION_MATRIX"] = "projection_matrix";
	actions.renames["INV_PROJECTION_MATRIX"] = "inv_projection_matrix";
	actions.renames["MODELVIEW_MATRIX"] = "modelview";
	actions.renames["MODELVIEW_NORMAL_MATRIX"] = "modelview_normal";
	actions.renames["MAIN_CAM_INV_VIEW_MATRIX"] = "inv_view_matrix";
	actions.renames["VERTEX"] = "vertex";
	actions.renames["NORMAL"] = "normal_highp";
	actions.renames["TANGENT"] = "tangent";
	actions.renames["BINORMAL"] = "binormal";
	actions.renames["POSITION"] = "position";
	actions.renames["UV"] = "uv_interp";
	actions.renames["STREAMING_LOD"] = "streaming_lod";
	actions.renames["UV2"] = "uv2_interp";
	actions.renames["COLOR"] = "color_interp";
	actions.renames["POINT_SIZE"] = "point_size";
	actions.renames["INSTANCE_ID"] = "host_instance_id";
	actions.renames["VERTEX_ID"] = "host_vertex_id";
	actions.renames["Z_CLIP_SCALE"] = "z_clip_scale";
	actions.renames["ALPHA_SCISSOR_THRESHOLD"] = "alpha_scissor_threshold";
	actions.renames["ALPHA_HASH_SCALE"] = "alpha_hash_scale";
	actions.renames["ALPHA_ANTIALIASING_EDGE"] = "alpha_antialiasing_edge";
	actions.renames["ALPHA_TEXTURE_COORDINATE"] = "alpha_texture_coordinate";
	actions.renames["TIME"] = "global_time";
	actions.renames["EXPOSURE"] = "1.0";
	actions.renames["PI"] = String::num(Math::PI);
	actions.renames["TAU"] = String::num(Math::TAU);
	actions.renames["E"] = String::num(Math::E);
	actions.renames["OUTPUT_IS_SRGB"] = "false";
	actions.renames["CLIP_SPACE_FAR"] = "0.0";
	actions.renames["IN_SHADOW_PASS"] = "host_is_shadow";
	actions.renames["VIEWPORT_SIZE"] = "global_shader_uniforms.host_viewport.xy";
	actions.renames["FRAGCOORD"] = "host_frag_coord";
	actions.renames["FRONT_FACING"] = "host_front_facing";
	actions.renames["NORMAL_MAP"] = "normal_map";
	actions.renames["NORMAL_MAP_DEPTH"] = "normal_map_depth";
	actions.renames["BENT_NORMAL_MAP"] = "bent_normal_map";
	actions.renames["ALBEDO"] = "albedo_highp";
	actions.renames["ALPHA"] = "alpha_highp";
	actions.renames["PREMUL_ALPHA_FACTOR"] = "premul_alpha";
	actions.renames["METALLIC"] = "metallic_highp";
	actions.renames["SPECULAR"] = "specular";
	actions.renames["ROUGHNESS"] = "roughness_highp";
	actions.renames["RIM"] = "rim";
	actions.renames["RIM_TINT"] = "rim_tint";
	actions.renames["CLEARCOAT"] = "clearcoat";
	actions.renames["CLEARCOAT_ROUGHNESS"] = "clearcoat_roughness";
	actions.renames["ANISOTROPY"] = "anisotropy";
	actions.renames["ANISOTROPY_FLOW"] = "anisotropy_flow";
	actions.renames["SSS_STRENGTH"] = "sss_strength";
	actions.renames["SSS_TRANSMITTANCE_COLOR"] = "transmittance_color";
	actions.renames["SSS_TRANSMITTANCE_DEPTH"] = "transmittance_depth";
	actions.renames["SSS_TRANSMITTANCE_BOOST"] = "transmittance_boost";
	actions.renames["BACKLIGHT"] = "backlight";
	actions.renames["AO"] = "ao";
	actions.renames["AO_LIGHT_AFFECT"] = "ao_light_affect";
	actions.renames["EMISSION"] = "emission";
	actions.renames["POINT_COORD"] = "point_coord";
	actions.renames["INSTANCE_CUSTOM"] = "instance_custom";
	actions.renames["SCREEN_UV"] = "(host_frag_coord.xy * global_shader_uniforms.host_viewport.zw)";
	actions.renames["DEPTH"] = "host_out_depth";
	actions.renames["FOG"] = "fog";
	actions.renames["RADIANCE"] = "custom_radiance";
	actions.renames["IRRADIANCE"] = "custom_irradiance";
	actions.renames["BONE_INDICES"] = "bone_attrib";
	actions.renames["BONE_WEIGHTS"] = "weight_attrib";
	actions.renames["CUSTOM0"] = "custom0_attrib";
	actions.renames["CUSTOM1"] = "custom1_attrib";
	actions.renames["CUSTOM2"] = "custom2_attrib";
	actions.renames["CUSTOM3"] = "custom3_attrib";
	actions.renames["LIGHT_VERTEX"] = "light_vertex";
	actions.renames["NODE_POSITION_WORLD"] = "read_model_matrix[3].xyz";
	actions.renames["CAMERA_POSITION_WORLD"] = "inv_view_matrix[3].xyz";
	actions.renames["CAMERA_DIRECTION_WORLD"] = "inv_view_matrix[2].xyz";
	actions.renames["CAMERA_VISIBLE_LAYERS"] = "0xFFFFFFFFu";
	actions.renames["NODE_POSITION_VIEW"] = "(read_view_matrix * read_model_matrix)[3].xyz";
	actions.renames["IS_MULTIVIEW"] = "false";
	actions.renames["VIEW_INDEX"] = "0";
	actions.renames["VIEW_MONO_LEFT"] = "0";
	actions.renames["VIEW_RIGHT"] = "1";
	actions.renames["EYE_OFFSET"] = "eye_offset";
	actions.renames["VIEW"] = "view_highp";
	actions.renames["SPECULAR_AMOUNT"] = "specular_amount_highp";
	actions.renames["LIGHT_COLOR"] = "light_color_highp";
	actions.renames["LIGHT_IS_DIRECTIONAL"] = "is_directional";
	actions.renames["LIGHT_IS_AREA"] = "is_area";
	actions.renames["LIGHT_AREA_DIFFUSE_MULTIPLIER"] = "area_diffuse";
	actions.renames["LIGHT_AREA_SPECULAR_MULTIPLIER"] = "area_specular";
	actions.renames["LIGHT"] = "light_highp";
	actions.renames["ATTENUATION"] = "attenuation_highp";
	actions.renames["DIFFUSE_LIGHT"] = "diffuse_light_highp";
	actions.renames["SPECULAR_LIGHT"] = "specular_light_highp";

	actions.usage_defines["NORMAL_MAP"] = "#define NORMAL_MAP_USED\n";
	actions.usage_defines["NORMAL_MAP_DEPTH"] = "@NORMAL_MAP";
	actions.usage_defines["POSITION"] = "#define OVERRIDE_POSITION\n";
	actions.usage_defines["Z_CLIP_SCALE"] = "#define Z_CLIP_SCALE_USED\n";
	actions.usage_defines["ALPHA_SCISSOR_THRESHOLD"] = "#define ALPHA_SCISSOR_USED\n";
	actions.usage_defines["ALPHA_HASH_SCALE"] = "#define ALPHA_HASH_USED\n";
	actions.render_mode_defines["skip_vertex_transform"] = "#define SKIP_TRANSFORM_USED\n";
	actions.render_mode_defines["world_vertex_coords"] = "#define VERTEX_WORLD_COORDS_USED\n";

	actions.base_texture_binding_index = 0;
	actions.texture_layout_set = 1;
	actions.base_uniform_string = "material.";
	actions.base_varying_index = VARYING_LOCATION;
	actions.default_filter = ShaderLanguage::FILTER_LINEAR_MIPMAP;
	actions.default_repeat = ShaderLanguage::REPEAT_ENABLE;
	actions.global_buffer_array_variable = "global_shader_uniforms.data";
	actions.instance_uniform_index_variable = "host_instance_data";
	compiler.initialize(actions);
}
