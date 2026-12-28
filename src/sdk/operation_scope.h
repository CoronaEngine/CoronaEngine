#pragma once

#include <string>
#include <utility>

namespace Corona::Sdk::detail {
// Both the editor binding and the full SDK are linked into the host. This
// correlation label has no role in access control or conflict arbitration.
inline thread_local std::string operation_id;

struct OperationScope {
    explicit OperationScope(std::string id) : previous(std::exchange(operation_id, std::move(id))) {}
    ~OperationScope() { operation_id = std::move(previous); }
    OperationScope(const OperationScope&) = delete;
    OperationScope& operator=(const OperationScope&) = delete;

   private:
    std::string previous;
};
}  // namespace Corona::Sdk::detail
