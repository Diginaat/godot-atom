/**************************************************************************/
/*  atom_bridge.cpp                                                       */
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

#include "atom_bridge.h"

#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/os/os.h"
#include "core/os/semaphore.h"
#include "core/os/thread.h"
#include "servers/rendering/rendering_device.h"

#ifdef ATOM_ENABLED

#include "speed_atom_scene.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include "atom_gpu_timeline.h"

using Microsoft::WRL::ComPtr;

extern "C" void *speed_atom_find_function(const char *p_name);

static constexpr uint32_t RING_DEPTH = SPEED_ATOM_PROBE_MAX_SLOTS;
static constexpr int MIN_SIZE = 64;
static constexpr int MAX_SIZE = 3840;
static constexpr DWORD GPU_IDLE_TIMEOUT_MS = 5000;

// With rendering/atom/render_thread a thread renders Atom's frame while Godot works on its own. The GPU waits for it, so that
// changes nothing but the speed. Atom is never entered by two threads at once: everything else waits for this thread to
// become idle first.
struct AtomBridgeData {
	void *instance = nullptr;
	ComPtr<ID3D12Device> device;
	ComPtr<ID3D12CommandQueue> queue;
	SpeedAtomLuid luid = {};
	decltype(&speed_atom_scene_use_device) use_device = nullptr;
	AtomGpuTimeline timeline;
	AtomGpuTimeline light_timeline;
	HashMap<RID, ComPtr<ID3D12Resource>> opened_textures; // Godot does not keep the resources alive.
	ComPtr<ID3D12Fence> texture_fence; // Reaches the next value when the GPU has drawn to these textures.
	uint64_t texture_fence_value = 0;
	uint64_t textures_written_frame = 0;
	bool textures_written = false; // Atom does not know it yet.

	decltype(&speed_atom_probe_create_ex) create = nullptr;
	decltype(&speed_atom_probe_destroy) destroy = nullptr;
	decltype(&speed_atom_probe_viewport_create) viewport_create = nullptr;
	decltype(&speed_atom_probe_viewport_destroy) viewport_destroy = nullptr;
	decltype(&speed_atom_probe_viewport_set_camera) viewport_set_camera = nullptr;
	decltype(&speed_atom_probe_viewport_request_frame) viewport_request_frame = nullptr;
	decltype(&speed_atom_probe_viewport_acquire_ready) viewport_acquire_ready = nullptr;
	decltype(&speed_atom_probe_viewport_recycle) viewport_recycle = nullptr;
	decltype(&speed_atom_probe_viewport_stats) viewport_stats = nullptr;
	decltype(&speed_atom_scene_viewport_set_antialiasing) viewport_set_antialiasing = nullptr;
	decltype(&speed_atom_scene_viewport_set_transparent) viewport_set_transparent = nullptr;
	decltype(&speed_atom_scene_viewport_set_projection) viewport_set_projection = nullptr;
	decltype(&speed_atom_scene_viewport_set_layers) viewport_set_layers = nullptr;
	decltype(&speed_atom_scene_viewport_share_depth) viewport_share_depth = nullptr;
	decltype(&speed_atom_scene_viewport_share_light) viewport_share_light = nullptr;
	decltype(&speed_atom_scene_viewport_use_light) viewport_use_light = nullptr;
	decltype(&speed_atom_scene_viewport_share_effect) viewport_share_effect = nullptr;
	decltype(&speed_atom_scene_viewport_use_effects) viewport_use_effects = nullptr;
	decltype(&speed_atom_scene_viewport_effect_values) viewport_effect_values = nullptr;
	decltype(&speed_atom_scene_viewport_reserve_frame) viewport_reserve_frame = nullptr;
	HashMap<void *, uint32_t> msaa_samples; // Of every viewport.
	ComPtr<IDXGIAdapter3> adapter;

	// For indirect light, see AtomLightImages::device.
	RenderingDevice *light_device = nullptr;
	bool light_device_failed = false;
	ComPtr<ID3D12CommandQueue> light_queue;
	ComPtr<ID3D12Fence> main_fence; // What Godot's queue has done.
	uint64_t main_fence_value = 0;
	bool light_waits = false; // For the rest of Godot's frame, which is only submitted later.

	// Godot's previous frame is submitted: the light can start after it.
	void start_light() {
		if (light_waits) {
			light_waits = false;
			if (FAILED(queue->Signal(main_fence.Get(), main_fence_value))) {
				main_fence->Signal(main_fence_value);
			}
		}
	}

	bool start_light_device() {
		if (light_device || light_device_failed) {
			return light_device != nullptr;
		}
		light_device_failed = true;
		if (!GLOBAL_GET("rendering/atom/indirect_light_on_compute_queue") || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&main_fence)))) {
			return false;
		}
		light_device = RenderingDevice::get_singleton()->create_compute_queue_device();
		if (!light_device) {
			return false;
		}
		light_queue = reinterpret_cast<ID3D12CommandQueue *>(light_device->get_driver_resource(RenderingDevice::DRIVER_RESOURCE_COMMAND_QUEUE));
		light_device_failed = !light_queue;
		return !light_device_failed;
	}

	Thread thread;
	Semaphore job_posted;
	Semaphore job_done;
	bool job_running = false;
	bool exit_thread = false;
	void *job_viewport = nullptr;
	SpeedAtomStatus *job_status = nullptr;

	static void _thread_function(void *p_data) {
		AtomBridgeData *data = static_cast<AtomBridgeData *>(p_data);
		while (true) {
			data->job_posted.wait();
			if (data->exit_thread) {
				return;
			}
			*data->job_status = data->viewport_request_frame(data->instance, data->job_viewport);
			data->job_done.post();
		}
	}

	void start_frame(void *p_viewport, SpeedAtomStatus *r_status) {
		wait_idle();
		job_viewport = p_viewport;
		job_status = r_status;
		job_running = true;
		job_posted.post();
	}

	void wait_idle() {
		if (job_running) {
			job_done.wait();
			job_running = false;
		}
	}

	template <typename T>
	bool load_symbol(T &r_function, const char *p_name) {
		r_function = reinterpret_cast<T>(speed_atom_find_function(p_name));
		return r_function != nullptr;
	}

	// Blocks until the work submitted to Godot's queue so far has finished.
	bool wait_for_queue() {
		return wait_for_queue(queue.Get());
	}

	bool wait_for_queue(ID3D12CommandQueue *p_queue) {
		start_light();
		ComPtr<ID3D12Fence> fence;
		if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
			return false;
		}
		HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (!event) {
			return false;
		}
		const bool idle = SUCCEEDED(p_queue->Signal(fence.Get(), 1)) &&
				SUCCEEDED(fence->SetEventOnCompletion(1, event)) &&
				WaitForSingleObject(event, GPU_IDLE_TIMEOUT_MS) == WAIT_OBJECT_0;
		CloseHandle(event);
		return idle;
	}

	~AtomBridgeData() {
		wait_idle();
		if (thread.is_started()) {
			exit_thread = true;
			job_posted.post();
			thread.wait_to_finish();
		}
		if (light_device) {
			wait_for_queue(light_queue.Get()); // Also starts light that still waits.
			if (AtomLightProvider::singleton.release_device) {
				AtomLightProvider::singleton.release_device(light_device);
			}
			light_queue.Reset();
			memdelete(light_device);
		}
		if (instance) {
			destroy(instance);
		}
	}
};

