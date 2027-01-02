#pragma once

#include <any>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <utility>

#include "object_ref.h"

namespace Corona::Reflection {

using Data = nlohmann::json;

// Immutable payloads keep descriptor copies from executing user code under the registry lock.
// A default Value is null. Only a missing payload represents void.
class Value {
   public:
    Value(std::nullptr_t = nullptr) : data_(std::make_shared<const std::any>(nullptr)) {}
    Value(const char* text) : Value(std::string(text)) {}
    Value(std::string_view text) : Value(std::string(text)) {}

    template <class T>
        requires(!std::is_pointer_v<T> && !std::is_same_v<T, Value>)
    Value(T value) : data_(std::make_shared<const std::any>(std::in_place_type<T>, std::move(value))) {}

    static Value void_result() {
        Value value;
        value.data_.reset();
        return value;
    }

    std::type_index type() const { return data_ ? data_->type() : typeid(void); }
    bool is_null() const { return type() == typeid(std::nullptr_t); }
    bool is_void() const { return !data_; }

    template <class T>
    const T* get_if() const { return std::any_cast<T>(data_.get()); }

    template <class T>
    const T& get() const {
        if (!data_) throw std::bad_any_cast();
        return std::any_cast<const T&>(*data_);
    }

   private:
    std::shared_ptr<const std::any> data_;
};

}  // namespace Corona::Reflection
