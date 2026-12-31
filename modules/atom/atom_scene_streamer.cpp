/**************************************************************************/
/*  atom_scene_streamer.cpp                                               */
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

#include "atom_scene_streamer.h"

#include "core/config/engine.h"
#include "core/io/resource_loader.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "scene/3d/camera_3d.h"
#include "scene/main/instance_placeholder.h"
#include "scene/main/viewport.h"

static constexpr uint32_t MAX_LOADING = 4;
// What entering and leaving the tree can take in one frame. At least one scene does so, however long that takes.
static constexpr uint64_t MAX_FRAME_USEC = 1500;
// Scenes stay a bit longer than needed, or walking around at the edge would load them again and again.
static constexpr float LEAVE_FACTOR = 1.2f;

void AtomSceneStreamer::_collect(Node *p_node) {
	for (int i = 0; i < p_node->get_child_count(); i++) {
		Node *child = p_node->get_child(i);
		InstancePlaceholder *placeholder = Object::cast_to<InstancePlaceholder>(child);
		if (!placeholder) {
			if (!Object::cast_to<AtomSceneStreamer>(child)) { // Which has its own distance.
				_collect(child);
			}
			continue;
		}
		Item item;
		item.placeholder = placeholder;
		item.placeholder_id = placeholder->get_instance_id();
		item.parent = p_node->get_instance_id();
		const Variant transform = placeholder->get(SNAME("transform")); // Null at the place of the parent.
		if (transform.get_type() == Variant::TRANSFORM3D) {
			item.position = Transform3D(transform).origin;
		}
		items.push_back(item);
	}
}

// Finds out what the game has done to it. Returns false when this has nothing to do with it any more.
bool AtomSceneStreamer::_update_item(Item &r_item, const Vector3 &p_view) {
	if (r_item.state == STATE_GONE) {
		return false;
	}
	const Node *parent = ObjectDB::get_instance<Node>(r_item.parent);
	const Node *instance = ObjectDB::get_instance<Node>(r_item.instance);
	const bool is_known = r_item.state == STATE_PRESENT ? instance && instance->get_parent() == parent && !instance->is_queued_for_deletion() : ObjectDB::get_instance(r_item.placeholder_id) && r_item.placeholder->get_parent() == parent;
	if (!parent || !parent->is_inside_tree() || !is_known) {
		if (r_item.state == STATE_PRESENT) {
			memdelete(r_item.placeholder);
		}
		_cancel(r_item);
		r_item.state = STATE_GONE;
		r_item.placeholder = nullptr;
		r_item.scene.unref();
		return false;
	}
	const Node3D *parent_3d = Object::cast_to<Node3D>(parent);
	const Node3D *instance_3d = Object::cast_to<Node3D>(instance);
	const Vector3 place = instance_3d ? instance_3d->get_global_position() : (parent_3d ? parent_3d->get_global_transform().xform(r_item.position) : r_item.position);
	r_item.distance = place.distance_to(p_view);
	return true;
}

void AtomSceneStreamer::_finish_loading(Item &r_item) {
	const String path = r_item.placeholder->get_instance_path();
	r_item.scene = ResourceLoader::load_threaded_get(path);
	r_item.state = STATE_LOADED;
	if (r_item.scene.is_null()) {
		ERR_PRINT(vformat("Cannot load the scene \"%s\".", path));
		r_item.state = STATE_GONE;
	}
}

void AtomSceneStreamer::_build(void *p_item) {
	Item *item = static_cast<Item *>(p_item);
	item->built = item->scene->instantiate();
}

void AtomSceneStreamer::_start_building(int p_item) {
	building = p_item;
	items[p_item].state = STATE_BUILDING;
	build_task = WorkerThreadPool::get_singleton()->add_native_task(&AtomSceneStreamer::_build, &items[p_item], false, "Atom scene streaming");
}

void AtomSceneStreamer::_finish_building() {
	WorkerThreadPool::get_singleton()->wait_for_task_completion(build_task);
	Item &item = items[building];
	item.state = item.built ? STATE_BUILT : STATE_GONE;
	build_task = WorkerThreadPool::INVALID_TASK_ID;
	building = -1;
}

