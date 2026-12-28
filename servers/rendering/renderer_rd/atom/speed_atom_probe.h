/*
 * speed_atom_probe.h - Prototype C ABI (v1) between the Atom DX12 shared-output
 * producer DLL (MSVC, O3DE profile libs) and the Godot D3D12 viewer GDExtension
 * (MinGW) in adapters/godot/spike/godot-d3d12-viewer.
 *
 * STATUS: prototype / spike contract (illustrative of the future `speed_atom`
 * C ABI in docs/design/atom-d3d12-shared-output-design.md section 7). Not a
 * frozen public API. Producer and consumer must be compiled from this exact
 * header; bump SPEED_ATOM_PROBE_ABI_VERSION on any layout or semantic change.
 *
 * Conventions
 *  - extern "C", explicit cdecl, fixed-width integers, blittable structs only.
 *  - No C++ exception or STL type crosses the boundary. Every entry point is
 *    noexcept at the boundary and maps failures to SpeedAtomStatus values.
 *  - ABI handshake: the consumer MUST call speed_atom_probe_abi_version() first
 *    and refuse to load the DLL unless it returns SPEED_ATOM_PROBE_ABI_VERSION.
 *    Every struct passed by pointer carries struct_size/abi_version (except
 *    the plain SpeedAtomFrame output): the caller sets struct_size = sizeof(T)
 *    and abi_version = SPEED_ATOM_PROBE_ABI_VERSION; the callee validates both
 *    BEFORE reading/writing any other field. On invalid size/version or
 *    non-zero reserved fields it returns SPEED_ATOM_INVALID_ARGUMENT.
 *  - Out-parameters: pointer arguments are never dereferenced when NULL
 *    (returns SPEED_ATOM_INVALID_ARGUMENT unless documented as optional/null-
 *    safe). Handle outputs (*out_instance, *out_viewport, and *out_ring on
 *    failure) are written NULL/zeroed on failure. *out_ring and *out_stats are
 *    zeroed by the callee on entry after validation; *out_frame is zeroed when
 *    acquire returns SPEED_ATOM_NO_FRAME.
 *  - Error buffers (err, err_cap): optional. If err == NULL or err_cap == 0
 *    nothing is written. Otherwise error text is cleared on entry (err[0] = 0),
 *    is ASCII/UTF-8 never splitting a UTF-8 sequence, is always NUL-terminated
 *    within err_cap bytes, is truncated to err_cap-1 bytes if needed, and never
 *    contains raw NT handle values. Status codes are authoritative.
 *  - All functions except speed_atom_probe_abi_version() must be called on the
 *    owner thread (the thread that created the instance/viewport), which is
 *    the Godot main thread. Functions are not re-entrant. No producer-internal
 *    worker threads are required by this contract; rendering/submission is
 *    synchronous on the calling thread (GPU work may complete asynchronously,
 *    ordered by the shared fences below). Per-frame calls (request_frame,
 *    acquire_ready, recycle, stats, set_visible) must not block waiting for
 *    GPU completion (no CPU spin-waits; bounded-time CPU work only). Teardown
 *    calls (viewport_destroy, destroy) MAY wait for GPU idle before releasing
 *    resources.
 *
 * Ring / fence protocol (K = slot_count, 1..3; mailbox depth 1)
 *  - One producer D3D12 device on the adapter matching required_luid, one
 *    viewport ring of K shareable R8G8B8A8 textures plus two shared fences
 *    (ready_fence, recycle_fence). Both fences start at value 0. The producer
 *    signals ready_fence with strictly increasing values starting at 1 (one per
 *    rendered frame); the consumer signals recycle_fence with strictly
 *    increasing tokens starting at 1. Values never wrap: if a fence is about to
 *    reach UINT64_MAX the producer returns SPEED_ATOM_INTERNAL (sticky error)
 *    instead of wrapping.
 *  - Slot states: free (never used or recycled), pending (rendered, waiting for
 *    acquire), acquired (handed to the consumer; must be recycled).
 *  - request_frame (synchronous, non-blocking): if hidden -> NO_FRAME (no new
 *    work; hidden takes precedence over a pending frame, which stays
 *    acquirable via acquire_ready). If visible and a pending frame exists -> OK
 *    (nothing new; mailbox depth 1). Otherwise pick the next slot round-robin
 *    that is not pending/acquired and
 *    (if it was used before) whose last recycle token has been reached by the
 *    recycle fence (GetCompletedValue >= token). If no slot is reusable ->
 *    frames_skipped++, return NO_FRAME (a full ring drops the request; this is
 *    not an error). Otherwise render one frame into that slot via Atom's RHI
 *    frame graph, submit it on the producer queue, signal ready_fence with a
 *    new strictly increasing ready_value AFTER the render submission is queued,
 *    mark the slot pending, frames_rendered++, return OK.
 *  - acquire_ready (non-blocking): if a pending frame exists, returns OK, fills
 *    *out_frame {slot_index, ready_value} and marks the slot acquired; else
 *    zeroes *out_frame and returns NO_FRAME. Each frame can be acquired once.
 *    There is no discard call: a frame that was acquired must be recycled.
 *  - Consumer obligations: GPU-wait ready_fence >= ready_value on its own queue
 *    BEFORE sampling slot_index; after its last GPU use of the slot, queue
 *    Signal(recycle_fence, token) with a fresh token and call viewport_recycle.
 *  - viewport_recycle (non-blocking): slot_index >= slot_count or token == 0 ->
 *    INVALID_ARGUMENT. last_token[slot] = max(last_token[slot], token); a stale
 *    or duplicate token (<= stored max) is a no-op returning OK and never
 *    regresses the stored value. Recycling a slot that is pending or never
 *    acquired is harmless (only records the token). The producer MUST NOT
 *    overwrite a slot until the recycle fence has reached the stored token for
 *    that slot; the slot stays unavailable to request_frame until then.
 *  - set_visible(0): stops new frames; an already-pending frame remains
 *    acquirable (acquire_ready may still return it). set_visible(1) allows
 *    request_frame to render again.
 *  - Lifetime: viewport_destroy must be called only after the consumer has
 *    released every RD/Texture2DRD wrapper and all of its GPU work referencing
 *    the ring (or after GPU idle); it releases the ring and its NT handles.
 *    speed_atom_probe_destroy(instance) also destroys any viewports still
 *    alive on that instance first. NULL instance/viewport is a no-op for
 *    destroy, INVALID_ARGUMENT for other functions.
 *  - Handle ownership (prototype is same-process): the PRODUCER creates the
 *    shared NT handles via D3D12 and OWNS them for the whole viewport lifetime;
 *    it closes them in viewport_destroy (and on create failure). The consumer
 *    MUST NOT CloseHandle them; it passes the handle values to
 *    ID3D12Device::OpenSharedHandle on its own device and releases only the
 *    opened COM references / RD wrappers. NT handles are only valid in the
 *    producer process; the viewer loads this DLL in-process.
 *  - Slot texture: 2D, 1 mip, 1 layer, 1 sample, DXGI_FORMAT_R8G8B8A8_TYPELESS
 *    (27) created with D3D12_HEAP_FLAG_SHARED + ALLOW_RENDER_TARGET +
 *    ALLOW_SIMULTANEOUS_ACCESS (Atom renders through a UNORM RTV). The
 *    consumer MUST verify GetDesc() on the opened resource: format 27, exact
 *    width/height, MipLevels 1, DepthOrArraySize 1, SampleDesc.Count 1, flags
 *    include ALLOW_RENDER_TARGET | ALLOW_SIMULTANEOUS_ACCESS and exclude
 *    ALLOW_CROSS_ADAPTER; then wrap as R8G8B8A8_SRGB for sampling (bytes are
 *    display-referred; design doc section 8). Consumer must check the Godot
 *    device adapter LUID equals ring.adapter_luid before opening handles.
 *  - Generation/ring_rebuilds: `generation` is a per-instance counter starting
 *    at 1 for the first successful viewport_create and incremented by 1 for
 *    each subsequent successful viewport_create on that instance. ring_rebuilds
 *    counts ring recreations (no resize API exists in v1, so 0; kept for the
 *    future resize protocol). All counters are per viewport/instance on the
 *    owner thread (no atomics needed).
 *  - last_error/last_error_text: per-viewport; record the most recent failing
 *    viewport call for that viewport. Sticky for the viewport lifetime; cleared
 *    only by a successful viewport_create (fresh viewport). NO_FRAME,
 *    frames_skipped and stale-recycle no-ops are not errors and never set
 *    last_error. last_error is a SpeedAtomStatus numeric value
 *    (0 = none); last_error_text is a NUL-terminated ASCII/UTF-8 description
 *    (truncated to 159 bytes, never splitting UTF-8, no raw handle values).
 */
