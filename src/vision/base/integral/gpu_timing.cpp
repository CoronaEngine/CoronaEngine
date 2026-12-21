#include "integrator.h"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#ifdef _WIN32
#include <windows.h>
#endif

namespace vision {
using namespace ocarina;
namespace {
using Queries = HardwareExecutor::TimestampPool;

uint64_t profile_clock() {
#ifdef _WIN32
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
#else
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
#endif
}

uint64_t profile_frequency() {
#ifdef _WIN32
    LARGE_INTEGER value{};
    QueryPerformanceFrequency(&value);
    return value.QuadPart;
#else
    return 1000000000;
#endif
}

double elapsed_ms(const Queries &pool, uint64_t first, uint64_t last) {
    return double((last - first) & pool.validMask()) * pool.periodNs() / 1e6;
}

// CoronaTests pairs the two CSV files by row. Keep a frame's rows together
// even if several camera pipelines are rendering to the same files.
struct ProfileOutput {
    std::mutex mutex;
    std::ofstream passes, diagnostics;
    uint64_t frame{};
    const uint64_t frequency = profile_frequency();

    ProfileOutput() {
        const char *path = std::getenv("REBLUR_GPU_PROFILE");
        if (!path || !*path || std::string_view(path) == "0") return;
        passes.open(std::filesystem::u8path(path), std::ios::app);
        if (!passes) {
            OC_WARNING("Cannot open REBLUR_GPU_PROFILE output");
            return;
        }
        if (passes.tellp() == 0) passes << "batch,name,width,height,ms,context\n";
        passes << std::setprecision(12);
        const char *raw = std::getenv("REBLUR_GPU_PROFILE_DIAGNOSTICS");
        if (!raw || !*raw) return;
        std::error_code ec;
        if (std::filesystem::equivalent(std::filesystem::u8path(path), std::filesystem::u8path(raw), ec)) {
            OC_WARNING("GPU diagnostics require a separate CSV path");
            return;
        }
        diagnostics.open(std::filesystem::u8path(raw), std::ios::app);
        if (!diagnostics) {
            OC_WARNING("Cannot open REBLUR_GPU_PROFILE_DIAGNOSTICS output");
            return;
        }
        if (diagnostics.tellp() == 0)
            diagnostics << "profile_batch,range_index,name,width,height,begin_tick,end_tick,timestamp_period_ns,"
                           "timestamp_mask,qpc_frequency,submit_begin_qpc,fence_ready_qpc,context\n";
        diagnostics << std::setprecision(17);
    }

