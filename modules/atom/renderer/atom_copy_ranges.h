/**************************************************************************/
/*  atom_copy_ranges.h                                                    */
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

#include "core/os/mutex.h"
#include "core/templates/hash_map.h"
#include "core/templates/rid.h"

// How far from the camera each copy of a MultiMesh is drawn by Atom. The visibility range of Godot hides a MultiMesh as a whole. Has to
// be known before there is an instance of the MultiMesh. Only for copies that are objects of their own, see AtomScene::_is_dense().
class AtomCopyRanges {
	static inline Mutex mutex;
	static inline HashMap<RID, float> ranges;

public:
	static void set(RID p_multimesh, float p_end) {
		const MutexLock lock(mutex);
		ranges[p_multimesh] = p_end;
	}
	static void remove(RID p_multimesh) {
		const MutexLock lock(mutex);
		ranges.erase(p_multimesh);
	}
	static float get(RID p_multimesh) { // 0 without a limit.
		const MutexLock lock(mutex);
		const float *range = ranges.getptr(p_multimesh);
		return range ? *range : 0.0f;
	}
};
