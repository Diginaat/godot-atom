/**************************************************************************/
/*  atom_terrain_data.cpp                                                 */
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

#include "atom_terrain_data.h"

#include "core/io/dir_access.h"
#include "core/io/resource_loader.h"
#include "core/io/resource_saver.h"
#include "core/object/callable_mp.h"
#include "core/object/class_db.h"

static int _divide(int p_value, int p_size) {
	return p_value >= 0 ? p_value / p_size : -((p_size - 1 - p_value) / p_size); // Rounds down, also below zero.
}

void AtomTerrainRegion::set_heights(const Ref<Image> &p_heights) {
	ERR_FAIL_COND_MSG(p_heights.is_valid() && (p_heights->get_format() != Image::FORMAT_RF || p_heights->has_mipmaps()), "The heights of a terrain region need an image in FORMAT_RF without mipmaps.");
	heights = p_heights;
	emit_changed();
}

void AtomTerrainRegion::set_layers(const Ref<Image> &p_layers) {
	ERR_FAIL_COND_MSG(p_layers.is_valid() && (p_layers->get_format() != Image::FORMAT_RGBA8 || p_layers->has_mipmaps()), "The layers of a terrain region need an image in FORMAT_RGBA8 without mipmaps.");
	layers = p_layers;
	emit_changed();
}

void AtomTerrainRegion::set_color(const Ref<Texture2D> &p_color) {
	color = p_color;
	emit_changed();
}

void AtomTerrainRegion::set_plants(const TypedDictionary<StringName, Image> &p_plants) {
	plants.clear();
	for (const KeyValue<Variant, Variant> &E : p_plants) {
		const Ref<Image> image = E.value;
		ERR_CONTINUE_MSG(image.is_null() || image->get_format() != Image::FORMAT_L8 || image->has_mipmaps(), "The plants of a terrain region need images in FORMAT_L8 without mipmaps.");
		plants[E.key] = image;
	}
	emit_changed();
}

TypedDictionary<StringName, Image> AtomTerrainRegion::get_plants() const {
	TypedDictionary<StringName, Image> result;
	for (const KeyValue<StringName, Ref<Image>> &E : plants) {
		result[E.key] = E.value;
	}
	return result;
}

Ref<Image> AtomTerrainRegion::get_plant_image(const StringName &p_paint_name, int p_size) const {
	const Ref<Image> *image = plants.getptr(p_paint_name);
	return image && (*image)->get_size() == Size2i(p_size, p_size) ? *image : Ref<Image>();
}

Ref<Image> AtomTerrainRegion::create_plant_image(const StringName &p_paint_name, int p_size) {
	Ref<Image> image = get_plant_image(p_paint_name, p_size);
	if (image.is_null()) {
		image = Image::create_empty(p_size, p_size, false, Image::FORMAT_L8);
		memset(image->ptrw(), PLANTS_BY_RULES, size_t(p_size) * p_size);
		plants[p_paint_name] = image;
	}
	return image;
}

Vector2 AtomTerrainRegion::get_height_range() const {
	float lowest = Math::INF;
	float highest = -Math::INF;
	if (heights.is_valid()) {
		const Vector<uint8_t> bytes = heights->get_data();
		const float *values = reinterpret_cast<const float *>(bytes.ptr());
		for (int64_t i = 0; i < bytes.size() / int64_t(sizeof(float)); i++) {
			if (Math::is_finite(values[i])) {
				lowest = MIN(lowest, values[i]);
				highest = MAX(highest, values[i]);
			}
		}
	}
	return lowest <= highest ? Vector2(lowest, highest) : Vector2();
}

bool AtomTerrainRegion::has_size(int p_size) const {
	const Size2i size = Size2i(p_size, p_size);
	return heights.is_valid() && layers.is_valid() && heights->get_size() == size && layers->get_size() == size;
}

void AtomTerrainRegion::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_heights", "heights"), &AtomTerrainRegion::set_heights);
	ClassDB::bind_method(D_METHOD("get_heights"), &AtomTerrainRegion::get_heights);
	ClassDB::bind_method(D_METHOD("set_layers", "layers"), &AtomTerrainRegion::set_layers);
	ClassDB::bind_method(D_METHOD("get_layers"), &AtomTerrainRegion::get_layers);
	ClassDB::bind_method(D_METHOD("set_color", "color"), &AtomTerrainRegion::set_color);
	ClassDB::bind_method(D_METHOD("get_color"), &AtomTerrainRegion::get_color);
	ClassDB::bind_method(D_METHOD("set_plants", "plants"), &AtomTerrainRegion::set_plants);
	ClassDB::bind_method(D_METHOD("get_plants"), &AtomTerrainRegion::get_plants);
	ClassDB::bind_method(D_METHOD("get_height_range"), &AtomTerrainRegion::get_height_range);

	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "heights", PROPERTY_HINT_RESOURCE_TYPE, "Image"), "set_heights", "get_heights");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "layers", PROPERTY_HINT_RESOURCE_TYPE, "Image"), "set_layers", "get_layers");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "color", PROPERTY_HINT_RESOURCE_TYPE, "Texture2D"), "set_color", "get_color");
	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "plants", PROPERTY_HINT_DICTIONARY_TYPE, vformat("%d/%d:;%d/%d:Image", Variant::STRING_NAME, PROPERTY_HINT_NONE, Variant::OBJECT, PROPERTY_HINT_RESOURCE_TYPE)), "set_plants", "get_plants");

	BIND_ENUM_CONSTANT(FLAG_HOLE);
}