void AtomSceneStreamer::_add_scene(Item &r_item) {
	Node *parent = r_item.placeholder->get_parent();
	Node *instance = r_item.built;
	r_item.built = nullptr;
	r_item.placeholder->prepare_instance(instance);
	const Node *owner = r_item.placeholder->get_owner();
	r_item.owner = owner ? owner->get_instance_id() : ObjectID();
	const int index = r_item.placeholder->get_index();
	r_item.placeholder->set_owner(nullptr);
	parent->remove_child(r_item.placeholder);
	parent->add_child(instance);
	parent->move_child(instance, index);
	r_item.instance = instance->get_instance_id();
	r_item.state = STATE_PRESENT;
	emit_signal(SNAME("scene_loaded"), instance);
}

void AtomSceneStreamer::_remove_scene(Item &r_item) {
	Node *instance = ObjectDB::get_instance<Node>(r_item.instance);
	emit_signal(SNAME("scene_unloading"), instance);
	instance = ObjectDB::get_instance<Node>(r_item.instance);
	Node *parent = ObjectDB::get_instance<Node>(r_item.parent);
	if (!instance || !parent || instance->get_parent() != parent || instance->is_queued_for_deletion()) {
		return; // The game has taken it over just now. The next update finds that out.
	}
	const int index = instance->get_index();
	parent->remove_child(instance);
	instance->queue_free();
	parent->add_child(r_item.placeholder);
	parent->move_child(r_item.placeholder, index);
	Node *owner = ObjectDB::get_instance<Node>(r_item.owner);
	if (owner && owner->is_ancestor_of(r_item.placeholder)) {
		r_item.placeholder->set_owner(owner);
	}
	r_item.instance = ObjectID();
	r_item.scene.unref();
	r_item.state = STATE_AWAY;
}

// Stops what is going on in the background. The placeholder can be gone already.
void AtomSceneStreamer::_cancel(Item &r_item) {
	if (r_item.state == STATE_BUILDING) {
		_finish_building();
	}
	if (r_item.state == STATE_LOADING && ObjectDB::get_instance(r_item.placeholder_id)) {
		_finish_loading(r_item); // Otherwise it stays in memory.
	}
	if (r_item.built) {
		memdelete(r_item.built);
		r_item.built = nullptr;
	}
	if (r_item.state != STATE_PRESENT && r_item.state != STATE_GONE) {
		r_item.scene.unref();
		r_item.state = STATE_AWAY;
	}
}

void AtomSceneStreamer::_cancel_all() {
	for (Item &item : items) {
		_cancel(item);
	}
}

void AtomSceneStreamer::_update(bool p_wait) {
	const Camera3D *camera = is_inside_tree() ? get_viewport()->get_camera_3d() : nullptr;
	if (!camera || items.is_empty()) {
		return;
	}
	const Vector3 view = camera->get_global_position();
	const float leave_distance = distance * LEAVE_FACTOR;
	const uint64_t start = OS::get_singleton()->get_ticks_usec();
	const auto has_time = [&]() { return p_wait || OS::get_singleton()->get_ticks_usec() - start < MAX_FRAME_USEC; };

	struct Near {
		float distance;
		uint32_t item;
		bool operator<(const Near &p_other) const { return distance < p_other.distance; }
	};
	LocalVector<Near> order;
	uint32_t loading = 0;
	bool is_changed = false;
	for (uint32_t i = 0; i < items.size(); i++) {
		Item &item = items[i];
		if (!_update_item(item, view)) {
			continue;
		}
		if (item.distance > leave_distance) {
			if (item.state == STATE_PRESENT) {
				if (!is_changed || has_time()) {
					_remove_scene(item);
					is_changed = true;
				}
			} else if (item.state == STATE_LOADED || item.state == STATE_BUILT) {
				_cancel(item);
			}
		}
		loading += item.state == STATE_LOADING;
		if (item.state != STATE_PRESENT && (item.state != STATE_AWAY || item.distance <= distance)) {
			order.push_back({ item.distance, i });
		}
	}

	// The closest first.
	order.sort();
	for (const Near &next : order) {
		Item &item = items[next.item];
		const String path = item.placeholder->get_instance_path();
		if (item.state == STATE_AWAY && (p_wait || loading < MAX_LOADING)) {
			if (ResourceLoader::load_threaded_request(path, "PackedScene") != OK) {
				item.state = STATE_GONE;
				continue;
			}
			item.state = STATE_LOADING;
			loading++;
		}
		if (item.state == STATE_LOADING && (p_wait || ResourceLoader::load_threaded_get_status(path) != ResourceLoader::THREAD_LOAD_IN_PROGRESS)) {
			_finish_loading(item);
		}
		if (item.state == STATE_BUILDING && (p_wait || WorkerThreadPool::get_singleton()->is_task_completed(build_task))) {
			_finish_building();
		}
		if (item.state == STATE_LOADED && (p_wait || building < 0)) {
			if (building >= 0) {
				_finish_building();
			}
			_start_building(next.item);
			if (p_wait) {
				_finish_building();
			}
		}
		if (item.state == STATE_BUILT && (!is_changed || has_time())) {
			_add_scene(item);
			is_changed = true;
		}
	}
}

