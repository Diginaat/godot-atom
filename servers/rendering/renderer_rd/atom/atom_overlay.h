/**************************************************************************/
/*  atom_overlay.h                                                        */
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

#include "servers/rendering/renderer_rd/pipeline_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/effects/atom_overlay.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

// The buffers in which Godot draws over an image of Atom: linear color and depth, with the MSAA setting of the viewport.
class AtomOverlay {
	AtomOverlayShaderRD shader;
	RID shader_version;
	PipelineCacheRD pipelines[RSE::VIEWPORT_MSAA_MAX]; // Set up when they are needed.
	bool pipelines_ready[RSE::VIEWPORT_MSAA_MAX] = {};

public:
	struct Target {
		RID color;
		RID depth;
	};

	// Copies Atom's image and depth. Returns the textures to draw in.
	Target begin(const Ref<RenderSceneBuffersRD> &p_buffers, const Size2i &p_size, RID p_color, RID p_depth);
	// Returns the finished image, with linear colors.
	RID end(const Ref<RenderSceneBuffersRD> &p_buffers);

	AtomOverlay();
	~AtomOverlay();
};
