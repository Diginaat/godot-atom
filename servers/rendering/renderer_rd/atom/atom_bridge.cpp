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

#include "core/io/file_access.h"
#include "core/config/project_settings.h"
#include "core/os/os.h"
#include "core/os/semaphore.h"
#include "core/os/thread.h"
#include "servers/rendering/rendering_device.h"

#if defined(WINDOWS_ENABLED) && defined(D3D12_ENABLED)

#include "speed_atom_scene.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <d3d12.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

static constexpr uint32_t RING_DEPTH = SPEED_ATOM_PROBE_MAX_SLOTS;
static constexpr int MIN_SIZE = 64;
static constexpr int MAX_SIZE = 3840;
static constexpr DWORD GPU_IDLE_TIMEOUT_MS = 5000;

// With rendering/atom/render_ahead one thread renders Atom's next frame while Godot works on its own. The library is
// never entered by two threads at once: everything else waits for this thread to become idle first.
struct AtomBridgeData {
	HMODULE library = nullptr;
	void *instance = nullptr;
	ComPtr<ID3D12Device> device;
	ComPtr<ID3D12CommandQueue> queue;
	SpeedAtomLuid luid = {};
	HashMap<RID, ComPtr<ID3D12Resource>> opened_textures; // Godot does not keep the resources alive.
	ComPtr<ID3D12Fence> texture_fence; // Reaches the next value when the GPU has drawn to these textures.
	uint64_t texture_fence_value = 0;
	uint64_t textures_written_frame = 0;
	bool textures_written = false; // Atom does not know it yet.

	decltype(&speed_atom_probe_abi_version) abi_version = nullptr;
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
	decltype(&speed_atom_scene_viewport_share_depth) viewport_share_depth = nullptr;
	HashMap<void *, uint32_t> msaa_samples; // Of every viewport.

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
		r_function = reinterpret_cast<T>(reinterpret_cast<void *>(GetProcAddress(library, p_name)));
		return r_function != nullptr;
	}

	// Blocks until the work submitted to Godot's queue so far has finished.
	bool wait_for_queue() {
		ComPtr<ID3D12Fence> fence;
		if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
			return false;
		}
		HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (!event) {
			return false;
		}
		const bool idle = SUCCEEDED(queue->Signal(fence.Get(), 1)) &&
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
		if (instance) {
			destroy(instance);
		}
		if (library) {
			FreeLibrary(library);
		}
	}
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
	ComPtr<ID3D12Fence> ready_fence;
	ComPtr<ID3D12Fence> recycle_fence;
	uint64_t recycle_token = 0;
	int held_slot = -1; // The slot on screen. Atom may not write to it until it has been recycled.
	uint64_t held_since_frame = 0;
	bool frame_started = false; // A frame was started in the background and not collected yet.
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

// Atom is in the folder "atom" next to the program, unless a setting names another place (to work on Atom itself).
// Settings accept res:// and user:// paths, absolute paths, and a leading %VARIABLE%.
static String _path_setting(const String &p_name, const String &p_default = String()) {
	String path = String(GLOBAL_GET(p_name)).strip_edges();
	if (path.begins_with("%")) {
		const int end = path.find_char('%', 1);
		if (end > 1) {
			path = OS::get_singleton()->get_environment(path.substr(1, end - 1)) + path.substr(end + 1);
		}
	}
	if (path.is_empty() && !p_default.is_empty()) {
		return OS::get_singleton()->get_executable_path().get_base_dir().path_join("atom").path_join(p_default);
	}
	return path.is_empty() ? path : ProjectSettings::get_singleton()->globalize_path(path).replace_char('\\', '/');
}

