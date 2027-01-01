#include "reblur_dispatch.h"
#include "reblur_params.h"
#include "dsl/compiler/parallel_compile.h"
#include "math/half.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <vector>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace vision::reblur {
namespace {
unsigned compile_workers() {
    if (const char *value = std::getenv("CORONA_KERNEL_COMPILE_WORKERS")) {
        unsigned count{};
        const auto end = value + std::strlen(value);
        const auto parsed = std::from_chars(value, end, count);
        if (parsed.ec == std::errc{} && parsed.ptr == end && count > 0)
            return std::min(count, 8u);
    }
    return 4;
}

void require_edsl(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(std::string("ReBLUR: ") + message);
}
void check_edsl(reblur_cpu::Result result, const char *operation) {
    require_edsl(result == reblur_cpu::Result::SUCCESS, operation);
}
reblur_cpu::ReblurSettings method_settings(const Settings &settings) {
    reblur_cpu::ReblurSettings result{};
    result.maxAccumulatedFrameNum = static_cast<uint>(std::clamp(settings.max_history, 0.f, 63.f));
    result.maxFastAccumulatedFrameNum = static_cast<uint>(std::clamp(settings.fast_history, 0.f, 63.f));
    result.responsiveAccumulationRoughnessThreshold = settings.responsive_roughness;
    result.maxStabilizedFrameNum = settings.stabilization <= 0.f ? 0u :
        static_cast<uint>(std::clamp(std::round(settings.stabilization / std::max(1.f - settings.stabilization, 1e-6f)), 0.f, 63.f));
    result.historyFixFrameNum = static_cast<uint>(std::clamp(settings.history_fix_frames, 0.f, 3.f));
    result.historyFixBasePixelStride = static_cast<uint>(std::max(settings.history_fix_stride, 1.f));
    result.diffusePrepassBlurRadius = settings.diffuse_prepass; result.specularPrepassBlurRadius = settings.specular_prepass;
    result.minBlurRadius = settings.min_radius; result.maxBlurRadius = settings.max_radius;
    result.lobeAngleFraction = settings.lobe_fraction; result.roughnessFraction = settings.roughness_fraction;
    result.planeDistanceSensitivity = settings.plane_sensitivity; result.minHitDistanceWeight = settings.min_hit_weight;
    result.antilagSettings.luminanceSigmaScale = settings.antilag_sigma;
    result.antilagSettings.luminanceSensitivity = settings.antilag_sensitivity;
    result.enableAntiFirefly = settings.anti_firefly != 0u;
    result.hitDistanceReconstructionMode = static_cast<reblur_cpu::HitDistanceReconstructionMode>(settings.reconstruction);
    result.enablePerformanceMode = false; result.checkerboardMode = reblur_cpu::CheckerboardMode::OFF;
    return result;
}
uint storage_bytes(reblur_cpu::Format format) {
    switch (format) {
        case reblur_cpu::Format::R8_UNORM: return 1u;
        case reblur_cpu::Format::RG8_UNORM: case reblur_cpu::Format::R16_SFLOAT: case reblur_cpu::Format::R16_UINT: return 2u;
        case reblur_cpu::Format::R32_SFLOAT: case reblur_cpu::Format::R32_UINT: case reblur_cpu::Format::R10_G10_B10_A2_UNORM: return 4u;
        case reblur_cpu::Format::RGBA16_SFLOAT: return 8u;
        default: throw std::runtime_error("ReBLUR: unsupported pool format");
    }
}
struct Storage {
    GpuTexture2D texture;
    uint2 size{};
    reblur_cpu::Format format{};
    [[nodiscard]] edsl::ImageDesc descriptor() const { return {texture, size}; }
};
struct PackedGeometry {
    Storage motion, normal, view_z, disocclusion;
};
struct Resources {
    reblur_cpu::Instance *instance{};
    uint2 size{};
    uint layer_count{};
    std::array<uint, 4> frames{UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
    float plane1_pack_range{};
    std::vector<Storage> permanent, transient;
    PackedGeometry geometry, secondary;
    float primary_pack_range{};
    bool paired_direct{};
    Storage input_d, input_s, output_d, output_s;
    bool shared_io{};
    std::array<Storage, 2> deferred_d, deferred_s;
    Storage ta_probe, ts_probe, hf_probe, hrd_probe, prepass_probe;
    std::vector<std::byte> zeros;
    ~Resources() { if (instance) reblur_cpu::DestroyInstance(*instance); }
};
}

struct ReblurDispatcher::Impl {
    // The compiled pass and the scheduler must agree on whether motion can be modified.
    static constexpr bool has_base_color_metalness = false;
    const bool preserve_inputs = !has_base_color_metalness && !std::getenv("REBLUR_EDSL_EDGE_PROBE");
    Device &device;
    const bool compact_guide_cache;
    // Probes change generated kernels and their bindings. Always rebuild diagnostic variants.
    static bool diagnostic_mode() noexcept {
        return std::getenv("REBLUR_GUIDE_BLOCK") || std::getenv("REBLUR_EDSL_SNAPSHOT_DIR") || std::getenv("REBLUR_SNAPSHOT_FRAME") ||
               std::getenv("REBLUR_EDSL_HRD_PROBE") || std::getenv("REBLUR_EDSL_PREPASS_PROBE") ||
               std::getenv("REBLUR_EDSL_HF_PROBE") || std::getenv("REBLUR_EDSL_TA_PROBE") ||
               std::getenv("REBLUR_EDSL_TA_BLEND_PROBE") || std::getenv("REBLUR_EDSL_TA_EDGE_PROBE") ||
               std::getenv("REBLUR_EDSL_XVIRTUAL_PROBE") || std::getenv("REBLUR_EDSL_EDGE_PROBE");
    }
    const bool diagnostic = diagnostic_mode();
    edsl::PassShader pack, unpack, classify, reconstruct3, reconstruct5, stabilization;
    struct CompileBatch {
        Device &device;
        std::vector<std::function<void()>> jobs;

