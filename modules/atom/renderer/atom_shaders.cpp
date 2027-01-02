/**************************************************************************/
/*  atom_shaders.cpp                                                      */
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

#include "atom_shaders.h"

#include "core/crypto/crypto_core.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/json.h"
#include "core/os/os.h"

#include "speed_atom_scene.h"

static constexpr uint32_t CACHE_VERSION = 1;

static String _get_data_path() {
	return OS::get_singleton()->get_executable_path().get_base_dir().path_join("atom");
}

static String _get_cache_path() {
	return OS::get_singleton()->get_user_data_dir().path_join("shader_cache/atom");
}

static Error _run(const String &p_program, const List<String> &p_arguments, String &r_output) {
	// Windows sometimes cannot start a program at first, for example while a virus scanner still looks at it.
	constexpr int ATTEMPTS = 5;
	constexpr uint32_t WAIT_USEC = 200000;
	int exit_code = 0;
	Error error = OS::get_singleton()->execute(p_program, p_arguments, &r_output, &exit_code, true);
	for (int i = 1; i < ATTEMPTS && error != OK; i++) {
		OS::get_singleton()->delay_usec(WAIT_USEC * i);
		error = OS::get_singleton()->execute(p_program, p_arguments, &r_output, &exit_code, true);
	}
	return error == OK && exit_code != 0 ? FAILED : error;
}

static bool _load_stage(const String &p_path, AtomCompiledStage &r_stage) {
	const Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::READ);
	if (file.is_null() || file->get_32() != CACHE_VERSION) {
		return false;
	}
	const uint64_t offset_count = file->get_32();
	const uint64_t code_size = file->get_32();
	if (offset_count % 2 != 0 || code_size == 0 || file->get_length() != 12 + offset_count * 4 + code_size) {
		return false; // Damaged, so it is made again.
	}
	for (uint64_t i = 0; i < offset_count; i++) {
		r_stage.offsets.push_back(file->get_32());
	}
	r_stage.code = file->get_buffer(code_size);
	return true;
}

static void _save_stage(const String &p_path, const AtomCompiledStage &p_stage, const String &p_temporary_path) {
	{
		const Ref<FileAccess> file = FileAccess::open(p_temporary_path, FileAccess::WRITE);
		if (file.is_null()) {
			return; // Only costs time in the next run.
		}
		file->store_32(CACHE_VERSION);
		file->store_32(p_stage.offsets.size());
		file->store_32(p_stage.code.size());
		for (const uint32_t offset : p_stage.offsets) {
			file->store_32(offset);
		}
		file->store_buffer(p_stage.code);
	}
	// Another program can have saved the same shader in the meantime.
	DirAccess::rename_absolute(p_temporary_path, p_path);
}

void AtomShader::_compile(uint32_t p_index) {
	Job &job = jobs[p_index];
	const String entry = job.fragment ? "PixelShader" : "VertexShader";
	const String cache = _get_cache_path().path_join((entry + job.source).sha256_text());
	if (_load_stage(cache + ".dxil", job.result)) {
		return;
	}

	// Two shaders that only differ in another stage compile the same source, possibly at the same time.
	static SafeNumeric<uint32_t> file_count;
	const String temporary = cache + vformat("_%d_%d", OS::get_singleton()->get_process_id(), file_count.increment());
	const String source = temporary + ".hlsl";
	const String compiled = temporary + ".tmp";
	const String patched = temporary + ".patched";
	const String offsets = temporary + ".json";
	{
		const Ref<FileAccess> file = FileAccess::open(source, FileAccess::WRITE);
		if (file.is_null()) {
			job.error = "cannot write " + source;
			return;
		}
		file->store_string(job.source);
	}
	const String tools = _get_data_path().path_join("compiler");
	String output;
	// The arguments of O3DE. Its second program finds the places of the specialization constants.
	if (_run(tools.path_join("dxc.exe"), { "-E", entry, "-T", job.fragment ? "ps_6_2" : "vs_6_2", "-Zpr", "-enable-16bit-types", "-Fo", compiled, source }, output) != OK ||
			_run(tools.path_join("dxsc.exe"), { "-sv=1164413184", "-o=" + patched, "-f=" + offsets, compiled }, output) != OK) {
		job.error = output.is_empty() ? "cannot run the compiler in " + tools : output;
	} else {
		job.result.code = FileAccess::get_file_as_bytes(patched);
		const Dictionary places = JSON::parse_string(FileAccess::get_file_as_string(offsets));
		for (const KeyValue<Variant, Variant> &place : places) {
			job.result.offsets.push_back(String(place.key).to_int());
			job.result.offsets.push_back(place.value);
		}
		if (job.result.code.is_empty()) {
			job.error = "the compiler made nothing";
		} else {
			_save_stage(cache + ".dxil", job.result, temporary + ".new");
		}
	}
	for (const String &file : { source, compiled, patched, offsets }) {
		if (FileAccess::exists(file)) {
			DirAccess::remove_absolute(file);
		}
	}
}

