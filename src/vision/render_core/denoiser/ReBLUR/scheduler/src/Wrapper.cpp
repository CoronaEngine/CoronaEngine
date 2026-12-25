#include "ReblurScheduler.h"
#include "InstanceImpl.h"
#include "Version.h"

#include <array>

static_assert(VERSION_MAJOR == REBLUR_VERSION_MAJOR, "VERSION_MAJOR & REBLUR_VERSION_MAJOR don't match!");
static_assert(VERSION_MINOR == REBLUR_VERSION_MINOR, "VERSION_MINOR & REBLUR_VERSION_MINOR don't match!");
static_assert(VERSION_BUILD == REBLUR_VERSION_BUILD, "VERSION_BUILD & REBLUR_VERSION_BUILD don't match!");
static_assert(REBLUR_NORMAL_ENCODING >= 0 && REBLUR_NORMAL_ENCODING < (uint32_t)reblur_cpu::NormalEncoding::MAX_NUM, "REBLUR_NORMAL_ENCODING out of bounds!");
static_assert(REBLUR_ROUGHNESS_ENCODING >= 0 && REBLUR_ROUGHNESS_ENCODING < (uint32_t)reblur_cpu::RoughnessEncoding::MAX_NUM, "REBLUR_ROUGHNESS_ENCODING out of bounds!");

constexpr std::array<reblur_cpu::Denoiser, 1> g_ReblurSupportedDenoisers =
{
    reblur_cpu::Denoiser::REBLUR_DIFFUSE_SPECULAR,
};

constexpr reblur_cpu::LibraryDesc g_ReblurLibraryDesc =
{
    { 100, 200, 300, 400 }, // IMPORTANT: must match values used in CMake
    g_ReblurSupportedDenoisers.data(),
    (uint32_t)g_ReblurSupportedDenoisers.size(),
    VERSION_MAJOR,
    VERSION_MINOR,
    VERSION_BUILD,
    (reblur_cpu::NormalEncoding)REBLUR_NORMAL_ENCODING,
    (reblur_cpu::RoughnessEncoding)REBLUR_ROUGHNESS_ENCODING
};

const char* g_ReblurResourceTypeNames[] =
{
    "IN_MV",
    "IN_NORMAL_ROUGHNESS",
    "IN_VIEWZ",
    "IN_DIFF_RADIANCE_HITDIST",
    "IN_SPEC_RADIANCE_HITDIST",
    "IN_DIFF_HITDIST",
    "IN_SPEC_HITDIST",
    "IN_DIFF_DIRECTION_HITDIST",
    "IN_DIFF_SH0",
    "IN_DIFF_SH1",
    "IN_SPEC_SH0",
    "IN_SPEC_SH1",
    "IN_DIFF_CONFIDENCE",
    "IN_SPEC_CONFIDENCE",
    "IN_DISOCCLUSION_THRESHOLD_MIX",
    "IN_BASECOLOR_METALNESS",
    "IN_PENUMBRA",
    "IN_TRANSLUCENCY",
    "IN_SIGNAL",

    "OUT_DIFF_RADIANCE_HITDIST",
    "OUT_SPEC_RADIANCE_HITDIST",
    "OUT_DIFF_SH0",
    "OUT_DIFF_SH1",
    "OUT_SPEC_SH0",
    "OUT_SPEC_SH1",
    "OUT_DIFF_HITDIST",
    "OUT_SPEC_HITDIST",
    "OUT_DIFF_DIRECTION_HITDIST",
    "OUT_SHADOW_TRANSLUCENCY",
    "OUT_SIGNAL",
    "OUT_VALIDATION",

    "TRANSIENT_POOL",
    "PERMANENT_POOL",
};
static_assert( GetCountOf(g_ReblurResourceTypeNames) == (uint32_t)reblur_cpu::ResourceType::MAX_NUM );

