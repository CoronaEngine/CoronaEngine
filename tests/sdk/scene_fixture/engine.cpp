#include "internal.h"

using namespace Corona::Sdk;

namespace {
const engine_api* service() { return get_engine_api(ABI_VERSION); }
}

const char* status_string(abi_status code) { return service()->status_string(code); }
const char* engine_last_error() { return service()->last_error(); }
void engine_desc_default(engine_desc* desc, size_t size) { service()->desc_default(desc, size); }
abi_status engine_initialize(const engine_desc* desc) { return service()->initialize(desc); }
abi_status engine_shutdown() {
    auto status = service()->shutdown();
    CApi::scene_registry().clear();
    CApi::object_registry().clear();
    CApi::trigger_events_registry().clear();
    return status;
}
uint8_t engine_initialized() { return service()->initialized(); }
abi_status engine_tick(double dt) { return service()->tick(dt); }
abi_status engine_flush() { return service()->flush(); }
void engine_request_exit() { service()->request_exit(); }
uint8_t engine_should_exit() { return service()->should_exit(); }
