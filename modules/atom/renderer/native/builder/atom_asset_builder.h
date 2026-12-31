#pragma once

#include <cstdint>

// Prepares Atom's shaders, passes and material types with O3DE's own code, without O3DE's Asset Processor. Part of the editor.
struct SpeedAtomBuildRequest
{
    const char* sourcePath; // The folder with Atom's `Gems` folder.
    const char* basePath; // Prepared data to start from. Holds what is not made here, such as images, and the HLSL compiler.
    const char* azslcPath; // O3DE's compiler from AZSL to HLSL.
    const char* workPath; // Intermediate files and the result. A next run only makes what changed.
    uint32_t threadCount; // 0: one for every thread of the processor.
    void* user;
    void (*message)(void* user, bool error, const char* text); // Called from any thread, but never by two at once.
};

struct SpeedAtomBuildResult
{
    uint32_t madeJobs;
    uint32_t unchangedJobs;
    uint32_t failedJobs;
};

// The result is in `<workPath>/Cache/pc`, with the same layout as basePath. Returns false when it is not usable. Not while Atom
// draws in the same process.
extern "C" bool speed_atom_build_data(const SpeedAtomBuildRequest* request, SpeedAtomBuildResult* result);
