#include "runtime.h"
#include <cstdlib>
#include <future>
#include <map>

bool ocarina::gpu_pass_profiling_enabled() noexcept {
    const char *stage = std::getenv("VISION_STAGE_PROFILE");
    if (stage && *stage && *stage != '0') return true;
    const char *path = std::getenv("REBLUR_GPU_PROFILE");
    return path && *path && std::string_view{path} != "0";
}

namespace ocarina::gpu {
struct PipelineCache {
    string name;
    std::mutex mutex;
    std::map<string, ::ComputePipeline<>> compute;
    std::map<string, ::RayTracePipeline<>> trace;
    // Destroy the async future before the maps. The worker borrows a stable
    // map node, never the Shader, its scene captures or the hot-reload module.
    std::future<void> preparation;
};

std::shared_ptr<PipelineCache> make_cache(const string &name) {
    auto cache = std::make_shared<PipelineCache>();
    cache->name = name.empty() ? "unnamed" : name;
    return cache;
}

void prewarm_compute(PipelineCache &cache, const KernelVariant &variant) {
    std::lock_guard lock(cache.mutex);
    const auto [it, inserted] = cache.compute.try_emplace(variant.key, variant.compute);
    if (!inserted) return;
    // Only static programs opt in, so there is one job at most per cache.
    // First use shares Horizon's once_flag and retries failed preparation.
    try {
        cache.preparation = std::async(std::launch::async, [pipeline = &it->second] { pipeline->prepare(); });
    } catch (const std::system_error &) {
        // Worker unavailable. The normal first submission initializes it.
    }
}

CommandBatch dispatch(PipelineCache &cache, const KernelVariant &variant,
                      ShaderExecutionMode mode, const DispatchArguments &args, uint2 extent) {
    CommandBatch batch;
    if (args.parts.empty()) return batch;
    const bool profile = gpu_pass_profiling_enabled();
    std::lock_guard lock(cache.mutex);
    auto record = [&](const auto &pipeline) {
        for (const auto &part : args.parts) {
            auto command = pipeline.dispatch(part.groups, part.push, args.bindings, args.uniform,
                                             args.arguments, args.address_offset, args.pointers);
            if (profile) batch << ProfiledDispatch{std::move(command), cache.name, extent.x, extent.y};
            else batch << std::move(command);
        }
    };
    if (mode == ShaderExecutionMode::RayTracingPipeline)
        record(cache.trace.try_emplace(variant.key, variant.rays).first->second);
    else
        record(cache.compute.try_emplace(variant.key, variant.compute).first->second);
    return batch;
}

namespace {
HardwareBuffer zeroed(uint count, uint stride) {
    auto buffer = allocate(count, stride);
    complete(buffer.fill(0));
    return buffer;
}
struct Diagnostics {
    HardwareBuffer printer = zeroed(1u << 18, sizeof(uint));
    HardwareBuffer debugger = zeroed(1u, sizeof(DebugData));
    Diagnostics() {
        Env::printer().init(printer);
        Env::debugger().init(debugger);
    }
};
Diagnostics &diagnostics() {
    static Diagnostics instance;
    return instance;
}
} // namespace

void initialize_diagnostics() { (void)diagnostics(); }
CommandBatch update_debugger() {
    return upload(diagnostics().debugger, 0, sizeof(DebugData), &Env::debugger().host_data());
}
CommandBatch retrieve_prints() {
    auto &buffer = diagnostics().printer;
    auto words = std::make_shared<std::vector<uint>>(buffer.getElementCount());
    auto batch = download(buffer, 0, words->size() * sizeof(uint), words->data());
    batch << [words] { Env::printer().output_log(*words); } << buffer.fill(0);
    return batch;
}

const DynamicModule *plugin(const string &name) {
    // Module handles outlive node constructors and hotfix callbacks.
    static std::map<string, DynamicModule> modules;
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    return &modules.try_emplace(name, ShaderFiles::instance().runtime_directory(), name).first->second;
}

void clear_shader_cache() {
    const auto dir = ShaderFiles::instance().cache_directory() / "slang_cache";
    if (!fs::is_directory(dir)) return;
    for (const auto &file : fs::directory_iterator(dir))
        if (file.is_regular_file() && file.path().extension() == ".spv")
            fs::remove(file.path());
}
} // namespace ocarina::gpu
