/**************************************************************************/
/*  atom_terrain_editor_plugin.cpp                                        */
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

#include "atom_terrain_editor_plugin.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "editor/editor_node.h"
#include "editor/editor_undo_redo_manager.h"
#include "scene/3d/camera_3d.h"
#include "scene/gui/box_container.h"
#include "scene/gui/label.h"
#include "scene/gui/option_button.h"
#include "scene/gui/spin_box.h"

static TypedDictionary<StringName, Image> _copy_plants(const Ref<AtomTerrainRegion> &p_region) {
	TypedDictionary<StringName, Image> result;
	for (const KeyValue<Variant, Variant> &E : p_region->get_plants()) {
		result[E.key] = Ref<Image>(E.value)->duplicate();
	}
	return result;
}

// The one that is selected, or the one with the plants that are.
AtomTerrain *AtomTerrainEditorPlugin::_find_terrain(Object *p_object) {
	const AtomVegetation *vegetation = Object::cast_to<AtomVegetation>(p_object);
	return Object::cast_to<AtomTerrain>(vegetation ? vegetation->get_parent() : p_object);
}

AtomTerrainEditorPlugin::Tool AtomTerrainEditorPlugin::_get_tool() const {
	return Tool(tool_button->get_selected_id());
}

void AtomTerrainEditorPlugin::_tool_selected(int p_index) {
	const Tool tool = _get_tool();
	const bool has_brush = tool >= TOOL_RAISE && tool <= TOOL_RESET_PLANTS;
	const bool has_strength = has_brush && tool != TOOL_HOLE && tool != TOOL_FILL_HOLE;
	radius_label->set_visible(has_brush);
	radius_box->set_visible(has_brush);
	strength_label->set_visible(has_strength);
	strength_box->set_visible(has_strength);
	layer_label->set_visible(tool == TOOL_PAINT);
	layer_button->set_visible(tool == TOOL_PAINT);
	plant_label->set_visible(_is_plant_tool(tool));
	plant_button->set_visible(_is_plant_tool(tool));
	if (_is_plant_tool(tool)) {
		_update_plants();
	}
	has_cursor = false;
	update_overlays();
}

void AtomTerrainEditorPlugin::_update_layers() {
	const AtomTerrain *terrain = _get_terrain();
	const int selected = layer_button->get_selected();
	layer_button->clear();
	if (!terrain) {
		return;
	}
	const TypedArray<Material> layers = terrain->get_layers();
	for (int i = 0; i < layers.size(); i++) {
		const Ref<Material> material = layers[i];
		String name = material.is_valid() ? material->get_name() : String();
		if (name.is_empty() && material.is_valid()) {
			name = material->get_path().get_file().get_basename();
		}
		layer_button->add_item(name.is_empty() ? itos(i) : vformat("%d: %s", i, name), i);
	}
	if (layer_button->get_item_count() > 0) {
		layer_button->select(CLAMP(selected, 0, layer_button->get_item_count() - 1));
	}
}

void AtomTerrainEditorPlugin::_update_plants() {
	const AtomTerrain *terrain = _get_terrain();
	const Ref<AtomPlant> selected = _get_plant();
	plant_button->clear();
	if (!terrain) {
		return;
	}
	for (int i = 0; i < terrain->get_child_count(); i++) {
		const AtomVegetation *vegetation = Object::cast_to<AtomVegetation>(terrain->get_child(i));
		if (!vegetation) {
			continue;
		}
		const TypedArray<AtomPlant> plants = vegetation->get_plants();
		for (int j = 0; j < plants.size(); j++) {
			const Ref<AtomPlant> plant = plants[j];
			if (plant.is_null()) {
				continue;
			}
			String name = plant->get_paint_name();
			if (name.is_empty()) {
				name = plant->get_name();
			}
			if (name.is_empty() && plant->get_mesh().is_valid()) {
				const Ref<Mesh> mesh = plant->get_mesh();
				name = mesh->get_name().is_empty() && !mesh->is_built_in() ? mesh->get_path().get_file().get_basename() : mesh->get_name();
			}
			plant_button->add_item(name.is_empty() ? vformat(TTR("Plant %d"), j) : name);
			plant_button->set_item_metadata(-1, plant);
			if (plant == selected) {
				plant_button->select(plant_button->get_item_count() - 1);
			}
		}
	}
}

Ref<AtomPlant> AtomTerrainEditorPlugin::_get_plant() const {
	return plant_button->get_selected() >= 0 ? Ref<AtomPlant>(plant_button->get_selected_metadata()) : Ref<AtomPlant>();
}

