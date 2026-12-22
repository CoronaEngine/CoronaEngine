#pragma once

#include <condition_variable>
#include <mutex>
#include <set>

#include "../registry.h"

namespace Corona::Reflection::detail {

struct Entry {
    std::shared_ptr<const FunctionInfo> info;
    std::vector<Parameter> params;
    Invoker invoke;
    std::function<bool(const void*)> alive;
};

struct Batch {
    std::map<std::type_index, std::shared_ptr<const TypeInfo>> types;
    std::map<std::string, std::shared_ptr<const FunctionInfo>, std::less<>> globals;
    std::map<uint64_t, std::shared_ptr<const Entry>> calls;
    std::map<std::type_index, std::shared_ptr<const TypeInfo>> dependencies;
};

struct State {
    uint64_t instance{}, next{};
    std::mutex mutex;
    std::condition_variable idle;
    bool closed{};
    size_t active{};
    std::map<std::thread::id, size_t> callers;
    std::map<uint64_t, std::shared_ptr<Batch>> batches;

    void retire(uint64_t id);
};

std::optional<Value> convert(const Value&, std::type_index, CallContext);

}  // namespace Corona::Reflection::detail