        template<class S>
        void enqueue(S &destination, edsl::KernelJob<S> job) {
            jobs.emplace_back([this, &destination, job = std::move(job)] {
                destination = device.compile(job.kernel, job.name, job.options);
            });
        }
        void run() { ocarina::compile_independent_kernels(jobs, compile_workers()); }
    };
    // Native Pack encodes material 0 in every normal, including invalid pixels.
    // External packed replay may carry arbitrary material IDs.
    struct MaterialPasses {
        edsl::PassShader prepass, temporal, history_fix, blur, post, post_no_ts;
        void enqueue(CompileBatch &batch, bool uniform_material) {
            // Start the expensive passes first to reduce idle time at the end.
            batch.enqueue(history_fix, edsl::make_history_fix(uniform_material));
            batch.enqueue(temporal, edsl::make_temporal(uniform_material));
            batch.enqueue(post, edsl::make_blur(true, true, uniform_material));
            batch.enqueue(post_no_ts, edsl::make_blur(true, false, uniform_material));
            batch.enqueue(blur, edsl::make_blur(false, true, uniform_material));
            batch.enqueue(prepass, edsl::make_prepass(uniform_material));
        }
    } native_passes, replay_passes;
    edsl::ComposingUnpackShader unpack_compose;
    edsl::RestirUnpackShader unpack_restir;
    edsl::BatchedUnpackShader unpack_batch;
    std::shared_ptr<Resources> resources;
    std::array<std::shared_ptr<Resources>, 3> replay_resources;
    edsl::PassShader replay_begin, replay_end;
    bool replay_boundaries_ready{};
    std::filesystem::path snapshot_directory;
    bool snapshot_frame_enabled{};
    uint32_t snapshot_frame{};
    bool ta_probe_enabled{}, ts_probe_enabled{}, hf_probe_enabled{}, hrd_probe_enabled{}, prepass_probe_enabled{};
    bool prepass_probe_runtime{};
    uint2 prepass_probe_pixel{1235u, 529u};
    std::array<ocarina::half, 24u * 4u> prepass_probe_initial{};
    explicit Impl(Device &d, bool compact_guide)
        : device(d), compact_guide_cache(compact_guide) {
        if (const char *value = std::getenv("REBLUR_SNAPSHOT_FRAME")) {
            const char *end = value + std::strlen(value);
            const auto parsed = std::from_chars(value, end, snapshot_frame);
            if (value == end || parsed.ec != std::errc{} || parsed.ptr != end)
                throw std::invalid_argument("REBLUR_SNAPSHOT_FRAME must be an unsigned decimal uint32");
            snapshot_frame_enabled = true;
        }
        if (const char *value = std::getenv("REBLUR_EDSL_HRD_PROBE")) hrd_probe_enabled = std::strcmp(value, "1") == 0;
        if (const char *value = std::getenv("REBLUR_EDSL_PREPASS_PROBE")) {
            prepass_probe_runtime = std::strcmp(value, "4") == 0;
            prepass_probe_enabled = std::strcmp(value, "1") == 0 || std::strcmp(value, "2") == 0 ||
                std::strcmp(value, "3") == 0 || prepass_probe_runtime;
        }
        if (prepass_probe_runtime) {
            if (const char *value = std::getenv("REBLUR_PREPASS_PROBE_PIXEL")) {
                const std::string_view pixel{value};
                const auto comma = pixel.find(',');
                auto parse = [](std::string_view text, uint &coordinate) {
                    const auto result = std::from_chars(text.data(), text.data() + text.size(), coordinate);
                    return !text.empty() && result.ec == std::errc{} && result.ptr == text.data() + text.size() && coordinate <= 2048u;
                };
                if (comma == pixel.npos || !parse(pixel.substr(0u, comma), prepass_probe_pixel.x) ||
                    !parse(pixel.substr(comma + 1u), prepass_probe_pixel.y))
                    throw std::invalid_argument("REBLUR_PREPASS_PROBE_PIXEL must be x,y unsigned decimals in [0,2048]");
            }
            prepass_probe_initial[23u * 4u] = ocarina::half(prepass_probe_pixel.x);
            prepass_probe_initial[23u * 4u + 1u] = ocarina::half(prepass_probe_pixel.y);
        }
        if (const char *value = std::getenv("REBLUR_EDSL_HF_PROBE")) hf_probe_enabled = std::strcmp(value, "1") == 0;
        if (const char *value = std::getenv("REBLUR_EDSL_TA_PROBE")) ta_probe_enabled = std::strcmp(value, "1") == 0;
        if (const char *value = std::getenv("REBLUR_EDSL_EDGE_PROBE"))
            ts_probe_enabled = std::strcmp(value, "2") == 0 || std::strcmp(value, "3") == 0 ||
                std::strcmp(value, "4") == 0 || std::strcmp(value, "5") == 0 || std::strcmp(value, "6") == 0;
        if (const char *path = std::getenv("REBLUR_EDSL_SNAPSHOT_DIR"); path && *path) {
            require_edsl(!std::getenv("REBLUR_GPU_PROFILE"), "snapshots and performance profiling cannot run together");
            snapshot_directory = path; std::filesystem::create_directories(snapshot_directory);
        }
        const auto &library = reblur_cpu::GetLibraryDesc();
        require_edsl(library.versionMajor == 4u && library.versionMinor == 14u && library.versionBuild == 3u &&
            library.normalEncoding == reblur_cpu::NormalEncoding::R10_G10_B10_A2_UNORM && library.roughnessEncoding == reblur_cpu::RoughnessEncoding::LINEAR,
            "incompatible REBLUR CPU scheduler");
        CompileBatch batch{device, {}};
        native_passes.enqueue(batch, true);
        batch.enqueue(reconstruct5, edsl::make_reconstruction(true));
        batch.enqueue(stabilization, edsl::make_stabilization(has_base_color_metalness));
        batch.enqueue(pack, edsl::make_pack());
        batch.enqueue(reconstruct3, edsl::make_reconstruction(false));
        batch.enqueue(unpack, edsl::make_unpack(compact_guide));
        if (compact_guide) {
            batch.enqueue(unpack_compose, edsl::make_unpack_and_compose(true));
            batch.enqueue(unpack_restir, edsl::make_unpack_restir());
            batch.enqueue(unpack_batch, edsl::make_unpack_batch());
        }
        batch.enqueue(classify, edsl::make_classify());
        batch.run();
    }
    Storage allocate(uint2 size, reblur_cpu::Format format) {
        PixelStorage storage;
        switch (format) {
            case reblur_cpu::Format::R8_UNORM: storage=PixelStorage::UNORM1; break;
            case reblur_cpu::Format::RG8_UNORM: storage=PixelStorage::UNORM2; break;
            case reblur_cpu::Format::R16_SFLOAT: storage=PixelStorage::HALF1; break;
            case reblur_cpu::Format::R16_UINT: storage=PixelStorage::USHORT1; break;
            case reblur_cpu::Format::R32_SFLOAT: storage=PixelStorage::FLOAT1; break;
            case reblur_cpu::Format::R32_UINT: storage=PixelStorage::UINT1; break;
            case reblur_cpu::Format::RGBA16_SFLOAT: storage=PixelStorage::HALF4; break;
            case reblur_cpu::Format::R10_G10_B10_A2_UNORM: storage=PixelStorage::RGB10A2; break;
            default: throw std::runtime_error("ReBLUR: unsupported image format");
        }
        return {device.create_texture2d(size,storage,"REBLUR EDSL resource"),size,format};
    }
    std::string snapshot_prefix(uint frame, uint layer, uint pass) const {
        return "f" + std::to_string(frame) + "_l" + std::to_string(layer) + "_p" + std::to_string(pass);
    }
    void snapshot(CommandBatch &commands, const Storage &storage, uint frame, uint layer, uint pass, uint slot,
                  std::string_view shader_name) {
        if (snapshot_directory.empty() || (snapshot_frame_enabled && frame != snapshot_frame)) return;
        const std::string name = snapshot_prefix(frame, layer, pass) + "_u" + std::to_string(slot) + ".bin";
        const auto path = snapshot_directory / name;
        const size_t logical_bytes = size_t(storage.size.x) * storage.size.y * storage_bytes(storage.format);
        auto bytes = std::make_shared<std::vector<std::byte>>(logical_bytes);
        commands << storage.texture.download(bytes->data()) << synchronize();
        commands << [bytes, path, logical_bytes] {
            std::ofstream file(path, std::ios::binary); file.write(reinterpret_cast<const char *>(bytes->data()), logical_bytes);
            require_edsl(bool(file), "snapshot write failed");
        };
        std::ofstream meta(snapshot_directory / "metadata.jsonl", std::ios::app);
        meta << "{\"path\":\"" << name << "\",\"frame\":" << frame << ",\"layer\":" << layer
             << ",\"pass\":" << pass << ",\"slot\":" << slot << ",\"shader\":\"" << shader_name
             << "\",\"formatValue\":" << uint(storage.format) << ",\"width\":" << storage.size.x
             << ",\"height\":" << storage.size.y << ",\"rowBytes\":" << storage.size.x * storage_bytes(storage.format);
        if (prepass_probe_runtime && slot == 3u && storage.size.x == 24u && storage.size.y == 1u &&
            shader_name == "REBLUR_DiffuseSpecular_PrePass.cs")
            meta << ",\"prepassProbeMode\":\"runtime-early17\",\"probePixel\":[" << prepass_probe_pixel.x
                 << ',' << prepass_probe_pixel.y << "],\"probeCoordinateSlot\":23,\"probeMarkerSlot\":22";
        meta << "}\n";
    }
    PackedGeometry allocate_geometry(uint2 size) {
        return {allocate(size, reblur_cpu::Format::RGBA16_SFLOAT),
                allocate(size, reblur_cpu::Format::R10_G10_B10_A2_UNORM),
                allocate(size, reblur_cpu::Format::R32_SFLOAT),
                allocate(size, reblur_cpu::Format::R8_UNORM)};
    }
    std::shared_ptr<Resources> allocate_resources(uint2 size, uint layer_count, bool shared_io = false) {
        auto r = std::make_shared<Resources>(); r->size = size;
        r->zeros.resize(size_t(size.x)*size.y*8u);
        r->layer_count = layer_count;
        std::array<reblur_cpu::DenoiserDesc, 4> denoisers{};
        for (uint i = 0; i < layer_count; ++i)
            denoisers[i] = {i, reblur_cpu::Denoiser::REBLUR_DIFFUSE_SPECULAR};
        reblur_cpu::InstanceCreationDesc creation{};
        creation.denoisers = denoisers.data();
        creation.denoisersNum = layer_count;
        check_edsl(reblur_cpu::CreateInstance(creation, r->instance), "CreateInstance");
        const auto &desc = reblur_cpu::GetInstanceDesc(*r->instance);
        auto pool = [&](const reblur_cpu::TextureDesc *textures, uint count, std::vector<Storage> &result) {
            for (uint i = 0u; i != count; ++i) {
                uint factor = std::max(uint(textures[i].downsampleFactor), 1u);
                result.push_back(allocate(make_uint2((size.x + factor - 1u) / factor, (size.y + factor - 1u) / factor), textures[i].format));
            }
        };
        pool(desc.permanentPool, desc.permanentPoolSize, r->permanent);
        pool(desc.transientPool, desc.transientPoolSize, r->transient);
        r->geometry = allocate_geometry(size);
        r->input_d = allocate(size, reblur_cpu::Format::RGBA16_SFLOAT); r->input_s = allocate(size, reblur_cpu::Format::RGBA16_SFLOAT);
        r->shared_io = shared_io;
        if (!shared_io) {
            r->output_d = allocate(size, reblur_cpu::Format::RGBA16_SFLOAT);
            r->output_s = allocate(size, reblur_cpu::Format::RGBA16_SFLOAT);
        }
        if (hrd_probe_enabled) {
            r->hrd_probe = allocate(make_uint2(4u, 1u), reblur_cpu::Format::RGBA16_SFLOAT);
            r->zeros.resize(std::max(r->zeros.size(), size_t(4u * 8u)));
        }
        if (ta_probe_enabled) {
            r->ta_probe = allocate(make_uint2(63u, 1u), reblur_cpu::Format::RGBA16_SFLOAT);
            r->zeros.resize(std::max(r->zeros.size(), size_t(63u * 8u)));
        }
        if (ts_probe_enabled) {
            r->ts_probe = allocate(make_uint2(4u, 1u), reblur_cpu::Format::RGBA16_SFLOAT);
            r->zeros.resize(std::max(r->zeros.size(), size_t(4u * 8u)));
        }
        if (hf_probe_enabled) {
            r->hf_probe = allocate(make_uint2(80u, 1u), reblur_cpu::Format::RGBA16_SFLOAT);
            r->zeros.resize(std::max(r->zeros.size(), size_t(80u * 8u)));
        }
        if (prepass_probe_enabled) {
            r->prepass_probe = allocate(make_uint2(24u, 1u), reblur_cpu::Format::RGBA16_SFLOAT);
            r->zeros.resize(std::max(r->zeros.size(), size_t(24u * 8u)));
        }
        return r;
    }
    Resources &prepare(uint2 size, bool shared_io, uint layer_count) {
        if (!resources || resources->size.x != size.x || resources->size.y != size.y || resources->shared_io != shared_io ||
            resources->layer_count != layer_count)
            resources = allocate_resources(size, layer_count, shared_io);
        return *resources;
    }
    std::shared_ptr<Resources> prepare_replay(uint2 size, uint layer) {
        require_edsl(layer < replay_resources.size() && size.x && size.y &&
            size.x <= UINT16_MAX && size.y <= UINT16_MAX, "invalid replay plane/resolution");
        auto &r = replay_resources[layer];
        if (!r || r->size.x != size.x || r->size.y != size.y) r = allocate_resources(size, 1u);
        return r;
    }
    static Storage &resolve(Resources &r, const reblur_cpu::ResourceDesc &resource, uint deferred_layer = 2u) {
        switch (resource.type) {
            case reblur_cpu::ResourceType::IN_MV: return r.geometry.motion;
            case reblur_cpu::ResourceType::IN_NORMAL_ROUGHNESS: return r.geometry.normal;
            case reblur_cpu::ResourceType::IN_VIEWZ: return r.geometry.view_z;
            case reblur_cpu::ResourceType::IN_DISOCCLUSION_THRESHOLD_MIX: return r.geometry.disocclusion;
            case reblur_cpu::ResourceType::IN_DIFF_RADIANCE_HITDIST: return r.input_d;
            case reblur_cpu::ResourceType::IN_SPEC_RADIANCE_HITDIST: return r.input_s;
            case reblur_cpu::ResourceType::OUT_DIFF_RADIANCE_HITDIST: return r.shared_io ? r.input_d : deferred_layer < 2u ? r.deferred_d[deferred_layer] : r.output_d;
            case reblur_cpu::ResourceType::OUT_SPEC_RADIANCE_HITDIST: return r.shared_io ? r.input_s : deferred_layer < 2u ? r.deferred_s[deferred_layer] : r.output_s;
            case reblur_cpu::ResourceType::PERMANENT_POOL: return r.permanent.at(resource.indexInPool);
            case reblur_cpu::ResourceType::TRANSIENT_POOL: return r.transient.at(resource.indexInPool);
            default: throw std::runtime_error("ReBLUR: unexpected optional resource");
        }
    }
    edsl::PassShader &shader(std::string_view file, MaterialPasses &passes) {
        if (file.find("ClassifyTiles") != file.npos) return classify;
        if (file.find("HitDistReconstruction") != file.npos) return file.find("5x5") != file.npos ? reconstruct5 : reconstruct3;
        if (file.find("PrePass") != file.npos) return passes.prepass;
        if (file.find("TemporalAccumulation") != file.npos) return passes.temporal;
        if (file.find("HistoryFix") != file.npos) return passes.history_fix;
        if (file.find("PostBlur") != file.npos) return file.find("NoTemporalStabilization") != file.npos ? passes.post_no_ts : passes.post;
        if (file.find("Blur") != file.npos) return passes.blur;
        if (file.find("TemporalStabilization") != file.npos) return stabilization;
        throw std::runtime_error("ReBLUR: unsupported scheduled pass: " + std::string(file));
    }
    CommandBatch upload_replay_inputs(uint2 size, uint layer, std::shared_ptr<const PackedReblurInputs> inputs) {
        require_edsl(bool(inputs), "missing replay input owner");
        auto r = prepare_replay(size, layer);
        Storage *textures[]{&r->geometry.motion, &r->geometry.normal, &r->geometry.view_z, &r->input_d, &r->input_s, &r->geometry.disocclusion};
        CommandBatch commands;
        for (uint slot = 0u; slot != inputs->size(); ++slot) {
            const auto &image = *textures[slot];
            require_edsl((*inputs)[slot].size() == size_t(size.x) * size.y * storage_bytes(image.format),
                "packed replay input byte size mismatch");
            commands << image.texture.upload((*inputs)[slot].data());
        }
        commands << [r, inputs = std::move(inputs)] { (void)r; (void)inputs; };
        return commands;
    }
    CommandBatch replay_dispatch(uint2 size, uint layer, const reblur_cpu::CommonSettings &common,
                                 const reblur_cpu::ReblurSettings &method) {
        auto r = prepare_replay(size, layer);
        require_edsl(common.resourceSize[0] == size.x && common.resourceSize[1] == size.y,
            "captured replay dimensions disagree with common settings");
        require_edsl(method.checkerboardMode == reblur_cpu::CheckerboardMode::OFF && !method.enablePerformanceMode,
            "packed replay requires full-resolution quality REBLUR");
        // Pass the captured complete records straight to the same ReBLUR CPU
        // scheduler. Do not project them through Corona's smaller Settings.
        check_edsl(reblur_cpu::SetDenoiserSettings(*r->instance, 0u, &method), "replay SetDenoiserSettings");
        check_edsl(reblur_cpu::SetCommonSettings(*r->instance, common), "replay SetCommonSettings");
        const reblur_cpu::Identifier identifier = 0u;
        const reblur_cpu::DispatchDesc *dispatches{}; uint count{};
        check_edsl(reblur_cpu::GetComputeDispatches(*r->instance, &identifier, 1u, dispatches, count), "replay GetComputeDispatches");
        if (!replay_boundaries_ready) {
            Kernel begin_boundary = [](Var<edsl::Dispatch>) { ocarina::configure_block(16u, 8u); };
            Kernel end_boundary = [](Var<edsl::Dispatch>) { ocarina::configure_block(16u, 8u); };
            // Existing profiler recognizes these two names. In packed replay
            // they are empty boundary dispatches, never format conversions.
            replay_begin = device.compile(begin_boundary, "REBLUR-EDSL-Pack");
            replay_end = device.compile(end_boundary, "REBLUR-EDSL-Unpack");
            CompileBatch batch{device, {}};
            replay_passes.enqueue(batch, false);
            batch.run();
            replay_boundaries_ready = true;
        }
        edsl::Dispatch parameters{}; parameters.external.size = size;
        parameters.external.frame = common.frameIndex;
        parameters.temporal_stabilization = method.maxStabilizedFrameNum != 0u;
        parameters.reconstruction_5x5 = method.hitDistanceReconstructionMode == reblur_cpu::HitDistanceReconstructionMode::AREA_5X5;
        CommandBatch commands;
        const Storage *packed[]{&r->input_d, &r->input_s, &r->geometry.normal, &r->geometry.view_z, &r->geometry.motion, &r->geometry.disocclusion};
        for (uint slot = 0u; slot != 6u; ++slot)
            snapshot(commands, *packed[slot], common.frameIndex, layer, 0u, slot, "Pack");
        commands << replay_begin(parameters).dispatch(size);
        const auto &instance = reblur_cpu::GetInstanceDesc(*r->instance);
        uint ordinal = 0u;
        for (uint i = 0u; i != count; ++i) {
            const auto &dispatch = dispatches[i];
            const auto &pipeline = instance.pipelines[dispatch.pipelineIndex];
            const std::string_view file(pipeline.shaderFileName);
            if (file.find("Clear") != file.npos) {
                for (uint slot = 0u; slot != dispatch.resourcesNum; ++slot) {
                    require_edsl(dispatch.resources[slot].descriptorType == reblur_cpu::DescriptorType::STORAGE_TEXTURE,
                        "replay clear bound a read-only resource");
                    commands << resolve(*r, dispatch.resources[slot]).texture.upload(r->zeros.data());
                }
                continue;
            }
            require_edsl(dispatch.constantBufferDataSize == sizeof(edsl::SharedConstants), "replay shared constant layout mismatch");
            std::memcpy(&parameters.constants, dispatch.constantBufferData, sizeof(parameters.constants));
            uint resource = 0u;
            for (uint range_index = 0u; range_index != pipeline.resourceRangesNum; ++range_index) {
                const auto &range = pipeline.resourceRanges[range_index];
                for (uint offset = 0u; offset != range.descriptorsNum; ++offset) {
                    require_edsl(resource < dispatch.resourcesNum, "replay resource range overflow");
                    auto image = resolve(*r, dispatch.resources[resource++]).descriptor();
                    const auto slot = range.baseRegisterIndex + offset;
                    if (range.descriptorType == reblur_cpu::DescriptorType::TEXTURE) {
                        require_edsl(slot < parameters.inputs.size(), "replay input slot overflow"); parameters.inputs[slot] = image;
                    } else {
                        require_edsl(slot < parameters.outputs.size(), "replay output slot overflow"); parameters.outputs[slot] = image;
                    }
                }
            }
            require_edsl(resource == dispatch.resourcesNum, "replay resource range mismatch");
            const uint block_y = file.find("ClassifyTiles") != file.npos ? 4u : 16u;
            const bool capture_hrd = hrd_probe_enabled && file == "REBLUR_DiffuseSpecular_HitDistReconstruction_5x5.cs";
            const bool capture_ts = ts_probe_enabled && file == "REBLUR_DiffuseSpecular_TemporalStabilization.cs";
            const bool capture_prepass = prepass_probe_enabled && file == "REBLUR_DiffuseSpecular_PrePass.cs";
            if (capture_hrd) {
                commands << r->hrd_probe.texture.upload(r->zeros.data());
                parameters.outputs.t2 = r->hrd_probe.descriptor();
            }
            if (capture_ts) {
                commands << r->ts_probe.texture.upload(r->zeros.data());
                parameters.outputs.t6 = r->ts_probe.descriptor();
            }
            if (capture_prepass) {
                // Texture2DUpload emits transfer-write -> shader-read/write
                // visibility in the Vulkan command visitor before returning.
                commands << r->prepass_probe.texture.upload(prepass_probe_runtime
                    ? static_cast<const void *>(prepass_probe_initial.data()) : static_cast<const void *>(r->zeros.data()));
                parameters.outputs.t3 = r->prepass_probe.descriptor();
            }
            commands << shader(file, replay_passes)(parameters).dispatch(make_uint2(dispatch.gridWidth * 8u, dispatch.gridHeight * block_y));
            ++ordinal;
            if (!snapshot_directory.empty() && (!snapshot_frame_enabled || common.frameIndex == snapshot_frame)) {
                std::ofstream constants(snapshot_directory / (snapshot_prefix(common.frameIndex, layer, ordinal) + ".constants.bin"), std::ios::binary);
                constants.write(reinterpret_cast<const char *>(dispatch.constantBufferData), dispatch.constantBufferDataSize);
                require_edsl(bool(constants), "replay snapshot constants write failed");
                for (uint range_index = 0u, resource_index = 0u; range_index != pipeline.resourceRangesNum; ++range_index) {
                    const auto &range = pipeline.resourceRanges[range_index];
                    for (uint offset = 0u; offset != range.descriptorsNum; ++offset, ++resource_index) {
                        if (range.descriptorType == reblur_cpu::DescriptorType::STORAGE_TEXTURE)
                            snapshot(commands, resolve(*r, dispatch.resources[resource_index]), common.frameIndex,
                                layer, ordinal, range.baseRegisterIndex + offset, file);
                    }
                }
            }
            if (capture_hrd) snapshot(commands, r->hrd_probe, common.frameIndex, layer, ordinal, 2u, file);
            if (capture_ts) snapshot(commands, r->ts_probe, common.frameIndex, layer, ordinal, 6u, file);
            if (capture_prepass) snapshot(commands, r->prepass_probe, common.frameIndex, layer, ordinal, 3u, file);
        }
        commands << replay_end(parameters).dispatch(size);
        commands << ocarina::retain_until_complete(r);
        return commands;
    }
    CommandBatch readback_replay_outputs(uint2 size, uint layer, std::shared_ptr<PackedReblurOutputs> outputs) {
        require_edsl(bool(outputs), "missing replay output owner");
        auto r = prepare_replay(size, layer);
        const size_t bytes = size_t(size.x) * size.y * 8u;
        for (auto &pixels : *outputs) pixels.resize(bytes);
        CommandBatch commands;
        commands << r->output_d.texture.download((*outputs)[0].data())
                 << r->output_s.texture.download((*outputs)[1].data());
        commands << [r, outputs = std::move(outputs)] { (void)r; (void)outputs; };
        return commands;
    }
    CommandBatch dispatch(FilterParam p, const NativeCameraParams &camera, uint layer, const Settings &settings, bool reset,
                          const ReblurDispatcher::PackCommand &prepare_and_pack, const edsl::ComposeParam *composition, bool defer_unpack,
                          const edsl::RestirComposeParam *restir, uint layer_count) {
        require_edsl(!compact_guide_cache || bool(prepare_and_pack), "compact guide cache requires a fused preparation command");
        require_edsl(!restir || (layer == restir->layer && compact_guide_cache && !composition), "invalid ReSTIR plane composition");
        require_edsl(!composition || compact_guide_cache, "composing Unpack requires compact guide cache");
        require_edsl(!defer_unpack || composition, "batched Unpack requires composition parameters");
        if (defer_unpack) {
            const char *profile = std::getenv("REBLUR_GPU_PROFILE");
            if (profile && *profile) {
                const char *mode = std::getenv("REBLUR_GPU_PROFILE_MODE");
                require_edsl(!mode || (std::strcmp(mode, "filter") != 0 &&
                    std::strcmp(mode, "intervals") != 0),
                    "batched Unpack supports dispatch/core profiling; filter ranges require one Unpack per Pack");
            }
        }
        require_edsl(layer < layer_count && layer_count <= 4u && p.size.x && p.size.y && p.size.x <= UINT16_MAX && p.size.y <= UINT16_MAX, "invalid layer/resolution");
        require_edsl(std::isfinite(camera.denoising_range) && camera.denoising_range > 0.f, "invalid denoising range");
        // Reconstruction consumes IN and writes TMP2. PrePass can then store
        // TEMP1 (OUT) in the retired IN images. Without specular PrePass,
        // TemporalAccumulation reads neighboring hit distances from TEMP1,
        // including pixels skipped by PrePass. Keep those images separate.
        auto method = method_settings(settings);
        const bool shared_io = restir && !defer_unpack && preserve_inputs &&
            method.hitDistanceReconstructionMode != reblur_cpu::HitDistanceReconstructionMode::OFF &&
            method.specularPrepassBlurRadius > 0.f &&
            snapshot_directory.empty() && !ta_probe_enabled && !ts_probe_enabled &&
            !hf_probe_enabled && !hrd_probe_enabled && !prepass_probe_enabled;
        auto &r = prepare(p.size, shared_io, layer_count);
        const bool layered_batch = defer_unpack && composition->layer_count == 3u;
        const uint deferred_layer = layered_batch ? layer : 2u;
        if (layered_batch && r.deferred_d[0].size.x == 0u) {
            for (uint i = 0u; i != 2u; ++i) {
                r.deferred_d[i] = allocate(p.size, reblur_cpu::Format::RGBA16_SFLOAT);
                r.deferred_s[i] = allocate(p.size, reblur_cpu::Format::RGBA16_SFLOAT);
            }
        }
        check_edsl(reblur_cpu::SetDenoiserSettings(*r.instance, layer, &method), "SetDenoiserSettings");
        reblur_cpu::CommonSettings common{};
        std::memcpy(common.worldToViewMatrix, camera.world_to_view.data(), sizeof(common.worldToViewMatrix));
        std::memcpy(common.worldToViewMatrixPrev, camera.world_to_view_prev.data(), sizeof(common.worldToViewMatrixPrev));
        std::memcpy(common.viewToClipMatrix, camera.view_to_clip.data(), sizeof(common.viewToClipMatrix));
        std::memcpy(common.viewToClipMatrixPrev, camera.view_to_clip_prev.data(), sizeof(common.viewToClipMatrixPrev));
        std::memcpy(common.cameraJitter, camera.jitter.data(), sizeof(common.cameraJitter));
        std::memcpy(common.cameraJitterPrev, camera.jitter_prev.data(), sizeof(common.cameraJitterPrev));
        common.motionVectorScale[0] = 1.f / float(p.size.x); common.motionVectorScale[1] = 1.f / float(p.size.y); common.motionVectorScale[2] = 1.f;
        common.isBaseColorMetalnessAvailable = has_base_color_metalness;
        common.isMotionVectorInWorldSpace = false; common.isDisocclusionThresholdMixAvailable = true;
        common.timeDeltaBetweenFrames = camera.frame_delta_ms; common.denoisingRange = camera.denoising_range;
        common.disocclusionThreshold = camera.disocclusion_threshold; common.disocclusionThresholdAlternate = camera.disocclusion_threshold_alternate;
        common.frameIndex = p.frame;
        common.resourceSize[0] = common.resourceSizePrev[0] = common.rectSize[0] = common.rectSizePrev[0] = uint16_t(p.size.x);
        common.resourceSize[1] = common.resourceSizePrev[1] = common.rectSize[1] = common.rectSizePrev[1] = uint16_t(p.size.y);
        const bool continuous = p.history_valid && r.frames[layer] != UINT32_MAX && r.frames[layer] + 1u == p.frame;
        common.accumulationMode = (reset || !continuous) ? reblur_cpu::AccumulationMode::CLEAR_AND_RESTART : reblur_cpu::AccumulationMode::CONTINUE;
        check_edsl(reblur_cpu::SetCommonSettings(*r.instance, common), "SetCommonSettings");
        const reblur_cpu::Identifier identifier = layer;
        const reblur_cpu::DispatchDesc *dispatches{}; uint count{};
        check_edsl(reblur_cpu::GetComputeDispatches(*r.instance, &identifier, 1u, dispatches, count), "GetComputeDispatches");
        edsl::Dispatch parameters{}; parameters.external = p;
        parameters.restir_layer = restir ? layer : 0u;
        parameters.defer_unpack = uint(defer_unpack);
        // All six Pack inputs and the compact guide are shared. Only the immediately
        // preceding, non-deferred Plane 1 can supply Plane 2's invalid texels.
        // Invalid depths survive PrePass, HistoryFix and stabilization. A missing
        // pair of secondary branches also skips both composing Unpacks.
        const bool compact_pack = compact_guide_cache && !defer_unpack && preserve_inputs;
        // Preserve plane zero's packed geometry for DI, without changing the
        // order in which the three GI planes consume shared transient textures.
        const bool cache_primary = compact_pack && restir && restir->cache_primary;
        const bool secondary_plane = layer == 1u || layer == 2u;
        const bool secondary = cache_primary && secondary_plane;
        // With shared I/O, reconstruction and Blur are the only neighborhood
        // consumers of the retired input pair. They mask depth-rejected taps.
        parameters.sparse_secondary = uint(secondary && shared_io && !diagnostic);
        if (secondary) {
            if (!r.secondary.motion.size.x) r.secondary = allocate_geometry(p.size);
            std::swap(r.geometry, r.secondary);
        }
        if (layer == 0u) r.primary_pack_range = cache_primary ? camera.denoising_range : 0.f;
        parameters.reuse_primary_guide = uint(cache_primary && layer == 3u &&
            r.frames[0] == p.frame && r.primary_pack_range == camera.denoising_range);
        parameters.reuse_invalid_inputs = uint(compact_pack && layer == 2u && r.frames[1] == p.frame &&
                                               r.plane1_pack_range == camera.denoising_range);
        r.plane1_pack_range = compact_pack && layer == 1u ? camera.denoising_range : 0.f;
        parameters.constants.gDenoisingRange = camera.denoising_range;
        parameters.constants.gHitDistParams = make_float4(3.f, .1f, 20.f, -25.f);
        for (uint c = 0u; c != 4u; ++c) parameters.previous_view_depth_row[c] = camera.world_to_view_prev[c * 4u + 2u];
        if (restir && continuous) {
            float travel = 0.f;
            for (uint axis = 0; axis < 3; ++axis)
                travel += (p.camera[axis] - p.prev_camera[axis]) * camera.world_to_view[axis * 4u + 2u];
            // Secondary paths can magnify parallax at a reflection or refraction.
            // Halve the projected scale change allowed over their history.
            parameters.axial_travel = std::abs(travel) * (secondary_plane ? 2.f : 1.f);
        }
        auto alias = [](const Buffer<float4> &a, const Buffer<float4> &b) {
            return a.offset_in_byte() == b.offset_in_byte() &&
                   GpuBuffer<float4>{a}.native() == GpuBuffer<float4>{b}.native();
        };
        parameters.output_alias_mask = uint(alias(p.raw_diffuse, p.output_diffuse)) | (uint(alias(p.raw_specular, p.output_specular)) << 1u);
        require_edsl(!defer_unpack || parameters.output_alias_mask == 3u,
            "batched Unpack requires retired in-place raw/output lobe buffers");
        // With shared I/O the separate output pair is unused. Reserve it
        // for Direct across the secondary planes. No history image is swapped.
        if (layer == 0u) {
            r.paired_direct = cache_primary && shared_io && !diagnostic && restir->stacked_lobes;
            if (r.paired_direct && !r.output_d.size.x) {
                r.output_d = allocate(p.size, reblur_cpu::Format::RGBA16_SFLOAT);
                r.output_s = allocate(p.size, reblur_cpu::Format::RGBA16_SFLOAT);
            }
        }
        const bool consume_direct = r.paired_direct && parameters.reuse_primary_guide;
        if (consume_direct) {
            std::swap(r.input_d, r.output_d);
            std::swap(r.input_s, r.output_s);
        }
        const bool produce_direct = r.paired_direct && layer == 0u;
        parameters.paired_direct = uint(produce_direct || consume_direct);
        parameters.outputs[6] = (produce_direct ? r.output_d : r.input_d).descriptor();
        parameters.outputs[7] = (produce_direct ? r.output_s : r.input_s).descriptor();
        parameters.outputs[0] = r.input_d.descriptor(); parameters.outputs[1] = r.input_s.descriptor();
        parameters.outputs[2] = r.geometry.normal.descriptor(); parameters.outputs[3] = r.geometry.view_z.descriptor();
        parameters.outputs[4] = r.geometry.motion.descriptor(); parameters.outputs[5] = r.geometry.disocclusion.descriptor();
        CommandBatch commands;
        // Keep CPU-side replay and snapshot data alive across queued resizes.
        // Hardware commands retain their own sampled/storage descriptors.
        if (prepare_and_pack) commands << prepare_and_pack(parameters);
        else commands << pack(parameters).dispatch(p.size);
        const Storage *packed[]{&r.input_d, &r.input_s, &r.geometry.normal, &r.geometry.view_z, &r.geometry.motion, &r.geometry.disocclusion};
        for (uint slot=0u; slot!=6u; ++slot)
            snapshot(commands,*packed[slot],p.frame,layer,0u,slot,
                prepare_and_pack ? (defer_unpack ? "Pack-FusedGuides-BatchCompose" : "Pack-FusedGuides") : "Pack");
        const auto &instance = reblur_cpu::GetInstanceDesc(*r.instance);
        uint ordinal = 0u;
        for (uint i = 0u; i != count; ++i) {
            const auto &dispatch = dispatches[i];
            const std::string_view file(instance.pipelines[dispatch.pipelineIndex].shaderFileName);
            if (file.find("Clear") != file.npos) {
                for (uint slot = 0; slot != dispatch.resourcesNum; ++slot) {
                    require_edsl(dispatch.resources[slot].descriptorType == reblur_cpu::DescriptorType::STORAGE_TEXTURE, "clear bound a read-only resource");
                    // Pack has initialized every texel, including invalid pixels.
                    const auto type = dispatch.resources[slot].type;
                    if (shared_io && (type == reblur_cpu::ResourceType::OUT_DIFF_RADIANCE_HITDIST ||
                                      type == reblur_cpu::ResourceType::OUT_SPEC_RADIANCE_HITDIST)) continue;
                    commands << resolve(r, dispatch.resources[slot], deferred_layer).texture.upload(r.zeros.data());
                }
                continue;
            }
            require_edsl(dispatch.constantBufferDataSize == sizeof(edsl::SharedConstants), "shared constant layout mismatch");
            std::memcpy(&parameters.constants, dispatch.constantBufferData, sizeof(parameters.constants));
            const auto &pipeline = instance.pipelines[dispatch.pipelineIndex];
            uint resource = 0;
            for (uint range_index = 0; range_index != pipeline.resourceRangesNum; ++range_index) {
                const auto &range = pipeline.resourceRanges[range_index];
                for (uint offset = 0; offset != range.descriptorsNum; ++offset) {
                    require_edsl(resource < dispatch.resourcesNum, "resource range overflow");
                    const auto &storage = resolve(r, dispatch.resources[resource++], deferred_layer);
                    auto image = storage.descriptor();
                    const auto slot = range.baseRegisterIndex + offset;
                    if (range.descriptorType == reblur_cpu::DescriptorType::TEXTURE) {
                        require_edsl(slot < parameters.inputs.size(), "input slot overflow"); parameters.inputs[slot] = image;
                    } else {
                        require_edsl(slot < parameters.outputs.size(), "output slot overflow"); parameters.outputs[slot] = image;
                    }
                }
            }
            require_edsl(resource == dispatch.resourcesNum, "resource range mismatch");
            parameters.temporal_stabilization = method.maxStabilizedFrameNum != 0u;
            parameters.reconstruction_5x5 = settings.reconstruction == HitDistanceReconstructionMode::AREA_5X5;
            const uint block_y = file.find("ClassifyTiles") != file.npos ? 4u : 16u;
            const bool capture_hf = hf_probe_enabled && file == "REBLUR_DiffuseSpecular_HistoryFix.cs";
            const bool capture_ta = ta_probe_enabled && file == "REBLUR_DiffuseSpecular_TemporalAccumulation.cs";
            const bool capture_hrd = hrd_probe_enabled && file == "REBLUR_DiffuseSpecular_HitDistReconstruction_5x5.cs";
            const bool capture_ts = ts_probe_enabled && file == "REBLUR_DiffuseSpecular_TemporalStabilization.cs";
            const bool capture_prepass = prepass_probe_enabled && file == "REBLUR_DiffuseSpecular_PrePass.cs";
            if (capture_hf) {
                commands << r.hf_probe.texture.upload(r.zeros.data());
                parameters.outputs.t4 = r.hf_probe.descriptor();
            }
            if (capture_prepass) {
                commands << r.prepass_probe.texture.upload(prepass_probe_runtime
                    ? static_cast<const void *>(prepass_probe_initial.data()) : static_cast<const void *>(r.zeros.data()));
                parameters.outputs.t3 = r.prepass_probe.descriptor();
            }
            if (capture_ta) {
                commands << r.ta_probe.texture.upload(r.zeros.data());
                parameters.outputs.t7 = r.ta_probe.descriptor();
            }
            if (capture_hrd) {
                commands << r.hrd_probe.texture.upload(r.zeros.data());
                parameters.outputs.t2 = r.hrd_probe.descriptor();
            }
            if (capture_ts) {
                commands << r.ts_probe.texture.upload(r.zeros.data());
                parameters.outputs.t6 = r.ts_probe.descriptor();
            }
            commands << shader(file, native_passes)(parameters).dispatch(make_uint2(dispatch.gridWidth * 8u, dispatch.gridHeight * block_y));
            ++ordinal;
            if (!snapshot_directory.empty() && (!snapshot_frame_enabled || p.frame == snapshot_frame)) {
                std::ofstream constants(snapshot_directory / (snapshot_prefix(p.frame,layer,ordinal) + ".constants.bin"), std::ios::binary);
                constants.write(reinterpret_cast<const char *>(dispatch.constantBufferData), dispatch.constantBufferDataSize);
                uint output_slot=0u;
                for (uint range_index=0u, resource_index=0u; range_index!=pipeline.resourceRangesNum; ++range_index) {
                    const auto &range=pipeline.resourceRanges[range_index];
                    for (uint offset=0u; offset!=range.descriptorsNum; ++offset,++resource_index) {
                        if (range.descriptorType==reblur_cpu::DescriptorType::STORAGE_TEXTURE) {
                            output_slot=range.baseRegisterIndex+offset;
                            snapshot(commands,resolve(r,dispatch.resources[resource_index], deferred_layer),p.frame,layer,ordinal,output_slot,file);
                        }
                    }
                }
            }
            if (capture_hf) snapshot(commands, r.hf_probe, p.frame, layer, ordinal, 4u, file);
            if (capture_ta) snapshot(commands, r.ta_probe, p.frame, layer, ordinal, 7u, file);
            if (capture_hrd) snapshot(commands, r.hrd_probe, p.frame, layer, ordinal, 2u, file);
            if (capture_ts) snapshot(commands, r.ts_probe, p.frame, layer, ordinal, 6u, file);
            if (capture_prepass) snapshot(commands, r.prepass_probe, p.frame, layer, ordinal, 3u, file);
        }
        parameters.inputs[0] = (shared_io ? r.input_d : r.output_d).descriptor();
        parameters.inputs[1] = (shared_io ? r.input_s : r.output_s).descriptor();
        if (defer_unpack) {
            if (layer + 1u == composition->layer_count) {
                edsl::BatchUnpackParam batch;
                batch.composition = *composition;
                batch.diffuse0 = layered_batch ? r.deferred_d[0].descriptor() : r.output_d.descriptor();
                batch.specular0 = layered_batch ? r.deferred_s[0].descriptor() : r.output_s.descriptor();
                // Layer count is a runtime branch. Ocarina binds every sampled
                // argument before dispatch, even on the single-layer DI path.
                // Reuse the read-only output views for the inactive layers.
                batch.diffuse1 = layered_batch ? r.deferred_d[1].descriptor() : r.output_d.descriptor();
                batch.specular1 = layered_batch ? r.deferred_s[1].descriptor() : r.output_s.descriptor();
                batch.diffuse2 = r.output_d.descriptor();
                batch.specular2 = r.output_s.descriptor();
                commands << unpack_batch(parameters, batch).dispatch(p.size);
            }
        } else if (restir) commands << unpack_restir(parameters, *restir).dispatch(p.size);
        else if (composition) commands << unpack_compose(parameters, *composition).dispatch(p.size);
        else commands << unpack(parameters).dispatch(p.size);
        commands << ocarina::retain_until_complete(resources);
        if (consume_direct) {
            std::swap(r.input_d, r.output_d);
            std::swap(r.input_s, r.output_s);
        }
        if (secondary) std::swap(r.geometry, r.secondary);
        r.frames[layer] = p.frame;
        return commands;
    }
};
ReblurDispatcher::ReblurDispatcher(Device &device, bool compact_guide)
    : impl_(std::make_unique<Impl>(device, compact_guide)) {}
ReblurDispatcher::~ReblurDispatcher() = default;
bool ReblurDispatcher::matches(const Device &device, bool compact_guide) const noexcept {
    return &impl_->device == &device && impl_->compact_guide_cache == compact_guide &&
           !impl_->diagnostic && !Impl::diagnostic_mode();
}
void ReblurDispatcher::reset_history() noexcept {
    // Keep the device programs, but start the new scene with a fresh scheduler instance and history.
    impl_->resources.reset();
}
CommandBatch ReblurDispatcher::dispatch(FilterParam p, const NativeCameraParams &camera, uint layer, const Settings &settings, bool reset,
                                 const PackCommand &prepare_and_pack, const edsl::ComposeParam *composition, bool defer_unpack,
                                 const edsl::RestirComposeParam *restir, uint layer_count) {
    return impl_->dispatch(p, camera, layer, settings, reset, prepare_and_pack, composition, defer_unpack, restir, layer_count);
}
CommandBatch ReblurDispatcher::upload_replay_inputs(uint2 size, uint layer, std::shared_ptr<const PackedReblurInputs> inputs) {
    return impl_->upload_replay_inputs(size, layer, std::move(inputs));
}
CommandBatch ReblurDispatcher::replay_dispatch(uint2 size, uint layer, const reblur_cpu::CommonSettings &common, const reblur_cpu::ReblurSettings &settings) {
    return impl_->replay_dispatch(size, layer, common, settings);
}
CommandBatch ReblurDispatcher::readback_replay_outputs(uint2 size, uint layer, std::shared_ptr<PackedReblurOutputs> outputs) {
    return impl_->readback_replay_outputs(size, layer, std::move(outputs));
}
}
