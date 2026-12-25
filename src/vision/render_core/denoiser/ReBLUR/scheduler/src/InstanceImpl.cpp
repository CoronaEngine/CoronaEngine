#include "CpuBindings.h"
#include "InstanceImpl.h"
#include "render_core/denoiser/filter_rotation.h"

#include <assert.h> // assert
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

constexpr std::array<reblur_cpu::Sampler, (size_t)reblur_cpu::Sampler::MAX_NUM> g_Samplers =
{
    reblur_cpu::Sampler::NEAREST_CLAMP,
    reblur_cpu::Sampler::LINEAR_CLAMP,
};

constexpr std::array<bool, (size_t)reblur_cpu::Format::MAX_NUM> g_IsIntegerFormat =
{
    false,        // R8_UNORM
    false,        // R8_SNORM
    true,         // R8_UINT
    false,        // R8_SINT
    false,        // RG8_UNORM
    false,        // RG8_SNORM
    true,         // RG8_UINT
    false,        // RG8_SINT
    false,        // RGBA8_UNORM
    false,        // RGBA8_SNORM
    true,         // RGBA8_UINT
    false,        // RGBA8_SINT
    false,        // RGBA8_SRGB
    false,        // R16_UNORM
    false,        // R16_SNORM
    true,         // R16_UINT
    false,        // R16_SINT
    false,        // R16_SFLOAT
    false,        // RG16_UNORM
    false,        // RG16_SNORM
    true,         // RG16_UINT
    false,        // RG16_SINT
    false,        // RG16_SFLOAT
    false,        // RGBA16_UNORM
    false,        // RGBA16_SNORM
    true,         // RGBA16_UINT
    false,        // RGBA16_SINT
    false,        // RGBA16_SFLOAT
    true,         // R32_UINT
    false,        // R32_SINT
    false,        // R32_SFLOAT
    true,         // RG32_UINT
    false,        // RG32_SINT
    false,        // RG32_SFLOAT
    true,         // RGB32_UINT
    false,        // RGB32_SINT
    false,        // RGB32_SFLOAT
    true,         // RGBA32_UINT
    false,        // RGBA32_SINT
    false,        // RGBA32_SFLOAT
    false,        // R10_G10_B10_A2_UNORM
    true,         // R10_G10_B10_A2_UINT
    false,        // R11_G11_B10_UFLOAT
    false,        // R9_G9_B9_E5_UFLOAT
};

#include "CpuResourceLayouts.h"

inline bool IsInList(reblur_cpu::Identifier identifier, const reblur_cpu::Identifier* identifiers, uint32_t identifiersNum)
{
    for (uint32_t i = 0; i < identifiersNum; i++)
    {
        if (identifiers[i] == identifier)
            return true;
    }

    return false;
}

