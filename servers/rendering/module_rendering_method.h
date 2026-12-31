/**************************************************************************/
/*  module_rendering_method.h                                               */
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

#include "core/math/color.h"
#include "core/string/ustring.h"
#include "core/templates/list.h"
#include "core/templates/local_vector.h"
#include "core/templates/vector.h"

class RendererSceneRenderRD;

// A rendering method that a module adds to Godot's own. It has the storage and features of Forward+, and draws the 3D scenes in
// its own way. The module adds it in MODULE_INITIALIZATION_LEVEL_CORE, and only when it can work in this program: a project that
// uses an unknown rendering method is drawn by the default one.
struct ModuleRenderingMethod {
	String name; // The value of the project setting.
	String title; // For the editor, not translated.
	Color color; // For the editor.
	Vector<String> description; // Lines for the project manager.
	String driver; // The only rendering driver that it works with.
	String data_folder; // Next to the program, and copied with exported games. Can be empty.

	RendererSceneRenderRD *(*create_renderer)() = nullptr;
	void (*register_project_settings)() = nullptr; // Optional.
	void (*handle_cmdline_args)(const List<String> &p_args) = nullptr; // Optional. Only in the editor, when everything has started.

	static void add(const ModuleRenderingMethod &p_method);
	static void remove(const String &p_name);
	static const ModuleRenderingMethod *find(const String &p_name); // Null when there is none.
	static const LocalVector<ModuleRenderingMethod> &get_all();
};
