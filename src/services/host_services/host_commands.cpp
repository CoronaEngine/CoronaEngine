#include <services/host_services/host_commands.h>

#include <mutex>
#include <utility>

namespace Corona::Host {
namespace {

std::mutex& handler_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::function<void()>& show_window_handler() {
    static std::function<void()> handler;
    return handler;
}

}  // namespace

void request_show_window() {
    std::function<void()> handler;
    {
        std::lock_guard lock(handler_mutex());
        handler = show_window_handler();
    }
    if (handler) {
        handler();
    }
}

void set_show_window_handler(std::function<void()> handler) {
    std::lock_guard lock(handler_mutex());
    show_window_handler() = std::move(handler);
}

}  // namespace Corona::Host