reblur_cpu::Result reblur_cpu::InstanceImpl::Create(const InstanceCreationDesc& instanceCreationDesc)
{
    const LibraryDesc& libraryDesc = GetLibraryDesc();

    // Collect dispatches from all denoisers
    for (uint32_t i = 0; i < instanceCreationDesc.denoisersNum; i++)
    {
        const DenoiserDesc& denoiserDesc = instanceCreationDesc.denoisers[i];

        // Check that denoiser is supported
        uint32_t j = 0;
        for (; j < libraryDesc.supportedDenoisersNum; j++)
        {
            if (denoiserDesc.denoiser == libraryDesc.supportedDenoisers[j])
                break;
        }
        if (j == libraryDesc.supportedDenoisersNum)
            return Result::UNSUPPORTED;

        // Check that identifier is unique
        for (j = 0; j < instanceCreationDesc.denoisersNum; j++)
        {
            if (i != j && instanceCreationDesc.denoisers[j].identifier == denoiserDesc.identifier)
                return Result::NON_UNIQUE_IDENTIFIER;
        }

        // Append dispatches for the current denoiser
        m_PermanentPoolOffset = (uint16_t)m_PermanentPool.size();
        m_TransientPoolOffset = (uint16_t)m_TransientPool.size();

        m_IndexRemap.clear();

        DenoiserData denoiserData = {};
        denoiserData.desc = denoiserDesc;
        denoiserData.dispatchOffset = m_Dispatches.size();
        denoiserData.pingPongOffset = m_PingPongs.size();

        size_t resourceOffset = m_Resources.size();

        if (denoiserDesc.denoiser == Denoiser::REBLUR_DIFFUSE_SPECULAR)
            Add_ReblurDiffuseSpecular(denoiserData);
        else
            return Result::UNSUPPORTED;

        denoiserData.pingPongNum = m_PingPongs.size() - denoiserData.pingPongOffset;

        // Patch identifiers
        for (size_t dispatchIndex = denoiserData.dispatchOffset; dispatchIndex < m_Dispatches.size(); dispatchIndex++)
        {
            InternalDispatchDesc& internalDispatchDesc = m_Dispatches[dispatchIndex];
            internalDispatchDesc.identifier = denoiserDesc.identifier;
        }

        // Gather resources, which need to be cleared
        for (size_t resourceIndex = resourceOffset; resourceIndex < m_Resources.size(); resourceIndex++)
        {
            const ResourceDesc& resource = m_Resources[resourceIndex];

            // Loop through all resources and find all used as STORAGE (i.e. ignore read-only user provided inputs)
            if (resource.descriptorType != DescriptorType::STORAGE_TEXTURE)
                continue;

            // Skip "OUT_VALIDATION" resource because it can be not provided
            if (resource.type == ResourceType::OUT_VALIDATION)
                continue;

            // Keep only unique instances
            bool isFound = false;
            for (const ClearResource& temp : m_ClearResources)
            {
                if (temp.resource.descriptorType == resource.descriptorType &&
                    temp.resource.type == resource.type &&
                    temp.resource.indexInPool == resource.indexInPool)
                {
                    isFound = true;
                    break;
                }
            }

            if (!isFound)
            {
                // Is integer?
                bool isInteger = false;
                uint16_t downsampleFactor = 1;
                if (resource.type == ResourceType::PERMANENT_POOL || resource.type == ResourceType::TRANSIENT_POOL)
                {
                    TextureDesc& textureDesc = resource.type == ResourceType::PERMANENT_POOL ? m_PermanentPool[resource.indexInPool] : m_TransientPool[resource.indexInPool];
                    isInteger = g_IsIntegerFormat[(size_t)textureDesc.format];
                    downsampleFactor = textureDesc.downsampleFactor;
                }

                // Add PING resource
                m_ClearResources.push_back( {denoiserDesc.identifier, resource, downsampleFactor, isInteger} );

                // Add PONG resource
                for (uint32_t p = 0; p < denoiserData.pingPongNum; p++)
                {
                    const PingPong& pingPong = m_PingPongs[denoiserData.pingPongOffset + p];
                    if (pingPong.resourceIndex == (uint32_t)resourceIndex)
                    {
                        ResourceDesc resourcePong = {resource.descriptorType, resource.type, pingPong.indexInPoolToSwapWith};
                        m_ClearResources.push_back( {denoiserDesc.identifier, resourcePong, downsampleFactor, isInteger} );
                        break;
                    }
                }
            }
        }

        m_DenoiserData.push_back(denoiserData);
    }

    // Add "clear" dispatches
    m_DispatchClearIndex[0] = m_Dispatches.size();
    _PushPass("Clear (f)");
    {
        PushOutput(0);
        AddDispatchNoConstants( Clear_Float, Clear_Float, 1 );
    }

    m_DispatchClearIndex[1] = m_Dispatches.size();
    _PushPass("Clear (ui)");
    {
        PushOutput(0);
        AddDispatchNoConstants( Clear_Uint, Clear_Uint, 1 );
    }

    PrepareDesc();

    // IMPORTANT: since now all std::vectors become "locked" (no reallocations)

    return Result::SUCCESS;
}

namespace
{
    std::complex<float> SampleAxis(uint32_t index, float offset)
    {
        // ReBLUR interprets the high byte as signed before rounding to float.
        const auto fixed = std::bit_cast<int32_t>(vision::denoiser::phase_bits(index));
        return vision::denoiser::quarter_turn(std::ldexp(float(fixed), -24) + offset);
    }

    float4 BlurRotator(uint32_t index)
    {
        // Radical inverse in base two, restricted to a sixteen-frame cycle.
        float turns = 0.0f;
        for (uint32_t mask = 8; mask; mask >>= 1)
            turns = (turns + float((index & mask) != 0)) * 0.5f;

        const auto dither = std::polar(1.0f, turns * (2.0f * std::numbers::pi_v<float>));
        return vision::denoiser::rotation_columns(SampleAxis(index, 0.0f) * dither);
    }

    float4x4 LoadMatrix(const float (&columns)[16])
    {
        return std::bit_cast<float4x4>(columns);
    }

