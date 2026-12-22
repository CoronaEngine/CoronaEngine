#pragma once

#include <cstdint>
#include <memory>

namespace Corona::Reflection {

struct TypeId {
    uint64_t registry{}, serial{};
    bool operator==(const TypeId&) const = default;
};

struct FunctionId {
    uint64_t registry{}, serial{};
    bool operator==(const FunctionId&) const = default;
};

class ObjectRef {
   public:
    TypeId type_id() const { return type_; }

   private:
    friend class Registry;
    TypeId type_;
    std::weak_ptr<void> object_;
};

}  // namespace Corona::Reflection