    void write(const IntegratorStageProfile &profile, const Queries &pool, std::span<const uint64_t> ticks,
               uint64_t begin, uint64_t ready) {
        if (!passes.is_open()) return;
        std::lock_guard lock(mutex);
        ++frame;
        for (size_t i = 0; i < profile.passes.size(); ++i) {
            const auto &p = profile.passes[i];
            const auto name = std::quoted(p.name, '"', '"');
            passes << frame << ',' << name << ',' << p.width << ',' << p.height << ',' << p.ms << ',' << p.context << '\n';
            if (diagnostics.is_open())
                diagnostics << frame << ',' << i << ',' << name << ',' << p.width << ',' << p.height << ','
                            << ticks[2*i] << ',' << ticks[2*i+1] << ',' << pool.periodNs() << ',' << pool.validMask()
                            << ',' << frequency << ',' << begin << ',' << ready << ',' << p.context << '\n';
        }
        passes.flush();
        if (diagnostics.is_open()) diagnostics.flush();
    }
};
} // namespace

// Pools are local to an integrator. Its next frame begins only after the
// previous Pipeline::commit_command has completed, including earlier batches.
struct Integrator::GpuTiming {
    Queries denoise{2};
    bool recording{};
    bool denoising{};
    static constexpr uint32_t queries_per_pool = 128;
    std::vector<Queries> pools;
    std::vector<Stage> stages;
    std::vector<uint64_t> ticks;
    uint64_t begin{};
};

double Integrator::cur_denoise_time() const noexcept { return denoise_ms_; }

void Integrator::reset_gpu_timing() const noexcept {
    denoise_ms_ = 0.;
    auto passes = std::move(cur_stage_profile_.passes);
    passes.clear();
    cur_stage_profile_ = {};
    cur_stage_profile_.passes = std::move(passes);
    if (!gpu_timing_) gpu_timing_ = std::make_shared<GpuTiming>();
    auto &timing = *gpu_timing_;
    timing.recording = true;
    timing.denoising = false;
    timing.stages.clear();
    cur_stage_profile_.enabled = gpu_pass_profiling_enabled() && timing.denoise.supported();
}

void Integrator::begin_denoise_timing(Stream &stream) const noexcept {
    if (gpu_timing_->denoise.supported()) stream << gpu_timing_->denoise.write(0);
}

void Integrator::end_denoise_timing(Stream &stream) const noexcept {
    if (gpu_timing_->denoise.supported()) {
        stream << gpu_timing_->denoise.write(1);
        gpu_timing_->denoising = true;
    }
}

void Integrator::submit_passes(Stream &stream, CommandBatch commands, Stage stage, std::string_view context) const {
    auto &timing = *gpu_timing_;
    auto &profile = cur_stage_profile_;
    std::move(commands).for_each_pass([&](CommandBatch part, std::string_view name, uint32_t width, uint32_t height) {
        if (name.empty()) {
            stream << std::move(part);
            return;
        }
        const auto first = profile.passes.size() * 2;
        const auto page = first / GpuTiming::queries_per_pool;
        const auto slot = static_cast<uint32_t>(first % GpuTiming::queries_per_pool);
        if (page == timing.pools.size()) timing.pools.emplace_back(GpuTiming::queries_per_pool);
        const auto &pool = timing.pools[page];
        if (!pool.supported()) {
            profile.enabled = false;
            stream << std::move(part);
            return;
        }
        if (!first) timing.begin = profile_clock();
        stream << pool.write(slot) << std::move(part) << pool.write(slot + 1);
        profile.passes.push_back({std::string(name), std::string(context), width, height});
        timing.stages.push_back(stage);
    });
}

void Integrator::submit_display_pass(Stream &stream, CommandBatch commands) const {
    // Import and view retirement also drain the stream outside a render.
    if (gpu_timing_ && gpu_timing_->recording)
        stage_submitter(stream)(std::move(commands), &IntegratorStageProfile::render_final_ms);
    else
        stream << std::move(commands);
}

void Integrator::resolve_gpu_timing() const noexcept {
    if (!gpu_timing_ || !gpu_timing_->recording) return;
    auto &timing = *gpu_timing_;
    timing.recording = false;
    auto &profile = cur_stage_profile_;
    const auto ready = profile.enabled ? profile_clock() : 0;
    if (timing.denoising) {
        std::array<uint64_t, 2> ticks{};
        if (timing.denoise.read(ticks)) denoise_ms_ = elapsed_ms(timing.denoise, ticks[0], ticks[1]);
    }
    if (!profile.enabled || profile.passes.empty()) return;
    timing.ticks.resize(profile.passes.size() * 2);
    auto remaining = std::span(timing.ticks);
    for (const auto &page : timing.pools) {
        if (remaining.empty()) break;
        const size_t count = (std::min)(remaining.size(), size_t(GpuTiming::queries_per_pool));
        if (!page.read(remaining.first(count))) {
            profile = {};
            OC_WARNING("GPU timestamp results unavailable after frame completion");
            return;
        }
        remaining = remaining.subspan(count);
    }
    const auto &pool = timing.pools.front();
    for (size_t i = 0; i < profile.passes.size(); ++i) {
        auto &pass = profile.passes[i];
        pass.ms = elapsed_ms(pool, timing.ticks[2*i], timing.ticks[2*i+1]);
        if (auto field = timing.stages[i]) profile.*field += pass.ms;
    }
    // ReSTIR uses the same transport column as PT in the capture API.
    profile.path_tracing_ms += profile.restir_di_ms + profile.restir_gi_ms;
    static ProfileOutput output;
    output.write(profile, pool, timing.ticks, timing.begin, ready);
}
} // namespace vision
