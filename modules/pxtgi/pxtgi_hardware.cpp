#include "pxtgi_hardware.h"

#include "modules/modules_enabled.gen.h" // For atom, which translates the shaders.

#if !defined(D3D12_ENABLED) || !defined(MODULE_ATOM_ENABLED) || !defined(FORWARD_RD_ENABLED)

struct PXTGIHardware::Data {};

bool PXTGIHardware::is_supported(RenderingDevice *p_device) {
	return false;
}
void PXTGIHardware::compile_shader(int p_pass, const String &p_name, const String &p_glsl) {
}
bool PXTGIHardware::has_shader(int p_pass) {
	return false;
}
void PXTGIHardware::set_shapes(const Vector<float> &p_bounds, uint64_t p_version) {
}
bool PXTGIHardware::dispatch(int p_pass, const Vector<RD::Uniform> &p_uniforms, const Vector<int> &p_writable_buffers, RID p_nearest_sampler, const Size2i &p_size, const void *p_push, uint32_t p_push_size) {
	return false;
}
PXTGIHardware::PXTGIHardware(RenderingDevice *p_device) {
}
PXTGIHardware::~PXTGIHardware() {
}

#else

#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/os/mutex.h"
#include "core/os/os.h"
#include "core/os/semaphore.h"
#include "core/os/thread.h"
#include "core/templates/safe_refcount.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "drivers/d3d12/rendering_device_driver_d3d12.h"
#include "modules/atom/renderer/atom_shader_translator.h"

#include <memory>

using Microsoft::WRL::ComPtr;

