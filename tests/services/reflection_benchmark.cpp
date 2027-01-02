#include <abi/bindings/reflection_binding.h>
#include <abi/reflection/api.h>
#include <reflection/core/registry.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace Corona;
namespace Binding = Abi::Binding;
volatile uint64_t checksum;

double median_ns(size_t iterations, auto operation) {
    using Clock = std::chrono::steady_clock;
    std::array<double, 7> samples{};
    for (double& sample : samples) {
        uint64_t total = 0;
        const auto start = Clock::now();
        for (size_t i = 0; i < iterations; ++i) total += operation(i);
        const auto elapsed = Clock::now() - start;
        checksum = total;
        sample = std::chrono::duration<double, std::nano>(elapsed).count() / iterations;
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

void measure(size_t count) {
    Reflection::Registration batch{Reflection::Access::Api};
    std::vector<std::string> names;
    for (size_t i = 0; i < count; ++i) {
        names.push_back("bench.fn" + std::to_string(10000 + i));
        batch.function(names.back(), +[] { return 42; });
    }
    auto owner = Reflection::runtime_registry().commit(std::move(batch));
    if (!owner.ok()) throw std::runtime_error("benchmark registration failed");
    const auto& api = *Reflection::api(ABI_VERSION);
    Binding::Snapshot view(api);
    const auto& fn = view.global(names.back());
    if (view.functions().size() != count || Binding::Frame(view).invoke(fn).scalar.integer != 42)
        throw std::runtime_error("unexpected benchmark fixture");
    auto snapshot = median_ns(12, [&](size_t) { return Binding::Snapshot(api).functions().size(); });
    // Stride coprime to each table size. Keep key construction outside timed loops.
    auto linear = median_ns(32768, [&](size_t i) {
        return Binding::named(view.functions().data(), count, names[(i * 37) % count]).id.serial;
    });
    auto lookup = median_ns(32768, [&](size_t i) { return view.global(names[(i * 37) % count]).id.serial; });
    auto invoke = median_ns(8192, [&](size_t) { return Binding::Frame(view).invoke(fn).scalar.integer; });
    auto both = median_ns(8192, [&](size_t i) {
        return Binding::Frame(view).invoke(view.global(names[(i * 37) % count])).scalar.integer;
    });
    std::printf("%zu,%.1f,%.1f,%.1f,%.1f,%.1f\n", count, snapshot, linear, lookup, invoke, both);
}
}  // namespace

int main() {
    std::puts("globals,snapshot_ns,linear_ns,indexed_ns,cached_invoke_ns,lookup_invoke_ns");
    for (size_t count : {40, 512, 2048}) measure(count);
}
