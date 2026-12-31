/**************************************************************************/
/*  atom_terrain_source.h                                                 */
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

#include "core/math/color.h"
#include "core/math/rect2i.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"

// The ground of a scenario, for Atom's own terrain renderer. A module fills this in. Everything runs on the rendering thread.
struct AtomTerrainSource {
	struct Settings {
		int region_size = 0; // Points along a side, a power of 2.
		float spacing = 1.0; // Between two points.
		float min_height = 0.0; // No point may be outside of these.
		float max_height = 1.0;
		float distance = 4096.0;
		float detail_distance = 128.0;
		float layer_distance = 512.0;
		float layer_fade = 64.0;
		float layer_scale = 1.0;
		bool height_blending = false;
		bool tint = false; // The color textures also color the layers.
		LocalVector<RID> layers; // An AtomMaterial for each.
	};

	// All points with x first. The contents are those of an image, FORMAT_RF and FORMAT_RGBA8.
	struct Region {
		Vector<uint8_t> heights;
		Vector<uint8_t> layers; // The numbers of two layers, how much of the second one is visible, and 1 for a hole.
		RID color; // A texture of the whole region.
		uint64_t version = 0;
		// To send only this part to who has the previous version.
		uint64_t previous_version = 0;
		Rect2i changed;
	};

	RID scenario;
	bool visible = false;
	Settings settings;
	uint64_t version = 0; // Of the settings.
	HashMap<Vector2i, Region> regions;

	static inline HashMap<uint64_t, AtomTerrainSource> all;
	static inline uint64_t last_version = 0;
};