namespace {

constexpr uint32_t PUSH_CONSTANTS = 4;
constexpr uint32_t DESCRIPTOR_COUNT = 1024; // far more than the textures of all frames that can be in flight
constexpr uint64_t FRAMES_KEPT = 8; // a replaced buffer is freed after this many frames, when no frame uses it anymore
constexpr int UPLOAD_SLOTS = FRAMES_KEPT;
constexpr float BOUNDS_MARGIN = 0.001f; // a flat shape keeps some thickness

struct Pipeline {
	ComPtr<ID3D12RootSignature> root;
	ComPtr<ID3D12PipelineState> state;
};

struct UploadBuffer {
	ComPtr<ID3D12Resource> buffer;
	uint64_t size = 0;
	uint8_t *mapped = nullptr;
};

struct OldBuffer {
	ComPtr<ID3D12Resource> buffer;
	uint64_t frame = 0;
};

struct TextureBinding {
	RDD::TextureID texture;
	bool writable = false;
	uint32_t descriptor = 0;
};

// Everything that the commands of one pass need. The callback runs later, when Godot records the frame.
struct Job {
	ComPtr<ID3D12DescriptorHeap> heap;
	Pipeline pipeline;
	LocalVector<TextureBinding> textures;
	LocalVector<D3D12_GPU_VIRTUAL_ADDRESS> buffers; // per root parameter; the types are in buffer_types
	LocalVector<D3D12_ROOT_PARAMETER_TYPE> buffer_types;
	uint32_t push[PUSH_CONSTANTS] = {};
	uint32_t push_count = 0;
	uint32_t first_descriptor = 0;
	Size2i groups;
	ID3D12Device *device = nullptr;
	// Set when the shapes changed.
	bool build = false;
	D3D12_RAYTRACING_GEOMETRY_DESC geometry = {};
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC shapes = {};
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC scene = {};
	ComPtr<ID3D12Resource> kept[4];
};

// Godot's own path to Direct3D 12 can't translate ray queries, so: GLSL to SPIR-V to HLSL to machine code.
Vector<uint8_t> compile(RenderingDevice *p_rd, const String &p_glsl, String &r_error) {
	const String folder = OS::get_singleton()->get_user_data_dir().path_join("shader_cache/pxtgi");
	const String path = folder.path_join(("cs_6_5 1 " + p_glsl).sha256_text() + ".dxil");
	Vector<uint8_t> code = FileAccess::exists(path) ? FileAccess::get_file_as_bytes(path) : Vector<uint8_t>();
	if (code.size() > 4 && memcmp(code.ptr(), "DXBC", 4) == 0) {
		return code;
	}
	code.clear();
	const Vector<uint8_t> spirv = p_rd->shader_compile_spirv_from_source(RD::SHADER_STAGE_COMPUTE, p_glsl, RD::SHADER_LANGUAGE_GLSL, &r_error);
	if (spirv.is_empty()) {
		return code;
	}
	String hlsl;
	HashSet<String> flat_varyings;
	if (!atom_spirv_to_hlsl(spirv, hlsl, flat_varyings, r_error, 65)) {
		return code;
	}
	DirAccess::make_dir_recursive_absolute(folder);
	// Named after the process, as another one can be compiling the same shader.
	const String temporary = path + "." + itos(OS::get_singleton()->get_process_id());
	const String source = temporary + ".hlsl";
	const String compiled = temporary + ".tmp";
	{
		const Ref<FileAccess> file = FileAccess::open(source, FileAccess::WRITE);
		if (file.is_null()) {
			r_error = "cannot write " + source;
			return code;
		}
		file->store_string(hlsl);
	}
	const String compiler = OS::get_singleton()->get_executable_path().get_base_dir().path_join("atom/compiler/dxc.exe");
	const List<String> arguments = { "-T", "cs_6_5", "-E", "main", "-O3", "-Fo", compiled, source };
	String output;
	int exit_code = 0;
	if (OS::get_singleton()->execute(compiler, arguments, &output, &exit_code, true) != OK) {
		r_error = "cannot run " + compiler;
	} else if (exit_code != 0) {
		r_error = output;
	} else {
		code = FileAccess::get_file_as_bytes(compiled);
		if (code.is_empty()) {
			r_error = "the compiler made nothing";
		}
	}
	DirAccess::remove_absolute(source);
	// If this fails, the next run only has to compile again.
	if (!code.is_empty() && DirAccess::rename_absolute(compiled, path) == OK) {
		return code;
	}
	if (FileAccess::exists(compiled)) {
		DirAccess::remove_absolute(compiled);
	}
	return code;
}

void uav_barrier(ID3D12GraphicsCommandList4 *p_list) {
	D3D12_RESOURCE_BARRIER barrier = {};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
	p_list->ResourceBarrier(1, &barrier);
}

void record(RenderingDeviceDriver *p_driver, RDD::CommandBufferID p_command_buffer, void *p_job) {
	const std::unique_ptr<Job, void (*)(Job *)> job(static_cast<Job *>(p_job), [](Job *p) { memdelete(p); });
	RenderingDeviceDriverD3D12 *driver = static_cast<RenderingDeviceDriverD3D12 *>(p_driver);
	ComPtr<ID3D12GraphicsCommandList4> list;
	if (FAILED(driver->command_buffer_use_native(p_command_buffer)->QueryInterface(IID_PPV_ARGS(&list)))) {
		ERR_FAIL_MSG("PXTGI: the command list has no ray tracing.");
	}
	if (job->build) {
		job->shapes.Inputs.pGeometryDescs = &job->geometry;
		uav_barrier(list.Get()); // passes of the last frame may still read the old one
		list->BuildRaytracingAccelerationStructure(&job->shapes, 0, nullptr);
		uav_barrier(list.Get());
		list->BuildRaytracingAccelerationStructure(&job->scene, 0, nullptr);
		uav_barrier(list.Get());
	}

	const uint32_t step = job->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE cpu = job->heap->GetCPUDescriptorHandleForHeapStart();
	cpu.ptr += SIZE_T(job->first_descriptor) * step;
	for (const TextureBinding &binding : job->textures) {
		const RenderingDeviceDriverD3D12::NativeTexture texture = driver->texture_get_native(binding.texture);
		D3D12_CPU_DESCRIPTOR_HANDLE target = cpu;
		target.ptr += SIZE_T(binding.descriptor) * step;
		if (binding.writable) {
			job->device->CreateUnorderedAccessView(texture.resource, nullptr, &texture.uav, target);
		} else {
			job->device->CreateShaderResourceView(texture.resource, &texture.srv, target);
		}
	}

	ID3D12DescriptorHeap *heap = job->heap.Get();
	list->SetDescriptorHeaps(1, &heap);
	list->SetComputeRootSignature(job->pipeline.root.Get());
	list->SetPipelineState(job->pipeline.state.Get());
	list->SetComputeRoot32BitConstants(0, PUSH_CONSTANTS, job->push, 0);
	D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap->GetGPUDescriptorHandleForHeapStart();
	gpu.ptr += UINT64(job->first_descriptor) * step;
	list->SetComputeRootDescriptorTable(1, gpu);
	for (uint32_t i = 0; i < job->buffers.size(); i++) {
		switch (job->buffer_types[i]) {
			case D3D12_ROOT_PARAMETER_TYPE_CBV:
				list->SetComputeRootConstantBufferView(2 + i, job->buffers[i]);
				break;
			case D3D12_ROOT_PARAMETER_TYPE_UAV:
				list->SetComputeRootUnorderedAccessView(2 + i, job->buffers[i]);
				break;
			default:
				list->SetComputeRootShaderResourceView(2 + i, job->buffers[i]);
				break;
		}
	}
	list->Dispatch(job->groups.x, job->groups.y, 1);
}

} // namespace

