/**************************************************************************/
/*  atom_material_property.h                                                */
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

#include <cstdint>

// A property of one of Atom's material types.
struct AtomMaterialProperty {
	enum Kind {
		BOOL,
		INT,
		FLOAT,
		VECTOR2,
		VECTOR3,
		VECTOR4,
		COLOR, // Linear.
		IMAGE,
		ENUM,
		CHANNEL, // An ENUM that Atom does not have: the part of the texture in the property before it that is used.
	};

	const char *name; // Groups are separated by dots, as in Atom.
	Kind kind;
	float default_value[4];
	const char *default_choice; // Of an ENUM or CHANNEL.
	const char *hint; // The range, or the choices of an ENUM or CHANNEL.
};

struct AtomMaterialType {
	const char *name;
	const char *file; // Without its extension.
	const AtomMaterialProperty *properties;
	int property_count;
};