Ref<AtomBridge> AtomBridge::create(const Size2i &p_viewport_size, const AtomCamera &p_camera) {
	if (OS::get_singleton()->get_current_rendering_driver_name() != "d3d12") {
		ERR_PRINT("The Atom renderer requires the d3d12 rendering driver.");
		return Ref<AtomBridge>();
	}

	const String library_path = _path_setting("rendering/atom/library_path", "speed_atom_probe.dll");
	const CharString engine_path = _path_setting("rendering/atom/engine_path", "engine").utf8();
	const CharString project_path = _path_setting("rendering/atom/project_path", "project").utf8();
	const CharString material_map = _path_setting("rendering/atom/material_map").utf8();
	const CharString model = String(GLOBAL_GET("rendering/atom/model")).utf8();
	const CharString material = String(GLOBAL_GET("rendering/atom/default_material")).utf8();
	if (!FileAccess::exists(library_path)) {
		ERR_PRINT(vformat("Atom was not found at '%s'. The folder \"atom\" belongs next to the Godot program.", library_path));
		return Ref<AtomBridge>();
	}
	if (!library_path.is_absolute_path()) {
		ERR_PRINT("rendering/atom/library_path must be an absolute path: " + library_path);
		return Ref<AtomBridge>();
	}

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

	// The altered search path makes the O3DE libraries next to this one resolvable.
	const String native_path = library_path.replace_char('/', '\\');
	data.library = LoadLibraryExW((LPCWSTR)native_path.utf16().get_data(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (!data.library) {
		ERR_PRINT(vformat("Cannot load the Atom library '%s' (Windows error %d).", library_path, (int64_t)GetLastError()));
		return Ref<AtomBridge>();
	}
	if (!data.load_symbol(data.abi_version, "speed_atom_probe_abi_version") || data.abi_version() != SPEED_ATOM_PROBE_ABI_VERSION) {
		ERR_PRINT(vformat("The Atom library '%s' has another interface version; expected %d.", library_path, SPEED_ATOM_PROBE_ABI_VERSION));
		return Ref<AtomBridge>();
	}
	if (!data.load_symbol(data.create, "speed_atom_probe_create_ex") ||
			!data.load_symbol(data.destroy, "speed_atom_probe_destroy") ||
			!data.load_symbol(data.viewport_create, "speed_atom_probe_viewport_create") ||
			!data.load_symbol(data.viewport_destroy, "speed_atom_probe_viewport_destroy") ||
			!data.load_symbol(data.viewport_set_camera, "speed_atom_probe_viewport_set_camera") ||
			!data.load_symbol(data.viewport_request_frame, "speed_atom_probe_viewport_request_frame") ||
			!data.load_symbol(data.viewport_acquire_ready, "speed_atom_probe_viewport_acquire_ready") ||
			!data.load_symbol(data.viewport_recycle, "speed_atom_probe_viewport_recycle") ||
			!data.load_symbol(data.viewport_stats, "speed_atom_probe_viewport_stats") ||
			!data.load_symbol(data.viewport_set_antialiasing, "speed_atom_scene_viewport_set_antialiasing") ||
			!data.load_symbol(data.viewport_share_depth, "speed_atom_scene_viewport_share_depth")) {
		ERR_PRINT(vformat("The Atom library '%s' is missing functions.", library_path));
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
	config.engine_path = engine_path.get_data();
	config.project_path = project_path.get_data();
	if (model.length()) {
		config.meshes = &mesh;
		config.mesh_count = 1;
	} else {
		config.flags = SPEED_ATOM_CONFIG_HOST_SCENE;
	}
	const bool render_ahead = GLOBAL_GET("rendering/atom/render_ahead");
	if (render_ahead) {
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
	const SpeedAtomStatus status = data.create(&config, error, sizeof(error), &data.instance);
	if (status != SPEED_ATOM_OK || !data.instance) {
		data.instance = nullptr;
		ERR_PRINT(vformat("Atom failed to start (status %d): %s", status, String::utf8(error)));
		return Ref<AtomBridge>();
	}
	if (render_ahead) {
		data.thread.start(AtomBridgeData::_thread_function, &data);
	}
	print_line(vformat("Atom renderer started in %d ms.", OS::get_singleton()->get_ticks_msec() - start));
	return bridge;
}

void AtomBridge::wait_idle() {
	data->wait_idle();
}

void *AtomBridge::get_instance() const {
	return data->instance;
}

void *AtomBridge::get_symbol(const char *p_name) const {
	return reinterpret_cast<void *>(GetProcAddress(data->library, p_name));
}

RID AtomBridge::open_texture(uint64_t p_handle, int p_size, int p_layers, int p_mipmaps, uint32_t p_usage) {
	ComPtr<ID3D12Resource> resource;
	ERR_FAIL_COND_V(FAILED(data->device->OpenSharedHandle(reinterpret_cast<HANDLE>(p_handle), IID_PPV_ARGS(&resource))), RID());
	const D3D12_RESOURCE_DESC desc = resource->GetDesc();
	const bool format_ok = desc.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS || desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
	ERR_FAIL_COND_V_MSG(desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !format_ok ||
					desc.Width != (UINT64)p_size || desc.Height != (UINT)p_size || desc.MipLevels != p_mipmaps || desc.DepthOrArraySize != p_layers ||
					!(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS),
			RID(), vformat("Atom shared a texture with an unexpected layout: format %d, %dx%d, %d mipmaps, %d layers, flags %x.",
						   (int)desc.Format, (int64_t)desc.Width, desc.Height, desc.MipLevels, desc.DepthOrArraySize, (int)desc.Flags));
	const RID texture = RenderingDevice::get_singleton()->texture_create_from_extension(RenderingDevice::TEXTURE_TYPE_2D_ARRAY,
			RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, RenderingDevice::TEXTURE_SAMPLES_1, RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT | p_usage,
			reinterpret_cast<uint64_t>(resource.Get()), p_size, p_size, 1, p_layers, p_mipmaps);
	if (texture.is_valid()) {
		data->opened_textures.insert(texture, resource);
	}
	return texture;
}

void AtomBridge::close_texture(RID p_texture) {
	if (p_texture.is_valid()) {
		data->wait_for_queue();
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
	const bool idle = data.wait_for_queue();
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

RID AtomViewport::get_depth_texture() const {
	return state && state->held_slot >= 0 ? state->depth_textures[state->held_slot] : RID();
}

RID AtomViewport::render(const Size2i &p_size, const AtomCamera &p_camera, const AtomAntialiasing &p_antialiasing, bool p_needs_depth, uint64_t p_frame) {
	if (failed || bridge.is_null()) {
		return RID();
	}
	if (p_size.width < MIN_SIZE || p_size.height < MIN_SIZE || p_size.width > MAX_SIZE || p_size.height > MAX_SIZE) {
		return RID();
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
		return RID();
	}

	AtomBridgeData &data = *bridge->data;
	if (state->held_slot >= 0 && state->held_since_frame == p_frame) {
		return state->textures[state->held_slot]; // Already rendered in this frame.
	}

	const uint64_t start = OS::get_singleton()->get_ticks_usec();
	const SpeedAtomProbeCamera camera = _to_atom_camera(p_camera);
	data.wait_idle();
	if (p_needs_depth && !state->depth_requested) {
		_share_depth();
	}
	SpeedAtomStatus status = SPEED_ATOM_OK;
	SpeedAtomFrame frame = {};
	const uint32_t antialiasing = (p_antialiasing.taa ? SPEED_ATOM_AA_TAA : 0) | (p_antialiasing.smaa ? SPEED_ATOM_AA_SMAA : 0);
	data.viewport_set_antialiasing(data.instance, state->viewport, antialiasing, p_antialiasing.msaa_samples);
	data.msaa_samples[state->viewport] = p_antialiasing.msaa_samples;
	for (const KeyValue<void *, uint32_t> &E : data.msaa_samples) {
		if (E.value != p_antialiasing.msaa_samples) {
			WARN_PRINT_ONCE("Atom uses the highest MSAA setting of all viewports for every viewport.");
		}
	}
	if (state->frame_started) {
		// The frame that was started during the previous Godot frame.
		state->frame_started = false;
		status = state->started_status;
	} else {
		status = data.viewport_set_camera(data.instance, state->viewport, &camera);
		if (status == SPEED_ATOM_OK) {
			status = data.viewport_request_frame(data.instance, state->viewport);
		}
	}
	if (status == SPEED_ATOM_OK) {
		status = data.viewport_acquire_ready(data.instance, state->viewport, &frame);
	}

	if (status == SPEED_ATOM_OK && frame.slot_index < state->slot_count) {
		// Everything Godot submits from here on runs after Atom has finished this frame.
		if (FAILED(data.queue->Wait(state->ready_fence.Get(), frame.ready_value))) {
			status = SPEED_ATOM_DEVICE_REMOVED;
		} else {
			if (state->held_slot >= 0) {
				// The previous slot was last used by an earlier, already submitted frame.
				const uint64_t token = ++state->recycle_token;
				if (SUCCEEDED(data.queue->Signal(state->recycle_fence.Get(), token))) {
					data.viewport_recycle(data.instance, state->viewport, state->held_slot, token);
				}
			}
			state->held_slot = frame.slot_index;
			state->held_since_frame = p_frame;
			state->frames++;
			state->render_usec += OS::get_singleton()->get_ticks_usec() - start;
		}
	}
	if (status != SPEED_ATOM_OK && status != SPEED_ATOM_NO_FRAME) {
		SpeedAtomProbeStats stats = {};
		stats.struct_size = sizeof(stats);
		stats.abi_version = SPEED_ATOM_PROBE_ABI_VERSION;
		data.viewport_stats(data.instance, state->viewport, &stats);
		ERR_PRINT(vformat("Atom stopped rendering this viewport (status %d): %s", status, String::utf8(stats.last_error_text)));
		_destroy_state();
		failed = true;
		return RID();
	}
	if (data.thread.is_started() && data.viewport_set_camera(data.instance, state->viewport, &camera) == SPEED_ATOM_OK) {
		state->frame_started = true;
		data.start_frame(state->viewport, &state->started_status);
	}
	// Without a new frame the held one stays valid, because it has not been recycled.
	return state->held_slot >= 0 ? state->textures[state->held_slot] : RID();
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

void *AtomBridge::get_instance() const {
	return nullptr;
}

void *AtomBridge::get_symbol(const char *p_name) const {
	return nullptr;
}

RID AtomBridge::open_texture(uint64_t p_handle, int p_size, int p_layers, int p_mipmaps, uint32_t p_usage) {
	return RID();
}

void AtomBridge::close_texture(RID p_texture) {}

void AtomBridge::textures_written(uint64_t p_frame) {}

bool AtomBridge::publish_textures(uint64_t p_frame) {
	return false;
}

AtomBridge::~AtomBridge() {}

RID AtomViewport::get_depth_texture() const {
	return RID();
}

RID AtomViewport::render(const Size2i &p_size, const AtomCamera &p_camera, const AtomAntialiasing &p_antialiasing, bool p_needs_depth, uint64_t p_frame) {
	return RID();
}

AtomViewport::~AtomViewport() {}

#endif // WINDOWS_ENABLED && D3D12_ENABLED

void AtomBridge::register_project_settings() {
	GLOBAL_DEF_RST(PropertyInfo(Variant::STRING, "rendering/atom/library_path", PROPERTY_HINT_GLOBAL_FILE, "*.dll"), "");
	GLOBAL_DEF_RST(PropertyInfo(Variant::STRING, "rendering/atom/engine_path", PROPERTY_HINT_GLOBAL_DIR), "");
	GLOBAL_DEF_RST(PropertyInfo(Variant::STRING, "rendering/atom/project_path", PROPERTY_HINT_GLOBAL_DIR), "");
	GLOBAL_DEF_RST("rendering/atom/model", "");
	GLOBAL_DEF_RST("rendering/atom/default_material", "");
	GLOBAL_DEF_RST(PropertyInfo(Variant::STRING, "rendering/atom/material_map", PROPERTY_HINT_GLOBAL_FILE, "*.tsv"), "");
	GLOBAL_DEF_RST(PropertyInfo(Variant::FLOAT, "rendering/atom/sun_illuminance", PROPERTY_HINT_RANGE, "0.01,100,0.01,or_greater,suffix:lx"), 12.0);
	GLOBAL_DEF_RST("rendering/atom/sun_direction", Vector3(-0.35, -0.56, 0.75));
	GLOBAL_DEF_RST(PropertyInfo(Variant::INT, "rendering/atom/sky_size", PROPERTY_HINT_RANGE, "128,4096,1,suffix:px"), 1024); // Of a cubemap face.
	GLOBAL_DEF_RST(PropertyInfo(Variant::INT, "rendering/atom/tonemapper", PROPERTY_HINT_ENUM, "Environment,Atom ACES"), 0);
	GLOBAL_DEF_RST("rendering/atom/default_ambient_occlusion", true); // For environments without SSAO.
	GLOBAL_DEF_RST("rendering/atom/render_in_editor", true);
	GLOBAL_DEF_RST("rendering/atom/render_ahead", false);
}
