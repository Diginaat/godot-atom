#pragma once

#include "core/templates/vector.h"
#include "servers/rendering/rendering_device.h"

// Traces PXTGI's rays with the ray tracing hardware of the graphics card: it finds the shapes whose bounds a ray passes
// through, and the shader then intersects those shapes exactly as it does without the hardware. Only with Direct3D 12 and
// a card with DXR 1.1; everywhere else is_supported() is false and the shaders walk their own tree.
//
// Godot's Direct3D 12 driver has no ray tracing, so this records its own commands in a driver callback. To be used on the
// render thread.
class PXTGIHardware {
	struct Data;
	Data *data = nullptr;

public:
	// The uniforms are the ones of the software pass. The shader has the acceleration structure at this binding.
	static constexpr int SHAPES_BINDING = 20;
	static constexpr int BOUNDS_FLOATS = 6; // the lowest and the highest corner

	static bool is_supported(RenderingDevice *p_device);

	// Compiles a pass's GLSL in the background, or loads it from the cache of an earlier run. Until has_shader() returns
	// true, and always if compiling fails, the software pass has to be used.
	void compile_shader(int p_pass, const String &p_name, const String &p_glsl);
	bool has_shader(int p_pass);

	// The bounds of every shape in world space, in the order of the shader's records. Sent only when the version changes.
	void set_shapes(const Vector<float> &p_bounds, uint64_t p_version);

	// Runs a pass over groups of 8x8 texels. Samplers in p_nearest read without filtering, all others filter linearly.
	bool dispatch(int p_pass, const Vector<RD::Uniform> &p_uniforms, const Vector<int> &p_writable_buffers, RID p_nearest_sampler, const Size2i &p_size, const void *p_push, uint32_t p_push_size);

	explicit PXTGIHardware(RenderingDevice *p_device);
	~PXTGIHardware();
};