// One of Atom's pauses, see SpeedAtomSceneEffectImage.
struct AtomEffectState {
	bool requested = false;
	RID color; // Null if it could not be shared.
	ComPtr<ID3D12Fence> reached;
	ComPtr<ID3D12Fence> done;
	uint64_t value = 0; // Atom waits until done has this value. 0 for no pause.
};

struct AtomViewportState {
	void *viewport = nullptr;
	Size2i size;
	uint32_t slot_count = 0;
	ComPtr<ID3D12Resource> resources[RING_DEPTH];
	RID textures[RING_DEPTH];
	ComPtr<ID3D12Resource> depth_resources[RING_DEPTH];
	RID depth_textures[RING_DEPTH];
	bool depth_requested = false;
	bool light_requested = false;
	bool light_has_frame = false; // since the last begin_light()
	bool light_written = false; // for the next frame
	RID light_array;
	AtomLightImages light;
	ComPtr<ID3D12Fence> light_fence; // Signaled when the light is written on the compute queue.
	uint64_t light_fence_value = 0;
	bool light_is_beside = false; // Atom's next frame has to wait for that value.
	int blurred_slot = 0;
	// The same images on the device of the compute queue.
	RID queue_depths[RING_DEPTH];
	RID queue_light_array;
	AtomLightImages queue_light;
	bool queue_light_opened = false;
	// Copies of the roughest level of the sky's radiance map. One is read while the other one is written.
	struct {
		ComPtr<ID3D12Resource> resource;
		RID main;
		RID queue;
	} skies[2];
	Size2i sky_size;
	int current_sky = -1; // The last one that was written.
	uint64_t current_sky_frame = 0;
	RID copied_radiance;
	uint32_t copied_radiance_version = 0;
	AtomEffectState effects[ATOM_EFFECT_COUNT];
	bool has_normals = false; // Of the new frame.
	bool has_light = false;
	bool has_new_frame = false; // Until finish().
	SpeedAtomFrame new_frame = {};
	uint64_t new_frame_number = 0;
	ComPtr<ID3D12Fence> ready_fence;
	ComPtr<ID3D12Fence> recycle_fence;
	uint64_t recycle_token = 0;
	int recycled_slot = -1; // Atom does not know it yet, as it was busy.
	int held_slot = -1; // The slot on screen. Atom may not write to it until it has been recycled.
	uint64_t held_since_frame = 0;
	bool frame_reserved = false; // The last frame was made in the background; its result is not checked yet.
	SpeedAtomStatus started_status = SPEED_ATOM_OK;
	uint64_t frames = 0;
	uint64_t render_usec = 0;
};

static SpeedAtomProbeCamera _to_atom_camera(const AtomCamera &p_camera) {
	// Atom's world is Z up: (x, y, z) in Godot is (x, -z, y) there.
	const auto store = [](const Vector3 &p_from, float *r_to) {
		r_to[0] = p_from.x;
		r_to[1] = -p_from.z;
		r_to[2] = p_from.y;
	};
	SpeedAtomProbeCamera camera = {};
	const Basis basis = p_camera.transform.basis.orthonormalized();
	store(p_camera.transform.origin, camera.position);
	store(-basis.get_column(Vector3::AXIS_Z), camera.forward);
	store(basis.get_column(Vector3::AXIS_Y), camera.up);
	camera.fov_y_deg = p_camera.fov_y_degrees;
	camera.near_z = p_camera.z_near;
	camera.far_z = p_camera.z_far;
	return camera;
}

static SpeedAtomStatus _set_camera(const AtomBridgeData &p_data, void *p_viewport, const AtomCamera &p_camera) {
	// Where the sides of the view are at a distance of 1, or everywhere for an orthogonal one.
	const Projection &projection = p_camera.projection;
	const auto get_side = [&](int p_axis, real_t p_edge) {
		return float((p_edge + (p_camera.orthogonal ? -projection.columns[3][p_axis] : projection.columns[2][p_axis])) / projection.columns[p_axis][p_axis]);
	};
	const float x[2] = { get_side(0, -1.0), get_side(0, 1.0) };
	const float y[2] = { get_side(1, -1.0), get_side(1, 1.0) };
	const float sides[4] = { MIN(x[0], x[1]), MAX(x[0], x[1]), MIN(y[0], y[1]), MAX(y[0], y[1]) };
	SpeedAtomStatus status = p_data.viewport_set_projection(p_data.instance, p_viewport, p_camera.orthogonal, sides);
	if (status == SPEED_ATOM_OK) {
		status = p_data.viewport_set_layers(p_data.instance, p_viewport, p_camera.visible_layers);
	}
	if (status == SPEED_ATOM_OK) {
		const SpeedAtomProbeCamera camera = _to_atom_camera(p_camera);
		status = p_data.viewport_set_camera(p_data.instance, p_viewport, &camera);
	}
	return status;
}

// Accepts res:// and user:// paths, absolute paths, and a leading %VARIABLE%.
static String _path_setting(const String &p_name) {
	String path = String(GLOBAL_GET(p_name)).strip_edges();
	if (path.begins_with("%")) {
		const int end = path.find_char('%', 1);
		if (end > 1) {
			path = OS::get_singleton()->get_environment(path.substr(1, end - 1)) + path.substr(end + 1);
		}
	}
	return path.is_empty() ? path : ProjectSettings::get_singleton()->globalize_path(path).replace_char('\\', '/');
}