// Gives the plant a name that no other plant here has. Returns false when there is no plant.
bool AtomTerrainEditorPlugin::_name_plant() {
	const Ref<AtomPlant> plant = _get_plant();
	if (plant.is_null()) {
		return false;
	}
	if (!plant->get_paint_name().is_empty()) {
		return true;
	}
	HashSet<StringName> used;
	for (int i = 0; i < plant_button->get_item_count(); i++) {
		used.insert(Ref<AtomPlant>(plant_button->get_item_metadata(i))->get_paint_name());
	}
	// Nor a name of plants that were there before.
	for (const KeyValue<Vector2i, Ref<AtomTerrainRegion>> &E : _get_terrain()->get_data()->get_region_map()) {
		for (const KeyValue<Variant, Variant> &F : E.value->get_plants()) {
			used.insert(F.key);
		}
	}
	const String base = plant_button->get_item_text(plant_button->get_selected());
	String name = base;
	for (int i = 2; used.has(name); i++) {
		name = vformat("%s %d", base, i);
	}
	plant->set_paint_name(name);
	named_plant = plant;
	return true;
}

void AtomTerrainEditorPlugin::_move_cursor(Camera3D *p_camera, const Vector2 &p_position) {
	has_cursor = false;
	camera_id = p_camera->get_instance_id();
	const AtomTerrain *terrain = _get_terrain();
	if (!terrain || terrain->get_data().is_null() || _get_tool() == TOOL_SELECT) {
		return;
	}
	const Vector3 from = p_camera->project_ray_origin(p_position);
	const Vector3 to = from + p_camera->project_ray_normal(p_position) * p_camera->get_far();
	const Variant hit = terrain->get_data()->intersect_segment(from, to);
	if (hit.get_type() == Variant::VECTOR3) {
		cursor = hit;
		has_cursor = true;
		return;
	}
	// Next to the ground and in its holes.
	Vector3 on_plane;
	if (Plane(Vector3(0, 1, 0), is_painting ? cursor.y : 0.0f).intersects_segment(from, to, &on_plane)) {
		cursor = on_plane;
		has_cursor = true;
	}
}

void AtomTerrainEditorPlugin::_apply(float p_delta) {
	AtomTerrain *terrain = _get_terrain();
	if (!terrain || terrain->get_data().is_null()) {
		return;
	}
	const Ref<AtomTerrainData> ground = terrain->get_data();
	const float radius = radius_box->get_value();
	const float size = ground->get_region_size() * ground->get_spacing();
	const Vector2i first = Vector2i(Math::floor((cursor.x - radius) / size), Math::floor((cursor.z - radius) / size));
	const Vector2i last = Vector2i(Math::floor((cursor.x + radius) / size), Math::floor((cursor.z + radius) / size));
	for (int z = first.y; z <= last.y; z++) {
		for (int x = first.x; x <= last.x; x++) {
			const Vector2i location = Vector2i(x, z);
			const Ref<AtomTerrainRegion> region = ground->get_region(location);
			if (region.is_valid() && region->has_size(ground->get_region_size()) && !stroke.has(location)) {
				stroke[location] = { region->get_heights()->duplicate(), region->get_layers()->duplicate(), _copy_plants(region) };
			}
		}
	}

	const float strength = strength_box->get_value();
	const float part = 1.0f - Math::pow(1.0f - CLAMP(strength, 0.0f, 0.999f), p_delta * 10.0f); // The same at every frame rate.
	switch (_get_tool()) {
		case TOOL_RAISE:
		case TOOL_LOWER: {
			const bool raises = (_get_tool() == TOOL_RAISE) != is_inverted;
			ground->apply_brush(raises ? AtomTerrainData::BRUSH_RAISE : AtomTerrainData::BRUSH_LOWER, cursor, radius, strength * radius * p_delta);
		} break;
		case TOOL_SMOOTH: {
			ground->apply_brush(AtomTerrainData::BRUSH_SMOOTH, cursor, radius, part);
		} break;
		case TOOL_FLATTEN: {
			ground->apply_brush(AtomTerrainData::BRUSH_FLATTEN, cursor, radius, part, flatten_height);
		} break;
		case TOOL_PAINT: {
			if (layer_button->get_selected() >= 0) {
				ground->apply_brush(AtomTerrainData::BRUSH_LAYER, cursor, radius, part, layer_button->get_selected_id());
			}
		} break;
		case TOOL_HOLE:
		case TOOL_FILL_HOLE: {
			const bool digs = (_get_tool() == TOOL_HOLE) != is_inverted;
			ground->apply_brush(digs ? AtomTerrainData::BRUSH_HOLE : AtomTerrainData::BRUSH_FILL_HOLE, cursor, radius, 1.0f);
		} break;
		case TOOL_ADD_PLANTS:
		case TOOL_REMOVE_PLANTS:
		case TOOL_RESET_PLANTS: {
			if (const Ref<AtomPlant> plant = _get_plant(); plant.is_valid()) {
				const float amount = _get_tool() == TOOL_RESET_PLANTS ? 0.0f : ((_get_tool() == TOOL_ADD_PLANTS) != is_inverted ? 1.0f : -1.0f);
				ground->paint_plants(plant->get_paint_name(), cursor, radius, part, amount);
			}
		} break;
		default: {
		} break;
	}
}

