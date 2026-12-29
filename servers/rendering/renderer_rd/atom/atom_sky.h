/**************************************************************************/
/*  atom_scene.h                                                          */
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

#include "servers/rendering/renderer_rd/atom/atom_bridge.h"
#include "servers/rendering/renderer_rd/environment/sky.h"
#include "servers/rendering/renderer_rd/pipeline_deferred_rd.h"
#include "servers/rendering/renderer_rd/shaders/environment/atom_sky.glsl.gen.h"

class RenderDataRD;
struct SpeedAtomSceneAtmosphere;

// What an Environment asks for, with exposure and energy applied. Colors are linear.
struct AtomEnvironment {
	Color background;
	Color ambient;
	Color reflection;
	float ambient_sky_mix = 0.0; // How much of the ambient light comes from the sky.
	float reflection_sky_mix = 0.0;
	bool sky_background = false;
	RID sky; // Null when nothing uses it.
	Basis sky_orientation;
	float sky_energy = 1.0;

	bool has_sky_light() const { return ambient_sky_mix > 0.0 || reflection_sky_mix > 0.0; }
};

// Copies one of Godot's radiance octmaps to a cubemap for Atom.
class AtomCubemapFilter {
	AtomSkyShaderRD shader;
	RID shader_version;
	PipelineDeferredRD pipeline;

public:
	static constexpr int FACES = 6;
	static constexpr int SPECULAR_MIPS = 6;

	struct PushConstant {
		float orientation[12];
		float color[3];
		float sky_mix;
		float border_size[2];
		float max_roughness_lod;
		uint32_t size;
		uint32_t mip;
		float roughness;
		uint32_t diffuse;
		uint32_t pad;
	};

	// Sets everything that does not depend on the color and target.
	static PushConstant create_push_constant(const Basis &p_world_to_radiance, float p_border_size);

	void draw(RID p_radiance, RID p_target, const PushConstant &p_push_constant);
	void draw_specular(RID p_radiance, const RID *p_mips, int p_size, PushConstant p_push_constant);

	// With arrays the roughness selects a layer of the radiance, otherwise a mipmap.
	AtomCubemapFilter(bool p_radiance_arrays);
	~AtomCubemapFilter();
};

// Lets Godot draw its sky into cubemaps that Atom shares, for the background, ambient light and reflections.
// Atom shows what was drawn here one frame later. Everything here must be called on the rendering thread.
class AtomSky {
	static constexpr int FACES = AtomCubemapFilter::FACES;
	static constexpr int SPECULAR_MIPS = AtomCubemapFilter::SPECULAR_MIPS;
	static constexpr int MIN_SPECULAR_SIZE = 256;
	static constexpr int DIFFUSE_SIZE = 32;
	static constexpr int HIDDEN_TILES = 4; // Along one side of a face.
	static constexpr uint32_t ALL_FACES = (1 << FACES) - 1;

	struct Images;

	Ref<AtomBridge> bridge;
	Images *images = nullptr;
	bool failed = false;

	AtomCubemapFilter filter;

	RID sky; // That the images show.
	Basis orientation;
	float energy = 1.0;
	uint32_t content_version = 0; // Of the sky, when it was drawn last.
	uint32_t radiance_version = 0;
	uint32_t dirty_faces = ALL_FACES;
	int hidden_tile = 0; // The next one to draw while the sky keeps changing.
	Vector<uint8_t> light_settings; // Of the light images.
	bool light_drawn = false;
	bool background_ready = false; // Atom may use the image.
	bool light_ready = false;

	Vector<uint8_t> atmosphere_settings; // That Atom has.
	bool atmosphere_failed = false;
	int atmosphere_redraws = 0; // Until the sky shows the last change for certain.
	float atmosphere_altitude = 0.0; // Of the camera when the sky was drawn, in kilometers.
	RID atmosphere_image;

	bool written = false; // Something was drawn and Atom does not know it yet.
	uint64_t written_frame = 0;

	bool _create_images(int p_specular_size);
	bool _create_atmosphere_image();
	bool _set_atmosphere(const SpeedAtomSceneAtmosphere &p_description); // Returns whether it changed.
	void _update_atmosphere(RendererRD::SkyRD &p_sky, const RenderDataRD *p_render_data, const AtomEnvironment &p_environment, RendererRD::SkyRD::Sky *p_source);
	bool _draw_background(RendererRD::SkyRD &p_sky, const RenderDataRD *p_render_data, const AtomEnvironment &p_environment, double p_time, bool p_changed); // Returns whether it drew something.
	bool _draw_light(RendererRD::SkyRD &p_sky, const AtomEnvironment &p_environment, bool p_radiance_changed);

public:
	// Call this after publishing the textures, before Atom renders.
	void begin_frame(uint64_t p_frame);
	void draw(RendererRD::SkyRD &p_sky, const RenderDataRD *p_render_data, const AtomEnvironment &p_environment, double p_time, uint64_t p_frame);

	void remove_atmosphere(); // For an environment without a sky.
	void send_atmosphere(); // Again, after Atom had that of another sky.

	bool is_background_ready() const { return background_ready; }
	bool is_light_ready() const { return light_ready; }

	AtomSky(const Ref<AtomBridge> &p_bridge, bool p_radiance_arrays);
	~AtomSky();
};