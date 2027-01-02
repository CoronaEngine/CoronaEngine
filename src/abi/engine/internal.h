#pragma once

#include <CoronaEngine.h>
#include <CoronaEngineC.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Corona::Sdk::CApi {

void clear_error() noexcept;
const char* last_error_text() noexcept;
abi_status fail(abi_status status, const char* message) noexcept;
abi_status fail_status(Corona::Sdk::Status status, const char* context) noexcept;
abi_status check_header(const struct_header* header, std::size_t minimum_size) noexcept;
template <class Fn>
abi_status guarded(Fn&& fn) noexcept {
    try {
        clear_error();
        return fn();
    } catch (const std::invalid_argument& error) {
        return fail(ABI_INVALID_ARGUMENT, error.what());
    } catch (const std::exception& error) {
        return fail(ABI_INTERNAL, error.what());
    } catch (...) {
        return fail(ABI_INTERNAL, "unknown exception");
    }
}

}  // namespace Corona::Sdk::CApi
