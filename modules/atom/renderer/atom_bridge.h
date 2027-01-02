/**************************************************************************/
/*  atom_bridge.h                                                         */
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

#include "core/math/transform_3d.h"
#include "core/object/ref_counted.h"
#include "atom_light.h"
#include "servers/rendering/renderer_rd/storage_rd/render_buffer_custom_data_rd.h"
#include "servers/rendering/rendering_device.h"

// Only this bridge talks to Atom. Atom runs in its own library on its own D3D12 device and hands finished
// frames over as shared textures; two shared fences order the work of both devices on the GPU.
// Everything here must be called on the rendering thread.

struct AtomBridgeData;
struct AtomViewportState;

struct AtomCamera {
	Transform3D transform; // Godot world: Y up, looking along -Z.
	Projection projection;
	bool orthogonal = false;
	uint32_t visible_layers = UINT32_MAX;
	float fov_y_degrees = 75.0; // Of a perspective projection.
	float z_near = 0.05;
	float z_far = 4000.0;
};

struct AtomAntialiasing {
	bool taa = false;
	bool smaa = false;
	uint32_t msaa_samples = 1;
};

// Moments in Atom's frame at which Godot can change the image.
enum AtomEffectMoment {
	ATOM_EFFECT_BEFORE_TRANSPARENT,
	ATOM_EFFECT_AFTER_TRANSPARENT,
	ATOM_EFFECT_COUNT,
};

// What an effect works with. All have the size of the viewport's image.
struct AtomEffectImages {
	Size2i size;
	RID color; // To read and write; linear.
	RID depth; // Of the opaque objects, in the same format as Godot's.
	RID normal_roughness; // Null if it was not asked for.
};

class AtomBridge : public RefCounted {
	GDSOFTCLASS(AtomBridge, RefCounted);

	friend class AtomViewport;

	AtomBridgeData *data = nullptr;

	bool _signal_textures();

public:
	static void register_project_settings();

	// Loads the library and starts Atom. Returns null after printing the reason when that is not possible.
	static Ref<AtomBridge> create(const Size2i &p_viewport_size, const AtomCamera &p_camera);

	// Blocks until the frame that is being rendered in the background is done. Needed before any call into the library.
	void wait_idle();
	// Hands everything Godot recorded to the GPU, and makes the next frame of Atom wait for it.
	bool submit_textures();

	// Little is left of the video memory that the system lets this program use.
	bool is_video_memory_low() const;

	void *get_instance() const;
	void *get_symbol(const char *p_name) const;

	// Opens a texture that the library shares, for drawing. A 2D texture array if it has more than one layer.
	RID open_texture(uint64_t p_handle, const Size2i &p_size, int p_layers, int p_mipmaps, uint32_t p_usage, RenderingDevice::DataFormat p_format = RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
	// Waits for the GPU, except for the frame that is being recorded.
	// p_idle: the GPU does not use it anymore. Otherwise this waits for the GPU.
	void close_texture(RID p_texture, bool p_idle = false);

	// Call this after drawing to an opened texture.
	void textures_written(uint64_t p_frame);
	// Lets Atom's next frame wait for the textures that were drawn in earlier frames. Those of this frame have to wait for
	// the next one, because Godot submits a frame as a whole.
	bool publish_textures(uint64_t p_frame);

	~AtomBridge();
};

// The Atom side of one Godot viewport. Stored in the render buffers, so it lives as long as they do.
class AtomViewport : public RenderBufferCustomDataRD {
	GDCLASS(AtomViewport, RenderBufferCustomDataRD);

	// Wait for this many frames of unchanged size before rebuilding the shared textures of a resized viewport.
	static constexpr int RESIZE_SETTLE_FRAMES = 6;

	Ref<AtomBridge> bridge;
	AtomViewportState *state = nullptr;
	Size2i wanted_size;
	int wanted_size_frames = 0;
	bool failed = false;
	uint32_t world = 0;

	bool _create_state(const Size2i &p_size);
	void _destroy_state();
	void _share_depth();
	void _share_light();
	bool _open_light_on_queue();
	bool _update_light_sky(RID p_radiance, uint32_t p_version, uint64_t p_frame);
	void _share_effect(uint32_t p_moment);
	void _release_effect(uint32_t p_moment);

public:
	// The buffers are reconfigured on every resize step; the shared textures are replaced in render() instead.
	virtual void configure(RenderSceneBuffersRD *p_render_buffers) override {}
	virtual void free_data() override {}

	// Renders the Atom scene. Returns false when this viewport cannot be rendered by Atom. Otherwise finish() has to follow, after
	// the effects: p_effects has a bit for every AtomEffectMoment.
	bool render(const Size2i &p_size, const AtomCamera &p_camera, const AtomAntialiasing &p_antialiasing, bool p_transparent, bool p_needs_depth, bool p_needs_light, bool p_needs_normals, uint32_t p_effects, uint64_t p_frame);

	// Everything that Godot draws between these two happens in the middle of Atom's frame. Without a pause for this moment,
	// begin_effect() returns false and end_effect() may not be called.
	bool begin_effect(AtomEffectMoment p_moment, AtomEffectImages &r_images);
	void end_effect(AtomEffectMoment p_moment);

	// Returns the texture to show, holding display-referred sRGB bytes, or an invalid RID when there is none.
	RID finish();

	// The depth of the image that finish() returned, in the same format as Godot's. Null if it was not asked for.
	RID get_depth_texture() const;

	// The images for a light provider, of the image that finish() returned. Not valid if they were not asked for, or if there is
	// no new image since the last call. p_beside: to be calculated on a compute queue while Atom already draws its next frame; if that
	// isn't possible, the images are those of the main device. p_radiance: the radiance map of the sky, for that queue.
	AtomLightImages begin_light(bool p_beside, RID p_radiance, uint32_t p_radiance_version, uint64_t p_frame);
	// Always needed after begin_light() returned valid images. p_drawn: they were written.
	void end_light(const AtomLightImages &p_images, bool p_drawn, uint64_t p_frame);

	void set_bridge(const Ref<AtomBridge> &p_bridge) { bridge = p_bridge; }
	// The world of the scene that render() shows. It has to be selected in Atom.
	void set_world(uint32_t p_world);

	~AtomViewport();
};
