#pragma once

#include "api.h"
#include <abi/data.h>
#include "registry.h"

namespace Corona::Reflection::detail {
class ValueViews {
   public:
    ValueViews() = default;
    ValueViews(const ValueViews&) = delete;
    ~ValueViews();
    reflection_value encode(const Value& value);

   private:
    Abi::Views views_;
    std::vector<uint64_t> borrowed_;
};
abi_status ABI_CALL visit_functions(reflection_visit_fn, void*) noexcept;
abi_status ABI_CALL visit_types(reflection_type_visit_fn, void*) noexcept;
}  // namespace Corona::Reflection::detail