#ifndef SPEED_ATOM_PROBE_H
#define SPEED_ATOM_PROBE_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  if defined(SPEED_ATOM_PROBE_BUILD_DLL)
#    define SPEED_ATOM_PROBE_API __declspec(dllexport)
#  elif defined(SPEED_ATOM_PROBE_USE_DLL)
#    define SPEED_ATOM_PROBE_API __declspec(dllimport)
#  else
#    define SPEED_ATOM_PROBE_API
#  endif
#  define SPEED_ATOM_PROBE_CALL __cdecl
#else
#  define SPEED_ATOM_PROBE_API
#  define SPEED_ATOM_PROBE_CALL
#endif

#if defined(__cplusplus)
#  define SPEED_ATOM_PROBE_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#  define SPEED_ATOM_PROBE_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define SPEED_ATOM_PROBE_ABI_VERSION 2u
#define SPEED_ATOM_PROBE_MAX_SLOTS 3u
#define SPEED_ATOM_PROBE_ERR_CAP 256u
#define SPEED_ATOM_PROBE_FORMAT_TYPELESS_RGBA8 27u /* DXGI_FORMAT_R8G8B8A8_TYPELESS */

/* Status values (typedef to a fixed-width int32_t so the C ABI size is explicit). */
typedef int32_t SpeedAtomStatus;
enum SpeedAtomStatusCode {
    SPEED_ATOM_OK = 0,
    SPEED_ATOM_NO_FRAME = 1,
    SPEED_ATOM_INVALID_ARGUMENT = 2,
    SPEED_ATOM_UNSUPPORTED = 3,
    SPEED_ATOM_SHARING_UNSUPPORTED = 4,
    SPEED_ATOM_ADAPTER_MISMATCH = 5,
    SPEED_ATOM_OPEN_FAILED = 6,
    SPEED_ATOM_DEVICE_REMOVED = 7,
    SPEED_ATOM_OUT_OF_MEMORY = 8,
    SPEED_ATOM_TIMEOUT = 9,
    SPEED_ATOM_INTERNAL = 10
};