    float4x4 InvertRigid(const float4x4& view)
    {
        // For an orthonormal camera, the inverse origin is -R^T t.
        const auto rotation = ocarina::transpose(ocarina::make_float3x3(view));
        const auto origin = -(rotation * ocarina::float3(view[3].xyz()));
        return ocarina::make_float4x4(ocarina::make_float4(rotation[0], 0.0f),
                                      ocarina::make_float4(rotation[1], 0.0f),
                                      ocarina::make_float4(rotation[2], 0.0f),
                                      ocarina::make_float4(origin, 1.0f));
    }

    bool IsLeftHanded(const float4x4& projection)
    {
        // Reprojection reconstructs positive view depth. Perspective clip.w
        // determines forward Z even when the camera mirrors the raster X axis.
        if (projection[3].w == 0.0f)
            return projection[2].w > 0.0f;

        // Orthographic depth maps the origin near 0 for forward Z or 1 for reverse Z.
        const bool reversed = projection[3].z > 0.5f;
        return ((projection[2].z > 0.0f) != reversed) == (projection[0].x > 0.0f);
    }

    float4 Frustum(const float4x4& projection)
    {
        // Solve clip.xy = ndc.xy * clip.w at the top-left and bottom-right
        // corners. The filter multiplies orthographic coordinates by -1.
        const auto scale = ocarina::float2(projection[0].x, projection[1].y);
        if (projection[3].w == 1.0f)
        {
            const float2 shift = projection[3].xy();
            const float2 extent = 1.0f / ocarina::abs(scale);
            const float2 lo = (shift - 1.0f) * extent;
            const float2 hi = (shift + 1.0f) * extent;
            const bool flip = scale.y < 0.0f;
            return float4(hi.x, flip ? hi.y : lo.y, lo.x - hi.x,
                          flip ? lo.y - hi.y : hi.y - lo.y);
        }

        // Unit line normals keep the same FP32 rounding for narrow FOVs.
        const auto slope = [](float focal, float offset) {
            const auto n = ocarina::normalize(ocarina::float2(focal, offset));
            return n.y / n.x;
        };
        const float2 center = projection[2].xy();
        const auto w = projection[2].w;
        const float left = slope(scale.x, -w - center.x);
        const float top = slope(scale.y, w - center.y);
        return float4(left, top, slope(scale.x, w - center.x) - left,
                      slope(scale.y, -w - center.y) - top);
    }
}

