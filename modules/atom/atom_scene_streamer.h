/**************************************************************************/
/*  atom_scene_streamer.h                                                 */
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

#include "core/object/worker_thread_pool.h"
#include "scene/3d/node_3d.h"
#include "scene/resources/packed_scene.h"

class InstancePlaceholder;

// Loads the scenes below this node that are set to "Load As Placeholder" when the camera comes near, and removes them when it leaves.
class AtomSceneStreamer : public Node3D {
	GDCLASS(AtomSceneStreamer, Node3D);

	enum State {
		STATE_AWAY, // The placeholder is in the tree.
		STATE_LOADING, // The file, in the background.
		STATE_LOADED, // Waits for its turn to be built.
		STATE_BUILDING, // The nodes, in the background.
		STATE_BUILT, // Waits for its turn to enter the tree.
		STATE_PRESENT, // The scene is in the tree, and the placeholder is not.
		STATE_GONE, // The game has removed or moved it, or it cannot be loaded.
	};

	struct Item {
		State state = STATE_AWAY;
		InstancePlaceholder *placeholder = nullptr; // Belongs to this while it is not in the tree.
		ObjectID placeholder_id;
		ObjectID parent;
		ObjectID owner;
		ObjectID instance; // In the tree.
		Node *built = nullptr; // Not in the tree yet.
		Ref<PackedScene> scene;
		Vector3 position; // In the space of the parent.
		float distance = 0.0; // To the camera.
	};

	float distance = 256.0;
	LocalVector<Item> items;
	int building = -1; // One at a time, as scenes share resources.
	WorkerThreadPool::TaskID build_task = WorkerThreadPool::INVALID_TASK_ID;

	void _collect(Node *p_node);
	bool _update_item(Item &r_item, const Vector3 &p_view);
	void _update(bool p_wait);
	void _finish_loading(Item &r_item);
	void _start_building(int p_item);
	void _finish_building();
	void _add_scene(Item &r_item);
	void _remove_scene(Item &r_item);
	void _cancel(Item &r_item);
	void _cancel_all();
	static void _build(void *p_item);

protected:
	static void _bind_methods();
	void _notification(int p_what);

public:
	void set_distance(float p_distance);
	float get_distance() const { return distance; }

	int get_scene_count() const { return items.size(); }
	int get_loaded_count() const;
	bool is_loading() const;
	void force_update();

	virtual PackedStringArray get_configuration_warnings() const override;

	~AtomSceneStreamer();
};
