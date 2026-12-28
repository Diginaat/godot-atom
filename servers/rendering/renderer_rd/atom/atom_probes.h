/**************************************************************************/
/*  atom_probes.h                                                         */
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
#include "servers/rendering/renderer_rd/atom/atom_sky.h"
#include "servers/rendering/renderer_scene_cull.h"

// Gives Atom the reflection probes of a scenario. Godot draws and blurs what a probe sees with Forward+, and this copies the
// result to a cubemap that Atom shares. Atom shows it one frame later.
// Everything here must be called on the rendering thread.
class AtomProbes {
	struct Probe {
		RID image; // Null until the first reflection is complete.
		RID mips[AtomCubemapFilter::SPECULAR_MIPS];
		int image_size = 0;
		uint64_t version = 0; // Of the reflection in the image.
		Basis orientation;
		bool ready = false; // Atom may use the image.
		uint64_t drawn_frame = 0;
		Vector<uint8_t> sent; // The description that Atom has.
	};

	struct Api;

	Ref<AtomBridge> bridge;
	Api *api = nullptr;
	AtomCubemapFilter filter;
	HashMap<RID, Probe> probes;
	HashMap<RID, LocalVector<RID>> atlas_views; // One view per reflection, by the texture of the atlas. Freed with that texture.

	bool _check(int32_t p_status, const char *p_what) const;
	RID _get_atlas_view(RID p_reflections, uint32_t p_index);
	bool _create_image(RID p_instance, Probe &r_probe, int p_size);
	void _draw(RID p_instance, Probe &r_probe, RID p_probe_instance, const Basis &p_orientation, uint64_t p_frame);
	void _send(RID p_instance, Probe &r_probe, const RendererSceneCull::Instance &p_source, float p_exposure);
	void _free(RID p_instance, Probe &r_probe);

public:
	// Of an instance with a reflection probe.
	void add(RID p_instance);
	void remove(RID p_instance);
	void clear();

	// Call this after publishing the textures, before Atom renders.
	void update(float p_exposure, uint64_t p_frame);

	AtomProbes(const Ref<AtomBridge> &p_bridge);
	~AtomProbes();
};