void AtomTerrainEditorPlugin::_end_stroke() {
	is_painting = false;
	set_process(false);
	AtomTerrain *terrain = _get_terrain();
	if (!terrain || terrain->get_data().is_null() || stroke.is_empty()) {
		stroke.clear();
		named_plant.unref();
		return;
	}
	const Ref<AtomTerrainData> ground = terrain->get_data();
	EditorUndoRedoManager *undo_redo = EditorUndoRedoManager::get_singleton();
	const bool has_plants = _is_plant_tool(_get_tool());
	undo_redo->create_action(has_plants ? TTR("Paint Plants") : TTR("Change Terrain"), UndoRedo::MERGE_DISABLE, terrain);
	if (named_plant.is_valid()) {
		undo_redo->add_do_property(named_plant.ptr(), "paint_name", named_plant->get_paint_name());
		undo_redo->add_undo_property(named_plant.ptr(), "paint_name", StringName());
		named_plant->set_edited(true);
		named_plant.unref();
	}
	for (const KeyValue<Vector2i, Before> &E : stroke) {
		const Ref<AtomTerrainRegion> region = ground->get_region(E.key);
		if (region.is_null()) {
			continue;
		}
		if (has_plants) {
			undo_redo->add_do_property(region.ptr(), "plants", _copy_plants(region));
			undo_redo->add_undo_property(region.ptr(), "plants", E.value.plants);
		} else {
			undo_redo->add_do_property(region.ptr(), "heights", region->get_heights()->duplicate());
			undo_redo->add_do_property(region.ptr(), "layers", region->get_layers()->duplicate());
			undo_redo->add_undo_property(region.ptr(), "heights", E.value.heights);
			undo_redo->add_undo_property(region.ptr(), "layers", E.value.layers);
		}
		region->set_edited(true);
	}
	ground->set_edited(true); // So that saving the scene also saves a terrain in a file of its own.
	undo_redo->commit_action(false);
	stroke.clear();
}

void AtomTerrainEditorPlugin::_change_region(bool p_add) {
	AtomTerrain *terrain = _get_terrain();
	if (!terrain || terrain->get_data().is_null()) {
		return;
	}
	const Ref<AtomTerrainData> ground = terrain->get_data();
	const float size = ground->get_region_size() * ground->get_spacing();
	const Vector2i location = Vector2i(Math::floor(cursor.x / size), Math::floor(cursor.z / size));
	const Ref<AtomTerrainRegion> region = ground->get_region(location);
	if (region.is_valid() == p_add) {
		return;
	}
	EditorUndoRedoManager *undo_redo = EditorUndoRedoManager::get_singleton();
	undo_redo->create_action(p_add ? TTR("Add Terrain Region") : TTR("Remove Terrain Region"), UndoRedo::MERGE_DISABLE, terrain);
	if (p_add) {
		// At the height of the ground beside it.
		float height = 0.0f;
		const Vector2i middle = location * ground->get_region_size() + Vector2i(1, 1) * (ground->get_region_size() / 2);
		for (const Vector2i &step : { Vector2i(-1, 0), Vector2i(1, 0), Vector2i(0, -1), Vector2i(0, 1) }) {
			const float beside = ground->get_point_height(middle + step * (ground->get_region_size() / 2 + 1));
			if (!Math::is_nan(beside)) {
				height = beside;
				break;
			}
		}
		undo_redo->add_do_method(ground.ptr(), "create_region", location, height);
		undo_redo->add_undo_method(ground.ptr(), "remove_region", location);
	} else {
		undo_redo->add_do_method(ground.ptr(), "remove_region", location);
		undo_redo->add_undo_method(ground.ptr(), "set_region", location, region);
	}
	ground->set_edited(true);
	undo_redo->commit_action();
}

