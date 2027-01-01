/**************************************************************************/
/*  atom_terrain_data.h                                                   */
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

#include "core/io/image.h"
#include "core/io/resource.h"
#include "core/os/mutex.h"
#include "core/templates/hash_map.h"
#include "core/templates/hash_set.h"
#include "core/variant/typed_array.h"
#include "core/variant/typed_dictionary.h"
#include "scene/resources/texture.h"

// A square part of a terrain, that can be loaded on its own.
class AtomTerrainRegion : public Resource {
	GDCLASS(AtomTerrainRegion, Resource);

	Ref<Image> heights;
	Ref<Image> layers;
	Ref<Texture2D> color;
	HashMap<StringName, Ref<Image>> plants;

protected:
	static void _bind_methods();

public:
	enum Flag {
		FLAG_HOLE = 1,
	};

	// FORMAT_RF: metres.
	void set_heights(const Ref<Image> &p_heights);
	Ref<Image> get_heights() const { return heights; }
	// FORMAT_RGBA8: the numbers of two layers, how much of the second one is visible, and a Flag.
	void set_layers(const Ref<Image> &p_layers);
	Ref<Image> get_layers() const { return layers; }

	// Of the whole region. Null = the colors of the layers.
	void set_color(const Ref<Texture2D> &p_color);
	Ref<Texture2D> get_color() const { return color; }

	// FORMAT_L8, by the paint name of an AtomPlant. Without an image they grow by their rules everywhere.
	static constexpr int PLANTS_BY_RULES = 128; // Below it fewer, to none at 0. Above it also where the rules allow none, to everywhere at 255.
	void set_plants(const TypedDictionary<StringName, Image> &p_plants);
	TypedDictionary<StringName, Image> get_plants() const;
	// Null when nothing is painted.
	Ref<Image> get_plant_image(const StringName &p_paint_name, int p_size) const;
	Ref<Image> create_plant_image(const StringName &p_paint_name, int p_size);

	bool has_size(int p_size) const;
	Vector2 get_height_range() const;
};

// Points on a grid with a height and two layers each, in square regions.
class AtomTerrainData : public Resource {
	GDCLASS(AtomTerrainData, Resource);

	int region_size = 256;
	float spacing = 1.0;
	HashMap<Vector2i, Ref<AtomTerrainRegion>> regions;

	// With a folder every region has a file of its own, and only some of them are in memory.
	String region_folder;
	HashSet<Vector2i> stored_regions; // That have a file.
	HashSet<Vector2i> unsaved_regions; // That differ from their file.
	bool is_loading = false;
#ifdef TOOLS_ENABLED
	static inline HashSet<AtomTerrainData *> with_folder; // Scenes can be loaded by another thread.
	static inline Mutex with_folder_mutex;
#endif

	Vector2i _get_location(const Vector2i &p_point) const;
	Vector2i _get_local(const Vector2i &p_point) const { return p_point - _get_location(p_point) * region_size; }
	void _set_unsaved(const Vector2i &p_location);
	void _region_changed(const Vector2i &p_location, const Rect2i &p_points);
	void _changed_all();
	void _region_resource_changed(const Vector2i &p_location);
	void _connect_region(const Vector2i &p_location, bool p_connect);

protected:
	static void _bind_methods();
	void _validate_property(PropertyInfo &p_property) const;

public:
	enum Brush {
		BRUSH_RAISE,
		BRUSH_LOWER,
		BRUSH_SMOOTH,
		BRUSH_FLATTEN, // To the height in the value.
		BRUSH_LAYER, // The number in the value.
		BRUSH_HOLE,
		BRUSH_FILL_HOLE,
	};

	static constexpr int MIN_REGION_SIZE = 16;
	static constexpr int MAX_REGION_SIZE = 2048;
	static constexpr int MAX_LAYERS = 254;

	// Changes nothing while there are regions.
	void set_region_size(int p_size);
	int get_region_size() const { return region_size; }
	void set_spacing(float p_spacing);
	float get_spacing() const { return spacing; }
	void set_regions(const TypedDictionary<Vector2i, AtomTerrainRegion> &p_regions);
	TypedDictionary<Vector2i, AtomTerrainRegion> get_regions() const;
	const HashMap<Vector2i, Ref<AtomTerrainRegion>> &get_region_map() const { return regions; }

	Ref<AtomTerrainRegion> create_region(const Vector2i &p_location, float p_height = 0.0f);
	void set_region(const Vector2i &p_location, const Ref<AtomTerrainRegion> &p_region);
	Ref<AtomTerrainRegion> get_region(const Vector2i &p_location) const;
	void remove_region(const Vector2i &p_location);
	void clear();

	void set_region_folder(const String &p_folder);
	String get_region_folder() const { return region_folder; }
	void set_stored_regions(const TypedArray<Vector2i> &p_locations);
	TypedArray<Vector2i> get_stored_regions() const;
	// Whether its file can be loaded. A region that was just removed still has one until the changes are saved.
	bool is_region_stored(const Vector2i &p_location) const { return stored_regions.has(p_location) && !unsaved_regions.has(p_location); }
	String get_region_path(const Vector2i &p_location) const;
	Error save_regions();
#ifdef TOOLS_ENABLED
	static void save_all_regions();
	~AtomTerrainData();
#endif
	Error load_region(const Vector2i &p_location);
	void add_loaded_region(const Vector2i &p_location, const Ref<AtomTerrainRegion> &p_region);
	// Only when its file has everything.
	bool unload_region(const Vector2i &p_location);

	// Creates the regions that are needed.
	Error import_heights(const Ref<Image> &p_image, const Vector2i &p_first_point, float p_black_height, float p_white_height);
	// Shows a layer where the image is white.
	Error import_layer(const Ref<Image> &p_image, const Vector2i &p_first_point, int p_layer);

	// For single points; the last points of the terrain also count for the triangles after them. NaN where there is no ground.
	void set_point_height(const Vector2i &p_point, float p_height);
	float get_point_height(const Vector2i &p_point) const;
	void set_point_layers(const Vector2i &p_point, int p_first, int p_second, float p_amount);
	void set_point_hole(const Vector2i &p_point, bool p_hole);

	// Changes all points in a circle, the ones in the middle the most. Strength is in metres for raising and lowering, else from 0 to 1.
	void apply_brush(Brush p_brush, const Vector3 &p_position, float p_radius, float p_strength, float p_value = 0.0f);
	// The same for the plants with a paint name. Amount: -1 for none, 0 for what their rules say, 1 for everywhere.
	void paint_plants(const StringName &p_paint_name, const Vector3 &p_position, float p_radius, float p_strength, float p_amount = 1.0f);

	// On the triangles between the points.
	float get_height(const Vector3 &p_position) const;
	Vector3 get_normal(const Vector3 &p_position) const;
	Vector2 get_height_range() const;
	// Null, or the first place where the line goes through the ground.
	Variant intersect_segment(const Vector3 &p_from, const Vector3 &p_to) const;
};

VARIANT_ENUM_CAST(AtomTerrainRegion::Flag);
VARIANT_ENUM_CAST(AtomTerrainData::Brush);
