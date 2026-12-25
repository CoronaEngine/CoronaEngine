#pragma once

#include <cstdint>
#include <cstddef>

#define REBLUR_VERSION_MAJOR 4
#define REBLUR_VERSION_MINOR 14
#define REBLUR_VERSION_BUILD 3
#define REBLUR_VERSION_DATE "20 March 2025"

#if defined(_WIN32)
    #define REBLUR_CALL __stdcall
#else
    #define REBLUR_CALL
#endif

#ifndef REBLUR_API
    #define REBLUR_API extern "C"
#endif

#include "ReblurDescs.h"
#include "ReblurSettings.h"

namespace reblur_cpu
{
    // Create and destroy
    REBLUR_API Result REBLUR_CALL CreateInstance(const InstanceCreationDesc& instanceCreationDesc, Instance*& instance);
    REBLUR_API void REBLUR_CALL DestroyInstance(Instance& instance);

    // Get
    REBLUR_API const LibraryDesc& REBLUR_CALL GetLibraryDesc();
    REBLUR_API const InstanceDesc& REBLUR_CALL GetInstanceDesc(const Instance& instance);

    // Typically needs to be called once per frame
    REBLUR_API Result REBLUR_CALL SetCommonSettings(Instance& instance, const CommonSettings& commonSettings);

    // Typically needs to be called at least once per denoiser (not necessarily on each frame)
    REBLUR_API Result REBLUR_CALL SetDenoiserSettings(Instance& instance, Identifier identifier, const void* denoiserSettings);

    // Retrieves dispatches for the list of identifiers (if they are parts of the instance)
    // IMPORTANT: returned memory is owned by the "instance" and will be overwritten by the next "GetComputeDispatches" call
    REBLUR_API Result REBLUR_CALL GetComputeDispatches(Instance& instance, const Identifier* identifiers, uint32_t identifiersNum, const DispatchDesc*& dispatchDescs, uint32_t& dispatchDescsNum);

    // Helpers
    REBLUR_API const char* GetResourceTypeString(ResourceType resourceType);
    REBLUR_API const char* GetDenoiserString(Denoiser denoiser);
}