reblur_cpu::Result reblur_cpu::InstanceImpl::SetCommonSettings(const CommonSettings& commonSettings)
{
    m_SplitScreenPrev = m_CommonSettings.splitScreen;

    memcpy(&m_CommonSettings, &commonSettings, sizeof(commonSettings));

    // Silently fix settings for known cases
    if (m_IsFirstUse)
    {
        m_CommonSettings.accumulationMode = AccumulationMode::CLEAR_AND_RESTART;
        m_IsFirstUse = false;
    }

    if (m_CommonSettings.accumulationMode != AccumulationMode::CONTINUE)
    {
        m_SplitScreenPrev = 0.0f;

        m_CommonSettings.resourceSizePrev[0] = m_CommonSettings.resourceSize[0];
        m_CommonSettings.resourceSizePrev[1] = m_CommonSettings.resourceSize[1];

        m_CommonSettings.rectSizePrev[0] = m_CommonSettings.rectSize[0];
        m_CommonSettings.rectSizePrev[1] = m_CommonSettings.rectSize[1];

        m_CommonSettings.cameraJitterPrev[0] = m_CommonSettings.cameraJitter[0];
        m_CommonSettings.cameraJitterPrev[1] = m_CommonSettings.cameraJitter[1];
    }

    // TODO: matrix verifications?
    bool isValid = m_CommonSettings.viewZScale > 0.0f;
    assert("'viewZScale' can't be <= 0" && isValid);

    isValid &= m_CommonSettings.resourceSize[0] != 0 && m_CommonSettings.resourceSize[1] != 0;
    assert("'resourceSize' can't be 0" && isValid);

    isValid &= m_CommonSettings.resourceSizePrev[0] != 0 && m_CommonSettings.resourceSizePrev[1] != 0;
    assert("'resourceSizePrev' can't be 0" && isValid);

    isValid &= m_CommonSettings.rectSize[0] != 0 && m_CommonSettings.rectSize[1] != 0;
    assert("'rectSize' can't be 0" && isValid);

    isValid &= m_CommonSettings.rectSizePrev[0] != 0 && m_CommonSettings.rectSizePrev[1] != 0;
    assert("'rectSizePrev' can't be 0" && isValid);

    isValid &= ((m_CommonSettings.motionVectorScale[0] != 0.0f && m_CommonSettings.motionVectorScale[1] != 0.0f) || m_CommonSettings.isMotionVectorInWorldSpace);
    assert("'mvScale.xy' can't be 0" && isValid);

    isValid &= m_CommonSettings.cameraJitter[0] >= -0.5f && m_CommonSettings.cameraJitter[0] <= 0.5f && m_CommonSettings.cameraJitter[1] >= -0.5f && m_CommonSettings.cameraJitter[1] <= 0.5f;
    assert("'cameraJitter' must be in range [-0.5; 0.5]" && isValid);

    isValid &= m_CommonSettings.cameraJitterPrev[0] >= -0.5f && m_CommonSettings.cameraJitterPrev[0] <= 0.5f && m_CommonSettings.cameraJitterPrev[1] >= -0.5f && m_CommonSettings.cameraJitterPrev[1] <= 0.5f;
    assert("'cameraJitterPrev' must be in range [-0.5; 0.5]" && isValid);

    isValid &= m_CommonSettings.denoisingRange > 0.0f;
    assert("'denoisingRange' must be >= 0" && isValid);

    isValid &= m_CommonSettings.disocclusionThreshold > 0.0f;
    assert("'disocclusionThreshold' must be > 0" && isValid);

    isValid &= m_CommonSettings.disocclusionThresholdAlternate > 0.0f;
    assert("'disocclusionThresholdAlternate' must be > 0" && isValid);

    isValid &= m_CommonSettings.strandMaterialID != 0.0f || GetLibraryDesc().normalEncoding == NormalEncoding::R10_G10_B10_A2_UNORM;
    assert("'strandMaterialID' can't be 0 if material ID is not supported by encoding" && isValid);

    isValid &= m_CommonSettings.cameraAttachedReflectionMaterialID != 0.0f || GetLibraryDesc().normalEncoding == NormalEncoding::R10_G10_B10_A2_UNORM;
    assert("'cameraAttachedReflectionMaterialID' can't be 0 if material ID is not supported by encoding" && isValid);

    const uint32_t frame = m_CommonSettings.frameIndex;
    m_RotatorPre = vision::denoiser::rotation_columns(SampleAxis(frame, 0.5f));
    m_Rotator = BlurRotator(frame * 2u);
    m_RotatorPost = BlurRotator(frame * 2u + 1u);

    m_ViewToClip = LoadMatrix(m_CommonSettings.viewToClipMatrix);
    auto viewToClipPrev = LoadMatrix(m_CommonSettings.viewToClipMatrixPrev);
    auto worldToView = LoadMatrix(m_CommonSettings.worldToViewMatrix);
    m_WorldToViewPrev = LoadMatrix(m_CommonSettings.worldToViewMatrixPrev);
    m_WorldPrevToWorld = LoadMatrix(m_CommonSettings.worldPrevToWorldMatrix);

    if (!IsLeftHanded(m_ViewToClip))
    {
        m_ViewToClip[2] = -m_ViewToClip[2];
        viewToClipPrev[2] = -viewToClipPrev[2];
        for (uint32_t i = 0; i < 4; ++i)
        {
            worldToView[i].z = -worldToView[i].z;
            m_WorldToViewPrev[i].z = -m_WorldToViewPrev[i].z;
        }
    }

    // Keep both views relative to the current camera to preserve precision.
    m_ViewToWorld = InvertRigid(worldToView);
    auto viewToWorldPrev = InvertRigid(m_WorldToViewPrev);
    m_CameraDelta = viewToWorldPrev[3] - m_ViewToWorld[3];
    m_ViewToWorld[3] = float4(0.0f, 0.0f, 0.0f, 1.0f);
    viewToWorldPrev[3] = ocarina::make_float4(m_CameraDelta.xyz(), 1.0f);
    m_WorldToViewPrev = InvertRigid(viewToWorldPrev);
    m_WorldToClip = m_ViewToClip * InvertRigid(m_ViewToWorld);
    m_WorldToClipPrev = viewToClipPrev * m_WorldToViewPrev;

    m_Frustum = Frustum(m_ViewToClip);
    m_FrustumPrev = Frustum(viewToClipPrev);
    m_ProjectY = std::abs(2.0f / m_Frustum.w);
    m_OrthoMode = m_ViewToClip[3].w == 1.0f ? -1.0f : 0.0f;
    m_ViewDirection = -m_ViewToWorld[2];
    m_ViewDirectionPrev = -viewToWorldPrev[2];

    m_Timer.UpdateElapsedTimeSinceLastSave();
    m_Timer.SaveCurrentTime();

    m_TimeDelta = m_CommonSettings.timeDeltaBetweenFrames > 0.0f ? m_CommonSettings.timeDeltaBetweenFrames : m_Timer.GetSmoothedElapsedTime();
    m_FrameRateScale = std::max(33.333f / m_TimeDelta, 1.0f);

    float dx = std::abs(m_CommonSettings.cameraJitter[0] - m_CommonSettings.cameraJitterPrev[0]);
    float dy = std::abs(m_CommonSettings.cameraJitter[1] - m_CommonSettings.cameraJitterPrev[1]);
    m_JitterDelta = std::max(dx, dy);

    float FPS = m_FrameRateScale * 30.0f;
    float nonLinearAccumSpeed = FPS * 0.25f / (1.0f + FPS * 0.25f);
    m_CheckerboardResolveAccumSpeed = nonLinearAccumSpeed + (0.5f - nonLinearAccumSpeed) * m_JitterDelta;

    return isValid ? Result::SUCCESS : Result::INVALID_ARGUMENT;
}

