#pragma once
#include "reblur_runtime.h"
#include "scheduler/include/ReblurScheduler.h"
#include "filter.h"

namespace vision::reblur {
namespace edsl {
struct Dispatch;
struct ComposeParam;
struct RestirComposeParam;
}
// Repository-local CPU scheduling and Ocarina EDSL GPU kernels.
class ReblurDispatcher {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    using PackCommand = std::function<CommandBatch(const edsl::Dispatch &)>;
    explicit ReblurDispatcher(Device &device, bool compact_guide = false);
    ~ReblurDispatcher();
    [[nodiscard]] bool matches(const Device &device, bool compact_guide) const noexcept;
    void reset_history() noexcept;
    ReblurDispatcher(const ReblurDispatcher &) = delete;
    ReblurDispatcher &operator=(const ReblurDispatcher &) = delete;
    [[nodiscard]] CommandBatch dispatch(FilterParam parameters, const NativeCameraParams &camera,
                                         uint layer, const Settings &settings, bool reset_history = false,
                                         const PackCommand &prepare_and_pack = {},
                                         const edsl::ComposeParam *composition = nullptr, bool defer_unpack = false,
                                         const edsl::RestirComposeParam *restir = nullptr, uint layer_count = 3u);
    // Diagnostic packed-input replay: transfers are separate from the filtering GPU
    // interval, and every plane owns an independent ReBLUR instance (identifier 0).
    [[nodiscard]] CommandBatch upload_replay_inputs(uint2 size, uint layer,
                                                    std::shared_ptr<const PackedReblurInputs> inputs);
    [[nodiscard]] CommandBatch replay_dispatch(uint2 size, uint layer,
                                               const reblur_cpu::CommonSettings &common,
                                               const reblur_cpu::ReblurSettings &settings);
    [[nodiscard]] CommandBatch readback_replay_outputs(uint2 size, uint layer,
                                                      std::shared_ptr<PackedReblurOutputs> outputs);
};
}