void AtomShaders::_thread_function(void *p_shaders) {
	AtomShaders *shaders = static_cast<AtomShaders *>(p_shaders);
	while (true) {
		shaders->queued.wait();
		if (shaders->stopping.is_set()) {
			return;
		}
		QueuedJob job;
		{
			MutexLock lock(shaders->queue_mutex);
			job = shaders->queue.front()->get();
			shaders->queue.pop_front();
		}
		job.shader->_compile(job.index);
		job.shader->unfinished_jobs.decrement();
	}
}

void AtomShaders::_start_threads() {
	if (!threads.is_empty()) {
		return;
	}
	Thread::Settings settings;
	settings.priority = Thread::PRIORITY_LOW;
	const int count = CLAMP(OS::get_singleton()->get_processor_count() - 2, 1, 16);
	for (int i = 0; i < count; i++) {
		threads.push_back(memnew(Thread));
		threads[i]->start(&AtomShaders::_thread_function, this, settings);
	}
}

AtomShader *AtomShaders::get_shader(const String &p_code, const String &p_path, AtomShaderUse p_use) {
	const String key = itos(p_use) + p_code;
	if (AtomShader **found = shaders.getptr(key)) {
		return *found;
	}
	AtomShader *shader = memnew(AtomShader);
	shaders[key] = shader;

	const String name = p_path.is_empty() ? String("(built-in shader)") : p_path;
	String error;
	if (!translator.translate(p_code, p_path, shader->translated, error)) {
		shader->state = AtomShader::FAILED;
		WARN_PRINT(vformat("Atom cannot use the shader %s, so its material is shown in gray: %s.", name, error));
		return shader;
	}

	const bool enhanced = (shader->translated.material_flags & SPEED_ATOM_MATERIAL_ENHANCED) != 0;
	const String material_type = enhanced ? "hostshaderenhanced_mainpipeline_" : "hostshader_mainpipeline_";
	const String lighting = enhanced ? "_enhancedlighting" : "_standardlighting";
	LocalVector<String> passes;
	const char *suffix = p_use == ATOM_SHADER_CUTOUT ? "_clip" : (p_use == ATOM_SHADER_DEPTH ? "_customz" : "");
	if (p_use == ATOM_SHADER_BLENDED) {
		passes = LocalVector<String>{ "transparent" + lighting, "depthpasstransparentmin", "depthpasstransparentmax", "shadowmappass", "shadowmappass_customz" };
	} else {
		passes = LocalVector<String>{ String("depthpass") + suffix, String("shadowmappass") + suffix, "forwardpass" + lighting + suffix, "meshmotionvector" };
	}
	DirAccess::make_dir_recursive_absolute(_get_cache_path());
	for (const String &pass : passes) {
		AtomShader::Job job;
		job.shader = material_type + pass;
		const String path = _get_data_path().path_join("hostshader").path_join(job.shader + "_dx12.hlsl");
		job.source = AtomShaderTranslator::insert(FileAccess::get_file_as_string(path), shader->translated, pass.begins_with("shadowmappass"));
		if (job.source.is_empty()) {
			shader->state = AtomShader::FAILED;
			ERR_FAIL_V_MSG(shader, "File of Atom not found or not usable: " + path);
		}
		shader->jobs.push_back(job);
		if (job.source.contains(" PixelShader(")) {
			job.fragment = true;
			shader->jobs.push_back(job);
		}
	}
	compiling = true;
	shader->unfinished_jobs.set(shader->jobs.size());
	{
		MutexLock lock(queue_mutex);
		for (uint32_t i = 0; i < shader->jobs.size(); i++) {
			queue.push_back({ shader, i });
		}
	}
	queued.post(shader->jobs.size());
	_start_threads();
	return shader;
}

bool AtomShaders::update() {
	if (!compiling) {
		return false;
	}
	compiling = false;
	bool changed = false;
	for (KeyValue<String, AtomShader *> &E : shaders) {
		AtomShader *shader = E.value;
		if (shader->state != AtomShader::COMPILING) {
			continue;
		}
		if (shader->unfinished_jobs.get() > 0) {
			compiling = true;
			continue;
		}
		shader->state = AtomShader::READY;
		for (AtomShader::Job &job : shader->jobs) {
			if (!job.error.is_empty()) {
				shader->state = AtomShader::FAILED;
				ERR_PRINT("Atom cannot compile a shader (" + job.shader + "): " + job.error);
				break;
			}
			if (!job.fragment) {
				shader->passes.push_back(AtomShader::Pass());
				shader->passes[shader->passes.size() - 1].name = job.shader;
			}
			AtomShader::Pass &pass = shader->passes[shader->passes.size() - 1];
			(job.fragment ? pass.fragment : pass.vertex) = job.result;
		}
		shader->jobs.clear();
		changed = true;
	}
	return changed;
}

AtomShaders::~AtomShaders() {
	stopping.set();
	queued.post(MAX(threads.size(), 1u));
	for (Thread *thread : threads) {
		thread->wait_to_finish();
		memdelete(thread);
	}
	for (KeyValue<String, AtomShader *> &E : shaders) {
		memdelete(E.value);
	}
}
