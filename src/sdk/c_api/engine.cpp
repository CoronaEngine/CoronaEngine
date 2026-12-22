#include "internal.h"

#include <exception>
#include <scene_reflection.h>
#include <services/reflection/api.h>

using namespace Corona::Sdk;

namespace {
// Initialization and shutdown are serialized on the SDK host thread.
bool owns_scene_registration = false;
}

const reflection_api* ABI_CALL get_reflection_api(uint32_t version) {
    return Corona::Reflection::api(version);
}

uint32_t abi_version(void) {
    return ABI_VERSION;
}

const char* status_string(abi_status status) {
    switch (status) {
        case ABI_OK: return "Ok";
        case ABI_INVALID_ARGUMENT: return "InvalidArgument";
        case ABI_WRONG_THREAD: return "WrongThread";
        case ABI_STALE_HANDLE: return "StaleHandle";
        case ABI_NOT_FOUND: return "NotFound";
        case ABI_UNSUPPORTED: return "Unsupported";
        case ABI_IO_ERROR: return "IoError";
        case ABI_OUT_OF_MEMORY: return "OutOfMemory";
        case ABI_SHUTTING_DOWN: return "ShuttingDown";
        case ABI_INTERNAL: return "Internal";
        case ABI_NOT_READY: return "NotReady";
        case ABI_BUFFER_TOO_SMALL: return "BufferTooSmall";
        default: return "Unknown";
    }
}

const char* engine_last_error(void) {
    return CApi::last_error_text();
}

abi_status engine_initialize(const engine_desc* desc) {
    return CApi::guarded([&]() -> abi_status {
        if (desc == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "engine descriptor is required");
        }
        const abi_status header_status = CApi::check_header(&desc->header, sizeof(engine_desc));
        if (header_status != ABI_OK) return header_status;
        if ((desc->systems & ~SYSTEMS_SCENE) != 0) {
            return CApi::fail(ABI_INVALID_ARGUMENT,
                              "the scene SDK accepts only scene systems");
        }

        EngineDesc native_desc{};
        corona_engine_desc_default(&native_desc);
        native_desc.systems = desc->systems;
        native_desc.tick_rate = desc->tick_rate;

        const bool already_running = static_cast<bool>(Engine::instance());
        const Status status = Engine::instance().initialize(native_desc);
        if (status != Status::Ok) return CApi::fail_status(status, "initialize");
        if (!owns_scene_registration) {
            try {
                owns_scene_registration = Bridge::register_scene_bridge();
            } catch (...) {
                if (!already_running) Engine::instance().shutdown();
                throw;
            }
            if (!owns_scene_registration) {
                if (!already_running) Engine::instance().shutdown();
                return CApi::fail(ABI_INTERNAL, "scene reflection registration conflict");
            }
        }
        return ABI_OK;
    });
}

abi_status engine_shutdown(void) {
    return CApi::guarded([]() -> abi_status {
        if (owns_scene_registration) {
            Bridge::unregister_scene_bridge();
            owns_scene_registration = false;
        }
        std::exception_ptr failure;
        try {
            Engine::instance().shutdown();
        } catch (...) {
            failure = std::current_exception();
        }
        CApi::scene_registry().clear();
        CApi::object_registry().clear();
        CApi::trigger_events_registry().clear();
        if (failure != nullptr) std::rethrow_exception(failure);
        return ABI_OK;
    });
}

uint8_t engine_initialized(void) {
    try {
        return Engine::instance() ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

abi_status engine_tick(double delta_seconds) {
    return CApi::guarded([&]() -> abi_status {
        Engine::instance().tick(delta_seconds);
        return ABI_OK;
    });
}

abi_status engine_flush(void) {
    return CApi::guarded([]() -> abi_status {
        const Status status = Engine::instance().flush();
        return CApi::fail_status(status, "flush");
    });
}

void engine_request_exit(void) {
    try {
        Engine::instance().request_exit();
    } catch (...) {
        (void)CApi::fail(ABI_INTERNAL, "request_exit failed");
    }
}

uint8_t engine_should_exit(void) {
    try {
        return Engine::instance().should_exit() ? 1 : 0;
    } catch (...) {
        (void)CApi::fail(ABI_INTERNAL, "should_exit failed");
        return 1;
    }
}
