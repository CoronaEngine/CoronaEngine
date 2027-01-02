#pragma once

#include "function.h"

namespace Corona::Reflection {

enum class ErrorCode { None,
                       MissingFunction,
                       Visibility,
                       Thread,
                       Argument,
                       Object,
                       Exception,
                       Closed };

class CallResult {
   public:
    CallResult(Value value) : value_(std::move(value)) {}
    CallResult(ErrorCode code, std::string message, std::string name,
               std::optional<size_t> index = {})
        : code_(code), error_(std::move(message)), name_(std::move(name)), index_(index) {}

    bool ok() const { return code_ == ErrorCode::None; }
    const Value& value() const { return value_.value(); }
    ErrorCode code() const { return code_; }
    const std::string& error() const { return error_; }
    const std::string& function_name() const { return name_; }
    std::optional<size_t> parameter_index() const { return index_; }

   private:
    std::optional<Value> value_;
    ErrorCode code_ = ErrorCode::None;
    std::string error_, name_;
    std::optional<size_t> index_;
};

using Arguments = std::vector<std::optional<Value>>;

}  // namespace Corona::Reflection
