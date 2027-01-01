#pragma once

#include "resources.h"
#include "core/runtime/dynamic_module.h"
#include <functional>
#include <tuple>
#include <vector>

namespace ocarina {
namespace gpu {
struct PipelineCache;
struct ComputeCache;
CORONA_GPU_API std::shared_ptr<ComputeCache> make_compute_cache();
CORONA_GPU_API std::shared_ptr<PipelineCache> make_cache(const string &name, ComputeCache *device,
                                                       const KernelVariant *variant);
CORONA_GPU_API void prewarm_compute(PipelineCache &cache, const KernelVariant &variant);
CORONA_GPU_API CommandBatch dispatch(PipelineCache &cache, const KernelVariant &variant,
                                     ShaderExecutionMode mode, const DispatchArguments &args, uint2 extent);
CORONA_GPU_API void initialize_diagnostics();
CORONA_GPU_API CommandBatch update_debugger();
CORONA_GPU_API CommandBatch retrieve_prints();
CORONA_GPU_API const DynamicModule *plugin(const string &name);
CORONA_GPU_API void clear_shader_cache();
} // namespace gpu

struct ShaderBase {
    virtual ~ShaderBase() = default;
};

template<class Signature> class Shader;

// Resource captures and argument encoding always belong to this program.
// Only fully resolved compute pipelines can be shared across recompiles.
template<class... Args>
class Shader<void(Args...)> final : public ShaderBase {
    using Program = KernelProgram<void(Args...)>;
    Program code_;
    std::shared_ptr<gpu::PipelineCache> cache_;
    struct Call {
        const Shader &shader;
        std::tuple<Args...> arguments;
        template<class Dim>
        [[nodiscard]] CommandBatch dispatch(Dim size) const {
            const auto &code = shader.code_;
            const auto &variant = code.variant();
            const auto encoded = std::apply([&](const auto &...args) { return code.encode(size, args...); }, arguments);
            uint2 extent;
            if constexpr (std::is_integral_v<Dim>) extent = make_uint2(uint(size), 1u);
            else extent = make_uint2(size.x, size.y);
            return gpu::dispatch(*shader.cache_, variant, code.execution_mode(), encoded, extent);
        }
    };
public:
    Shader() = default;
    explicit Shader(Program code, const string &name = {}, gpu::ComputeCache *device = nullptr)
        : code_(std::move(code)), cache_(gpu::make_cache(name, device, code_.static_variant())) {}
    void prewarm_compute() const {
        if (!cache_ || code_.execution_mode() == ShaderExecutionMode::RayTracingPipeline) return;
        if (const auto *variant = code_.static_variant()) gpu::prewarm_compute(*cache_, *variant);
    }
    [[nodiscard]] bool has_function() const { return bool(cache_); }
    [[nodiscard]] explicit operator bool() const { return has_function(); }
    [[nodiscard]] Call operator()(const Args &...args) const {
        return {*this, std::tuple<Args...>{args...}};
    }
    template<class T> void set(const Var<T> &var, const T &value) { code_.set(var, value); }
};

// Lightweight Vision allocation and compilation policy. Horizon owns the device.
class Device {
    TargetCapabilities caps_{::ComputePipeline<>::capabilities()};
    std::shared_ptr<gpu::ComputeCache> compute_cache_ = gpu::make_compute_cache();
public:
    Device() = default;
    explicit Device(TargetCapabilities caps) : caps_(caps) {}
    [[nodiscard]] bool software_trace() const { return trace_capabilities(caps_).software; }
    [[nodiscard]] const TargetCapabilities &capabilities() const { return caps_; }
    [[nodiscard]] bool supports_bc7_textures() const {
        using Format = HardwareImage::Format;
        constexpr auto sampled = HardwareImage::Usage::SampledImage;
        return HardwareImage::supportsFormat(Format::BC7_UNORM, sampled, true) &&
               HardwareImage::supportsFormat(Format::BC7_SRGB, sampled, true);
    }
    [[nodiscard]] Stream create_stream() const { return {}; }
    [[nodiscard]] GpuBindlessArray create_bindless_array() const { return {}; }

    template<class T>
    [[nodiscard]] GpuBuffer<T> create_buffer(size_t count, const string &name = {}) const {
        return GpuBuffer<T>{gpu::allocate(count, sizeof(T)), name};
    }
    [[nodiscard]] GpuByteBuffer create_byte_buffer(size_t bytes, const string &name = {}) const {
        return GpuByteBuffer{gpu::allocate(bytes, 1), name};
    }
    [[nodiscard]] GpuTexture2D create_texture2d(uint2 size, PixelStorage format, const string &name = {}) const {
        return GpuTexture2D{gpu::image(make_uint3(size, 1u), format, false), format, name};
    }
    [[nodiscard]] GpuTexture3D create_texture3d(uint3 size, PixelStorage format, const string &name = {}) const {
        return GpuTexture3D{gpu::image(size, format, true), format, name};
    }
    [[nodiscard]] GpuTexture3D create_texture3d(uint2 size, PixelStorage format, const string &name = {}) const {
        return create_texture3d(make_uint3(size, 1u), format, name);
    }
    template<class Signature>
    [[nodiscard]] Shader<Signature> compile(const Kernel<Signature> &kernel, const string &name = {},
                                            ShaderCompileOptions options = {}) const {
        // Vision allocates sampleable texture inputs. In-place kernels still
        // read their own writes through Horizon's storage view.
        options.sampled_texture_inputs = true;
        return Shader<Signature>{compile_kernel(kernel, caps_, name, options), name, compute_cache_.get()};
    }
};

namespace gpu {
// Build each graph under the owner's scene context. Only independent, complete
// kernels may enter this batch. Destinations must stay put until run() joins.
class KernelCompileBatch {
    // ReSTIR and the denoiser live in different DLLs. Share only the owner's
    // pending batch through the GPU runtime, never through a process-global queue.
    static CORONA_GPU_API KernelCompileBatch *&current() noexcept;
    KernelCompileBatch *previous_;
    unsigned workers_;
    std::vector<std::function<void()>> jobs_;

public:
    CORONA_GPU_API KernelCompileBatch() noexcept;
    KernelCompileBatch(const KernelCompileBatch &) = delete;
    KernelCompileBatch &operator=(const KernelCompileBatch &) = delete;
    CORONA_GPU_API ~KernelCompileBatch();

    template<class Signature>
    static void submit(const Device &device, Shader<Signature> &out, Kernel<Signature> &&kernel,
                       const string &name, ShaderCompileOptions options, bool prewarm = true) {
        auto compile = [&device, &out, kernel = std::move(kernel), name, options, prewarm] {
            out = device.compile(kernel, name, options);
            if (prewarm) out.prewarm_compute();
        };
        if (auto *batch = current()) batch->jobs_.emplace_back(std::move(compile));
        else compile();
    }

    CORONA_GPU_API void run();
};
} // namespace gpu
} // namespace ocarina
