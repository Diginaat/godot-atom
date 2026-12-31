/**************************************************************************/
/*  register_types.cpp                                                      */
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

#include "atom_material.h"
#include "atom_material_file.h"
#include "atom_plant.h"
#include "atom_scene_streamer.h"
#include "atom_terrain.h"
#include "atom_terrain_data.h"
#include "atom_vegetation.h"

#include "core/object/class_db.h"

#ifdef TOOLS_ENABLED
#include "editor/atom_material_conversion_plugin.h"
#include "editor/atom_terrain_editor_plugin.h"

#include "editor/editor_node.h"

static void _editor_init() {
	Ref<AtomMaterialConversionPlugin> plugin;
	plugin.instantiate();
	EditorNode::get_singleton()->add_resource_conversion_plugin(plugin);
}
#endif

static Ref<ResourceFormatLoaderAtomMaterial> resource_loader_atom_material;
static Ref<ResourceFormatSaverAtomMaterial> resource_saver_atom_material;

void initialize_atom_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SCENE) {
		AtomMaterial::initialize_types();
		GDREGISTER_CLASS(AtomMaterial);
		GDREGISTER_CLASS(AtomTerrainRegion);
		GDREGISTER_CLASS(AtomTerrainData);
		GDREGISTER_CLASS(AtomTerrain);
		GDREGISTER_CLASS(AtomPlant);
		GDREGISTER_CLASS(AtomVegetation);
		GDREGISTER_CLASS(AtomSceneStreamer);
		// In front, as Godot's own binary format has the same extension.
		resource_loader_atom_material.instantiate();
		ResourceLoader::add_resource_format_loader(resource_loader_atom_material, true);
		resource_saver_atom_material.instantiate();
		ResourceSaver::add_resource_format_saver(resource_saver_atom_material, true);
	}
#ifdef TOOLS_ENABLED
	if (p_level == MODULE_INITIALIZATION_LEVEL_EDITOR) {
		EditorNode::add_init_callback(_editor_init);
		EditorPlugins::add_by_type<AtomTerrainEditorPlugin>();
	}
#endif
}

void uninitialize_atom_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SCENE) {
		ResourceLoader::remove_resource_format_loader(resource_loader_atom_material);
		resource_loader_atom_material.unref();
		ResourceSaver::remove_resource_format_saver(resource_saver_atom_material);
		resource_saver_atom_material.unref();
		AtomMaterial::free_shaders();
		AtomTerrain::free_shader();
	}
}
