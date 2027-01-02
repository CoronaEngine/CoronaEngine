#pragma once

#include <map>
#include "invocation.h"
#include "registration.h"

namespace Corona::Reflection {

namespace detail {
struct State;
struct Lease;
}

class RegistrationResult {
   public:
    RegistrationResult() = default;
    RegistrationResult(RegistrationResult&&) = default;
    RegistrationResult& operator=(RegistrationResult&&) = default;
    bool ok() const;
    const std::string& error() const { return error_; }
    void reset() { owner_.reset(); }

   private:
    friend class Registry;
    std::shared_ptr<detail::Lease> owner_;
    std::string error_;
};

struct RegistrySnapshot {
    std::map<std::string, std::shared_ptr<const FunctionInfo>> functions;
    std::map<std::string, std::shared_ptr<const TypeInfo>> types;
};

class Registry {
   public:
    Registry();
    ~Registry();
    Registry(const Registry&) = delete;
    Registry& operator=(const Registry&) = delete;

    RegistrySnapshot snapshot(CallContext ctx) const;
    CallResult invoke(const ObjectRef& object, FunctionId id, const Arguments& args, CallContext ctx) const {
        return dispatch(id, &object, args, ctx);
    }
    RegistrationResult commit(Registration&& batch);
    std::shared_ptr<const TypeInfo> find_type(std::string_view name, CallContext ctx = {}) const;
    std::shared_ptr<const TypeInfo> find_type(TypeId id, CallContext ctx = {}) const;
    std::shared_ptr<const TypeInfo> type_of(const Value&, CallContext ctx = {}) const;
    std::vector<std::string> type_names(CallContext ctx = {}) const;
    std::shared_ptr<const FunctionInfo> find_function(std::string_view name, CallContext ctx = {}) const;
    std::vector<std::string> names(CallContext ctx = {}) const;

    CallResult invoke(std::string_view name, const Arguments& args, CallContext ctx = {}) const;
    CallResult invoke(FunctionId id, const Arguments& args, CallContext ctx = {}) const;

    template <class T>
    ObjectRef observe(std::weak_ptr<T> ptr) const {
        ObjectRef ref;
        ref.type_ = object_type(typeid(T));
        ref.object_ = ptr;
        return ref;
    }

    CallResult invoke(const ObjectRef&, std::string_view method, const Arguments&, CallContext = {}) const;
    CallResult get(const ObjectRef&, std::string_view property, CallContext = {}) const;
    CallResult set(const ObjectRef&, std::string_view property, Value value, CallContext = {}) const;

    void close();

   private:
    std::shared_ptr<detail::State> state_;
    TypeId object_type(std::type_index type) const;
    CallResult dispatch(FunctionId, const ObjectRef*, const Arguments&, CallContext) const;
    CallResult access(const ObjectRef&, std::string_view, const Arguments&, CallContext) const;
};

Registry& runtime_registry();

}  // namespace Corona::Reflection
