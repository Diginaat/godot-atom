/**************************************************************************/
/*  render_atom.h                                                         */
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

#include "servers/rendering/renderer_rd/atom/atom_overlay.h"
#include "servers/rendering/renderer_rd/atom/atom_scene.h"
#include "servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.h"

namespace RendererSceneRenderImplementation {

// Renders 3D viewports with O3DE's Atom. Forward+ stays underneath for what Atom does not take over yet:
// reflection probes, baking, orthogonal and stereo cameras, debug views, and viewports of the editor itself.
class RenderAtom : public RenderForwardClustered {
	Ref<AtomBridge> bridge;
	AtomScene *atom_scene = nullptr;
	AtomSky *atom_sky = nullptr; // Null with a fixed model, which comes with its own sky.
	AtomOverlay *overlay = nullptr; // Created when something is drawn over Atom's image.
	PagedArrayPool<RenderGeometryInstance *> overlay_pool;
	PagedArray<RenderGeometryInstance *> overlay_instances; // Of the viewport being rendered.
	RID scenario; // Of the viewport being rendered.
	RID effect_uniform_buffer; // The scene data for compositor effects.
	bool bridge_failed = false;
	bool render_in_editor = false;
	bool default_ssao = true;

	bool _can_render(const Ref<RenderSceneBuffersRD> &p_render_buffers, RID p_reflection_probe, const Projection &p_projection, bool p_orthogonal, uint32_t p_visible_layers) const;
	AtomEnvironment _get_environment(RID p_environment, const Color &p_clear_color, float p_exposure) const;
	AtomPostEffects _get_post_effects(RID p_environment, RID p_camera_attributes, bool p_debanding, float p_z_far) const;
	AtomVolumetricFog _get_volumetric_fog(const RenderDataRD *p_render_data, const AtomEnvironment &p_atom_environment) const;
	uint32_t _get_effect_moments(const RenderDataRD *p_render_data);
	void _run_compositor_effects(RenderDataRD *p_render_data, AtomViewport *p_viewport, const Color &p_default_bg_color);
	bool _render_with_atom(RenderDataRD *p_render_data, const Color &p_default_bg_color);

protected:
	virtual void _render_scene(RenderDataRD *p_render_data, const Color &p_default_bg_color) override;

public:
	virtual void set_scenario(RID p_scenario) override { scenario = p_scenario; }
	virtual void instance_changed(RID p_instance) override;
	virtual void instance_moved(RID p_instance) override;
	virtual bool always_pairs_lights() const override { return false; }
	virtual bool draws_meshes_itself(const Ref<RenderSceneBuffers> &p_render_buffers, const CameraData *p_camera_data, RID p_reflection_probe) const override;

	RenderAtom();
	~RenderAtom();
};

} // namespace RendererSceneRenderImplementation