Vector2i AtomTerrainData::_get_location(const Vector2i &p_point) const {
	return Vector2i(_divide(p_point.x, region_size), _divide(p_point.y, region_size));
}

void AtomTerrainData::_set_unsaved(const Vector2i &p_location) {
	unsaved_regions.insert(p_location);
#ifdef TOOLS_ENABLED
	set_edited(true); // As it has the list of all regions.
#endif
}

void AtomTerrainData::_region_changed(const Vector2i &p_location, const Rect2i &p_points) {
	if (!is_loading) {
		_set_unsaved(p_location);
	}
	emit_signal(SNAME("region_changed"), p_location, p_points);
}

void AtomTerrainData::_region_resource_changed(const Vector2i &p_location) {
	_region_changed(p_location, Rect2i(0, 0, region_size, region_size));
}

void AtomTerrainData::_connect_region(const Vector2i &p_location, bool p_connect) {
	const Ref<AtomTerrainRegion> region = get_region(p_location);
	if (region.is_null()) {
		return;
	}
	const Callable changed = callable_mp(this, &AtomTerrainData::_region_resource_changed).bind(p_location);
	if (p_connect) {
		region->connect_changed(changed);
	} else {
		region->disconnect_changed(changed);
	}
}

void AtomTerrainData::_changed_all() {
	notify_property_list_changed();
	emit_changed();
}

void AtomTerrainData::set_region_size(int p_size) {
	ERR_FAIL_COND_MSG(p_size < MIN_REGION_SIZE || p_size > MAX_REGION_SIZE || !Math::is_power_of_2(p_size), vformat("The region size has to be a power of 2 from %d to %d.", MIN_REGION_SIZE, MAX_REGION_SIZE));
	if (region_size == p_size) {
		return;
	}
	ERR_FAIL_COND_MSG(!regions.is_empty(), "The region size of a terrain can only change when it has no regions.");
	region_size = p_size;
	emit_changed();
}

void AtomTerrainData::set_spacing(float p_spacing) {
	ERR_FAIL_COND(!Math::is_finite(p_spacing) || p_spacing <= 0.0f);
	if (spacing != p_spacing) {
		spacing = p_spacing;
		emit_changed();
	}
}

void AtomTerrainData::set_regions(const TypedDictionary<Vector2i, AtomTerrainRegion> &p_regions) {
	for (const KeyValue<Vector2i, Ref<AtomTerrainRegion>> &E : regions) {
		_connect_region(E.key, false);
	}
	regions.clear();
	for (const KeyValue<Variant, Variant> &E : p_regions) {
		const Ref<AtomTerrainRegion> region = E.value;
		if (region.is_valid()) {
			regions[E.key] = region;
			_connect_region(E.key, true);
		}
	}
	_changed_all();
}

TypedDictionary<Vector2i, AtomTerrainRegion> AtomTerrainData::get_regions() const {
	TypedDictionary<Vector2i, AtomTerrainRegion> result;
	for (const KeyValue<Vector2i, Ref<AtomTerrainRegion>> &E : regions) {
		result[E.key] = E.value;
	}
	return result;
}

Ref<AtomTerrainRegion> AtomTerrainData::create_region(const Vector2i &p_location, float p_height) {
	Ref<AtomTerrainRegion> region;
	region.instantiate();
	Ref<Image> heights = Image::create_empty(region_size, region_size, false, Image::FORMAT_RF);
	heights->fill(Color(p_height, 0, 0));
	region->set_heights(heights);
	Ref<Image> layers = Image::create_empty(region_size, region_size, false, Image::FORMAT_RGBA8);
	layers->fill(Color(0, 0, 0, 0));
	region->set_layers(layers);
	set_region(p_location, region);
	return region;
}

void AtomTerrainData::set_region(const Vector2i &p_location, const Ref<AtomTerrainRegion> &p_region) {
	if (p_region.is_null()) {
		remove_region(p_location);
		return;
	}
	ERR_FAIL_COND_MSG(!p_region->has_size(region_size), vformat("A region of this terrain needs images of %d by %d pixels.", region_size, region_size));
	_connect_region(p_location, false);
	regions[p_location] = p_region;
	_connect_region(p_location, true);
	_region_changed(p_location, Rect2i(0, 0, region_size, region_size));
}

Ref<AtomTerrainRegion> AtomTerrainData::get_region(const Vector2i &p_location) const {
	const Ref<AtomTerrainRegion> *region = regions.getptr(p_location);
	return region ? *region : Ref<AtomTerrainRegion>();
}