/* Matches DXGI_ADAPTER_DESC1::AdapterLuid (high is LONG / int32_t). 8 bytes. */
typedef struct SpeedAtomLuid {
    uint32_t low;
    int32_t high;
} SpeedAtomLuid;

/* 24 bytes, align 8. nt_handle is a D3D12 shared NT handle owned by the producer. */
typedef struct SpeedAtomSlotDesc {
    uint64_t nt_handle;   /* shared texture NT handle (0 = slot unused) */
    uint32_t width;
    uint32_t height;
    uint32_t format;      /* DXGI_FORMAT numeric value; 27 = R8G8B8A8_TYPELESS */
    uint32_t reserved;    /* 0 */
} SpeedAtomSlotDesc;

/* 128 bytes, align 8. Caller sets struct_size/abi_version before viewport_create. */
typedef struct SpeedAtomRingDesc {
    uint32_t struct_size;          /* 0:  sizeof(SpeedAtomRingDesc) = 128 */
    uint32_t abi_version;          /* 4:  SPEED_ATOM_PROBE_ABI_VERSION */
    uint32_t generation;           /* 8:  filled: 1, 2, ... per instance viewport_create */
    uint32_t slot_count;           /* 12: filled: 1..SPEED_ATOM_PROBE_MAX_SLOTS */
    SpeedAtomSlotDesc slots[SPEED_ATOM_PROBE_MAX_SLOTS]; /* 16..87 (3 * 24) */
    uint64_t ready_fence_handle;   /* 88: shared fence NT handle (producer signals, consumer waits) */
    uint64_t recycle_fence_handle; /* 96: shared fence NT handle (consumer signals, producer waits) */
    SpeedAtomLuid adapter_luid;    /* 104: producer device adapter LUID */
    uint32_t reserved[4];          /* 112..127: 0 */
} SpeedAtomRingDesc;

/* 16 bytes, align 8. */
typedef struct SpeedAtomFrame {
    uint32_t slot_index;   /* 0: 0..slot_count-1 */
    uint32_t reserved;     /* 4: 0 */
    uint64_t ready_value;  /* 8: ready_fence value the consumer must wait for */
} SpeedAtomFrame;

