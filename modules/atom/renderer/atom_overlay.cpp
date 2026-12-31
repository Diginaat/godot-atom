/**************************************************************************/
/*  atom_overlay.cpp                                                      */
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
#include "atom_overlay.h"

#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using RendererRD::MaterialStorage;

#define RB_SCOPE_OVERLAY SNAME("atom_overlay")
#define RB_COLOR SNAME("color")
#define RB_COLOR_MSAA SNAME("color_msaa")
#define RB_DEPTH SNAME("depth")

AtomOverlay::Target AtomOverlay::begin(const Ref<RenderSceneBuffersRD> &p_buffers, const Size2i &p_size, RID p_color, RID p_depth) {
	const RD::DataFormat color_format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	const RSE::ViewportMSAA msaa = p_buffers->get_msaa_3d();
	const bool use_msaa = msaa != RSE::VIEWPORT_MSAA_DISABLED;
	const RD::TextureSamples samples = p_buffers->get_texture_samples();

	// The buffers of a viewport forget their textures when its size or MSAA changes.
	if (!p_buffers->has_texture(RB_SCOPE_OVERLAY, RB_COLOR)) {
		p_buffers->create_texture(RB_SCOPE_OVERLAY, RB_COLOR, color_format, RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT, RD::TEXTURE_SAMPLES_1, p_size, 1);
		if (use_msaa) {
			p_buffers->create_texture(RB_SCOPE_OVERLAY, RB_COLOR_MSAA, color_format, RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT, samples, p_size, 1);
		}
		p_buffers->create_texture(RB_SCOPE_OVERLAY, RB_DEPTH, RenderSceneBuffersRD::get_depth_format(false, use_msaa, true), RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, samples, p_size, 1);
	}
	const Target target = { p_buffers->get_texture(RB_SCOPE_OVERLAY, use_msaa ? RB_COLOR_MSAA : RB_COLOR), p_buffers->get_texture(RB_SCOPE_OVERLAY, RB_DEPTH) };
	const RID framebuffer = FramebufferCacheRD::get_singleton()->get_cache(target.color, target.depth);

	const RID shader_rd = shader.version_get_shader(shader_version, 0);
	if (!pipelines_ready[msaa]) {
		RD::PipelineMultisampleState multisample;
		multisample.sample_count = samples;
		RD::PipelineDepthStencilState depth_stencil;
		depth_stencil.enable_depth_test = true;
		depth_stencil.enable_depth_write = true;
		depth_stencil.depth_compare_operator = RD::COMPARE_OP_ALWAYS;
		pipelines[msaa].setup(shader_rd, RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), multisample, depth_stencil, RD::PipelineColorBlendState::create_disabled());
		pipelines_ready[msaa] = true;
	}

	// While a window is being resized Atom's image has another size. Depth must not be interpolated over edges.
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	const RID linear = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	const RID nearest = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	const RD::Uniform source_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ linear, p_color }));
	const RD::Uniform source_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ nearest, p_depth }));

	RenderingDevice *rd = RD::get_singleton();
	RD::DrawListID list = rd->draw_list_begin(framebuffer, RD::DRAW_CLEAR_ALL, Vector<Color>({ Color() }));
	rd->draw_list_bind_render_pipeline(list, pipelines[msaa].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(framebuffer)));
	rd->draw_list_bind_uniform_set(list, UniformSetCacheRD::get_singleton()->get_cache(shader_rd, 0, source_color, source_depth), 0);
	rd->draw_list_draw(list, false, 1u, 3u);
	rd->draw_list_end();
	return target;
}

RID AtomOverlay::end(const Ref<RenderSceneBuffersRD> &p_buffers) {
	const RID color = p_buffers->get_texture(RB_SCOPE_OVERLAY, RB_COLOR);
	if (p_buffers->has_texture(RB_SCOPE_OVERLAY, RB_COLOR_MSAA)) {
		RD::get_singleton()->texture_resolve_multisample(p_buffers->get_texture(RB_SCOPE_OVERLAY, RB_COLOR_MSAA), color);
	}
	return color;
}

AtomOverlay::AtomOverlay() {
	shader.initialize({ "" });
	shader_version = shader.version_create();
}

AtomOverlay::~AtomOverlay() {
	for (PipelineCacheRD &pipeline : pipelines) {
		pipeline.clear();
	}
	shader.version_free(shader_version);
}
