/**************************************************************************/
/*  module_rendering_method.cpp                                             */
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

#include "module_rendering_method.h"

#include "core/error/error_macros.h"

static LocalVector<ModuleRenderingMethod> methods;

void ModuleRenderingMethod::add(const ModuleRenderingMethod &p_method) {
	ERR_FAIL_COND(p_method.name.is_empty() || p_method.driver.is_empty() || !p_method.create_renderer);
	ERR_FAIL_COND_MSG(find(p_method.name), "There already is a rendering method with this name: " + p_method.name);
	methods.push_back(p_method);
}

void ModuleRenderingMethod::remove(const String &p_name) {
	for (uint32_t i = 0; i < methods.size(); i++) {
		if (methods[i].name == p_name) {
			methods.remove_at(i);
			break;
		}
	}
	if (methods.is_empty()) {
		methods.reset(); // Also frees its memory, before Godot checks for leaks.
	}
}

const ModuleRenderingMethod *ModuleRenderingMethod::find(const String &p_name) {
	for (const ModuleRenderingMethod &method : methods) {
		if (method.name == p_name) {
			return &method;
		}
	}
	return nullptr;
}

const LocalVector<ModuleRenderingMethod> &ModuleRenderingMethod::get_all() {
	return methods;
}
