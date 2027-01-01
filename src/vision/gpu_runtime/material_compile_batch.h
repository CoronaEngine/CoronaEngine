#pragma once

#include "runtime.h"
#include "dsl/compiler/parallel_compile.h"
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace ocarina::gpu {

// Build each graph under the owner's scene context. Only independent, complete
// kernels may enter this batch. Destinations must stay put until run() joins.
class MaterialCompileBatch {
    // ReSTIR and the denoiser live in different DLLs. Share only the owner's
    // pending batch through the GPU runtime, never through a process-global queue.
    static CORONA_GPU_API MaterialCompileBatch *&current() noexcept;
    MaterialCompileBatch *previous_;
    unsigned workers_;
    std::vector<std::function<void()>> jobs_;

    static unsigned worker_count() noexcept {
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
public:
    MaterialCompileBatch() noexcept : previous_(current()), workers_(worker_count()) {
        current() = workers_ > 1 ? this : nullptr;
    }
    MaterialCompileBatch(const MaterialCompileBatch &) = delete;
    MaterialCompileBatch &operator=(const MaterialCompileBatch &) = delete;
    ~MaterialCompileBatch() { current() = previous_; }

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

    void run() {
        // The fused spatial/final shading graph is recorded last and dominates
        // generation time. Start it first so it overlaps all the shorter jobs.
        std::reverse(jobs_.begin(), jobs_.end());
        compile_independent_kernels(jobs_, workers_);
        jobs_.clear();
    }
};
} // namespace ocarina::gpu