reblur_cpu::Result reblur_cpu::InstanceImpl::SetDenoiserSettings(Identifier identifier, const void* denoiserSettings)
{
    for (DenoiserData& denoiserData : m_DenoiserData)
    {
        if (denoiserData.desc.identifier == identifier)
        {
            memcpy(&denoiserData.settings, denoiserSettings, denoiserData.settingsSize);

            return Result::SUCCESS;
        }
    }

    return Result::INVALID_ARGUMENT;
}

reblur_cpu::Result reblur_cpu::InstanceImpl::GetComputeDispatches(const Identifier* identifiers, uint32_t identifiersNum, const DispatchDesc*& dispatchDescs, uint32_t& dispatchDescsNum)
{
    m_ConstantDataOffset = 0;
    m_ActiveDispatches.clear();

    // Trivial checks
    if (!identifiers || !identifiersNum)
    {
        dispatchDescs = nullptr;
        dispatchDescsNum = 0;

        return !identifiersNum ? Result::SUCCESS : Result::INVALID_ARGUMENT;
    }

    // Inject "clear" calls if needed
    if (m_CommonSettings.accumulationMode == AccumulationMode::CLEAR_AND_RESTART)
    {
        for (const ClearResource& clearResource : m_ClearResources)
        {
            // If current denoiser is in list
            if (!IsInList(clearResource.identifier, identifiers, identifiersNum))
                continue;

            // Add a clear dispatch
            const InternalDispatchDesc& internalDispatchDesc = m_Dispatches[ m_DispatchClearIndex[clearResource.isInteger ? 1 : 0] ];

            uint16_t w = DivideUp(m_CommonSettings.resourceSize[0], clearResource.downsampleFactor);
            uint16_t h = DivideUp(m_CommonSettings.resourceSize[1], clearResource.downsampleFactor);

            DispatchDesc dispatchDesc = {};
            dispatchDesc.name = internalDispatchDesc.name;
            dispatchDesc.identifier = clearResource.identifier;
            dispatchDesc.resources = &clearResource.resource;
            dispatchDesc.resourcesNum = 1;
            dispatchDesc.pipelineIndex = internalDispatchDesc.pipelineIndex;
            dispatchDesc.gridWidth = DivideUp(w, internalDispatchDesc.numThreads.width);
            dispatchDesc.gridHeight = DivideUp(h, internalDispatchDesc.numThreads.height);

            m_ActiveDispatches.push_back(dispatchDesc);
        }
    }

    // Collect dispatches for requested denoisers
    for (const DenoiserData& denoiserData : m_DenoiserData)
    {
        // If current denoiser is in list
        if (!IsInList(denoiserData.desc.identifier, identifiers, identifiersNum))
            continue;

        // Update denoiser and gather dispatches
        UpdatePingPong(denoiserData);

        Update_Reblur(denoiserData);
    }

    // Maximize CB reuse
    for (size_t i = 1; i < m_ActiveDispatches.size(); i++)
    {
        const DispatchDesc& dispatchDescPrev = m_ActiveDispatches[i - 1];
        DispatchDesc& dispatchDescCurr = m_ActiveDispatches[i];
        if (dispatchDescPrev.constantBufferDataSize == dispatchDescCurr.constantBufferDataSize)
        {
            if (!memcmp(dispatchDescPrev.constantBufferData, dispatchDescCurr.constantBufferData, dispatchDescCurr.constantBufferDataSize))
                dispatchDescCurr.constantBufferDataMatchesPreviousDispatch = true;
        }
    }

    // Output
    dispatchDescs = m_ActiveDispatches.data();
    dispatchDescsNum = (uint32_t)m_ActiveDispatches.size();

    return dispatchDescsNum ? Result::SUCCESS : Result::INVALID_ARGUMENT;
}