void AtomTerrainData::remove_region(const Vector2i &p_location) {
	_connect_region(p_location, false);
	if (regions.erase(p_location)) {
		_region_changed(p_location, Rect2i(0, 0, region_size, region_size));
	}
}

void AtomTerrainData::clear() {
	set_regions(TypedDictionary<Vector2i, AtomTerrainRegion>());
}

void AtomTerrainData::_validate_property(PropertyInfo &p_property) const {
	if (p_property.name == "regions" && !region_folder.is_empty()) {
		p_property.usage = PROPERTY_USAGE_NONE; // They are in the folder.
	}
}

void AtomTerrainData::set_region_folder(const String &p_folder) {
	if (region_folder == p_folder) {
		return;
	}
	region_folder = p_folder;
#ifdef TOOLS_ENABLED
	{
		MutexLock lock(with_folder_mutex);
		if (region_folder.is_empty()) {
			with_folder.erase(this);
		} else {
			with_folder.insert(this);
		}
	}
#endif
	// Nothing of what is in memory is in the new folder yet.
	for (const KeyValue<Vector2i, Ref<AtomTerrainRegion>> &E : regions) {
		unsaved_regions.insert(E.key);
	}
	_changed_all();
}

void AtomTerrainData::set_stored_regions(const TypedArray<Vector2i> &p_locations) {
	stored_regions.clear();
	for (const Variant &location : p_locations) {
		stored_regions.insert(location);
	}
	emit_changed();
}

TypedArray<Vector2i> AtomTerrainData::get_stored_regions() const {
	// As it will be when the changes are saved. The editor saves a scene before the regions.
	TypedArray<Vector2i> result;
	for (const Vector2i &location : stored_regions) {
		if (!regions.has(location) && !unsaved_regions.has(location)) {
			result.push_back(location);
		}
	}
	if (!region_folder.is_empty()) {
		for (const KeyValue<Vector2i, Ref<AtomTerrainRegion>> &E : regions) {
			result.push_back(E.key);
		}
	}
	result.sort(); // The same file when nothing changed.
	return result;
}

String AtomTerrainData::get_region_path(const Vector2i &p_location) const {
	return region_folder.path_join(vformat("region_%d_%d.res", p_location.x, p_location.y));
}

Error AtomTerrainData::save_regions() {
	ERR_FAIL_COND_V_MSG(region_folder.is_empty(), ERR_UNCONFIGURED, "The terrain has no folder for its regions.");
	if (unsaved_regions.is_empty()) {
		return OK;
	}
	const Ref<DirAccess> folder = DirAccess::create_for_path(region_folder);
	ERR_FAIL_COND_V(folder.is_null(), ERR_CANT_OPEN);
	Error error = folder->make_dir_recursive(region_folder);
	ERR_FAIL_COND_V_MSG(error != OK, error, vformat("Cannot make the folder \"%s\".", region_folder));
	LocalVector<Vector2i> saved;
	for (const Vector2i &location : unsaved_regions) {
		const String path = get_region_path(location);
		const Ref<AtomTerrainRegion> region = get_region(location);
		if (region.is_valid()) {
			const Error result = ResourceSaver::save(region, path, ResourceSaver::FLAG_COMPRESS);
			if (result != OK) {
				ERR_PRINT(vformat("Cannot save the terrain region \"%s\".", path));
				error = result;
				continue;
			}
			stored_regions.insert(location);
		} else if (stored_regions.has(location)) {
			const Error result = folder->remove(path);
			if (result != OK) {
				ERR_PRINT(vformat("Cannot remove the terrain region \"%s\".", path));
				error = result;
				continue;
			}
			stored_regions.erase(location);
		}
		saved.push_back(location);
	}
	for (const Vector2i &location : saved) {
		unsaved_regions.erase(location);
	}
	return error;
}

#ifdef TOOLS_ENABLED
// Of every terrain that is open in the editor, also when a script or the inspector changed it.
void AtomTerrainData::save_all_regions() {
	LocalVector<AtomTerrainData *> all;
	{
		MutexLock lock(with_folder_mutex);
		for (AtomTerrainData *data : with_folder) {
			all.push_back(data);
		}
	}
	for (AtomTerrainData *data : all) {
		data->save_regions();
	}
}

AtomTerrainData::~AtomTerrainData() {
	MutexLock lock(with_folder_mutex);
	with_folder.erase(this);
}
#endif

Error AtomTerrainData::load_region(const Vector2i &p_location) {
	if (regions.has(p_location)) {
		return OK;
	}
	ERR_FAIL_COND_V(!is_region_stored(p_location), ERR_DOES_NOT_EXIST);
	Error error = OK;
	const Ref<AtomTerrainRegion> region = ResourceLoader::load(get_region_path(p_location), "AtomTerrainRegion", ResourceFormatLoader::CACHE_MODE_REUSE, &error);
	if (region.is_null()) {
		return error == OK ? ERR_INVALID_DATA : error;
	}
	add_loaded_region(p_location, region);
	return OK;
}