/* 200 bytes, align 8. Caller sets struct_size/abi_version before viewport_stats. */
typedef struct SpeedAtomProbeStats {
    uint32_t struct_size;         /* 0:  sizeof(SpeedAtomProbeStats) = 200 */
    uint32_t abi_version;         /* 4:  SPEED_ATOM_PROBE_ABI_VERSION */
    uint64_t frames_rendered;     /* 8:  frames submitted by the producer for this viewport */
    uint64_t frames_skipped;      /* 16: request_frame calls that found no reusable slot */
    uint64_t ring_rebuilds;       /* 24: ring recreations (0 in v1; future resize) */
    uint32_t last_error;          /* 32: SpeedAtomStatus numeric of last failure (0 = none) */
    uint32_t reserved;            /* 36: 0 */
    char last_error_text[160];    /* 40..199: NUL-terminated UTF-8 (ASCII), max 159 bytes */
} SpeedAtomProbeStats;

/*
 * v2 (RPI producer) additions - deliberate ABI swap (design: docs/research/atom-rpi-producer-dll-design.md 2.4/3).
 * The v1 clear-probe ABI (1) is retired; a v1 consumer calling speed_atom_probe_abi_version() sees 2 and
 * must refuse the DLL. SpeedAtomRingDesc/SpeedAtomProbeStats/SpeedAtomFrame are layout-identical to v1.
 *
 * v2 camera: world is O3DE Z-up; position/forward/up are metres / direction vectors (forward normalized by
 * the producer; up is a hint). fov_y_deg vertical field of view in degrees (1..179). near_z/far_z <= 0 or
 * far_z <= near_z -> producer derives clip planes from the loaded scene bounds.
 */
typedef struct SpeedAtomProbeCamera {
    float position[3];     /* 0..11 */
    float forward[3];      /* 12..23 */
    float up[3];           /* 24..35 */
    float fov_y_deg;       /* 36 */
    float near_z;          /* 40 */
    float far_z;           /* 44 */
} SpeedAtomProbeCamera;    /* 48 bytes, align 4 */

/*
 * v2 mesh entry: all const char* are NUL-terminated UTF-8 absolute or product paths, read only during
 * create_ex and copied by the producer (caller may free them on return).
 *  - model_asset_path: required cooked product path, e.g. "assets/bistro/bistrointerior.fbx.azmodel" (<=255 chars).
 *  - material_asset_path: optional fallback material product for slots not covered by the map (NULL = embedded).
 *  - material_map_path: optional TSV file (lines: slot_name<TAB>material_product_path, '#' comments) copied into
 *    CustomMaterialMap for matching material slots (NULL = none).
 *  - flags/reserved must be 0. 32 bytes, align 8.
 */
typedef struct SpeedAtomProbeMeshDesc {
    const char* model_asset_path;      /* 0 */
    const char* material_asset_path;   /* 8 */
    const char* material_map_path;     /* 16 */
    uint32_t flags;                    /* 24: 0 */
    uint32_t reserved;                 /* 28: 0 */
} SpeedAtomProbeMeshDesc;

/*
 * v2 config (144 bytes, align 8). Caller sets struct_size/abi_version; producer validates all fields before
 * any boot/allocation. Strings: absolute paths <=1023 chars (incl. NUL); asset/product paths and
 * material_map_path <=255 chars; NULL allowed only for optional fields where documented.
 * mesh_count rule (QG-R38-01): 0 with meshes == NULL -> SPEED_ATOM_UNSUPPORTED (no built-in mesh in the
 * RPI producer); 0 with non-NULL meshes, > 64, or NULL meshes with count > 0 -> INVALID_ARGUMENT.
 * ring_depth 0 = default 3, else 1..3.
 * width/height precedence (QG-R38-02): viewport_create's width/height arguments (64..3840) are authoritative
 * for the ring/pipelines; config.width/height are the default viewport bounds (0 = 1280x720) validated as
 * 0 or 64..3840 and never override viewport_create. camera required: fov_y_deg 1..179, finite values,
 * forward non-zero (normalized), up non-zero and not parallel to forward (else INVALID_ARGUMENT; same rule
 * for viewport_set_camera); near_z/far_z <= 0 or far_z <= near_z -> derived from scene bounds; world units
 * are metres (O3DE Z-up). light_lux <= 0 -> default 8.0; light_direction scaled to unit (zero vector ->
 * default (0.2,0.5,-0.84)); light_direction is the direction the light travels (Z-up world). flags/reserved[3] must be 0.
 */