void AtomSceneStreamer::force_update() {
	ERR_FAIL_COND_MSG(!is_inside_tree(), "The streamer has to be in the scene tree.");
	_update(true);
}

int AtomSceneStreamer::get_loaded_count() const {
	int count = 0;
	for (const Item &item : items) {
		count += item.state == STATE_PRESENT;
	}
	return count;
}

bool AtomSceneStreamer::is_loading() const {
	for (const Item &item : items) {
		if (item.state != STATE_AWAY && item.state != STATE_PRESENT && item.state != STATE_GONE) {
			return true;
		}
	}
	return false;
}

void AtomSceneStreamer::_notification(int p_what) {
	if (Engine::get_singleton()->is_editor_hint()) {
		return; // The scenes themselves are there.
	}
	switch (p_what) {
		case NOTIFICATION_READY: {
			_collect(this);
		} break;
		case NOTIFICATION_ENTER_TREE: {
			set_process_internal(true);
		} break;
		case NOTIFICATION_INTERNAL_PROCESS: {
			_update(false);
		} break;
		case NOTIFICATION_EXIT_TREE: {
			set_process_internal(false);
			_cancel_all();
		} break;
	}
}

void AtomSceneStreamer::set_distance(float p_distance) {
	distance = MAX(p_distance, 1.0f);
}

static bool _has_placeholder(const Node *p_node) {
	for (int i = 0; i < p_node->get_child_count(); i++) {
		const Node *child = p_node->get_child(i);
		if (child->get_scene_instance_load_placeholder() || _has_placeholder(child)) {
			return true;
		}
	}
	return false;
}

PackedStringArray AtomSceneStreamer::get_configuration_warnings() const {
	PackedStringArray warnings = Node3D::get_configuration_warnings();
	if (!_has_placeholder(this)) {
		warnings.push_back(RTR("No scene to stream. Add scenes below this node, and choose \"Load As Placeholder\" in their context menus."));
	}
	return warnings;
}

void AtomSceneStreamer::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_distance", "distance"), &AtomSceneStreamer::set_distance);
	ClassDB::bind_method(D_METHOD("get_distance"), &AtomSceneStreamer::get_distance);
	ClassDB::bind_method(D_METHOD("get_scene_count"), &AtomSceneStreamer::get_scene_count);
	ClassDB::bind_method(D_METHOD("get_loaded_count"), &AtomSceneStreamer::get_loaded_count);
	ClassDB::bind_method(D_METHOD("is_loading"), &AtomSceneStreamer::is_loading);
	ClassDB::bind_method(D_METHOD("force_update"), &AtomSceneStreamer::force_update);

	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "distance", PROPERTY_HINT_RANGE, "8,4096,1,or_greater,exp,suffix:m"), "set_distance", "get_distance");

	ADD_SIGNAL(MethodInfo("scene_loaded", PropertyInfo(Variant::OBJECT, "instance", PROPERTY_HINT_RESOURCE_TYPE, "Node")));
	ADD_SIGNAL(MethodInfo("scene_unloading", PropertyInfo(Variant::OBJECT, "instance", PROPERTY_HINT_RESOURCE_TYPE, "Node")));
}

AtomSceneStreamer::~AtomSceneStreamer() {
	for (Item &item : items) {
		if (item.state == STATE_PRESENT) {
			memdelete(item.placeholder);
		}
	}
}