struct PXTGIHardware::Data {
	struct CompileJob {
		int pass = 0;
		String name;
		String glsl;
		// Set for the second step, which needs the first use of the pass for its root signature.
		Pipeline pipeline;
		Vector<uint8_t> code;
	};
	struct CompiledShader {
		int pass = 0;
		Vector<uint8_t> code;
	};
	Thread compile_thread;
	Semaphore compile_wanted;
	SafeFlag stopping;
	Mutex compile_mutex; // for the three lists
	List<CompileJob> compile_jobs;
	LocalVector<CompiledShader> compiled;
	HashMap<int, Pipeline> compiled_pipelines;

	static void compile_loop(void *p_data) {
		Data *data = static_cast<Data *>(p_data);
		while (true) {
			data->compile_wanted.wait();
			if (data->stopping.is_set()) {
				return;
			}
			CompileJob job;
			{
				MutexLock lock(data->compile_mutex);
				job = data->compile_jobs.front()->get();
				data->compile_jobs.pop_front();
			}
			if (job.pipeline.root) {
				// Takes seconds when the graphics driver has never seen it.
				D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
				state.pRootSignature = job.pipeline.root.Get();
				state.CS = { job.code.ptr(), (SIZE_T)job.code.size() };
				const HRESULT result = data->device->CreateComputePipelineState(&state, IID_PPV_ARGS(&job.pipeline.state));
				if (FAILED(result)) {
					ERR_PRINT(vformat("PXTGI: no pipeline for hardware ray tracing (0x%08ux).", uint64_t(uint32_t(result))));
					continue;
				}
				MutexLock lock(data->compile_mutex);
				data->compiled_pipelines[job.pass] = job.pipeline;
				continue;
			}
			String error;
			const Vector<uint8_t> code = compile(data->rd, job.glsl, error);
			if (code.is_empty()) {
				WARN_PRINT(vformat("PXTGI: the %s pass runs without ray tracing hardware, as its shader can't be compiled: %s", job.name, error));
				continue;
			}
			MutexLock lock(data->compile_mutex);
			data->compiled.push_back({ job.pass, code });
		}
	}

	~Data() {
		if (compile_thread.is_started()) {
			stopping.set();
			compile_wanted.post();
			compile_thread.wait_to_finish();
		}
	}

	RenderingDevice *rd = nullptr;
	ComPtr<ID3D12Device5> device;
	ComPtr<ID3D12DescriptorHeap> heap;
	uint32_t next_descriptor = 0;
	HashMap<int, Vector<uint8_t>> shaders;
	HashMap<int, Pipeline> pipelines;

	ComPtr<ID3D12Resource> shapes; // the shapes' bounds
	ComPtr<ID3D12Resource> scene; // the one instance of them that a ray query needs
	ComPtr<ID3D12Resource> scratch;
	uint64_t shapes_size = 0;
	uint64_t scene_size = 0;
	uint64_t scratch_size = 0;
	UploadBuffer uploads[UPLOAD_SLOTS];
	int next_upload = 0;
	LocalVector<OldBuffer> old_buffers;

	Vector<float> bounds;
	uint64_t version = UINT64_MAX;
	bool changed = false;

