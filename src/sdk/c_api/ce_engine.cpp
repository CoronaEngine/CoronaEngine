#include "ce_internal.h"

#include <exception>

using namespace Corona::Sdk;

uint32_t ce_abi_version(void) {
    return CE_ABI_VERSION;
}

const char* ce_status_string(ce_status status) {
    switch (status) {
        case CE_OK: return "Ok";
        case CE_INVALID_ARGUMENT: return "InvalidArgument";
        case CE_WRONG_THREAD: return "WrongThread";
        case CE_STALE_HANDLE: return "StaleHandle";
        case CE_NOT_FOUND: return "NotFound";
        case CE_UNSUPPORTED: return "Unsupported";
        case CE_IO_ERROR: return "IoError";
        case CE_OUT_OF_MEMORY: return "OutOfMemory";
        case CE_SHUTTING_DOWN: return "ShuttingDown";
        case CE_INTERNAL: return "Internal";
        case CE_NOT_READY: return "NotReady";
        case CE_BUFFER_TOO_SMALL: return "BufferTooSmall";
        default: return "Unknown";
    }
}

const char* ce_last_error(void) {
    return CApi::last_error_text();
}

ce_status ce_initialize(const ce_engine_desc* desc) {
    return CApi::guarded([&]() -> ce_status {
        if (desc == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "engine descriptor is required");
        }
        const ce_status header_status = CApi::check_header(&desc->header, sizeof(ce_engine_desc));
        if (header_status != CE_OK) return header_status;
        if ((desc->systems & ~CE_SYSTEMS_SCENE) != 0) {
            return CApi::fail(CE_INVALID_ARGUMENT,
                              "the scene SDK accepts only scene systems");
        }

        EngineDesc engine_desc{};
        corona_engine_desc_default(&engine_desc);
        engine_desc.systems = desc->systems;
        engine_desc.tick_rate = desc->tick_rate;

        const Status status = Engine::instance().initialize(engine_desc);
        return CApi::fail_status(status, "initialize");
    });
}

ce_status ce_shutdown(void) {
    return CApi::guarded([]() -> ce_status {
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
        return CE_OK;
    });
}

uint8_t ce_initialized(void) {
    try {
        return Engine::instance() ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

ce_status ce_tick(double delta_seconds) {
    return CApi::guarded([&]() -> ce_status {
        Engine::instance().tick(delta_seconds);
        return CE_OK;
    });
}

ce_status ce_flush(void) {
    return CApi::guarded([]() -> ce_status {
        const Status status = Engine::instance().flush();
        return CApi::fail_status(status, "flush");
    });
}

void ce_request_exit(void) {
    try {
        Engine::instance().request_exit();
    } catch (...) {
        (void)CApi::fail(CE_INTERNAL, "request_exit failed");
    }
}

uint8_t ce_should_exit(void) {
    try {
        return Engine::instance().should_exit() ? 1 : 0;
    } catch (...) {
        (void)CApi::fail(CE_INTERNAL, "should_exit failed");
        return 1;
    }
}
