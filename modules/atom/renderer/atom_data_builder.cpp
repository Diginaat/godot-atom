/**************************************************************************/
/*  atom_data_builder.cpp                                                   */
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

#include "atom_data_builder.h"

#ifdef TOOLS_ENABLED

#include "core/os/os.h"
#include "main/main.h"

#ifdef ATOM_ENABLED
#include "native/builder/atom_asset_builder.h"

static void _print_message(void *p_user, bool p_error, const char *p_text) {
	const String text = String::utf8(p_text);
	if (p_error) {
		OS::get_singleton()->printerr("ERROR: %s\n", text.utf8().get_data());
	} else {
		OS::get_singleton()->print("%s\n", text.utf8().get_data());
	}
}

static bool _build(const String &p_source, const String &p_work) {
	const CharString source = p_source.utf8();
	const CharString work = p_work.utf8();
	const String program_dir = OS::get_singleton()->get_executable_path().get_base_dir();
	const CharString base = program_dir.path_join("atom").utf8();
	const CharString azslc = program_dir.path_join("atom_tools/azslc.exe").utf8();
	SpeedAtomBuildRequest request = {};
	request.sourcePath = source.get_data();
	request.basePath = base.get_data();
	request.azslcPath = azslc.get_data();
	request.workPath = work.get_data();
	request.message = _print_message;
	SpeedAtomBuildResult result = {};
	const uint64_t start = OS::get_singleton()->get_ticks_msec();
	const bool done = speed_atom_build_data(&request, &result);
	print_line(vformat("Atom data: %d made, %d unchanged, %d failed, %.1f seconds.", result.madeJobs, result.unchangedJobs, result.failedJobs, (OS::get_singleton()->get_ticks_msec() - start) / 1000.0));
	return done;
}
#else
static bool _build(const String &p_source, const String &p_work) {
	ERR_FAIL_V_MSG(false, "This version of Godot does not contain Atom.");
}
#endif // ATOM_ENABLED

void AtomDataBuilder::handle_cmdline_args(const List<String> &p_cmdline_args) {
	const List<String>::Element *option = p_cmdline_args.find("--atom-build-data");
	if (!option) {
		return;
	}
	bool done = false;
	if (option->next() && option->next()->next()) {
		done = _build(option->next()->get(), option->next()->next()->get());
	} else {
		ERR_PRINT("--atom-build-data: expected the folder with Atom's source files and a folder for the result.");
	}
	Main::cleanup(true);
	::exit(done ? EXIT_SUCCESS : EXIT_FAILURE);
}

#endif // TOOLS_ENABLED