const char* g_ReblurDenoiserNames[] =
{
    "REBLUR_DIFFUSE",
    "REBLUR_DIFFUSE_OCCLUSION",
    "REBLUR_DIFFUSE_SH",
    "REBLUR_SPECULAR",
    "REBLUR_SPECULAR_OCCLUSION",
    "REBLUR_SPECULAR_SH",
    "REBLUR_DIFFUSE_SPECULAR",
    "REBLUR_DIFFUSE_SPECULAR_OCCLUSION",
    "REBLUR_DIFFUSE_SPECULAR_SH",
    "REBLUR_DIFFUSE_DIRECTIONAL_OCCLUSION",

    "RELAX_DIFFUSE",
    "RELAX_DIFFUSE_SH",
    "RELAX_SPECULAR",
    "RELAX_SPECULAR_SH",
    "RELAX_DIFFUSE_SPECULAR",
    "RELAX_DIFFUSE_SPECULAR_SH",

    "SIGMA_SHADOW",
    "SIGMA_SHADOW_TRANSLUCENCY",

    "REFERENCE",
};
static_assert( GetCountOf(g_ReblurDenoiserNames) == (uint32_t)reblur_cpu::Denoiser::MAX_NUM );

REBLUR_API const reblur_cpu::LibraryDesc& REBLUR_CALL reblur_cpu::GetLibraryDesc()
{
    return g_ReblurLibraryDesc;
}

REBLUR_API reblur_cpu::Result REBLUR_CALL reblur_cpu::CreateInstance(const InstanceCreationDesc& instanceCreationDesc, Instance*& instance)
{


    InstanceCreationDesc modifiedInstanceCreationDesc = instanceCreationDesc;
    CheckAndSetDefaultAllocator(modifiedInstanceCreationDesc.allocationCallbacks);

    StdAllocator<uint8_t> memoryAllocator(modifiedInstanceCreationDesc.allocationCallbacks);

    InstanceImpl* implementation = Allocate<InstanceImpl>(memoryAllocator, memoryAllocator);
    const Result result = implementation->Create(modifiedInstanceCreationDesc);

    if (result == Result::SUCCESS)
    {
        instance = (Instance*)implementation;
        return Result::SUCCESS;
    }

    Deallocate(memoryAllocator, implementation);

    return result;
}

REBLUR_API const reblur_cpu::InstanceDesc& REBLUR_CALL reblur_cpu::GetInstanceDesc(const Instance& denoiser)
{
    return ((const InstanceImpl&)denoiser).GetDesc();
}

REBLUR_API reblur_cpu::Result REBLUR_CALL reblur_cpu::SetCommonSettings(Instance& instance, const CommonSettings& commonSettings)
{
    return ((InstanceImpl&)instance).SetCommonSettings(commonSettings);
}

REBLUR_API reblur_cpu::Result REBLUR_CALL reblur_cpu::SetDenoiserSettings(Instance& instance, Identifier identifier, const void* denoiserSettings)
{
    return ((InstanceImpl&)instance).SetDenoiserSettings(identifier, denoiserSettings);
}

REBLUR_API reblur_cpu::Result REBLUR_CALL reblur_cpu::GetComputeDispatches(Instance& instance, const Identifier* identifiers, uint32_t identifiersNum, const DispatchDesc*& dispatchDescs, uint32_t& dispatchDescsNum)
{
    return ((InstanceImpl&)instance).GetComputeDispatches(identifiers, identifiersNum, dispatchDescs, dispatchDescsNum);
}

REBLUR_API void REBLUR_CALL reblur_cpu::DestroyInstance(Instance& instance)
{
    StdAllocator<uint8_t> memoryAllocator = ((InstanceImpl&)instance).GetStdAllocator();
    Deallocate(memoryAllocator, (InstanceImpl*)&instance);
}

REBLUR_API const char* REBLUR_CALL reblur_cpu::GetResourceTypeString(ResourceType resourceType)
{
    uint32_t i = (uint32_t)resourceType;

    return i < (uint32_t)ResourceType::MAX_NUM ? g_ReblurResourceTypeNames[i] : nullptr;
}

REBLUR_API const char* REBLUR_CALL reblur_cpu::GetDenoiserString(Denoiser denoiser)
{
    uint32_t i = (uint32_t)denoiser;

    return i < (uint32_t)Denoiser::MAX_NUM ? g_ReblurDenoiserNames[i] : nullptr;
}
