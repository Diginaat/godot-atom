/**************************************************************************/
/*  register_types.cpp                                                    */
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

#include "register_types.h"

#ifdef RD_ENABLED
#include "pxtgi_3d.h"
#include "pxtgi_effect.h"
#include "pxtgi_emission_meter.h"

#include "core/config/project_settings.h"
#include "core/object/class_db.h"

#ifdef TOOLS_ENABLED
#include "editor/pxtgi_emission_dialog.h"
#endif
#endif

void initialize_pxtgi_module(ModuleInitializationLevel p_level) {
#ifdef RD_ENABLED
	if (p_level == MODULE_INITIALIZATION_LEVEL_SCENE) {
		GLOBAL_DEF_RST("rendering/pxtgi/hardware_ray_tracing", true);
		GDREGISTER_CLASS(PXTGI3D);
		GDREGISTER_CLASS(PXTGIEmissionMeter);
		GDREGISTER_INTERNAL_CLASS(PXTGIEffect);
		GDREGISTER_INTERNAL_CLASS(PXTGICaptureEffect);
		AtomLightProvider::singleton.is_active = &PXTGIEffect::has_settings;
		AtomLightProvider::singleton.render = &PXTGIEffect::render_for_atom;
		AtomLightProvider::singleton.use_for_sdfgi = &PXTGI3D::use_for_sdfgi;
		AtomLightProvider::singleton.needs_main_device = &PXTGIEffect::needs_main_device;
		AtomLightProvider::singleton.release_device = &PXTGIEffect::release_device;
	}
#ifdef TOOLS_ENABLED
	if (p_level == MODULE_INITIALIZATION_LEVEL_EDITOR) {
		GDREGISTER_INTERNAL_CLASS(PXTGIEmissionDialog);
		GDREGISTER_INTERNAL_CLASS(EditorInspectorPluginPXTGI);
		GDREGISTER_INTERNAL_CLASS(PXTGIEditorPlugin);
		EditorPlugins::add_by_type<PXTGIEditorPlugin>();
	}
#endif
#endif
}

void uninitialize_pxtgi_module(ModuleInitializationLevel p_level) {
#ifdef RD_ENABLED
	if (p_level == MODULE_INITIALIZATION_LEVEL_SCENE) {
		AtomLightProvider::singleton = AtomLightProvider();
		PXTGIEffect::free_shared();
		PXTGI3D::free_shared();
	}
#endif
}