Ref<AtomBridge> AtomBridge::create(const Size2i &p_viewport_size, const AtomCamera &p_camera) {
	if (OS::get_singleton()->get_current_rendering_driver_name() != "d3d12") {
		ERR_PRINT("The Atom renderer requires the d3d12 rendering driver.");
		return Ref<AtomBridge>();
	}

	// Atom's prepared shaders are next to the program. The graphics driver's version of them is kept for all projects together.
	const String data_dir = OS::get_singleton()->get_executable_path().get_base_dir().path_join("atom");
	if (!FileAccess::exists(data_dir.path_join("assetcatalog.xml"))) {
		ERR_PRINT(vformat("Atom's shaders were not found in '%s'. This folder belongs next to the Godot program.", data_dir));
		return Ref<AtomBridge>();
	}
	const String user_dir = OS::get_singleton()->get_cache_path().path_join("godot_atom");
	DirAccess::make_dir_recursive_absolute(user_dir);
	const CharString data_path = data_dir.utf8();
	const CharString user_path = user_dir.utf8();
	const CharString material_map = _path_setting("rendering/atom/material_map").utf8();
	const CharString model = String(GLOBAL_GET("rendering/atom/model")).utf8();
	const CharString material = String(GLOBAL_GET("rendering/atom/default_material")).utf8();

	Ref<AtomBridge> bridge;
	bridge.instantiate();
	bridge->data = memnew(AtomBridgeData);
	AtomBridgeData &data = *bridge->data;

	RenderingDevice *rd = RenderingDevice::get_singleton();
	data.device = reinterpret_cast<ID3D12Device *>(rd->get_driver_resource(RenderingDevice::DRIVER_RESOURCE_LOGICAL_DEVICE));
	data.queue = reinterpret_cast<ID3D12CommandQueue *>(rd->get_driver_resource(RenderingDevice::DRIVER_RESOURCE_COMMAND_QUEUE));
	if (!data.device || !data.queue) {
		ERR_PRINT("The Atom renderer could not access Godot's D3D12 device.");
		return Ref<AtomBridge>();
	}
	const LUID luid = data.device->GetAdapterLuid();
	data.luid.low = luid.LowPart;
	data.luid.high = luid.HighPart;
	ComPtr<IDXGIFactory4> factory;
	if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
		factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&data.adapter)); // Without it, the memory is never seen as low.
	}

	if (!data.load_symbol(data.use_device, "speed_atom_scene_use_device") ||
			!data.load_symbol(data.create, "speed_atom_probe_create_ex") ||
			!data.load_symbol(data.destroy, "speed_atom_probe_destroy") ||
			!data.load_symbol(data.viewport_create, "speed_atom_probe_viewport_create") ||
			!data.load_symbol(data.viewport_destroy, "speed_atom_probe_viewport_destroy") ||
			!data.load_symbol(data.viewport_set_camera, "speed_atom_probe_viewport_set_camera") ||
			!data.load_symbol(data.viewport_request_frame, "speed_atom_probe_viewport_request_frame") ||
			!data.load_symbol(data.viewport_acquire_ready, "speed_atom_probe_viewport_acquire_ready") ||
			!data.load_symbol(data.viewport_recycle, "speed_atom_probe_viewport_recycle") ||
			!data.load_symbol(data.viewport_stats, "speed_atom_probe_viewport_stats") ||
			!data.load_symbol(data.viewport_set_antialiasing, "speed_atom_scene_viewport_set_antialiasing") ||
			!data.load_symbol(data.viewport_set_transparent, "speed_atom_scene_viewport_set_transparent") ||
			!data.load_symbol(data.viewport_set_projection, "speed_atom_scene_viewport_set_projection") ||
			!data.load_symbol(data.viewport_set_layers, "speed_atom_scene_viewport_set_layers") ||
			!data.load_symbol(data.viewport_share_depth, "speed_atom_scene_viewport_share_depth") ||
			!data.load_symbol(data.viewport_share_light, "speed_atom_scene_viewport_share_light") ||
			!data.load_symbol(data.viewport_use_light, "speed_atom_scene_viewport_use_light") ||
			!data.load_symbol(data.viewport_share_effect, "speed_atom_scene_viewport_share_effect") ||
			!data.load_symbol(data.viewport_use_effects, "speed_atom_scene_viewport_use_effects") ||
			!data.load_symbol(data.viewport_effect_values, "speed_atom_scene_viewport_effect_values") ||
			!data.load_symbol(data.viewport_reserve_frame, "speed_atom_scene_viewport_reserve_frame")) {
		ERR_PRINT("Atom is missing functions.");
		return Ref<AtomBridge>();
	}

	SpeedAtomProbeMeshDesc mesh = {};
	mesh.model_asset_path = model.get_data();
	mesh.material_asset_path = material.length() ? material.get_data() : nullptr;
	mesh.material_map_path = material_map.length() ? material_map.get_data() : nullptr;

	const Vector3 sun_direction = GLOBAL_GET("rendering/atom/sun_direction");
	SpeedAtomProbeConfig config = {};
	config.struct_size = sizeof(config);
	config.abi_version = SPEED_ATOM_PROBE_ABI_VERSION;
	config.required_luid = data.luid;
	config.user_path = user_path.get_data();
	config.data_path = data_path.get_data();
	if (model.length()) {
		config.meshes = &mesh;
		config.mesh_count = 1;
	} else {
		config.flags = SPEED_ATOM_CONFIG_HOST_SCENE;
	}
	const bool use_thread = GLOBAL_GET("rendering/atom/render_thread");
	if (use_thread) {
		config.flags |= SPEED_ATOM_CONFIG_HOST_SYNCHRONIZED;
	}
	config.ring_depth = RING_DEPTH;
	config.width = CLAMP(p_viewport_size.width, MIN_SIZE, MAX_SIZE);
	config.height = CLAMP(p_viewport_size.height, MIN_SIZE, MAX_SIZE);
	config.camera = _to_atom_camera(p_camera);
	config.light_lux = GLOBAL_GET("rendering/atom/sun_illuminance");
	config.light_direction[0] = sun_direction.x;
	config.light_direction[1] = -sun_direction.z;
	config.light_direction[2] = sun_direction.y;

	const uint64_t start = OS::get_singleton()->get_ticks_msec();
	char error[SPEED_ATOM_PROBE_ERR_CAP] = {};
	// With two devices the GPU changes between two address spaces every frame, and never does work of both at the same time.
	data.use_device(data.device.Get());
	const SpeedAtomStatus status = data.create(&config, error, sizeof(error), &data.instance);
	data.use_device(nullptr);
	if (status != SPEED_ATOM_OK || !data.instance) {
		data.instance = nullptr;
		ERR_PRINT(vformat("Atom failed to start (status %d): %s", status, String::utf8(error)));
		return Ref<AtomBridge>();
	}
	if (use_thread) {
		data.thread.start(AtomBridgeData::_thread_function, &data);
	}
	print_line(vformat("Atom renderer started in %d ms.", OS::get_singleton()->get_ticks_msec() - start));
	return bridge;
}

void AtomBridge::wait_idle() {
	data->wait_idle();
}

bool AtomBridge::is_video_memory_low() const {
	constexpr double LOW = 0.8;
	DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
	return data->adapter && SUCCEEDED(data->adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)) && info.CurrentUsage > info.Budget * LOW;
}

void *AtomBridge::get_instance() const {
	return data->instance;
}

void *AtomBridge::get_symbol(const char *p_name) const {
	return speed_atom_find_function(p_name);
}

RID AtomBridge::open_texture(uint64_t p_handle, const Size2i &p_size, int p_layers, int p_mipmaps, uint32_t p_usage, RenderingDevice::DataFormat p_format) {
	ComPtr<ID3D12Resource> resource;
	ERR_FAIL_COND_V(FAILED(data->device->OpenSharedHandle(reinterpret_cast<HANDLE>(p_handle), IID_PPV_ARGS(&resource))), RID());
	const D3D12_RESOURCE_DESC desc = resource->GetDesc();
	bool format_ok = false;
	switch (p_format) {
		case RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT:
			format_ok = desc.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS || desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
			break;
		case RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM:
			format_ok = desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
			break;
		case RenderingDevice::DATA_FORMAT_R32_SFLOAT:
			format_ok = desc.Format == DXGI_FORMAT_R32_TYPELESS || desc.Format == DXGI_FORMAT_R32_FLOAT;
			break;
		case RenderingDevice::DATA_FORMAT_R32G32B32A32_SFLOAT:
			format_ok = desc.Format == DXGI_FORMAT_R32G32B32A32_TYPELESS || desc.Format == DXGI_FORMAT_R32G32B32A32_FLOAT;
			break;
		default:
			break;
	}
	ERR_FAIL_COND_V_MSG(desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !format_ok ||
					desc.Width != (UINT64)p_size.width || desc.Height != (UINT)p_size.height || desc.MipLevels != p_mipmaps || desc.DepthOrArraySize != p_layers ||
					!(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS),
			RID(), vformat("Atom shared a texture with an unexpected layout: format %d, %dx%d, %d mipmaps, %d layers, flags %x.",
						   (int)desc.Format, (int64_t)desc.Width, desc.Height, desc.MipLevels, desc.DepthOrArraySize, (int)desc.Flags));
	const RID texture = RenderingDevice::get_singleton()->texture_create_from_extension(p_layers > 1 ? RenderingDevice::TEXTURE_TYPE_2D_ARRAY : RenderingDevice::TEXTURE_TYPE_2D,
			p_format, RenderingDevice::TEXTURE_SAMPLES_1, RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT | p_usage,
			reinterpret_cast<uint64_t>(resource.Get()), p_size.width, p_size.height, 1, p_layers, p_mipmaps);
	if (texture.is_valid()) {
		data->opened_textures.insert(texture, resource);
	}
	return texture;
}

