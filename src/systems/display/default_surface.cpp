#include <corona/systems/display/default_surface.h>

#include <atomic>

namespace Corona {

namespace {
std::atomic<void*> g_default_surface{nullptr};
}

void set_default_surface(void* surface) { g_default_surface.store(surface); }

void* get_default_surface() { return g_default_surface.load(); }

}  // namespace Corona