void AtomTerrainEditorPlugin::_notification(int p_what) {
	if (p_what == NOTIFICATION_PROCESS && is_painting && has_cursor) {
		_apply(MIN(get_process_delta_time(), 0.1));
		update_overlays();
	}
}

void AtomTerrainEditorPlugin::edit(Object *p_object) {
	if (is_painting) {
		_end_stroke();
	}
	const AtomTerrain *terrain = _find_terrain(p_object);
	terrain_id = terrain ? terrain->get_instance_id() : ObjectID();
	has_cursor = false;
	_update_layers();
	_update_plants();
}

void AtomTerrainEditorPlugin::make_visible(bool p_visible) {
	toolbar->set_visible(p_visible);
	if (!p_visible) {
		edit(nullptr);
	}
	update_overlays();
}

void AtomTerrainEditorPlugin::save_external_data() {
	AtomTerrainData::save_all_regions();
}

EditorPlugin::AfterGUIInput AtomTerrainEditorPlugin::forward_3d_gui_input(Camera3D *p_camera, const Ref<InputEvent> &p_event) {
	const Tool tool = _get_tool();
	if (!_get_terrain() || tool == TOOL_SELECT) {
		return AFTER_GUI_INPUT_PASS;
	}
	if (const Ref<InputEventMouseMotion> motion = p_event; motion.is_valid()) {
		is_inverted = motion->is_shift_pressed();
		_move_cursor(p_camera, motion->get_position());
		update_overlays();
		return is_painting ? AFTER_GUI_INPUT_STOP : AFTER_GUI_INPUT_PASS;
	}
	const Ref<InputEventMouseButton> button = p_event;
	if (button.is_null() || button->get_button_index() != MouseButton::LEFT) {
		return AFTER_GUI_INPUT_PASS;
	}
	if (!button->is_pressed()) {
		if (is_painting) {
			_end_stroke();
			return AFTER_GUI_INPUT_STOP;
		}
		return AFTER_GUI_INPUT_PASS;
	}
	if (button->is_alt_pressed()) {
		return AFTER_GUI_INPUT_PASS; // Moves the view.
	}
	is_inverted = button->is_shift_pressed();
	_move_cursor(p_camera, button->get_position());
	if (!has_cursor) {
		return AFTER_GUI_INPUT_STOP;
	}
	if (tool == TOOL_ADD_REGION || tool == TOOL_REMOVE_REGION) {
		_change_region(tool == TOOL_ADD_REGION);
		return AFTER_GUI_INPUT_STOP;
	}
	_update_layers(); // The materials can have changed.
	if (_is_plant_tool(tool)) {
		_update_plants();
		if (_get_terrain()->get_data().is_null() || !_name_plant()) {
			return AFTER_GUI_INPUT_STOP;
		}
	}
	flatten_height = cursor.y;
	is_painting = true;
	set_process(true);
	return AFTER_GUI_INPUT_STOP;
}

void AtomTerrainEditorPlugin::forward_3d_draw_over_viewport(Control *p_overlay) {
	const AtomTerrain *terrain = _get_terrain();
	const Camera3D *camera = ObjectDB::get_instance<Camera3D>(camera_id);
	if (!has_cursor || !terrain || terrain->get_data().is_null() || !camera) {
		return;
	}
	// Only over the view with the mouse.
	const Vector2 mouse = p_overlay->get_local_mouse_position();
	if (!Rect2(Point2(), p_overlay->get_size()).has_point(mouse)) {
		return;
	}
	const Ref<AtomTerrainData> ground = terrain->get_data();
	const Tool tool = _get_tool();
	LocalVector<Vector3> outline;
	if (tool == TOOL_ADD_REGION || tool == TOOL_REMOVE_REGION) {
		const float size = ground->get_region_size() * ground->get_spacing();
		const Vector3 corner = Vector3(Math::floor(cursor.x / size), 0, Math::floor(cursor.z / size)) * size;
		for (int i = 0; i < 64; i++) {
			const float along = (i % 16) / 16.0f * size;
			const int side = i / 16;
			outline.push_back(corner + (side == 0 ? Vector3(along, 0, 0) : (side == 1 ? Vector3(size, 0, along) : (side == 2 ? Vector3(size - along, 0, size) : Vector3(0, 0, size - along)))));
		}
	} else {
		const float radius = radius_box->get_value();
		for (int i = 0; i < 64; i++) {
			const float angle = Math::TAU * i / 64.0f;
			outline.push_back(Vector3(cursor.x + Math::cos(angle) * radius, 0, cursor.z + Math::sin(angle) * radius));
		}
	}
	for (Vector3 &point : outline) {
		const float height = ground->get_height(point);
		point.y = Math::is_nan(height) ? cursor.y : height;
	}
	const Color color = tool == TOOL_REMOVE_REGION || tool == TOOL_HOLE || tool == TOOL_REMOVE_PLANTS ? Color(1.0, 0.35, 0.3) : Color(1.0, 0.85, 0.3);
	for (uint32_t i = 0; i < outline.size(); i++) {
		const Vector3 &from = outline[i];
		const Vector3 &to = outline[(i + 1) % outline.size()];
		if (!camera->is_position_behind(from) && !camera->is_position_behind(to)) {
			p_overlay->draw_line(camera->unproject_position(from), camera->unproject_position(to), color, 2.0, true);
		}
	}
}