void AtomBridge::close_texture(RID p_texture, bool p_idle) {
	if (p_texture.is_valid()) {
		if (!p_idle) {
			data->wait_for_queue();
		}
		RenderingDevice::get_singleton()->free_rid(p_texture);
		data->opened_textures.erase(p_texture);
	}
}

void AtomBridge::textures_written(uint64_t p_frame) {
	data->textures_written = true;
	data->textures_written_frame = p_frame;
}

bool AtomBridge::publish_textures(uint64_t p_frame) {
	if (!data->textures_written || data->textures_written_frame == p_frame) {
		return true;
	}
	return _signal_textures();
}

bool AtomBridge::submit_textures() {
	RenderingDevice::get_singleton()->flush_main();
	return _signal_textures();
}

bool AtomBridge::_signal_textures() {
	data->textures_written = false;
	decltype(&speed_atom_scene_image_fence) image_fence = nullptr;
	decltype(&speed_atom_scene_images_written) images_written = nullptr;
	ERR_FAIL_COND_V(!data->load_symbol(image_fence, "speed_atom_scene_image_fence") || !data->load_symbol(images_written, "speed_atom_scene_images_written"), false);
	data->wait_idle();
	if (!data->texture_fence) {
		uint64_t handle = 0;
		ERR_FAIL_COND_V(image_fence(data->instance, &handle) != SPEED_ATOM_OK, false);
		ERR_FAIL_COND_V(FAILED(data->device->OpenSharedHandle(reinterpret_cast<HANDLE>(handle), IID_PPV_ARGS(&data->texture_fence))), false);
	}
	data->texture_fence_value++;
	ERR_FAIL_COND_V(FAILED(data->queue->Signal(data->texture_fence.Get(), data->texture_fence_value)), false);
	ERR_FAIL_COND_V(images_written(data->instance, data->texture_fence_value) != SPEED_ATOM_OK, false);
	return true;
}

AtomBridge::~AtomBridge() {
	if (data) {
		memdelete(data);
	}
}

bool AtomViewport::_create_state(const Size2i &p_size) {
	AtomBridgeData &data = *bridge->data;
	state = memnew(AtomViewportState);
	state->size = p_size;

	SpeedAtomRingDesc ring = {};
	ring.struct_size = sizeof(ring);
	ring.abi_version = SPEED_ATOM_PROBE_ABI_VERSION;
	char error[SPEED_ATOM_PROBE_ERR_CAP] = {};
	data.wait_idle();
	const SpeedAtomStatus status = data.viewport_create(data.instance, p_size.width, p_size.height, RING_DEPTH, &ring, error, sizeof(error), &state->viewport);
	if (status != SPEED_ATOM_OK || !state->viewport) {
		state->viewport = nullptr;
		ERR_FAIL_V_MSG(false, vformat("Atom could not create a %dx%d viewport (status %d): %s", p_size.width, p_size.height, status, String::utf8(error)));
	}
	ERR_FAIL_COND_V_MSG(ring.slot_count == 0 || ring.slot_count > RING_DEPTH || ring.adapter_luid.low != data.luid.low || ring.adapter_luid.high != data.luid.high,
			false, "Atom returned an invalid viewport description.");
	state->slot_count = ring.slot_count;

	// Atom owns the handles; only the opened objects belong to us.
	ERR_FAIL_COND_V(FAILED(data.device->OpenSharedHandle(reinterpret_cast<HANDLE>(ring.ready_fence_handle), IID_PPV_ARGS(&state->ready_fence))), false);
	ERR_FAIL_COND_V(FAILED(data.device->OpenSharedHandle(reinterpret_cast<HANDLE>(ring.recycle_fence_handle), IID_PPV_ARGS(&state->recycle_fence))), false);

	for (uint32_t i = 0; i < state->slot_count; i++) {
		ComPtr<ID3D12Resource> &resource = state->resources[i];
		ERR_FAIL_COND_V(FAILED(data.device->OpenSharedHandle(reinterpret_cast<HANDLE>(ring.slots[i].nt_handle), IID_PPV_ARGS(&resource))), false);
		const D3D12_RESOURCE_DESC desc = resource->GetDesc();
		ERR_FAIL_COND_V_MSG(desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Format != DXGI_FORMAT_R8G8B8A8_TYPELESS ||
						desc.Width != (UINT64)p_size.width || desc.Height != (UINT)p_size.height ||
						desc.MipLevels != 1 || desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1 ||
						!(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS),
				false, "Atom shared a texture with an unexpected layout.");
		state->textures[i] = RenderingDevice::get_singleton()->texture_create_from_extension(RenderingDevice::TEXTURE_TYPE_2D,
				RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM, RenderingDevice::TEXTURE_SAMPLES_1, RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT,
				reinterpret_cast<uint64_t>(resource.Get()), p_size.width, p_size.height, 1, 1);
		ERR_FAIL_COND_V(state->textures[i].is_null(), false);
	}
	return true;
}

