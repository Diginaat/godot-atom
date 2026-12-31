/**************************************************************************/
/*  atom_light.h                                                          */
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

#include "core/math/vector2i.h"
#include "core/templates/rid.h"

class RenderDataRD;
class RenderingDevice;

// What a light provider reads and writes for a viewport. All images have the size of the viewport.
struct AtomLightImages {
	Size2i size;
	// The device that all of these belong to, and that has to do the work. Null for the main one. Otherwise it runs beside the start of
	// Atom's next frame, on a compute queue, and nothing of the main device can be used.
	RenderingDevice *device = nullptr;

	// Of the frame that Atom has just drawn, in the formats of Forward+.
	RID depth;
	RID normal_roughness; // in view space
	RID color; // opaque objects and sky before tonemapping, linear with the primaries of sRGB

	// For the next frame of Atom. Alpha is the part of Atom's own ambient light or reflection that this replaces.
	RID ambient; // to be multiplied by the albedo
	RID reflection;
	RID guide; // the surface that the light belongs to: its normal in world space, and its distance along the view
	RID blurred; // in its corner: a small, strongly blurred copy of the ambient light, for transparent surfaces
	int blurred_slot = 0; // which of the two places for it, next to each other

	RID sky; // Only on another device: the roughest level of the sky's radiance map. Null without a sky.

	bool is_valid() const { return guide.is_valid() && blurred.is_valid(); }
};

// Calculates indirect light for Atom's image. Everything runs on the rendering thread.
struct AtomLightProvider {
	bool (*is_active)(RID p_scenario) = nullptr;
	bool (*render)(const RenderDataRD *p_render_data, RID p_scenario, const AtomLightImages &p_images) = nullptr; // false if it drew nothing
	// Atom has no SDFGI. Tells in every frame whether the environment asks for it, so that the provider can replace it.
	void (*use_for_sdfgi)(RID p_scenario, bool p_enabled, float p_energy) = nullptr;

	// Whether the light of this world can only be calculated on the main device.
	bool (*needs_main_device)(RID p_scenario) = nullptr;
	// This device is about to be freed.
	void (*release_device)(RenderingDevice *p_device) = nullptr;

	static AtomLightProvider singleton; // Filled in by a module.
};

inline AtomLightProvider AtomLightProvider::singleton;
