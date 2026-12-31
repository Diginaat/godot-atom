/**************************************************************************/
/*  atom_shader_translator.h                                              */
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

#include "servers/rendering/shader_compiler.h"

// The code of a spatial shader, made ready for the places that Atom's HostShader material type has for it.
struct AtomTranslatedShader {
	String varyings; // Members of the struct HostVaryings. Can be empty.
	String functions; // HLSL of both stages.
	String vertex_body; // Of HostVertexShader.
	String fragment_body; // Of HostFragmentShader.
	String light_body; // Of HostLightShader. Empty when the shader has no light().

	// The values of a material: Godot's uniform block, followed by a bindless index of 4 bytes per texture.
	HashMap<StringName, ShaderLanguage::ShaderNode::Uniform> uniforms;
	Vector<uint32_t> uniform_offsets;
	Vector<ShaderCompiler::GeneratedCode::Texture> textures;
	uint32_t texture_table_offset = 0;

	uint32_t material_flags = 0; // The SPEED_ATOM_MATERIAL_ flags of the lighting that it uses.
};

// Translates Godot's shader language to HLSL: Godot's own compiler makes GLSL, glslang makes SPIR-V of it, and SPIRV-Cross HLSL.
class AtomShaderTranslator {
	ShaderCompiler compiler;

	String _make_glsl(const ShaderCompiler::GeneratedCode &p_code, ShaderCompiler::Stage p_stage) const;

public:
	// Returns false with the reason in r_error when Atom has nothing for something that the shader uses.
	bool translate(const String &p_code, const String &p_path, AtomTranslatedShader &r_shader, String &r_error);

	// Puts the code in the HLSL of one of the shaders of the HostShader material type. Empty if that has no place for it.
	static String insert(const String &p_template, const AtomTranslatedShader &p_shader, bool p_is_shadow);

	AtomShaderTranslator();
};

// In its own file, as SPIRV-Cross reports errors with C++ exceptions, which Godot is made without.
bool atom_spirv_to_hlsl(const Vector<uint8_t> &p_spirv, String &r_hlsl, HashSet<String> &r_flat_varyings, String &r_error, uint32_t p_shader_model = 62);