	ComPtr<ID3D12Resource> create_buffer(uint64_t p_size, D3D12_HEAP_TYPE p_heap, D3D12_RESOURCE_FLAGS p_flags, D3D12_RESOURCE_STATES p_state) {
		D3D12_HEAP_PROPERTIES heap_properties = {};
		heap_properties.Type = p_heap;
		D3D12_RESOURCE_DESC desc = {};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = p_size;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		desc.Flags = p_flags;
		ComPtr<ID3D12Resource> buffer;
		const HRESULT result = device->CreateCommittedResource(&heap_properties, D3D12_HEAP_FLAG_NONE, &desc, p_state, nullptr, IID_PPV_ARGS(&buffer));
		ERR_FAIL_COND_V_MSG(FAILED(result), nullptr, vformat("PXTGI: no memory for ray tracing (0x%08ux).", uint64_t(uint32_t(result))));
		return buffer;
	}

	void retire(ComPtr<ID3D12Resource> &r_buffer) {
		if (r_buffer) {
			old_buffers.push_back({ r_buffer, rd->get_frames_drawn() });
			r_buffer.Reset();
		}
	}

	void free_old() {
		const uint64_t now = rd->get_frames_drawn();
		for (uint32_t i = 0; i < old_buffers.size();) {
			if (now > old_buffers[i].frame + FRAMES_KEPT) {
				old_buffers.remove_at_unordered(i);
			} else {
				i++;
			}
		}
	}

	bool grow(ComPtr<ID3D12Resource> &r_buffer, uint64_t &r_size, uint64_t p_needed, D3D12_RESOURCE_STATES p_state) {
		if (r_buffer && r_size >= p_needed) {
			return true;
		}
		retire(r_buffer);
		r_size = p_needed + p_needed / 2;
		r_buffer = create_buffer(r_size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, p_state);
		if (!r_buffer) {
			r_size = 0;
		}
		return r_buffer != nullptr;
	}