void AtomViewport::_destroy_state() {
	if (!state) {
		return;
	}
	AtomBridgeData &data = *bridge->data;
	data.wait_idle();
	for (uint32_t i = 0; i < ATOM_EFFECT_COUNT; i++) {
		_release_effect(i);
	}
	bool idle = data.wait_for_queue();
	if (data.light_device) {
		idle = data.wait_for_queue(data.light_queue.Get()) && idle;
		for (const RID &texture : { state->queue_light.ambient, state->queue_light.reflection, state->queue_light.guide, state->queue_light.blurred,
					 state->queue_light_array, state->queue_light.normal_roughness, state->queue_light.color, state->skies[0].queue, state->skies[1].queue }) {
			if (texture.is_valid()) {
				data.light_device->free_rid(texture);
			}
		}
		for (const RID &texture : state->queue_depths) {
			if (texture.is_valid()) {
				data.light_device->free_rid(texture);
			}
		}
	}
	for (const RID &texture : { state->skies[0].main, state->skies[1].main }) {
		if (texture.is_valid()) {
			RenderingDevice::get_singleton()->free_rid(texture);
		}
	}
	for (const RID &texture : state->textures) {
		if (texture.is_valid()) {
			RenderingDevice::get_singleton()->free_rid(texture);
		}
	}
	for (const RID &texture : state->depth_textures) {
		if (texture.is_valid()) {
			RenderingDevice::get_singleton()->free_rid(texture);
		}
	}
	for (const RID &texture : { state->light.ambient, state->light.reflection, state->light.guide, state->light.blurred }) {
		if (texture.is_valid()) {
			RenderingDevice::get_singleton()->free_rid(texture);
		}
	}
	for (const RID &texture : { state->light_array, state->light.normal_roughness, state->light.color }) {
		bridge->close_texture(texture);
	}
	for (const AtomEffectState &effect : state->effects) {
		bridge->close_texture(effect.color);
	}
	if (state->viewport) {
		data.msaa_samples.erase(state->viewport);
		if (state->frames > 0) {
			SpeedAtomProbeStats stats = {};
			stats.struct_size = sizeof(stats);
			stats.abi_version = SPEED_ATOM_PROBE_ABI_VERSION;
			data.viewport_stats(data.instance, state->viewport, &stats);
			print_verbose(vformat("Atom viewport %dx%d: %d frames, %d skipped, %.2f ms CPU per frame, last error %d.",
					state->size.width, state->size.height, state->frames, stats.frames_skipped,
					double(state->render_usec) / state->frames / 1000.0, stats.last_error));
		}
		if (idle) {
			data.viewport_destroy(data.instance, state->viewport);
		} else {
			ERR_PRINT("The GPU did not become idle; the shared textures stay allocated until Atom shuts down.");
		}
	}
	memdelete(state);
	state = nullptr;
}

void AtomViewport::_share_depth() {
	AtomBridgeData &data = *bridge->data;
	state->depth_requested = true; // Also when it fails, so that it is not tried again in every frame.
	uint64_t handles[SPEED_ATOM_PROBE_MAX_SLOTS] = {};
	const SpeedAtomStatus status = data.viewport_share_depth(data.instance, state->viewport, handles);
	ERR_FAIL_COND_MSG(status != SPEED_ATOM_OK, vformat("Atom could not share its depth (status %d).", status));
	for (uint32_t i = 0; i < state->slot_count; i++) {
		ComPtr<ID3D12Resource> &resource = state->depth_resources[i];
		ERR_FAIL_COND(FAILED(data.device->OpenSharedHandle(reinterpret_cast<HANDLE>(handles[i]), IID_PPV_ARGS(&resource))));
		const D3D12_RESOURCE_DESC desc = resource->GetDesc();
		ERR_FAIL_COND_MSG((desc.Format != DXGI_FORMAT_R32_TYPELESS && desc.Format != DXGI_FORMAT_R32_FLOAT) ||
						desc.Width != (UINT64)state->size.width || desc.Height != (UINT)state->size.height ||
						!(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS),
				"Atom shared a depth texture with an unexpected layout.");
		state->depth_textures[i] = RenderingDevice::get_singleton()->texture_create_from_extension(RenderingDevice::TEXTURE_TYPE_2D,
				RenderingDevice::DATA_FORMAT_R32_SFLOAT, RenderingDevice::TEXTURE_SAMPLES_1, RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT,
				reinterpret_cast<uint64_t>(resource.Get()), state->size.width, state->size.height, 1, 1);
	}
}

void AtomViewport::_share_light() {
	AtomBridgeData &data = *bridge->data;
	state->light_requested = true; // Also when it fails, so that it is not tried again in every frame.
	SpeedAtomSceneLightImages images = {};
	const SpeedAtomStatus status = data.viewport_share_light(data.instance, state->viewport, &images);
	if (status != SPEED_ATOM_OK) {
		SpeedAtomProbeStats stats = {};
		stats.struct_size = sizeof(stats);
		stats.abi_version = SPEED_ATOM_PROBE_ABI_VERSION;
		data.viewport_stats(data.instance, state->viewport, &stats);
		ERR_FAIL_MSG(vformat("Atom could not share the images for indirect light (status %d): %s", status, String::utf8(stats.last_error_text)));
	}
	ERR_FAIL_COND(FAILED(data.device->OpenSharedHandle(reinterpret_cast<HANDLE>(images.written_fence), IID_PPV_ARGS(&state->light_fence))));
	RenderingDevice *rd = RenderingDevice::get_singleton();
	AtomLightImages light;
	light.size = state->size;
	light.normal_roughness = state->light.normal_roughness = bridge->open_texture(images.normal_roughness, state->size, 1, 1, 0, RD::DATA_FORMAT_R8G8B8A8_UNORM);
	light.color = state->light.color = bridge->open_texture(images.color, state->size, 1, 1, 0);
	state->light_array = bridge->open_texture(images.light, state->size, 4, 1, RD::TEXTURE_USAGE_STORAGE_BIT);
	ERR_FAIL_COND(light.normal_roughness.is_null() || light.color.is_null() || state->light_array.is_null());
	light.ambient = rd->texture_create_shared_from_slice(RD::TextureView(), state->light_array, 0, 0);
	light.reflection = rd->texture_create_shared_from_slice(RD::TextureView(), state->light_array, 1, 0);
	light.guide = rd->texture_create_shared_from_slice(RD::TextureView(), state->light_array, 2, 0);
	light.blurred = rd->texture_create_shared_from_slice(RD::TextureView(), state->light_array, 3, 0);
	state->light = light;
}

static RID _open_on(RenderingDevice *p_device, ID3D12Resource *p_resource, const Size2i &p_size, int p_layers, RD::DataFormat p_format, uint32_t p_usage) {
	return p_device->texture_create_from_extension(p_layers > 1 ? RD::TEXTURE_TYPE_2D_ARRAY : RD::TEXTURE_TYPE_2D, p_format, RD::TEXTURE_SAMPLES_1, p_usage,
			reinterpret_cast<uint64_t>(p_resource), p_size.width, p_size.height, 1, p_layers);
}

bool AtomViewport::_open_light_on_queue() {
	if (state->queue_light_opened) {
		return state->queue_light.is_valid();
	}
	state->queue_light_opened = true; // Also when it fails, so that it is not tried again in every frame.
	AtomBridgeData &data = *bridge->data;
	if (!data.start_light_device()) {
		return false;
	}
	RenderingDevice *rd = data.light_device;
	const auto open = [&](RID p_texture, int p_layers, RD::DataFormat p_format, uint32_t p_usage) {
		return _open_on(rd, data.opened_textures[p_texture].Get(), state->size, p_layers, p_format, p_usage);
	};
	for (uint32_t i = 0; i < state->slot_count; i++) {
		ERR_FAIL_COND_V(!state->depth_resources[i], false);
		state->queue_depths[i] = _open_on(rd, state->depth_resources[i].Get(), state->size, 1, RD::DATA_FORMAT_R32_SFLOAT, RD::TEXTURE_USAGE_SAMPLING_BIT);
		ERR_FAIL_COND_V(state->queue_depths[i].is_null(), false);
	}
	AtomLightImages &light = state->queue_light;
	light.size = state->size;
	light.device = rd;
	light.normal_roughness = open(state->light.normal_roughness, 1, RD::DATA_FORMAT_R8G8B8A8_UNORM, RD::TEXTURE_USAGE_SAMPLING_BIT);
	light.color = open(state->light.color, 1, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_SAMPLING_BIT);
	state->queue_light_array = open(state->light_array, 4, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT);
	ERR_FAIL_COND_V(light.normal_roughness.is_null() || light.color.is_null() || state->queue_light_array.is_null(), false);
	light.ambient = rd->texture_create_shared_from_slice(RD::TextureView(), state->queue_light_array, 0, 0);
	light.reflection = rd->texture_create_shared_from_slice(RD::TextureView(), state->queue_light_array, 1, 0);
	light.blurred = rd->texture_create_shared_from_slice(RD::TextureView(), state->queue_light_array, 3, 0);
	light.guide = rd->texture_create_shared_from_slice(RD::TextureView(), state->queue_light_array, 2, 0);
	return light.is_valid();
}