typedef struct SpeedAtomProbeConfig {
    uint32_t struct_size;             /* 0: sizeof(SpeedAtomProbeConfig) = 144 */
    uint32_t abi_version;             /* 4: SPEED_ATOM_PROBE_ABI_VERSION (2) */
    SpeedAtomLuid required_luid;      /* 8: compared with selected DX12 adapter LUID before scene/assets */
    const char* engine_path;          /* 16: required absolute (e.g. C:/Repo/o3de) */
    const char* project_path;         /* 24: required absolute (cooked catalog at <project>/Cache/pc) */
    const char* regset_file_path;     /* 32: optional (NULL = none); merged via --regset-file=<path> */
    const SpeedAtomProbeMeshDesc* meshes; /* 40: array or NULL iff mesh_count == 0 */
    uint32_t mesh_count;              /* 48: 1..64 required for the RPI producer (0 + NULL meshes -> UNSUPPORTED) */
    uint32_t ring_depth;              /* 52: 0 = default 3, else 1..3 */
    uint32_t width;                   /* 56: 0 or 64..3840 (default 1280) */
    uint32_t height;                  /* 60: 0 or 64..3840 (default 720) */
    SpeedAtomProbeCamera camera;      /* 64..111 */
    float light_lux;                  /* 112: directional light intensity; <= 0 = default 8.0 */
    float light_direction[3];         /* 116..127: light travel direction (zero -> default 0.2,0.5,-0.84) */
    uint32_t flags;                   /* 128: 0 */
    uint32_t reserved[3];             /* 132..143: 0 */
} SpeedAtomProbeConfig;

SPEED_ATOM_PROBE_STATIC_ASSERT(sizeof(SpeedAtomLuid) == 8, "SpeedAtomLuid size");
SPEED_ATOM_PROBE_STATIC_ASSERT(sizeof(SpeedAtomSlotDesc) == 24, "SpeedAtomSlotDesc size");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomSlotDesc, nt_handle) == 0, "SlotDesc.nt_handle");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomSlotDesc, format) == 16, "SlotDesc.format");
SPEED_ATOM_PROBE_STATIC_ASSERT(sizeof(SpeedAtomRingDesc) == 128, "SpeedAtomRingDesc size");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomRingDesc, slots) == 16, "RingDesc.slots");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomRingDesc, ready_fence_handle) == 88, "RingDesc.ready_fence_handle");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomRingDesc, recycle_fence_handle) == 96, "RingDesc.recycle_fence_handle");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomRingDesc, adapter_luid) == 104, "RingDesc.adapter_luid");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomRingDesc, reserved) == 112, "RingDesc.reserved");
SPEED_ATOM_PROBE_STATIC_ASSERT(sizeof(SpeedAtomFrame) == 16, "SpeedAtomFrame size");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomFrame, ready_value) == 8, "Frame.ready_value");
SPEED_ATOM_PROBE_STATIC_ASSERT(sizeof(SpeedAtomProbeStats) == 200, "SpeedAtomProbeStats size");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomProbeStats, frames_rendered) == 8, "Stats.frames_rendered");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomProbeStats, last_error) == 32, "Stats.last_error");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomProbeStats, last_error_text) == 40, "Stats.last_error_text");
SPEED_ATOM_PROBE_STATIC_ASSERT(sizeof(SpeedAtomProbeCamera) == 48, "SpeedAtomProbeCamera size");
SPEED_ATOM_PROBE_STATIC_ASSERT(sizeof(SpeedAtomProbeMeshDesc) == 32, "SpeedAtomProbeMeshDesc size");
SPEED_ATOM_PROBE_STATIC_ASSERT(sizeof(SpeedAtomProbeConfig) == 144, "SpeedAtomProbeConfig size");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomProbeConfig, required_luid) == 8, "Config.required_luid");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomProbeConfig, engine_path) == 16, "Config.engine_path");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomProbeConfig, meshes) == 40, "Config.meshes");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomProbeConfig, camera) == 64, "Config.camera");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomProbeConfig, light_lux) == 112, "Config.light_lux");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomProbeConfig, flags) == 128, "Config.flags");
SPEED_ATOM_PROBE_STATIC_ASSERT(offsetof(SpeedAtomProbeConfig, reserved) == 132, "Config.reserved");

/* Returns SPEED_ATOM_PROBE_ABI_VERSION. Call this first (ABI handshake). */
SPEED_ATOM_PROBE_API uint32_t SPEED_ATOM_PROBE_CALL speed_atom_probe_abi_version(void);