	// Prepares the commands that build the acceleration structure of the current shapes.
	bool prepare_build(Job &r_job) {
		const uint32_t count = bounds.size() / BOUNDS_FLOATS;
		const uint64_t bounds_size = uint64_t(count) * sizeof(D3D12_RAYTRACING_AABB);
		const uint64_t instance_offset = (bounds_size + D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT - 1) & ~uint64_t(D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT - 1);
		const uint64_t upload_size = instance_offset + sizeof(D3D12_RAYTRACING_INSTANCE_DESC);

		// The shapes change at most once per frame, so no frame in flight reads this slot anymore.
		UploadBuffer &upload = uploads[next_upload];
		next_upload = (next_upload + 1) % UPLOAD_SLOTS;
		if (upload.size < upload_size) {
			retire(upload.buffer);
			upload.size = 0;
			upload.mapped = nullptr;
			upload.buffer = create_buffer(upload_size * 2, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
			const D3D12_RANGE nothing_read = {};
			void *mapped = nullptr;
			if (!upload.buffer || FAILED(upload.buffer->Map(0, &nothing_read, &mapped))) {
				upload.buffer.Reset();
				return false;
			}
			upload.mapped = static_cast<uint8_t *>(mapped);
			upload.size = upload_size * 2;
		}
		D3D12_RAYTRACING_AABB *boxes = reinterpret_cast<D3D12_RAYTRACING_AABB *>(upload.mapped);
		const float *source = bounds.ptr();
		for (uint32_t i = 0; i < count; i++, source += BOUNDS_FLOATS) {
			boxes[i] = {
				source[0] - BOUNDS_MARGIN, source[1] - BOUNDS_MARGIN, source[2] - BOUNDS_MARGIN,
				source[3] + BOUNDS_MARGIN, source[4] + BOUNDS_MARGIN, source[5] + BOUNDS_MARGIN
			};
		}

		r_job.geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
		// Not opaque: the shader decides whether a ray hits the shape inside the box.
		r_job.geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION;
		r_job.geometry.AABBs.AABBCount = count;
		r_job.geometry.AABBs.AABBs = { upload.buffer->GetGPUVirtualAddress(), sizeof(D3D12_RAYTRACING_AABB) };
		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS &shape_inputs = r_job.shapes.Inputs;
		shape_inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
		shape_inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
		shape_inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
		shape_inputs.NumDescs = 1;
		shape_inputs.pGeometryDescs = &r_job.geometry;
		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO shape_sizes = {};
		device->GetRaytracingAccelerationStructurePrebuildInfo(&shape_inputs, &shape_sizes);
		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS &scene_inputs = r_job.scene.Inputs;
		scene_inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
		scene_inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
		scene_inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
		scene_inputs.NumDescs = 1;
		scene_inputs.InstanceDescs = upload.buffer->GetGPUVirtualAddress() + instance_offset;
		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO scene_sizes = {};
		device->GetRaytracingAccelerationStructurePrebuildInfo(&scene_inputs, &scene_sizes);

		if (!grow(shapes, shapes_size, shape_sizes.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE) ||
				!grow(scene, scene_size, scene_sizes.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE) ||
				!grow(scratch, scratch_size, MAX(shape_sizes.ScratchDataSizeInBytes, scene_sizes.ScratchDataSizeInBytes), D3D12_RESOURCE_STATE_COMMON)) {
			return false;
		}
		D3D12_RAYTRACING_INSTANCE_DESC instance = {};
		instance.Transform[0][0] = instance.Transform[1][1] = instance.Transform[2][2] = 1.0f;
		instance.InstanceMask = 0xff;
		instance.AccelerationStructure = shapes->GetGPUVirtualAddress();
		memcpy(upload.mapped + instance_offset, &instance, sizeof(instance));

		r_job.shapes.DestAccelerationStructureData = shapes->GetGPUVirtualAddress();
		r_job.shapes.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
		r_job.scene.DestAccelerationStructureData = scene->GetGPUVirtualAddress();
		r_job.scene.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
		r_job.kept[0] = shapes;
		r_job.kept[1] = scene;
		r_job.kept[2] = scratch;
		r_job.kept[3] = upload.buffer;
		r_job.build = true;
		return true;
	}

	// Nothing until it is compiled.
	const Pipeline *get_pipeline(int p_pass, const Vector<RD::Uniform> &p_uniforms, const Vector<int> &p_writable_buffers, RID p_nearest_sampler) {
		if (const Pipeline *found = pipelines.getptr(p_pass)) {
			if (!found->state) {
				MutexLock lock(compile_mutex);
				const Pipeline *made = compiled_pipelines.getptr(p_pass);
				if (!made) {
					return nullptr;
				}
				pipelines[p_pass] = *made;
				print_verbose(vformat("PXTGI: pass %d uses ray tracing hardware, %d ms after the start.", p_pass, OS::get_singleton()->get_ticks_msec()));
			}
			return found;
		}
		Pipeline &pipeline = pipelines[p_pass]; // stays empty if it fails, so it is not tried every frame
		LocalVector<D3D12_DESCRIPTOR_RANGE> ranges;
		LocalVector<D3D12_STATIC_SAMPLER_DESC> samplers;
		LocalVector<D3D12_ROOT_PARAMETER> parameters;
		parameters.resize(2);
		parameters[0] = {};
		parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		parameters[0].Constants = { 0, 0, PUSH_CONSTANTS };
		const auto add_buffer = [&parameters](D3D12_ROOT_PARAMETER_TYPE p_type, int p_binding) {
			D3D12_ROOT_PARAMETER parameter = {};
			parameter.ParameterType = p_type;
			parameter.Descriptor.ShaderRegister = p_binding;
			parameters.push_back(parameter);
		};
		for (const RD::Uniform &uniform : p_uniforms) {
			switch (uniform.uniform_type) {
				case RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE: {
					ranges.push_back({ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, (UINT)uniform.binding, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND });
					D3D12_STATIC_SAMPLER_DESC sampler = {};
					sampler.Filter = uniform.get_id(0) == p_nearest_sampler ? D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
					sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
					sampler.MaxLOD = D3D12_FLOAT32_MAX;
					sampler.ShaderRegister = uniform.binding;
					samplers.push_back(sampler);
				} break;
				case RD::UNIFORM_TYPE_IMAGE: {
					ranges.push_back({ D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, (UINT)uniform.binding, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND });
				} break;
				case RD::UNIFORM_TYPE_STORAGE_BUFFER: {
					add_buffer(p_writable_buffers.has(uniform.binding) ? D3D12_ROOT_PARAMETER_TYPE_UAV : D3D12_ROOT_PARAMETER_TYPE_SRV, uniform.binding);
				} break;
				case RD::UNIFORM_TYPE_UNIFORM_BUFFER: {
					add_buffer(D3D12_ROOT_PARAMETER_TYPE_CBV, uniform.binding);
				} break;
				default:
					ERR_FAIL_V_MSG(nullptr, "PXTGI: a kind of uniform that the hardware passes don't have.");
			}
		}
		add_buffer(D3D12_ROOT_PARAMETER_TYPE_SRV, SHAPES_BINDING);
		parameters[1] = {};
		parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameters[1].DescriptorTable = { ranges.size(), ranges.ptr() };

		D3D12_ROOT_SIGNATURE_DESC desc = {};
		desc.NumParameters = parameters.size();
		desc.pParameters = parameters.ptr();
		desc.NumStaticSamplers = samplers.size();
		desc.pStaticSamplers = samplers.ptr();
		ComPtr<ID3DBlob> blob;
		ComPtr<ID3DBlob> error;
		if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error))) {
			ERR_FAIL_V_MSG(nullptr, "PXTGI: " + String(error ? static_cast<const char *>(error->GetBufferPointer()) : "no root signature"));
		}
		ERR_FAIL_COND_V(FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&pipeline.root))), nullptr);
		CompileJob job;
		job.pass = p_pass;
		job.pipeline = pipeline;
		job.code = shaders[p_pass];
		{
			MutexLock lock(compile_mutex);
			compile_jobs.push_back(job);
		}
		compile_wanted.post();
		return nullptr;
	}
};