void reblur_cpu::InstanceImpl::AddComputeDispatchDesc
(
    NumThreads numThreads,
    uint16_t downsampleFactor,
    uint32_t constantBufferDataSize,
    uint32_t maxRepeatNum,
    const char* shaderFileName,
    const ComputeShaderDesc& dxbc,
    const ComputeShaderDesc& dxil,
    const ComputeShaderDesc& spirv
)
{
    // Pipeline (unique only)
    size_t pipelineIndex = 0;
    for (; pipelineIndex < m_Pipelines.size(); pipelineIndex++)
    {
        const PipelineDesc& pipeline = m_Pipelines[pipelineIndex];

        if (!strcmp(pipeline.shaderFileName, shaderFileName))
            break;
    }

    if (pipelineIndex == m_Pipelines.size())
    {
        PipelineDesc pipelineDesc = {};
        pipelineDesc.shaderFileName = shaderFileName;
        pipelineDesc.shaderEntryPointName = REBLUR_STRINGIFY(REBLUR_CS_MAIN);
        pipelineDesc.computeShaderDXBC = dxbc;
        pipelineDesc.computeShaderDXIL = dxil;
        pipelineDesc.computeShaderSPIRV = spirv;
        pipelineDesc.resourceRanges = (ResourceRangeDesc*)m_ResourceRanges.size();
        pipelineDesc.hasConstantData = constantBufferDataSize != 0;

        for (size_t r = 0; r < 2; r++)
        {
            ResourceRangeDesc descriptorRange = {};
            descriptorRange.descriptorType = r == 0 ? DescriptorType::TEXTURE : DescriptorType::STORAGE_TEXTURE;

            for (size_t i = m_ResourceOffset; i < m_Resources.size(); i++ )
            {
                const ResourceDesc& resource = m_Resources[i];
                if (descriptorRange.descriptorType == resource.descriptorType)
                    descriptorRange.descriptorsNum++;
            }

            if (descriptorRange.descriptorsNum != 0)
            {
                m_ResourceRanges.push_back(descriptorRange);
                pipelineDesc.resourceRangesNum++;
            }
        }

        m_Pipelines.push_back( pipelineDesc );
    }

    // Dispatch
    InternalDispatchDesc computeDispatchDesc = {};
    computeDispatchDesc.name = m_PassName;
    computeDispatchDesc.pipelineIndex = (uint16_t)pipelineIndex;
    computeDispatchDesc.downsampleFactor = downsampleFactor;
    computeDispatchDesc.maxRepeatsNum = (uint16_t)maxRepeatNum;
    computeDispatchDesc.constantBufferDataSize = constantBufferDataSize;
    computeDispatchDesc.resourcesNum = uint32_t(m_Resources.size() - m_ResourceOffset);
    computeDispatchDesc.resources = (ResourceDesc*)m_ResourceOffset;
    computeDispatchDesc.numThreads = numThreads;

    m_Dispatches.push_back(computeDispatchDesc);
}

