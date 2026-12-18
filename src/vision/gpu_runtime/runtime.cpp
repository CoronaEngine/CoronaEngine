#include "runtime.h"
#include <map>

namespace ocarina::gpu {
struct PipelineCache {
    std::mutex mutex;
    std::map<string, ::ComputePipeline<>> compute;
    std::map<string, ::RayTracePipeline<>> trace;
};

std::shared_ptr<PipelineCache> make_cache() { return std::make_shared<PipelineCache>(); }

CommandBatch dispatch(PipelineCache &cache, const KernelVariant &variant,
                      ShaderExecutionMode mode, const DispatchArguments &args) {
    CommandBatch batch;
    if (args.parts.empty()) return batch;
    std::lock_guard lock(cache.mutex);
    auto record = [&](const auto &pipeline) {
        for (const auto &part : args.parts)
            batch << pipeline.dispatch(part.groups, part.push, args.bindings, args.uniform,
                                       args.arguments, args.address_offset, args.pointers);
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

const HardwareBuffer &texture_locks() {
    static auto locks = zeroed(TextureDesc::write_lock_count, sizeof(uint));
    return locks;
}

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
