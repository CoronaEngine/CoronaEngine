#include "runtime.h"
#include "core/runtime/platform.h"
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <future>
#include <list>
#include <map>
#include <string_view>

bool ocarina::gpu_pass_profiling_enabled() noexcept {
    const char *stage = std::getenv("VISION_STAGE_PROFILE");
    if (stage && *stage && *stage != '0') return true;
    const char *path = std::getenv("REBLUR_GPU_PROFILE");
    return path && *path && std::string_view{path} != "0";
}

namespace ocarina::gpu {
KernelCompileBatch *&KernelCompileBatch::current() noexcept {
    static thread_local KernelCompileBatch *active = nullptr;
    return active;
}

static unsigned kernel_compile_workers() noexcept {
    if (const char *value = std::getenv("VISION_MATERIAL_WORKERS")) {
        std::string_view text{value};
        unsigned count{};
        const auto end = text.data() + text.size();
        auto result = std::from_chars(text.data(), end, count);
        if (result.ec == std::errc{} && result.ptr == end && count > 0)
            return std::min(count, 8u);
    }
    return 4;
}

KernelCompileBatch::KernelCompileBatch() noexcept : previous_(current()), workers_(kernel_compile_workers()) {
    current() = workers_ > 1 ? this : nullptr;
}

KernelCompileBatch::~KernelCompileBatch() {
    current() = previous_;
}

void KernelCompileBatch::run() {
    // The fused spatial/final shading graph is recorded last and dominates
    // generation time. Start it first so it overlaps all the shorter jobs.
    std::reverse(jobs_.begin(), jobs_.end());
    compile_independent_kernels(jobs_, workers_);
    jobs_.clear();
}

struct PipelineCache {
    string name;
    std::mutex mutex;
    std::map<string, ::ComputePipeline<>> compute;
    std::map<string, ::RayTracePipeline<>> trace;
    // Destroy the async future before the maps. The worker borrows a stable
    // map node, never the Shader or its scene captures.
    std::future<void> preparation;
};

// A topology refresh replaces Shader objects, even when it emits the same
// SPIR-V. Keep recent native pipelines on the device without retaining the
// old KernelProgram, its scene resources or its uniform values.
struct ComputeCache {
    struct Entry {
        ::ComputePipeline<>::RuntimeShader shader;
        std::shared_ptr<PipelineCache> cache;
    };
    std::mutex mutex;
    std::list<Entry> recent;
    size_t bytes{};
};

std::shared_ptr<ComputeCache> make_compute_cache() {
    return std::make_shared<ComputeCache>();
}

std::shared_ptr<PipelineCache> make_cache(const string &name, ComputeCache *device, const KernelVariant *variant) {
    auto create = [&] {
        auto cache = std::make_shared<PipelineCache>();
        cache->name = name.empty() ? "unnamed" : name;
        return cache;
    };
    // Host-pruned branches and native ray pipelines keep per-program caches.
    if (!device || !variant || variant->compute.spirv.empty() || name.empty()) return create();
    const auto &shader = variant->compute;
    const auto bytes = shader.spirv.size() * sizeof(uint32_t);
    constexpr size_t max_bytes = 32u << 20;
    if (bytes > max_bytes) return create();
    std::lock_guard lock(device->mutex);
    auto &recent = device->recent;
    for (auto it = recent.begin(); it != recent.end(); ++it) {
        const auto &old = it->shader;
        if (it->cache->name == name && old.pushBytes == shader.pushBytes &&
            old.uniformBytes == shader.uniformBytes && old.entryPoint == shader.entryPoint &&
            old.spirv == shader.spirv) {
            recent.splice(recent.begin(), recent, it);
            return recent.front().cache;
        }
    }
    // Bound both the number of native objects and the SPIR-V comparison data.
    // Live shaders and recorded dispatches hold their own references.
    recent.push_front({shader, create()});
    device->bytes += bytes;
    while (recent.size() > 64 || device->bytes > max_bytes) {
        device->bytes -= recent.back().shader.spirv.size() * sizeof(uint32_t);
        recent.pop_back();
    }
    return recent.front().cache;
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
#ifdef _WIN32
    // The Windows GPU runtime DLL keeps its Vulkan context for the process
    // lifetime. Env's DLL-detach callback can run after Vulkan has unloaded.
    // Keep these two global diagnostic buffers with the context so that
    // releasing Env's aliases cannot call into the loader during detach.
    static auto* const instance = new Diagnostics();
    return *instance;
#else
    static Diagnostics instance;
    return instance;
#endif
}

fs::path resolve_plugin_path(const fs::path &directory, const string &name) {
    const auto candidate = directory / dynamic_module_name(name);
    std::error_code error;
    if (fs::exists(candidate, error) || !fs::is_directory(directory, error)) {
        return candidate;
    }
    // Node descriptors normalize logical plugin names to lower case. Windows
    // resolves mixed-case plugin targets such as vision-denoiser-ReBLUR
    // case-insensitively; match that behaviour on case-sensitive filesystems.
    const auto ascii_equal_ignoring_case = [](std::string_view lhs, std::string_view rhs) noexcept {
        if (lhs.size() != rhs.size()) return false;
        for (size_t i = 0; i < lhs.size(); ++i) {
            auto l = lhs[i];
            auto r = rhs[i];
            if (l >= 'A' && l <= 'Z') l = static_cast<char>(l - 'A' + 'a');
            if (r >= 'A' && r <= 'Z') r = static_cast<char>(r - 'A' + 'a');
            if (l != r) return false;
        }
        return true;
    };
    const auto wanted = candidate.filename().string();
    for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
        const auto actual = it->path().filename().string();
        if (ascii_equal_ignoring_case(actual, wanted)) {
            return it->path();
        }
    }
    return candidate;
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
    // Module handles outlive node constructors.
    static std::map<string, DynamicModule> modules;
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    const auto directory = ShaderFiles::instance().runtime_directory();
    const auto module_path = resolve_plugin_path(directory, name);
    return &modules.try_emplace(name, directory, module_path.filename().string()).first->second;
}

void clear_shader_cache() {
    const auto dir = ShaderFiles::instance().cache_directory() / "slang_cache";
    if (!fs::is_directory(dir)) return;
    for (const auto &file : fs::directory_iterator(dir))
        if (file.is_regular_file() && file.path().extension() == ".spv")
            fs::remove(file.path());
}
} // namespace ocarina::gpu
