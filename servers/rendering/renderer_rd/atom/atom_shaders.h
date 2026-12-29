/**************************************************************************/
/*  atom_shaders.h                                                        */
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

#include "servers/rendering/renderer_rd/atom/atom_shader_translator.h"

#include "core/object/worker_thread_pool.h"

// Which of Atom's shaders a material needs.
enum AtomShaderUse {
	ATOM_SHADER_OPAQUE,
	ATOM_SHADER_CUTOUT,
	ATOM_SHADER_BLENDED,
};

struct AtomCompiledStage {
	Vector<uint8_t> code;
	Vector<uint32_t> offsets; // Pairs of a specialization constant and its place in the code.
};

// A spatial shader for Atom. Compiling takes seconds, so that happens in the background.
class AtomShader {
	friend class AtomShaders;

	struct Job {
		String shader; // Of Atom.
		String source;
		bool fragment = false;
		AtomCompiledStage result;
		String error;
	};

	LocalVector<Job> jobs;
	WorkerThreadPool::GroupID task = WorkerThreadPool::INVALID_TASK_ID;

	void _compile(uint32_t p_index, void *p_userdata);

public:
	enum State {
		COMPILING,
		READY,
		FAILED,
	};

	struct Pass {
		String name;
		AtomCompiledStage vertex;
		AtomCompiledStage fragment;
	};

	AtomTranslatedShader translated;
	LocalVector<Pass> passes; // When ready.
	uint64_t id = 0; // In Atom. 0 until the owner of this has sent the passes.
	State state = COMPILING;

	~AtomShader();
};

class AtomShaders {
	AtomShaderTranslator translator;
	HashMap<String, AtomShader *> shaders; // By the code and use.
	bool compiling = false;

public:
	// Starts to compile a shader that was not asked for before.
	AtomShader *get_shader(const String &p_code, const String &p_path, AtomShaderUse p_use);
	// Returns true when a shader has become ready.
	bool update();
	bool is_compiling() const { return compiling; }

	~AtomShaders();
};