// Makes the sky's light available on the compute queue. Returns false if there is none yet: Godot submits the copy at the end of its
// frame, so only the next one can read it.
bool AtomViewport::_update_light_sky(RID p_radiance, uint32_t p_version, uint64_t p_frame) {
	AtomBridgeData &data = *bridge->data;
	RenderingDevice *rd = RenderingDevice::get_singleton();
	const RD::TextureFormat format = rd->texture_get_format(p_radiance);
	// An array has a layer for every roughness, a single texture a mipmap.
	const uint32_t layer = format.array_layers - 1;
	const uint32_t mipmap = format.array_layers > 1 ? 0 : format.mipmaps - 1;
	const Size2i size(MAX(format.width >> mipmap, 1u), MAX(format.height >> mipmap, 1u));
	if (state->sky_size != size) {
		data.wait_for_queue();
		data.wait_for_queue(data.light_queue.Get());
		state->sky_size = size;
		state->current_sky = -1;
		D3D12_HEAP_PROPERTIES heap = {};
		heap.Type = D3D12_HEAP_TYPE_DEFAULT;
		D3D12_RESOURCE_DESC desc = {};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = size.width;
		desc.Height = size.height;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
		desc.SampleDesc.Count = 1;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
		for (auto &sky : state->skies) {
			if (sky.main.is_valid()) {
				rd->free_rid(sky.main);
				data.light_device->free_rid(sky.queue);
				sky.main = sky.queue = RID();
			}
			sky.resource.Reset();
			ERR_FAIL_COND_V(FAILED(data.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&sky.resource))), false);
			sky.main = _open_on(rd, sky.resource.Get(), size, 1, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT);
			sky.queue = _open_on(data.light_device, sky.resource.Get(), size, 1, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_SAMPLING_BIT);
		}
	}
	ERR_FAIL_COND_V(state->skies[0].queue.is_null() || state->skies[1].queue.is_null(), false);
	const int readable = state->current_sky_frame < p_frame ? state->current_sky : -1;
	if (state->current_sky < 0 || state->copied_radiance != p_radiance || state->copied_radiance_version != p_version) {
		const int next = state->current_sky == 0 ? 1 : 0;
		rd->texture_copy(p_radiance, state->skies[next].main, Vector3(), Vector3(), Vector3(size.width, size.height, 1), mipmap, 0, layer, 0);
		state->current_sky = next;
		state->current_sky_frame = p_frame;
		state->copied_radiance = p_radiance;
		state->copied_radiance_version = p_version;
	}
	state->queue_light.sky = readable >= 0 ? state->skies[readable].queue : RID();
	return readable >= 0;
}

void AtomViewport::_share_effect(uint32_t p_moment) {
	AtomBridgeData &data = *bridge->data;
	AtomEffectState &effect = state->effects[p_moment];
	effect.requested = true; // Also when it fails, so that it is not tried again in every frame.
	SpeedAtomSceneEffectImage image = {};
	const SpeedAtomStatus status = data.viewport_share_effect(data.instance, state->viewport, p_moment, &image);
	ERR_FAIL_COND_MSG(status != SPEED_ATOM_OK, vformat("Atom could not share its image for a CompositorEffect (status %d).", status));
	ERR_FAIL_COND(FAILED(data.device->OpenSharedHandle(reinterpret_cast<HANDLE>(image.reached_fence), IID_PPV_ARGS(&effect.reached))));
	ERR_FAIL_COND(FAILED(data.device->OpenSharedHandle(reinterpret_cast<HANDLE>(image.done_fence), IID_PPV_ARGS(&effect.done))));
	// The same uses as the color texture of RenderSceneBuffersRD.
	effect.color = bridge->open_texture(image.color, state->size, 1, 1, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT);
}

// Lets Atom's frame continue. Always needed after a pause, or the GPU waits forever.
void AtomViewport::_release_effect(uint32_t p_moment) {
	AtomEffectState &effect = state->effects[p_moment];
	if (effect.value > 0) {
		if (FAILED(bridge->data->queue->Signal(effect.done.Get(), effect.value))) {
			effect.done->Signal(effect.value);
		}
		effect.value = 0;
	}
}

bool AtomViewport::begin_effect(AtomEffectMoment p_moment, AtomEffectImages &r_images) {
	if (!state || !state->has_new_frame || state->effects[p_moment].value == 0) {
		return false;
	}
	const AtomEffectState &effect = state->effects[p_moment];
	// Godot's queue gets the work of this frame only from now on, so all of it may wait.
	if (FAILED(bridge->data->queue->Wait(effect.reached.Get(), effect.value))) {
		_release_effect(p_moment);
		return false;
	}
	r_images.size = state->size;
	r_images.color = effect.color;
	r_images.depth = state->depth_textures[state->new_frame.slot_index];
	r_images.normal_roughness = state->has_normals ? state->light.normal_roughness : RID();
	return true;
}

void AtomViewport::end_effect(AtomEffectMoment p_moment) {
	RenderingDevice::get_singleton()->flush_main();
	_release_effect(p_moment);
}

RID AtomViewport::finish() {
	if (!state) {
		return RID();
	}
	for (uint32_t i = 0; i < ATOM_EFFECT_COUNT; i++) {
		_release_effect(i);
	}
	AtomBridgeData &data = *bridge->data;
	if (state->has_new_frame) {
		state->has_new_frame = false;
		// Everything Godot submits from here on runs after Atom has finished this frame.
		if (FAILED(data.queue->Wait(state->ready_fence.Get(), state->new_frame.ready_value))) {
			ERR_PRINT("Atom stopped rendering this viewport: the GPU cannot wait for its frame.");
			_destroy_state();
			failed = true;
			return RID();
		}
		data.timeline.mark(data.device.Get(), data.queue.Get(), "godot_begin");
		if (state->held_slot >= 0) {
			if (state->light_fence_value > 0) {
				data.queue->Wait(state->light_fence.Get(), state->light_fence_value); // It may still read the depth of that slot.
			}
			// The previous slot was last used by an earlier, already submitted frame.
			const uint64_t token = ++state->recycle_token;
			if (SUCCEEDED(data.queue->Signal(state->recycle_fence.Get(), token))) {
				if (data.job_running) {
					state->recycled_slot = state->held_slot;
				} else {
					data.viewport_recycle(data.instance, state->viewport, state->held_slot, token);
				}
			}
		}
		state->held_slot = state->new_frame.slot_index;
		state->held_since_frame = state->new_frame_number;
		state->light_has_frame = state->has_light;
		state->frames++;
	}
	// Without a new frame the held one stays valid, because it has not been recycled.
	return state->held_slot >= 0 ? state->textures[state->held_slot] : RID();
}