void reblur_cpu::InstanceImpl::PrepareDesc()
{
    m_Desc = {};

    m_Desc.constantBufferRegisterIndex = REBLUR_CONSTANT_BUFFER_REGISTER_INDEX;
    m_Desc.constantBufferSpaceIndex = REBLUR_CONSTANT_BUFFER_SPACE_INDEX;

    m_Desc.samplers = g_Samplers.data();
    m_Desc.samplersNum = (uint32_t)g_Samplers.size();
    m_Desc.samplersSpaceIndex = REBLUR_SAMPLERS_SPACE_INDEX;
    m_Desc.samplersBaseRegisterIndex = 0;

    m_Desc.pipelines = m_Pipelines.data();
    m_Desc.pipelinesNum = (uint32_t)m_Pipelines.size();
    m_Desc.resourcesSpaceIndex = REBLUR_RESOURCES_SPACE_INDEX;

    m_Desc.permanentPool = m_PermanentPool.data();
    m_Desc.permanentPoolSize = (uint32_t)m_PermanentPool.size();

    m_Desc.transientPool = m_TransientPool.data();
    m_Desc.transientPoolSize = (uint32_t)m_TransientPool.size();

    const bool samplersAreInSeparateSet = REBLUR_SAMPLERS_SPACE_INDEX != REBLUR_CONSTANT_BUFFER_SPACE_INDEX && REBLUR_SAMPLERS_SPACE_INDEX != REBLUR_RESOURCES_SPACE_INDEX;
    if (samplersAreInSeparateSet)
        m_Desc.descriptorPoolDesc.samplersMaxNum += m_Desc.samplersNum;

    // Calculate descriptor heap (sets) requirements
    for (InternalDispatchDesc& dispatchDesc : m_Dispatches)
    {
        size_t textureOffset = (size_t)dispatchDesc.resources;
        dispatchDesc.resources = &m_Resources[textureOffset];

        for (uint32_t i = 0; i < dispatchDesc.resourcesNum; i++)
        {
            const ResourceDesc& resource = dispatchDesc.resources[i];
            if (resource.descriptorType == DescriptorType::TEXTURE)
                m_Desc.descriptorPoolDesc.texturesMaxNum += dispatchDesc.maxRepeatsNum;
            else if (resource.descriptorType == DescriptorType::STORAGE_TEXTURE)
                m_Desc.descriptorPoolDesc.storageTexturesMaxNum += dispatchDesc.maxRepeatsNum;
        }

        m_Desc.descriptorPoolDesc.setsMaxNum += dispatchDesc.maxRepeatsNum;

        if (!samplersAreInSeparateSet)
            m_Desc.descriptorPoolDesc.samplersMaxNum += dispatchDesc.maxRepeatsNum * m_Desc.samplersNum;

        if (dispatchDesc.constantBufferDataSize != 0)
        {
            m_Desc.descriptorPoolDesc.constantBuffersMaxNum += dispatchDesc.maxRepeatsNum;
            m_Desc.constantBufferMaxDataSize = std::max(dispatchDesc.constantBufferDataSize, m_Desc.constantBufferMaxDataSize);
        }
    }

    // For potential clears
    uint32_t clearNum = (uint32_t)m_ClearResources.size();
    m_Desc.descriptorPoolDesc.storageTexturesMaxNum += clearNum;
    m_Desc.descriptorPoolDesc.setsMaxNum += clearNum;

    if (!samplersAreInSeparateSet)
        m_Desc.descriptorPoolDesc.samplersMaxNum += clearNum * m_Desc.samplersNum;

    // Assign resources
    for (PipelineDesc& pipelineDesc : m_Pipelines)
    {
        size_t descriptorRangeffset = (size_t)pipelineDesc.resourceRanges;
        pipelineDesc.resourceRanges = &m_ResourceRanges[descriptorRangeffset];
    }

    // *= number of "spaces"
    uint32_t descriptorSetNum = 1;
    if (m_Desc.constantBufferSpaceIndex != m_Desc.samplersSpaceIndex)
        descriptorSetNum++;
    if (m_Desc.samplersSpaceIndex != m_Desc.resourcesSpaceIndex)
        descriptorSetNum++;

    m_Desc.descriptorPoolDesc.setsMaxNum *= descriptorSetNum;
}

void reblur_cpu::InstanceImpl::UpdatePingPong(const DenoiserData& denoiserData)
{
    for (uint32_t i = 0; i < denoiserData.pingPongNum; i++)
    {
        PingPong& pingPong = m_PingPongs[denoiserData.pingPongOffset + i];
        ResourceDesc& resource = m_Resources[pingPong.resourceIndex];

        std::swap(resource.indexInPool, pingPong.indexInPoolToSwapWith);
    }
}