/*
 * v2: create the RPI-backed producer instance. Boots AzFramework::Application / RPI with the
 * engine/project paths, compares the selected DX12 adapter LUID with config->required_luid
 * BEFORE creating scene/meshes/assets (mismatch -> SPEED_ATOM_ADAPTER_MISMATCH + app.Stop()),
 * loads the cooked catalog/model/material(s), builds the scene/view/MainPipeline + feature
 * processors. Validation before any allocation: NULL config, short struct_size, wrong
 * abi_version, non-zero reserved/flags, invalid strings/arrays, mesh_count > 64 or 0 with non-NULL meshes
 * (0 + NULL -> SPEED_ATOM_UNSUPPORTED), bad ring_depth/width/height/camera -> SPEED_ATOM_INVALID_ARGUMENT
 * (out_instance = NULL).
 * Missing catalog/assets -> UNSUPPORTED or INTERNAL (with text); device init -> SHARING_UNSUPPORTED;
 * OOM -> OUT_OF_MEMORY. The producer is the single AzCore consumer in the process; one instance
 * per process; owner thread only. On success *out_instance != NULL.
 */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_create_ex(
    const SpeedAtomProbeConfig* config, char* err, uint32_t err_cap, void** out_instance);

/* Stop work, destroy any remaining viewports, release all resources and the
 * Atom device. NULL is a no-op. After this returns the instance pointer is invalid. */
SPEED_ATOM_PROBE_API void SPEED_ATOM_PROBE_CALL speed_atom_probe_destroy(void* instance);

/*
 * Create a viewport ring (width x height textures). width/height must be
 * 64..3840 (prototype bounds; INVALID_ARGUMENT otherwise); slot_count 0 =
 * instance ring_depth, else 1..SPEED_ATOM_PROBE_MAX_SLOTS. The caller sets
 * out_ring->struct_size = sizeof(SpeedAtomRingDesc) and abi_version =
 * SPEED_ATOM_PROBE_ABI_VERSION before the call (INVALID_ARGUMENT otherwise).
 * A short/unknown struct_size is never read or written past the first 4 bytes;
 * a full-size struct with invalid abi_version/reserved is zeroed on failure.
 * On success fills out_ring (producer-owned NT handles, adapter LUID,
 * generation) and *out_viewport. On any failure *out_viewport = NULL, all
 * partially created resources/handles released.
 * Owner thread only.
 */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_create(
    void* instance, uint32_t width, uint32_t height, uint32_t slot_count,
    SpeedAtomRingDesc* out_ring, char* err, uint32_t err_cap, void** out_viewport);

/* Release the viewport's ring images/fences/NT handles. Call only after the
 * consumer released all RD wrappers and GPU work referencing the ring. NULL
 * viewport is a no-op; an instance-foreign viewport returns without action
 * (void). */
SPEED_ATOM_PROBE_API void SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_destroy(void* instance, void* viewport);

/* visible: non-zero = allow frames, 0 = stop new frames (a pending frame stays
 * acquirable). Returns INVALID_ARGUMENT for NULL/foreign handles. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_set_visible(
    void* instance, void* viewport, int visible);

/* v2: update the camera used by subsequent frames (config->camera is the initial pose; camera
 * validated as in the config: fov_y_deg 1..179, finite values, non-zero forward). */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_set_camera(
    void* instance, void* viewport, const SpeedAtomProbeCamera* camera);

/* Render/queue one frame if visible and no pending frame exists and a slot is
 * reusable (see protocol). Non-blocking. Hidden -> NO_FRAME (even if a frame is
 * still pending; it stays acquirable). Visible with a pending frame or a newly
 * rendered frame -> OK. Visible with no reusable slot -> NO_FRAME and
 * frames_skipped++. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_request_frame(
    void* instance, void* viewport);

/* Non-blocking: OK + *out_frame if a frame is pending (slot becomes acquired),
 * else zeroes *out_frame and returns NO_FRAME. out_frame NULL -> INVALID_ARGUMENT. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_acquire_ready(
    void* instance, void* viewport, SpeedAtomFrame* out_frame);

/* Consumer released slot_index after signalling a fresh recycle token t (>0)
 * on recycle_fence. token == 0 or slot_index >= slot_count -> INVALID_ARGUMENT;
 * stale/duplicate token (<= stored max for that slot) -> OK no-op, never regresses. */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_recycle(
    void* instance, void* viewport, uint32_t slot_index, uint64_t recycle_token);

/* Copies cumulative stats. out_stats struct_size/abi_version/reserved validated
 * first (INVALID_ARGUMENT if short/bad; the buffer is not modified on failure); zeroed and
 * filled on success (struct_size = sizeof(SpeedAtomProbeStats), abi_version = ABI_VERSION). */
SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_stats(
    void* instance, void* viewport, SpeedAtomProbeStats* out_stats);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* SPEED_ATOM_PROBE_H */
