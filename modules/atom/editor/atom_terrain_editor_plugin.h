/**************************************************************************/
/*  atom_terrain_editor_plugin.h                                          */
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

#include "../atom_terrain.h"
#include "../atom_vegetation.h"

#include "editor/plugins/editor_plugin.h"

class Camera3D;
class HBoxContainer;
class Label;
class OptionButton;
class SpinBox;

// Brushes to shape and paint an AtomTerrain in the 3D editor.
class AtomTerrainEditorPlugin : public EditorPlugin {
	GDCLASS(AtomTerrainEditorPlugin, EditorPlugin);

	enum Tool {
		TOOL_SELECT, // The mouse works as always.
		TOOL_RAISE,
		TOOL_LOWER,
		TOOL_SMOOTH,
		TOOL_FLATTEN,
		TOOL_PAINT,
		TOOL_HOLE,
		TOOL_FILL_HOLE,
		TOOL_ADD_PLANTS,
		TOOL_REMOVE_PLANTS,
		TOOL_RESET_PLANTS,
		TOOL_ADD_REGION,
		TOOL_REMOVE_REGION,
	};

	struct Before {
		Ref<Image> heights;
		Ref<Image> layers;
		TypedDictionary<StringName, Image> plants;
	};

	ObjectID terrain_id;
	ObjectID camera_id; // Of the view with the mouse.
	HBoxContainer *toolbar = nullptr;
	OptionButton *tool_button = nullptr;
	Label *radius_label = nullptr;
	SpinBox *radius_box = nullptr;
	Label *strength_label = nullptr;
	SpinBox *strength_box = nullptr;
	Label *layer_label = nullptr;
	OptionButton *layer_button = nullptr;
	Label *plant_label = nullptr;
	OptionButton *plant_button = nullptr;

	bool has_cursor = false;
	Vector3 cursor;
	bool is_painting = false;
	bool is_inverted = false; // Shift: lower instead of raise, and so on.
	float flatten_height = 0.0f;
	HashMap<Vector2i, Before> stroke; // The regions that it changed, as they were.
	Ref<AtomPlant> named_plant; // That got its paint name in this stroke.

	AtomTerrain *_get_terrain() const { return ObjectDB::get_instance<AtomTerrain>(terrain_id); }
	Tool _get_tool() const;
	void _tool_selected(int p_index);
	static bool _is_plant_tool(Tool p_tool) { return p_tool >= TOOL_ADD_PLANTS && p_tool <= TOOL_RESET_PLANTS; }
	void _update_layers();
	void _update_plants();
	Ref<AtomPlant> _get_plant() const;
	bool _name_plant();
	static AtomTerrain *_find_terrain(Object *p_object);
	void _move_cursor(Camera3D *p_camera, const Vector2 &p_position);
	void _apply(float p_delta);
	void _end_stroke();
	void _change_region(bool p_add);

protected:
	void _notification(int p_what);

public:
	virtual String get_plugin_name() const override { return "AtomTerrain"; }
	virtual bool handles(Object *p_object) const override { return _find_terrain(p_object) != nullptr; }
	virtual void edit(Object *p_object) override;
	virtual void make_visible(bool p_visible) override;
	virtual void save_external_data() override;
	virtual EditorPlugin::AfterGUIInput forward_3d_gui_input(Camera3D *p_camera, const Ref<InputEvent> &p_event) override;
	virtual void forward_3d_draw_over_viewport(Control *p_overlay) override;

	AtomTerrainEditorPlugin();
};