void reblur_cpu::InstanceImpl::PushTexture(DescriptorType descriptorType, uint16_t localIndex, uint16_t indexToSwapWith)
{
    ResourceType resourceType = (ResourceType)localIndex;
    uint16_t globalIndex = 0;

    if (localIndex >= TRANSIENT_POOL_START)
    {
        resourceType = ResourceType::TRANSIENT_POOL;
        globalIndex = m_IndexRemap[localIndex - TRANSIENT_POOL_START];

        if (indexToSwapWith != uint16_t(-1))
        {
            assert(indexToSwapWith >= TRANSIENT_POOL_START && indexToSwapWith < PERMANENT_POOL_START);

            indexToSwapWith = m_IndexRemap[indexToSwapWith - TRANSIENT_POOL_START];
            m_PingPongs.push_back( {m_Resources.size(), indexToSwapWith} );
        }
    }
    else if (localIndex >= PERMANENT_POOL_START)
    {
        resourceType = ResourceType::PERMANENT_POOL;
        globalIndex = m_PermanentPoolOffset + localIndex - PERMANENT_POOL_START;

        if (indexToSwapWith != uint16_t(-1))
        {
            assert(indexToSwapWith >= PERMANENT_POOL_START);

            indexToSwapWith = m_PermanentPoolOffset + indexToSwapWith - PERMANENT_POOL_START;
            m_PingPongs.push_back( {m_Resources.size(), indexToSwapWith} );
        }
    }

    m_Resources.push_back( {descriptorType, resourceType, globalIndex} );
}

void reblur_cpu::InstanceImpl::AddTextureToTransientPool(const TextureDesc& textureDesc)
{
    // Try to find a replacement from previous denoisers
    for (uint16_t i = 0; i < m_TransientPoolOffset; i++)
    {
        // Format and dimensions must match
        const TextureDesc& t = m_TransientPool[i];
        if (t.format == textureDesc.format && t.downsampleFactor == textureDesc.downsampleFactor)
        {
            // The candidate must not be already in use in the current denoiser
            size_t j = 0;
            for (; j < m_IndexRemap.size(); j++)
            {
                if (m_IndexRemap[j] == i)
                    break;
            }

            // A replacement is found - reuse memory
            if (j == m_IndexRemap.size())
            {
                m_IndexRemap.push_back(i);

                return;
            }
        }
    }

    // A replacement is not found - add memory
    m_IndexRemap.push_back( (uint16_t)m_TransientPool.size() );
    m_TransientPool.push_back(textureDesc);
}

void* reblur_cpu::InstanceImpl::PushDispatch(const DenoiserData& denoiserData, uint32_t localIndex)
{
    size_t dispatchIndex = denoiserData.dispatchOffset + localIndex;
    const InternalDispatchDesc& internalDispatchDesc = m_Dispatches[dispatchIndex];

    // Copy data
    DispatchDesc dispatchDesc = {};
    dispatchDesc.name = internalDispatchDesc.name;
    dispatchDesc.identifier = internalDispatchDesc.identifier;
    dispatchDesc.resources = internalDispatchDesc.resources;
    dispatchDesc.resourcesNum = internalDispatchDesc.resourcesNum;
    dispatchDesc.pipelineIndex = internalDispatchDesc.pipelineIndex;

    // Update constant data
    if (m_ConstantDataOffset + internalDispatchDesc.constantBufferDataSize > CONSTANT_DATA_SIZE)
    {
        assert("Constant data doesn't fit into the prealocated array!" && false);
        dispatchDesc.constantBufferData = nullptr; // TODO: better crash
    }
    else
        dispatchDesc.constantBufferData = m_ConstantData + m_ConstantDataOffset;

    dispatchDesc.constantBufferDataSize = internalDispatchDesc.constantBufferDataSize;
    m_ConstantDataOffset += internalDispatchDesc.constantBufferDataSize;

    // Needed for "constantBufferDataMatchesPreviousDispatch"
    if (dispatchDesc.constantBufferData)
        memset((void*)dispatchDesc.constantBufferData, 0, dispatchDesc.constantBufferDataSize);

    // Update grid size
    uint16_t w = m_CommonSettings.rectSize[0];
    uint16_t h = m_CommonSettings.rectSize[1];
    uint16_t d = internalDispatchDesc.downsampleFactor;

    if (d == USE_MAX_DIMS)
    {
        w = std::max(w, m_CommonSettings.rectSizePrev[0]);
        h = std::max(h, m_CommonSettings.rectSizePrev[1]);
        d = 1;
    }
    else if (d == IGNORE_RS)
    {
        w = m_CommonSettings.resourceSize[0];
        h = m_CommonSettings.resourceSize[1];
        d = 1;
    }

    w = DivideUp(w, d);
    h = DivideUp(h, d);

    dispatchDesc.gridWidth = DivideUp(w, internalDispatchDesc.numThreads.width);
    dispatchDesc.gridHeight = DivideUp(h, internalDispatchDesc.numThreads.height);

    // Store
    m_ActiveDispatches.push_back(dispatchDesc);

    return (void*)dispatchDesc.constantBufferData;
}
