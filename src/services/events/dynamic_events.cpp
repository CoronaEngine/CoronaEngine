#include <services/events/dynamic_events.h>

#include <mutex>
#include <utility>

namespace Corona::Events {

namespace {

std::mutex& event_sink_mutex() {
    static std::mutex mutex;
    return mutex;
}

DynamicEventSink& event_sink() {
    static DynamicEventSink sink;
    return sink;
}

}  // namespace

void set_dynamic_event_sink(DynamicEventSink sink) {
    std::lock_guard lock(event_sink_mutex());
    event_sink() = std::move(sink);
}

void publish_dynamic_event(const std::string& name, const std::string& json) {
    DynamicEventSink sink;
    {
        std::lock_guard lock(event_sink_mutex());
        sink = event_sink();
    }
    if (sink) {
        sink(name, json);
    }
}

}  // namespace Corona::Events
