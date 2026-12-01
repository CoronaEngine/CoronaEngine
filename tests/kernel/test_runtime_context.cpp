// The runtime context owns service instances so they can be created and destroyed on purpose.
// These checks pin the two properties the transition depends on: an owned instance wins over the
// process-wide fallback, and destroying a context hands the previous one back.

#include <corona/kernel/runtime_context.h>
#include <corona/systems/acoustics/acoustics_commands.h>
#include <corona/systems/geometry/geometry_commands.h>

#include <cstdio>

namespace {

int g_failures = 0;

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using Corona::AcousticsCommandChannel;
using Corona::GeometryCommandChannel;
using Corona::RuntimeContext;

}  // namespace

int main() {
    // No context: the accessor falls back to the process-wide instance.
    CHECK(RuntimeContext::current() == nullptr);
    AcousticsCommandChannel* const fallback = &AcousticsCommandChannel::instance();

    {
        RuntimeContext context;
        CHECK(RuntimeContext::current() == &context);

        // An unowned service still resolves to the fallback.
        CHECK(&AcousticsCommandChannel::instance() == fallback);

        auto& owned = context.add<AcousticsCommandChannel>();
        CHECK(RuntimeContext::find<AcousticsCommandChannel>() == &owned);
        CHECK(&AcousticsCommandChannel::instance() == &owned);
        CHECK(&AcousticsCommandChannel::instance() != fallback);

        {
            // A nested context takes over and hands control back when it dies.
            RuntimeContext nested;
            CHECK(RuntimeContext::current() == &nested);
            auto& nested_channel = nested.add<AcousticsCommandChannel>();
            CHECK(&AcousticsCommandChannel::instance() == &nested_channel);
            CHECK(&nested_channel != &owned);
        }
        CHECK(RuntimeContext::current() == &context);
        CHECK(&AcousticsCommandChannel::instance() == &owned);

        // Services are per type: owning one does not create another.
        CHECK(RuntimeContext::find<GeometryCommandChannel>() == nullptr);
        auto& geometry = context.add<GeometryCommandChannel>();
        CHECK(RuntimeContext::find<GeometryCommandChannel>() == &geometry);
    }

    CHECK(RuntimeContext::current() == nullptr);
    CHECK(&AcousticsCommandChannel::instance() == fallback);

    if (g_failures == 0) std::printf("RuntimeContextTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