bool PXTGIHardware::is_supported(RenderingDevice *p_device) {
	if (OS::get_singleton()->get_current_rendering_driver_name() != "d3d12") {
		return false;
	}
	ID3D12Device *device = reinterpret_cast<ID3D12Device *>(p_device->get_driver_resource(RD::DRIVER_RESOURCE_LOGICAL_DEVICE));
	ComPtr<ID3D12Device5> device5;
	D3D12_FEATURE_DATA_D3D12_OPTIONS5 options = {};
	D3D12_FEATURE_DATA_SHADER_MODEL model = { D3D_SHADER_MODEL_6_5 };
	return device && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device5))) &&
			SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options, sizeof(options))) && options.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1 &&
			SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) && model.HighestShaderModel >= D3D_SHADER_MODEL_6_5;
}

void PXTGIHardware::compile_shader(int p_pass, const String &p_name, const String &p_glsl) {
	{
		MutexLock lock(data->compile_mutex);
		data->compile_jobs.push_back({ p_pass, p_name, p_glsl });
	}
	data->compile_wanted.post();
	if (!data->compile_thread.is_started()) {
		Thread::Settings settings;
		settings.priority = Thread::PRIORITY_LOW;
		data->compile_thread.start(&Data::compile_loop, data, settings);
	}
}

bool PXTGIHardware::has_shader(int p_pass) {
	if (data->shaders.has(p_pass)) {
		return true;
	}
	MutexLock lock(data->compile_mutex);
	for (const Data::CompiledShader &shader : data->compiled) {
		data->shaders[shader.pass] = shader.code;
	}
	data->compiled.clear();
	return data->shaders.has(p_pass);
}

void PXTGIHardware::set_shapes(const Vector<float> &p_bounds, uint64_t p_version) {
	if (p_version != data->version) {
		data->bounds = p_bounds;
		data->version = p_version;
		data->changed = true;
	}
}