void AtomTerrainData::add_loaded_region(const Vector2i &p_location, const Ref<AtomTerrainRegion> &p_region) {
	is_loading = true;
	set_region(p_location, p_region);
	is_loading = false;
}

bool AtomTerrainData::unload_region(const Vector2i &p_location) {
	if (!regions.has(p_location) || !is_region_stored(p_location)) {
		return false;
	}
	is_loading = true;
	remove_region(p_location);
	is_loading = false;
	return true;
}

Error AtomTerrainData::import_heights(const Ref<Image> &p_image, const Vector2i &p_first_point, float p_black_height, float p_white_height) {
	ERR_FAIL_COND_V(p_image.is_null() || p_image->is_empty(), ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(!Math::is_finite(p_black_height) || !Math::is_finite(p_white_height), ERR_INVALID_PARAMETER);
	Ref<Image> image = p_image->duplicate();
	if (image->is_compressed()) {
		const Error error = image->decompress();
		ERR_FAIL_COND_V(error != OK, error);
	}
	image->clear_mipmaps();
	image->convert(Image::FORMAT_RF);
	const Size2i size = image->get_size();
	const Vector<uint8_t> bytes = image->get_data();
	const float *source = reinterpret_cast<const float *>(bytes.ptr());

	const Vector2i first = _get_location(p_first_point);
	const Vector2i last = _get_location(p_first_point + size - Vector2i(1, 1));
	for (int y = first.y; y <= last.y; y++) {
		for (int x = first.x; x <= last.x; x++) {
			const Vector2i location = Vector2i(x, y);
			const Vector2i start = location * region_size;
			// Images often have one row and column more, for the end of the last triangles. A terrain does not need these.
			const Rect2i part = Rect2i(p_first_point - start, size).intersection(Rect2i(0, 0, region_size, region_size));
			if (!regions.has(location) && ((part.size.x == 1 && x > first.x) || (part.size.y == 1 && y > first.y))) {
				continue;
			}
			Ref<AtomTerrainRegion> region = get_region(location);
			if (region.is_null()) {
				region = create_region(location, p_black_height);
			}
			Ref<Image> heights = region->get_heights();
			float *target = reinterpret_cast<float *>(heights->ptrw());
			for (int row = part.position.y; row < part.get_end().y; row++) {
				for (int column = part.position.x; column < part.get_end().x; column++) {
					const Vector2i pixel = start + Vector2i(column, row) - p_first_point;
					target[row * region_size + column] = Math::lerp(p_black_height, p_white_height, source[pixel.y * size.x + pixel.x]);
				}
			}
			_region_changed(location, part);
		}
	}
	return OK;
}

Error AtomTerrainData::import_layer(const Ref<Image> &p_image, const Vector2i &p_first_point, int p_layer) {
	ERR_FAIL_COND_V(p_image.is_null() || p_image->is_empty(), ERR_INVALID_PARAMETER);
	ERR_FAIL_INDEX_V(p_layer, MAX_LAYERS, ERR_INVALID_PARAMETER);
	Ref<Image> image = p_image->duplicate();
	if (image->is_compressed()) {
		const Error error = image->decompress();
		ERR_FAIL_COND_V(error != OK, error);
	}
	image->clear_mipmaps();
	image->convert(Image::FORMAT_RF);
	const Size2i size = image->get_size();
	const Vector<uint8_t> bytes = image->get_data();
	const float *source = reinterpret_cast<const float *>(bytes.ptr());

	const Vector2i first = _get_location(p_first_point);
	const Vector2i last = _get_location(p_first_point + size - Vector2i(1, 1));
	for (int y = first.y; y <= last.y; y++) {
		for (int x = first.x; x <= last.x; x++) {
			const Vector2i location = Vector2i(x, y);
			const Ref<AtomTerrainRegion> region = get_region(location);
			if (region.is_null()) {
				continue;
			}
			const Vector2i start = location * region_size;
			const Rect2i part = Rect2i(p_first_point - start, size).intersection(Rect2i(0, 0, region_size, region_size));
			Ref<Image> layers = region->get_layers();
			uint8_t *target = layers->ptrw();
			for (int row = part.position.y; row < part.get_end().y; row++) {
				for (int column = part.position.x; column < part.get_end().x; column++) {
					const Vector2i pixel = start + Vector2i(column, row) - p_first_point;
					const uint8_t amount = CLAMP(int(Math::round(source[pixel.y * size.x + pixel.x] * 255.0f)), 0, 255);
					if (amount == 0) {
						continue;
					}
					uint8_t *point = target + (row * region_size + column) * 4;
					// The most visible one of the layers that were there stays below it.
					point[0] = point[2] > 127 ? point[1] : point[0];
					point[1] = p_layer;
					point[2] = amount;
				}
			}
			_region_changed(location, part);
		}
	}
	return OK;
}

void AtomTerrainData::set_point_height(const Vector2i &p_point, float p_height) {
	ERR_FAIL_COND(!Math::is_finite(p_height));
	const Vector2i location = _get_location(p_point);
	const Ref<AtomTerrainRegion> region = get_region(location);
	ERR_FAIL_COND_MSG(region.is_null(), "The terrain has no region at this point.");
	const Vector2i local = _get_local(p_point);
	Ref<Image> heights = region->get_heights();
	reinterpret_cast<float *>(heights->ptrw())[local.y * region_size + local.x] = p_height;
	_region_changed(location, Rect2i(local, Vector2i(1, 1)));
}

float AtomTerrainData::get_point_height(const Vector2i &p_point) const {
	Vector2i location = _get_location(p_point);
	Vector2i local = _get_local(p_point);
	Ref<AtomTerrainRegion> region = get_region(location);
	// The last triangles of a region without a neighbor are flat.
	for (int i = 1; region.is_null() && i < 4; i++) {
		const Vector2i step = Vector2i(i & 1, i >> 1);
		if ((step.x && local.x != 0) || (step.y && local.y != 0)) {
			continue;
		}
		region = get_region(location - step);
		if (region.is_valid()) {
			local += step * (region_size - 1);
		}
	}
	if (region.is_null()) {
		return float(Math::NaN);
	}
	const int index = local.y * region_size + local.x;
	const Ref<Image> layers = region->get_layers();
	if (layers->ptr()[index * 4 + 3] & AtomTerrainRegion::FLAG_HOLE) {
		return float(Math::NaN);
	}
	const Ref<Image> heights = region->get_heights();
	return reinterpret_cast<const float *>(heights->ptr())[index];
}

void AtomTerrainData::set_point_layers(const Vector2i &p_point, int p_first, int p_second, float p_amount) {
	ERR_FAIL_INDEX(p_first, MAX_LAYERS);
	ERR_FAIL_INDEX(p_second, MAX_LAYERS);
	const Vector2i location = _get_location(p_point);
	const Ref<AtomTerrainRegion> region = get_region(location);
	ERR_FAIL_COND_MSG(region.is_null(), "The terrain has no region at this point.");
	const Vector2i local = _get_local(p_point);
	Ref<Image> layers = region->get_layers();
	uint8_t *point = layers->ptrw() + (local.y * region_size + local.x) * 4;
	point[0] = p_first;
	point[1] = p_second;
	point[2] = CLAMP(int(Math::round(p_amount * 255.0f)), 0, 255);
	_region_changed(location, Rect2i(local, Vector2i(1, 1)));
}

void AtomTerrainData::set_point_hole(const Vector2i &p_point, bool p_hole) {
	const Vector2i location = _get_location(p_point);
	const Ref<AtomTerrainRegion> region = get_region(location);
	ERR_FAIL_COND_MSG(region.is_null(), "The terrain has no region at this point.");
	const Vector2i local = _get_local(p_point);
	Ref<Image> layers = region->get_layers();
	uint8_t &flags = layers->ptrw()[(local.y * region_size + local.x) * 4 + 3];
	flags = p_hole ? (flags | AtomTerrainRegion::FLAG_HOLE) : (flags & ~AtomTerrainRegion::FLAG_HOLE);
	_region_changed(location, Rect2i(local, Vector2i(1, 1)));
}

void AtomTerrainData::apply_brush(Brush p_brush, const Vector3 &p_position, float p_radius, float p_strength, float p_value) {
	ERR_FAIL_COND(!p_position.is_finite() || !Math::is_finite(p_radius) || !Math::is_finite(p_strength) || !Math::is_finite(p_value));
	ERR_FAIL_COND(p_brush == BRUSH_LAYER && (p_value < 0.0f || p_value >= MAX_LAYERS));
	const float radius = MAX(p_radius / spacing, 0.5f);
	const Vector2 center = Vector2(p_position.x, p_position.z) / spacing;
	const Vector2i first = Vector2i(Math::ceil(center.x - radius), Math::ceil(center.y - radius));
	const Vector2i last = Vector2i(Math::floor(center.x + radius), Math::floor(center.y + radius));
	const Rect2i area = Rect2i(first, last - first + Vector2i(1, 1));
	if (!area.has_area()) {
		return;
	}

	// The heights from before, with one more point on each side, as smoothing reads the points around each point.
	LocalVector<float> before;
	const int stride = area.size.x + 2;
	if (p_brush == BRUSH_SMOOTH) {
		before.reserve(stride * (area.size.y + 2));
		for (int z = -1; z <= area.size.y; z++) {
			for (int x = -1; x <= area.size.x; x++) {
				before.push_back(get_point_height(first + Vector2i(x, z)));
			}
		}
	}

	const Vector2i first_region = _get_location(first);
	const Vector2i last_region = _get_location(last);
	for (int region_z = first_region.y; region_z <= last_region.y; region_z++) {
		for (int region_x = first_region.x; region_x <= last_region.x; region_x++) {
			const Vector2i location = Vector2i(region_x, region_z);
			const Ref<AtomTerrainRegion> region = get_region(location);
			if (region.is_null()) {
				continue;
			}
			const Vector2i start = location * region_size;
			const Rect2i part = Rect2i(first - start, area.size).intersection(Rect2i(0, 0, region_size, region_size));
			const bool changes_layers = p_brush == BRUSH_LAYER || p_brush == BRUSH_HOLE || p_brush == BRUSH_FILL_HOLE;
			Ref<Image> image = changes_layers ? region->get_layers() : region->get_heights();
			uint8_t *layers = changes_layers ? image->ptrw() : nullptr;
			float *heights = changes_layers ? nullptr : reinterpret_cast<float *>(image->ptrw());
			for (int z = part.position.y; z < part.get_end().y; z++) {
				for (int x = part.position.x; x < part.get_end().x; x++) {
					const Vector2i point = start + Vector2i(x, z);
					const float distance = Vector2(point).distance_to(center) / radius;
					if (distance > 1.0f) {
						continue;
					}
					const int index = z * region_size + x;
					const float weight = p_strength * (1.0f - Math::smoothstep(0.0f, 1.0f, distance));
					switch (p_brush) {
						case BRUSH_RAISE: {
							heights[index] += weight;
						} break;
						case BRUSH_LOWER: {
							heights[index] -= weight;
						} break;
						case BRUSH_SMOOTH: {
							float sum = 0.0f;
							int count = 0;
							const int middle = (point.y - first.y + 1) * stride + point.x - first.x + 1;
							for (int side = 0; side < 9; side++) {
								const float height = before[middle + (side / 3 - 1) * stride + side % 3 - 1];
								if (!Math::is_nan(height)) {
									sum += height;
									count++;
								}
							}
							if (count > 0) {
								heights[index] = Math::lerp(heights[index], sum / count, CLAMP(weight, 0.0f, 1.0f));
							}
						} break;
						case BRUSH_FLATTEN: {
							heights[index] = Math::lerp(heights[index], p_value, CLAMP(weight, 0.0f, 1.0f));
						} break;
						case BRUSH_LAYER: {
							uint8_t *mix = layers + index * 4;
							const int layer = int(p_value);
							const int amount = Math::round(CLAMP(weight, 0.0f, 1.0f) * 255.0f);
							if (amount == 0) {
								break;
							}
							if (mix[0] == layer) {
								mix[2] = MAX(mix[2] - amount, 0);
							} else if (mix[1] == layer) {
								mix[2] = MIN(mix[2] + amount, 255);
							} else {
								// It takes the place of the layer that is the least visible.
								if (mix[2] > 127) {
									mix[0] = mix[1];
								}
								mix[1] = layer;
								mix[2] = amount;
							}
						} break;
						case BRUSH_HOLE: {
							layers[index * 4 + 3] |= AtomTerrainRegion::FLAG_HOLE;
						} break;
						case BRUSH_FILL_HOLE: {
							layers[index * 4 + 3] &= ~AtomTerrainRegion::FLAG_HOLE;
						} break;
					}
				}
			}
			_region_changed(location, part);
		}
	}
}

void AtomTerrainData::paint_plants(const StringName &p_paint_name, const Vector3 &p_position, float p_radius, float p_strength, float p_amount) {
	ERR_FAIL_COND_MSG(p_paint_name.is_empty(), "Only plants with a paint name can be painted.");
	ERR_FAIL_COND(!p_position.is_finite() || !Math::is_finite(p_radius) || !Math::is_finite(p_strength) || !Math::is_finite(p_amount));
	const float radius = MAX(p_radius / spacing, 0.5f);
	const Vector2 center = Vector2(p_position.x, p_position.z) / spacing;
	const Vector2i first = Vector2i(Math::ceil(center.x - radius), Math::ceil(center.y - radius));
	const Vector2i last = Vector2i(Math::floor(center.x + radius), Math::floor(center.y + radius));
	const Rect2i area = Rect2i(first, last - first + Vector2i(1, 1));
	if (!area.has_area()) {
		return;
	}
	constexpr int BY_RULES = AtomTerrainRegion::PLANTS_BY_RULES;
	const float amount = CLAMP(p_amount, -1.0f, 1.0f);
	const int target = Math::round(BY_RULES + amount * (amount < 0.0f ? BY_RULES : 255 - BY_RULES));

	const Vector2i first_region = _get_location(first);
	const Vector2i last_region = _get_location(last);
	for (int region_z = first_region.y; region_z <= last_region.y; region_z++) {
		for (int region_x = first_region.x; region_x <= last_region.x; region_x++) {
			const Vector2i location = Vector2i(region_x, region_z);
			const Ref<AtomTerrainRegion> region = get_region(location);
			if (region.is_null() || (target == BY_RULES && region->get_plant_image(p_paint_name, region_size).is_null())) {
				continue;
			}
			const Vector2i start = location * region_size;
			const Rect2i part = Rect2i(first - start, area.size).intersection(Rect2i(0, 0, region_size, region_size));
			const Ref<Image> image = region->create_plant_image(p_paint_name, region_size);
			uint8_t *values = image->ptrw();
			for (int z = part.position.y; z < part.get_end().y; z++) {
				for (int x = part.position.x; x < part.get_end().x; x++) {
					const float distance = Vector2(start + Vector2i(x, z)).distance_to(center) / radius;
					if (distance > 1.0f) {
						continue;
					}
					const float weight = CLAMP(p_strength * (1.0f - Math::smoothstep(0.0f, 1.0f, distance)), 0.0f, 1.0f);
					const int step = Math::round(weight * 255.0f);
					uint8_t &value = values[z * region_size + x];
					value = target > value ? MIN(value + step, target) : MAX(value - step, target);
				}
			}
			_set_unsaved(location);
			emit_signal(SNAME("plants_changed"), p_paint_name, location, part);
		}
	}
}

float AtomTerrainData::get_height(const Vector3 &p_position) const {
	const float x = p_position.x / spacing;
	const float z = p_position.z / spacing;
	const Vector2i point = Vector2i(Math::floor(x), Math::floor(z));
	const float right = x - point.x;
	const float down = z - point.y;
	// The same two triangles as in the renderer and in HeightMapShape3D.
	const float b = get_point_height(point + Vector2i(1, 0));
	const float c = get_point_height(point + Vector2i(0, 1));
	if (right + down <= 1.0f) {
		const float a = get_point_height(point);
		return a + (b - a) * right + (c - a) * down;
	}
	const float d = get_point_height(point + Vector2i(1, 1));
	return d + (c - d) * (1.0f - right) + (b - d) * (1.0f - down);
}

Vector3 AtomTerrainData::get_normal(const Vector3 &p_position) const {
	const Vector3 right = Vector3(spacing, 0, 0);
	const Vector3 down = Vector3(0, 0, spacing);
	const float slope_x = get_height(p_position - right) - get_height(p_position + right);
	const float slope_z = get_height(p_position - down) - get_height(p_position + down);
	if (Math::is_nan(slope_x) || Math::is_nan(slope_z)) {
		return Vector3(0, 1, 0);
	}
	return Vector3(slope_x, 2.0f * spacing, slope_z).normalized();
}

Vector2 AtomTerrainData::get_height_range() const {
	float lowest = Math::INF;
	float highest = -Math::INF;
	for (const KeyValue<Vector2i, Ref<AtomTerrainRegion>> &E : regions) {
		const Vector2 range = E.value->get_height_range();
		lowest = MIN(lowest, float(range.x));
		highest = MAX(highest, float(range.y));
	}
	return lowest <= highest ? Vector2(lowest, highest) : Vector2();
}

Variant AtomTerrainData::intersect_segment(const Vector3 &p_from, const Vector3 &p_to) const {
	ERR_FAIL_COND_V(!p_from.is_finite() || !p_to.is_finite(), Variant());
	const Vector3 line = p_to - p_from;
	// Only the part between the lowest and the highest point.
	const Vector2 range = get_height_range();
	float begin = 0.0f;
	float end = 1.0f;
	if (Math::abs(line.y) > CMP_EPSILON) {
		const float first = (range.x - 0.01f - p_from.y) / line.y;
		const float second = (range.y + 0.01f - p_from.y) / line.y;
		begin = MAX(begin, MIN(first, second));
		end = MIN(end, MAX(first, second));
	} else if (p_from.y < range.x || p_from.y > range.y) {
		return Variant();
	}
	const float flat_length = Vector2(line.x, line.z).length() * (end - begin);
	if (begin > end) {
		return Variant();
	}
	const int steps = CLAMP(int(Math::ceil(flat_length / (spacing * 0.5f))), 1, 1 << 16);
	float before = begin;
	float height_before = Math::NaN; // Above the ground.
	for (int i = 0; i <= steps; i++) {
		const float at = Math::lerp(begin, end, float(i) / steps);
		const Vector3 position = p_from + line * at;
		const float height = position.y - get_height(position);
		if (!Math::is_nan(height_before) && !Math::is_nan(height) && (height_before > 0.0f) != (height > 0.0f)) {
			return p_from + line * Math::lerp(before, at, height_before / (height_before - height));
		}
		before = at;
		height_before = height;
	}
	return Variant();
}

void AtomTerrainData::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_region_size", "size"), &AtomTerrainData::set_region_size);
	ClassDB::bind_method(D_METHOD("get_region_size"), &AtomTerrainData::get_region_size);
	ClassDB::bind_method(D_METHOD("set_spacing", "spacing"), &AtomTerrainData::set_spacing);
	ClassDB::bind_method(D_METHOD("get_spacing"), &AtomTerrainData::get_spacing);
	ClassDB::bind_method(D_METHOD("set_regions", "regions"), &AtomTerrainData::set_regions);
	ClassDB::bind_method(D_METHOD("get_regions"), &AtomTerrainData::get_regions);
	ClassDB::bind_method(D_METHOD("create_region", "location", "height"), &AtomTerrainData::create_region, DEFVAL(0.0));
	ClassDB::bind_method(D_METHOD("set_region", "location", "region"), &AtomTerrainData::set_region);
	ClassDB::bind_method(D_METHOD("get_region", "location"), &AtomTerrainData::get_region);
	ClassDB::bind_method(D_METHOD("remove_region", "location"), &AtomTerrainData::remove_region);
	ClassDB::bind_method(D_METHOD("clear"), &AtomTerrainData::clear);
	ClassDB::bind_method(D_METHOD("set_region_folder", "folder"), &AtomTerrainData::set_region_folder);
	ClassDB::bind_method(D_METHOD("get_region_folder"), &AtomTerrainData::get_region_folder);
	ClassDB::bind_method(D_METHOD("set_stored_regions", "locations"), &AtomTerrainData::set_stored_regions);
	ClassDB::bind_method(D_METHOD("get_stored_regions"), &AtomTerrainData::get_stored_regions);
	ClassDB::bind_method(D_METHOD("save_regions"), &AtomTerrainData::save_regions);
	ClassDB::bind_method(D_METHOD("load_region", "location"), &AtomTerrainData::load_region);
	ClassDB::bind_method(D_METHOD("unload_region", "location"), &AtomTerrainData::unload_region);
	ClassDB::bind_method(D_METHOD("import_heights", "image", "first_point", "black_height", "white_height"), &AtomTerrainData::import_heights);
	ClassDB::bind_method(D_METHOD("import_layer", "image", "first_point", "layer"), &AtomTerrainData::import_layer);
	ClassDB::bind_method(D_METHOD("set_point_height", "point", "height"), &AtomTerrainData::set_point_height);
	ClassDB::bind_method(D_METHOD("get_point_height", "point"), &AtomTerrainData::get_point_height);
	ClassDB::bind_method(D_METHOD("set_point_layers", "point", "first", "second", "amount"), &AtomTerrainData::set_point_layers);
	ClassDB::bind_method(D_METHOD("set_point_hole", "point", "hole"), &AtomTerrainData::set_point_hole);
	ClassDB::bind_method(D_METHOD("apply_brush", "brush", "position", "radius", "strength", "value"), &AtomTerrainData::apply_brush, DEFVAL(0.0));
	ClassDB::bind_method(D_METHOD("paint_plants", "paint_name", "position", "radius", "strength", "amount"), &AtomTerrainData::paint_plants, DEFVAL(1.0));
	ClassDB::bind_method(D_METHOD("get_height", "position"), &AtomTerrainData::get_height);
	ClassDB::bind_method(D_METHOD("get_normal", "position"), &AtomTerrainData::get_normal);
	ClassDB::bind_method(D_METHOD("get_height_range"), &AtomTerrainData::get_height_range);
	ClassDB::bind_method(D_METHOD("intersect_segment", "from", "to"), &AtomTerrainData::intersect_segment);

	ADD_PROPERTY(PropertyInfo(Variant::INT, "region_size", PROPERTY_HINT_ENUM, "16,32,64,128,256,512,1024,2048"), "set_region_size", "get_region_size");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "spacing", PROPERTY_HINT_RANGE, "0.1,16,0.01,or_greater,suffix:m"), "set_spacing", "get_spacing");
	// Before the regions, as it decides whether they are saved here.
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "region_folder", PROPERTY_HINT_DIR), "set_region_folder", "get_region_folder");
	ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "stored_regions", PROPERTY_HINT_ARRAY_TYPE, "Vector2i", PROPERTY_USAGE_STORAGE), "set_stored_regions", "get_stored_regions");
	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "regions", PROPERTY_HINT_DICTIONARY_TYPE, vformat("%d/%d:;%d/%d:AtomTerrainRegion", Variant::VECTOR2I, PROPERTY_HINT_NONE, Variant::OBJECT, PROPERTY_HINT_RESOURCE_TYPE)), "set_regions", "get_regions");

	BIND_ENUM_CONSTANT(BRUSH_RAISE);
	BIND_ENUM_CONSTANT(BRUSH_LOWER);
	BIND_ENUM_CONSTANT(BRUSH_SMOOTH);
	BIND_ENUM_CONSTANT(BRUSH_FLATTEN);
	BIND_ENUM_CONSTANT(BRUSH_LAYER);
	BIND_ENUM_CONSTANT(BRUSH_HOLE);
	BIND_ENUM_CONSTANT(BRUSH_FILL_HOLE);

	ADD_SIGNAL(MethodInfo("region_changed", PropertyInfo(Variant::VECTOR2I, "location"), PropertyInfo(Variant::RECT2I, "points")));
	ADD_SIGNAL(MethodInfo("plants_changed", PropertyInfo(Variant::STRING_NAME, "paint_name"), PropertyInfo(Variant::VECTOR2I, "location"), PropertyInfo(Variant::RECT2I, "points")));
}
