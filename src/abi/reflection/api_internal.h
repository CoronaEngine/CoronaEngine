#pragma once

#include <abi/bindings/data.h>

#include "api.h"
#include <reflection/core/registry.h>

namespace Corona::Reflection::detail {
class ValueViews {
   public:
    ValueViews() = default;
    ValueViews(const ValueViews&) = delete;
    ~ValueViews();
    reflection_value encode(const Value& value, unsigned depth = 0);

   private:
    Abi::Views views_;
    std::deque<Elements> elements_;
    std::deque<std::vector<reflection_value>> arrays_;
    std::vector<uint64_t> borrowed_;
};
abi_status ABI_CALL acquire_snapshot(const reflection_snapshot**) noexcept;
void ABI_CALL release_snapshot(const reflection_snapshot*) noexcept;
abi_status ABI_CALL invoke(const reflection_function*, uint64_t, const reflection_value*, size_t,
                           const reflection_result**) noexcept;
abi_status ABI_CALL get(const reflection_member*, uint64_t, const reflection_result**) noexcept;
abi_status ABI_CALL set(const reflection_member*, uint64_t, const reflection_value*, const reflection_result**) noexcept;
}  // namespace Corona::Reflection::detail
