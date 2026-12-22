#include <services/events/dynamic_events.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>

namespace {

int g_failures = 0;

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

}  // namespace

int main() {
    using namespace Corona::Events;

    set_dynamic_event_sink({});
    publish_dynamic_event("before", "{}");  // no sink: dropped, must not crash

    std::atomic<int> calls{0};
    std::string seen_name;
    std::string seen_json;
    std::thread::id seen_thread;
    set_dynamic_event_sink([&](const std::string& name, const std::string& json) {
        ++calls;
        seen_name = name;
        seen_json = json;
        seen_thread = std::this_thread::get_id();
    });

    publish_dynamic_event("scene.changed", R"({"scene":1})");
    CHECK(calls.load() == 1);
    CHECK(seen_name == "scene.changed");
    CHECK(seen_json == R"({"scene":1})");
    CHECK(seen_thread == std::this_thread::get_id());

    set_dynamic_event_sink({});
    publish_dynamic_event("after", "{}");
    CHECK(calls.load() == 1);

    int self_disconnecting_calls = 0;
    set_dynamic_event_sink([&](const std::string&, const std::string&) {
        ++self_disconnecting_calls;
        set_dynamic_event_sink({});
    });
    publish_dynamic_event("disconnect", "{}");
    publish_dynamic_event("after disconnect", "{}");
    CHECK(self_disconnecting_calls == 1);

    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    return 0;
}