AtomLightImages AtomViewport::begin_light(bool p_beside, RID p_radiance, uint32_t p_radiance_version, uint64_t p_frame) {
	if (!state || !state->light_has_frame || !state->light.is_valid() || get_depth_texture().is_null()) {
		return AtomLightImages();
	}
	state->light_has_frame = false;
	state->blurred_slot = 1 - state->blurred_slot;
	state->light.depth = get_depth_texture();
	state->light.blurred_slot = state->blurred_slot;
	const bool sky_fits = p_radiance.is_null() || RenderingDevice::get_singleton()->texture_get_format(p_radiance).format == RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	if (!p_beside || !sky_fits || !_open_light_on_queue()) {
		return state->light;
	}
	if (p_radiance.is_null()) {
		state->queue_light.sky = RID();
	} else if (!_update_light_sky(p_radiance, p_radiance_version, p_frame)) {
		return AtomLightImages();
	}
	// Everything before this has to be done first: Atom's frame, and what Godot submitted in earlier frames.
	AtomBridgeData &data = *bridge->data;
	data.start_light();
	data.main_fence_value++;
	data.light_waits = true;
	if (FAILED(data.light_queue->Wait(data.main_fence.Get(), data.main_fence_value))) {
		return AtomLightImages();
	}
	data.light_timeline.mark(data.device.Get(), data.light_queue.Get(), "light_begin");
	state->queue_light.depth = state->queue_depths[state->held_slot];
	state->queue_light.blurred_slot = state->blurred_slot;
	return state->queue_light;
}

void AtomViewport::end_light(const AtomLightImages &p_images, bool p_drawn, uint64_t p_frame) {
	if (p_images.device) {
		p_images.device->submit_compute_queue();
		bridge->data->light_timeline.mark(bridge->data->device.Get(), bridge->data->light_queue.Get(), "light_end");
		state->light_fence_value++;
		if (FAILED(bridge->data->light_queue->Signal(state->light_fence.Get(), state->light_fence_value))) {
			state->light_fence->Signal(state->light_fence_value);
		}
	} else if (p_drawn) {
		bridge->textures_written(p_frame);
	}
	state->light_is_beside = p_images.device != nullptr;
	state->light_written = p_drawn;
}

void AtomViewport::set_world(uint32_t p_world) {
	if (world != p_world) {
		_destroy_state();
		world = p_world;
	}
}

RID AtomViewport::get_depth_texture() const {
	return state && state->held_slot >= 0 ? state->depth_textures[state->held_slot] : RID();
}

bool AtomViewport::render(const Size2i &p_size, const AtomCamera &p_camera, const AtomAntialiasing &p_antialiasing, bool p_transparent, bool p_needs_depth, bool p_needs_light, bool p_needs_normals, uint32_t p_effects, uint64_t p_frame) {
	if (bridge.is_valid() && bridge->data) {
		bridge->data->start_light();
	}
	if (failed || bridge.is_null()) {
		return false;
	}
	if (p_size.width < MIN_SIZE || p_size.height < MIN_SIZE || p_size.width > MAX_SIZE || p_size.height > MAX_SIZE) {
		return false;
	}

	// Rebuilding is expensive. While a window is being dragged the last size is shown stretched.
	if (p_size != wanted_size) {
		wanted_size = p_size;
		wanted_size_frames = 0;
	} else {
		wanted_size_frames++;
	}
	if (state && state->size != p_size && wanted_size_frames >= RESIZE_SETTLE_FRAMES) {
		_destroy_state();
	}
	if (!state && !_create_state(p_size)) {
		_destroy_state();
		failed = true;
		return false;
	}

	AtomBridgeData &data = *bridge->data;
	if (state->held_slot >= 0 && state->held_since_frame == p_frame) {
		return true; // Already rendered in this frame.
	}

	const uint64_t start = OS::get_singleton()->get_ticks_usec();
	data.timeline.mark(data.device.Get(), data.queue.Get(), "godot_end"); // Of the previous frame.
	data.wait_idle();
	if (state->recycled_slot >= 0) {
		data.viewport_recycle(data.instance, state->viewport, state->recycled_slot, state->recycle_token);
		state->recycled_slot = -1;
	}
	SpeedAtomStatus status = SPEED_ATOM_OK;
	if (state->frame_reserved) {
		state->frame_reserved = false;
		status = state->started_status;
	}
	if (p_needs_depth && !state->depth_requested) {
		_share_depth();
	}
	if ((p_needs_light || p_needs_normals) && !state->light_requested) {
		_share_light();
	}
	if (state->light_requested) {
		const bool uses_light = p_needs_light && state->light_written;
		data.viewport_use_light(data.instance, state->viewport, p_needs_light || p_needs_normals, uses_light, state->blurred_slot,
				uses_light && state->light_is_beside ? state->light_fence_value : 0);
		state->light_written = false;
	}
	uint32_t effects = 0;
	for (uint32_t i = 0; i < ATOM_EFFECT_COUNT; i++) {
		if (p_effects & (1u << i)) {
			if (!state->effects[i].requested) {
				_share_effect(i);
			}
			effects |= state->effects[i].color.is_valid() ? 1u << i : 0;
		}
	}
	data.viewport_use_effects(data.instance, state->viewport, effects);
	SpeedAtomFrame frame = {};
	const uint32_t antialiasing = (p_antialiasing.taa ? SPEED_ATOM_AA_TAA : 0) | (p_antialiasing.smaa ? SPEED_ATOM_AA_SMAA : 0);
	data.viewport_set_antialiasing(data.instance, state->viewport, antialiasing, p_antialiasing.msaa_samples);
	data.viewport_set_transparent(data.instance, state->viewport, p_transparent);
	data.msaa_samples[state->viewport] = p_antialiasing.msaa_samples;
	for (const KeyValue<void *, uint32_t> &E : data.msaa_samples) {
		if (E.value != p_antialiasing.msaa_samples) {
			WARN_PRINT_ONCE("Atom uses the highest MSAA setting of all viewports for every viewport.");
		}
	}
	// Compositor effects need to know when Atom pauses for them, which is known only after it has submitted the frame.
	const bool in_background = data.thread.is_started() && effects == 0;
	if (status == SPEED_ATOM_OK) { // Otherwise the previous frame failed.
		status = _set_camera(data, state->viewport, p_camera);
	}
	if (status == SPEED_ATOM_OK) {
		status = in_background ? data.viewport_reserve_frame(data.instance, state->viewport, &frame) : data.viewport_request_frame(data.instance, state->viewport);
	}
	if (status == SPEED_ATOM_OK && !in_background) {
		status = data.viewport_acquire_ready(data.instance, state->viewport, &frame);
	}

	if (status == SPEED_ATOM_OK && frame.slot_index < state->slot_count) {
		uint64_t values[SPEED_ATOM_EFFECT_COUNT] = {};
		static_assert(int(SPEED_ATOM_EFFECT_COUNT) == ATOM_EFFECT_COUNT && int(SPEED_ATOM_EFFECT_AFTER_TRANSPARENT) == ATOM_EFFECT_AFTER_TRANSPARENT);
		if (in_background) {
			state->frame_reserved = true;
			data.start_frame(state->viewport, &state->started_status);
		} else {
			data.viewport_effect_values(data.instance, state->viewport, values);
		}
		for (uint32_t i = 0; i < ATOM_EFFECT_COUNT; i++) {
			state->effects[i].value = values[i];
		}
		state->has_new_frame = true;
		state->new_frame = frame;
		state->new_frame_number = p_frame;
		state->has_light = p_needs_light;
		state->has_normals = p_needs_normals;
		state->render_usec += OS::get_singleton()->get_ticks_usec() - start;
	}
	if (status != SPEED_ATOM_OK && status != SPEED_ATOM_NO_FRAME) {
		SpeedAtomProbeStats stats = {};
		stats.struct_size = sizeof(stats);
		stats.abi_version = SPEED_ATOM_PROBE_ABI_VERSION;
		data.viewport_stats(data.instance, state->viewport, &stats);
		ERR_PRINT(vformat("Atom stopped rendering this viewport (status %d): %s", status, String::utf8(stats.last_error_text)));
		_destroy_state();
		failed = true;
		return false;
	}
	return true;
}