AtomTerrainEditorPlugin::AtomTerrainEditorPlugin() {
	toolbar = memnew(HBoxContainer);
	tool_button = memnew(OptionButton);
	tool_button->set_accessibility_name(TTRC("Terrain Tool"));
	tool_button->add_item(TTRC("Terrain (Experimental): Select"), TOOL_SELECT);
	tool_button->add_item(TTRC("Raise"), TOOL_RAISE);
	tool_button->add_item(TTRC("Lower"), TOOL_LOWER);
	tool_button->add_item(TTRC("Smooth"), TOOL_SMOOTH);
	tool_button->add_item(TTRC("Flatten"), TOOL_FLATTEN);
	tool_button->add_item(TTRC("Paint Layer"), TOOL_PAINT);
	tool_button->add_item(TTRC("Make Hole"), TOOL_HOLE);
	tool_button->add_item(TTRC("Fill Hole"), TOOL_FILL_HOLE);
	tool_button->add_item(TTRC("Add Plants"), TOOL_ADD_PLANTS);
	tool_button->add_item(TTRC("Remove Plants"), TOOL_REMOVE_PLANTS);
	tool_button->add_item(TTRC("Plants by Their Rules"), TOOL_RESET_PLANTS);
	tool_button->add_item(TTRC("Add Region"), TOOL_ADD_REGION);
	tool_button->add_item(TTRC("Remove Region"), TOOL_REMOVE_REGION);
	tool_button->set_tooltip_text(TTRC("Hold Shift to do the opposite when raising, lowering, making or filling holes, and adding or removing plants."));
	tool_button->connect(SceneStringName(item_selected), callable_mp(this, &AtomTerrainEditorPlugin::_tool_selected));
	toolbar->add_child(tool_button);

	const auto add_number = [&](const String &p_name, Label *&r_label, SpinBox *&r_box, double p_min, double p_max, double p_step, double p_value) {
		r_label = memnew(Label);
		r_label->set_text(p_name);
		toolbar->add_child(r_label);
		r_box = memnew(SpinBox);
		r_box->set_accessibility_name(p_name);
		r_box->set_min(p_min);
		r_box->set_max(p_max);
		r_box->set_step(p_step);
		r_box->set_value(p_value);
		toolbar->add_child(r_box);
	};
	add_number(TTRC("Radius"), radius_label, radius_box, 0.5, 500.0, 0.5, 10.0);
	radius_box->set_suffix("m");
	add_number(TTRC("Strength"), strength_label, strength_box, 0.01, 1.0, 0.01, 0.3);

	layer_label = memnew(Label);
	layer_label->set_text(TTRC("Layer"));
	toolbar->add_child(layer_label);
	layer_button = memnew(OptionButton);
	layer_button->set_accessibility_name(TTRC("Layer"));
	toolbar->add_child(layer_button);

	plant_label = memnew(Label);
	plant_label->set_text(TTRC("Plant"));
	toolbar->add_child(plant_label);
	plant_button = memnew(OptionButton);
	plant_button->set_accessibility_name(TTRC("Plant"));
	plant_button->set_tooltip_text(TTRC("The plants of every AtomVegetation below the terrain."));
	toolbar->add_child(plant_button);

	add_control_to_container(CONTAINER_SPATIAL_EDITOR_MENU, toolbar);
	toolbar->hide();
	_tool_selected(0);
}