bool PXTGIHardware::dispatch(int p_pass, const Vector<RD::Uniform> &p_uniforms, const Vector<int> &p_writable_buffers, RID p_nearest_sampler, const Size2i &p_size, const void *p_push, uint32_t p_push_size) {
	ERR_FAIL_COND_V(p_push_size > PUSH_CONSTANTS * sizeof(uint32_t), false);
	if (!data->heap || data->bounds.is_empty() || !data->shaders.has(p_pass)) {
		return false;
	}
	data->free_old();
	const Pipeline *pipeline = data->get_pipeline(p_pass, p_uniforms, p_writable_buffers, p_nearest_sampler);
	if (!pipeline) {
		return false;
	}
	std::unique_ptr<Job, void (*)(Job *)> job(memnew(Job), [](Job *p) { memdelete(p); });
	if (data->changed && !data->prepare_build(*job)) {
		return false;
	}

	RenderingDevice *rd = data->rd;
	LocalVector<RD::CallbackResource> resources;
	for (const RD::Uniform &uniform : p_uniforms) {
		switch (uniform.uniform_type) {
			case RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE:
			case RD::UNIFORM_TYPE_IMAGE: {
				const bool writable = uniform.uniform_type == RD::UNIFORM_TYPE_IMAGE;
				const RID texture = uniform.get_id(writable ? 0 : 1);
				const RDD::TextureID id = rd->texture_get_driver_id(texture);
				ERR_FAIL_COND_V(!id, false);
				job->textures.push_back({ id, writable, job->textures.size() });
				resources.push_back({ texture, RD::CALLBACK_RESOURCE_TYPE_TEXTURE, writable ? RD::CALLBACK_RESOURCE_USAGE_STORAGE_IMAGE_READ_WRITE : RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE });
			} break;
			default: {
				const RID buffer = uniform.get_id(0);
				ID3D12Resource *resource = reinterpret_cast<ID3D12Resource *>(rd->get_driver_resource(RD::DRIVER_RESOURCE_BUFFER, buffer));
				ERR_FAIL_NULL_V(resource, false);
				const bool constant = uniform.uniform_type == RD::UNIFORM_TYPE_UNIFORM_BUFFER;
				const bool writable = !constant && p_writable_buffers.has(uniform.binding);
				job->buffers.push_back(resource->GetGPUVirtualAddress());
				job->buffer_types.push_back(constant ? D3D12_ROOT_PARAMETER_TYPE_CBV : (writable ? D3D12_ROOT_PARAMETER_TYPE_UAV : D3D12_ROOT_PARAMETER_TYPE_SRV));
				resources.push_back({ buffer, RD::CALLBACK_RESOURCE_TYPE_BUFFER, constant ? RD::CALLBACK_RESOURCE_USAGE_UNIFORM_BUFFER_READ : (writable ? RD::CALLBACK_RESOURCE_USAGE_STORAGE_BUFFER_READ_WRITE : RD::CALLBACK_RESOURCE_USAGE_STORAGE_BUFFER_READ) });
			} break;
		}
	}
	job->buffers.push_back(data->scene->GetGPUVirtualAddress());
	job->buffer_types.push_back(D3D12_ROOT_PARAMETER_TYPE_SRV);

	if (data->next_descriptor + job->textures.size() > DESCRIPTOR_COUNT) {
		data->next_descriptor = 0;
	}
	job->first_descriptor = data->next_descriptor;
	data->next_descriptor += job->textures.size();
	job->heap = data->heap;
	job->pipeline = *pipeline;
	job->device = data->device.Get();
	job->groups = Size2i((p_size.x + 7) / 8, (p_size.y + 7) / 8);
	if (p_push_size > 0) {
		memcpy(job->push, p_push, p_push_size);
	}
	if (rd->driver_callback_add(&record, job.get(), resources) != OK) {
		return false;
	}
	job.release(); // the callback deletes it
	data->changed = false;
	return true;
}

PXTGIHardware::PXTGIHardware(RenderingDevice *p_device) {
	data = memnew(Data);
	data->rd = p_device;
	ID3D12Device *device = reinterpret_cast<ID3D12Device *>(p_device->get_driver_resource(RD::DRIVER_RESOURCE_LOGICAL_DEVICE));
	ERR_FAIL_NULL(device);
	ERR_FAIL_COND(FAILED(device->QueryInterface(IID_PPV_ARGS(&data->device))));
	D3D12_DESCRIPTOR_HEAP_DESC desc = {};
	desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	desc.NumDescriptors = DESCRIPTOR_COUNT;
	desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	ERR_FAIL_COND(FAILED(data->device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&data->heap))));
}

PXTGIHardware::~PXTGIHardware() {
	memdelete(data);
}

#endif // D3D12_ENABLED && MODULE_ATOM_ENABLED && FORWARD_RD_ENABLED