AtomViewport::~AtomViewport() {
	_destroy_state();
}

#else

Ref<AtomBridge> AtomBridge::create(const Size2i &p_viewport_size, const AtomCamera &p_camera) {
	ERR_PRINT("The Atom renderer is only available on Windows with Direct3D 12.");
	return Ref<AtomBridge>();
}

void AtomBridge::wait_idle() {}

bool AtomBridge::is_video_memory_low() const {
	return false;
}

void *AtomBridge::get_instance() const {
	return nullptr;
}

void *AtomBridge::get_symbol(const char *p_name) const {
	return nullptr;
}

RID AtomBridge::open_texture(uint64_t p_handle, const Size2i &p_size, int p_layers, int p_mipmaps, uint32_t p_usage, RenderingDevice::DataFormat p_format) {
	return RID();
}

void AtomBridge::close_texture(RID p_texture, bool p_idle) {}

void AtomBridge::textures_written(uint64_t p_frame) {}

bool AtomBridge::submit_textures() {
	return false;
}

bool AtomBridge::publish_textures(uint64_t p_frame) {
	return false;
}

AtomBridge::~AtomBridge() {}

void AtomViewport::set_world(uint32_t p_world) {}

RID AtomViewport::get_depth_texture() const {
	return RID();
}

AtomLightImages AtomViewport::begin_light(bool p_beside, RID p_radiance, uint32_t p_radiance_version, uint64_t p_frame) {
	return AtomLightImages();
}

void AtomViewport::end_light(const AtomLightImages &p_images, bool p_drawn, uint64_t p_frame) {}

bool AtomViewport::render(const Size2i &p_size, const AtomCamera &p_camera, const AtomAntialiasing &p_antialiasing, bool p_transparent, bool p_needs_depth, bool p_needs_light, bool p_needs_normals, uint32_t p_effects, uint64_t p_frame) {
	return false;
}

bool AtomViewport::begin_effect(AtomEffectMoment p_moment, AtomEffectImages &r_images) {
	return false;
}

void AtomViewport::end_effect(AtomEffectMoment p_moment) {}

RID AtomViewport::finish() {
	return RID();
}

AtomViewport::~AtomViewport() {}

#endif // ATOM_ENABLED

void AtomBridge::register_project_settings() {
	GLOBAL_DEF_RST("rendering/atom/model", "");
	GLOBAL_DEF_RST("rendering/atom/default_material", "");
	GLOBAL_DEF_RST(PropertyInfo(Variant::STRING, "rendering/atom/material_map", PROPERTY_HINT_GLOBAL_FILE, "*.tsv"), "");
	GLOBAL_DEF_RST(PropertyInfo(Variant::FLOAT, "rendering/atom/sun_illuminance", PROPERTY_HINT_RANGE, "0.01,100,0.01,or_greater,suffix:lx"), 12.0);
	GLOBAL_DEF_RST("rendering/atom/sun_direction", Vector3(-0.35, -0.56, 0.75));
	GLOBAL_DEF_RST(PropertyInfo(Variant::INT, "rendering/atom/sky_size", PROPERTY_HINT_RANGE, "128,4096,1,suffix:px"), 1024); // Of a cubemap face.
	GLOBAL_DEF(PropertyInfo(Variant::INT, "rendering/atom/look", PROPERTY_HINT_ENUM, "Atom,Forward+"), 0); // Tonemapper, glow and strength of SSAO.
	// For Atom's look. The shape of the piecewise tonemapper is explained at AtomPiecewiseCurve.
	GLOBAL_DEF(PropertyInfo(Variant::INT, "rendering/atom/tonemapper", PROPERTY_HINT_ENUM, "Piecewise,ACES"), 0);
	GLOBAL_DEF(PropertyInfo(Variant::FLOAT, "rendering/atom/piecewise_toe_strength", PROPERTY_HINT_RANGE, "0,1,0.001"), 0.385);
	GLOBAL_DEF(PropertyInfo(Variant::FLOAT, "rendering/atom/piecewise_toe_length", PROPERTY_HINT_RANGE, "0,1,0.001"), 0.766);
	GLOBAL_DEF(PropertyInfo(Variant::FLOAT, "rendering/atom/piecewise_shoulder_strength", PROPERTY_HINT_RANGE, "0,8,0.01"), 4.0); // In stops.
	GLOBAL_DEF(PropertyInfo(Variant::FLOAT, "rendering/atom/piecewise_shoulder_length", PROPERTY_HINT_RANGE, "0,1,0.001"), 0.923);
	GLOBAL_DEF(PropertyInfo(Variant::FLOAT, "rendering/atom/piecewise_shoulder_angle", PROPERTY_HINT_RANGE, "0,1,0.001"), 0.632);
	GLOBAL_DEF_RST("rendering/atom/default_ambient_occlusion", true); // For environments without SSAO.
	// Small shadows of the sun that its shadow map misses. They need a sun with a shadow.
	GLOBAL_DEF("rendering/atom/contact_shadows", false);
	GLOBAL_DEF(PropertyInfo(Variant::FLOAT, "rendering/atom/contact_shadow_length", PROPERTY_HINT_RANGE, "12,60,1,suffix:px"), 60.0);
	GLOBAL_DEF(PropertyInfo(Variant::FLOAT, "rendering/atom/contact_shadow_thickness", PROPERTY_HINT_RANGE, "0.05,5,0.05,suffix:%"), 1.0); // Of what casts them, as a part of its distance to the camera.
	GLOBAL_DEF_RST("rendering/atom/render_in_editor", true);
	GLOBAL_DEF_RST("rendering/atom/render_thread", true);
	GLOBAL_DEF_RST("rendering/atom/compile_in_background", true);
	GLOBAL_DEF_RST("rendering/atom/indirect_light_on_compute_queue", true);
}
