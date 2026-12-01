#pragma once

#include <cstdint>
#include <utility>

namespace Corona::Sdk {

/// Every operation that can fail reports one of these. There is no exception, no bool and no
/// log-only failure path: the caller always gets a status it can branch on.
enum class Status : std::uint32_t {
    Ok = 0,
    InvalidArgument,
    WrongThread,
    StaleHandle,
    NotFound,
    Unsupported,
    IoError,
    OutOfMemory,
    ShuttingDown,
    Internal,
    /// 依赖的异步资源尚未就绪（例如模型还在导入）；稍后重试。
    NotReady,
};

[[nodiscard]] const char* to_string(Status status) noexcept;

/// Either a value or a status, never both. `value()` on a failed result is the caller's bug,
/// which is why the convenient accessor is `value_or`.
template <class T>
class Result {
   public:
    Result(T value) : value_(std::move(value)), status_(Status::Ok) {}
    Result(Status status) : value_{}, status_(status) {}

    [[nodiscard]] explicit operator bool() const noexcept { return status_ == Status::Ok; }
    [[nodiscard]] Status status() const noexcept { return status_; }

    [[nodiscard]] T& value() & { return value_; }
    [[nodiscard]] const T& value() const& { return value_; }
    [[nodiscard]] T&& value() && { return std::move(value_); }

    [[nodiscard]] T value_or(T fallback) const {
        return status_ == Status::Ok ? value_ : std::move(fallback);
    }

   private:
    T value_{};
    Status status_ = Status::Internal;
};

}  // namespace Corona::Sdk