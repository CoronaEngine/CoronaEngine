#include "dynamic_bindings.h"

#include <host/script/plugin_runtime.h>
#include <nanobind/eval.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <cstdint>
#include <exception>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace Corona::Script::Python {
namespace {

namespace nb = nanobind;

constexpr char capsule_name[] = "CoronaEngine.reflection_value";
constexpr char factory_source[] =
#include "reflection_bindings.inc"
    ;

extern "C" void ABI_CALL collect_dynamic_name(void* user, const reflection_function* function) {
    const char* name = function == nullptr ? nullptr : function->name;
    if (user != nullptr && name != nullptr) {
        static_cast<std::vector<std::string>*>(user)->emplace_back(name);
    }
}

const reflection_api& reflection_service() {
    const auto* host = Plugin::host_api();
    void* token = Plugin::plugin_token();
    const auto* api = host && token && host->get_reflection_api
                          ? host->get_reflection_api(token, ABI_VERSION)
                          : nullptr;
    if (!api || api->header.version != ABI_VERSION || api->header.size < sizeof(reflection_api) ||
        !api->visit_functions || !api->visit_types || !api->invoke || !api->invoke_id ||
        !api->invoke_method || !api->get || !api->set || !api->retain || !api->release) {
        throw std::runtime_error("host reflection service is unavailable");
    }
    return *api;
}

std::vector<std::string> dynamic_names() {
    std::vector<std::string> names;
    if (reflection_service().visit_functions(&collect_dynamic_name, &names) != ABI_OK) {
        throw std::runtime_error("cannot enumerate reflected functions");
    }
    return names;
}

struct OwnedValue {
    const reflection_api* api;
    reflection_value value;

    ~OwnedValue() {
        if (value.handle) api->release(value.handle);
    }
};

const reflection_value& native_value(nb::handle capsule) {
    if (!PyCapsule_IsValid(capsule.ptr(), capsule_name))
        throw std::invalid_argument("expected a reflected value");
    auto* owned = static_cast<OwnedValue*>(PyCapsule_GetPointer(capsule.ptr(), capsule_name));
    if (owned->api != &reflection_service()) throw std::invalid_argument("foreign reflection handle");
    return owned->value;
}

// Text is copied and handles are retained while the host callback still owns the view.
nb::object convert(const reflection_value& v) {
    switch (v.type) {
        case VALUE_MISSING:
        case VALUE_NULL:
        case VALUE_VOID:
            return nb::none();
        case VALUE_BOOL:
            return nb::bool_(v.scalar.boolean != 0);
        case VALUE_INT:
            return nb::int_(v.scalar.integer);
        case VALUE_UINT:
            return nb::int_(v.scalar.unsigned_integer);
        case VALUE_DOUBLE:
            return nb::float_(v.scalar.number);
        case VALUE_STRING:
            return nb::str(v.text ? v.text : "", v.text_size);
        case VALUE_LIST: {
            nb::list result;
            for (size_t i = 0; i < v.count; ++i) result.append(convert(v.items[i]));
            return result;
        }
        case VALUE_MAP: {
            nb::dict result;
            for (size_t i = 0; i < v.count; ++i) result[convert(v.keys[i])] = convert(v.items[i]);
            return result;
        }
        case VALUE_OBJECT:
        case VALUE_STRUCT:
        case VALUE_ENUM: {
            const auto& api = reflection_service();
            auto owner = std::make_unique<OwnedValue>();
            owner->api = &api;
            owner->value = v;
            owner->value.handle = 0;
            if (api.retain(v.handle, &owner->value.handle) != ABI_OK)
                throw std::runtime_error("cannot retain reflected value");
            nb::capsule capsule(owner.get(), capsule_name, [](void* ptr) noexcept {
                delete static_cast<OwnedValue*>(ptr);
            });
            owner.release();
            return nb::make_tuple(v.type_id.serial, capsule, v.type == VALUE_ENUM ? v.scalar.unsigned_integer : 0);
        }
        default:
            throw std::runtime_error("unknown reflection value");
    }
}

// Borrow UTF-8 from the live Python arguments. Array storage is stable through
// recursion and lasts until the synchronous host invocation returns.
struct Arguments {
    std::deque<std::vector<reflection_value>> arrays;

    reflection_value encode(nb::handle argument, unsigned depth = 0) {
        if (depth > 64) throw std::invalid_argument("value nesting exceeds 64");
        reflection_value value{};
        if (argument.is_none()) {
            value.type = depth ? VALUE_NULL : VALUE_MISSING;
        } else if (nb::isinstance<nb::bool_>(argument)) {
            value.type = VALUE_BOOL;
            value.scalar.boolean = nb::cast<bool>(argument) ? 1 : 0;
        } else if (nb::isinstance<nb::int_>(argument)) {
            std::int64_t integer;
            if (nb::try_cast(argument, integer)) {
                value.type = VALUE_INT;
                value.scalar.integer = integer;
            } else {
                value.type = VALUE_UINT;
                value.scalar.unsigned_integer = nb::cast<std::uint64_t>(argument);
            }
        } else if (nb::isinstance<nb::float_>(argument)) {
            value.type = VALUE_DOUBLE;
            value.scalar.number = nb::cast<double>(argument);
        } else if (nb::isinstance<nb::str>(argument)) {
            value.type = VALUE_STRING;
            Py_ssize_t size{};
            value.text = PyUnicode_AsUTF8AndSize(argument.ptr(), &size);
            if (!value.text) nb::raise_python_error();
            value.text_size = size;
        } else if (nb::isinstance<nb::dict>(argument)) {
            value.type = VALUE_MAP;
            auto dict = nb::borrow<nb::dict>(argument);
            auto& keys = arrays.emplace_back();
            auto& items = arrays.emplace_back();
            for (auto [key, item] : dict) {
                if (!nb::isinstance<nb::str>(key)) throw nb::type_error("map keys must be strings");
                keys.push_back(encode(key, depth + 1));
                items.push_back(encode(item, depth + 1));
            }
            value.keys = keys.data();
            value.items = items.data();
            value.count = items.size();
        } else if (nb::isinstance<nb::list>(argument) || nb::isinstance<nb::tuple>(argument)) {
            value.type = VALUE_LIST;
            auto& items = arrays.emplace_back();
            for (auto item : argument) items.push_back(encode(item, depth + 1));
            value.items = items.data();
            value.count = items.size();
        } else {
            if (depth) throw nb::type_error("cannot embed reflected handles in a data container");
            value = native_value(nb::getattr(argument, "_native", nb::none()));
        }
        return value;
    }
};

struct Result {
    nb::object value;
    std::exception_ptr exception;
};

void ABI_CALL receive(void* user, abi_status status, const reflection_value* value, const char* message) noexcept {
    auto& result = *static_cast<Result*>(user);
    try {
        const char* error = message ? message : "reflection call failed";
        if (status == ABI_STALE_HANDLE) {
            PyErr_SetString(PyExc_ReferenceError, error);
            nb::raise_python_error();
        }
        if (status == ABI_NOT_FOUND || status == ABI_INVALID_ARGUMENT) throw std::invalid_argument(error);
        if (status != ABI_OK || !value) throw std::runtime_error(error);
        result.value = convert(*value);
    } catch (...) {
        result.exception = std::current_exception();
    }
}

template <class Operation>
nb::object dispatch(nb::tuple arguments, Operation operation) {
    const auto& api = reflection_service();
    Arguments storage;
    std::vector<reflection_value> values;
    values.reserve(arguments.size());
    for (auto arg : arguments) values.push_back(storage.encode(arg));
    Result result;
    auto status = operation(api, values.data(), values.size(), &result);
    if (result.exception) std::rethrow_exception(result.exception);
    if (status != ABI_OK || !result.value.is_valid()) throw std::runtime_error("host did not deliver a result");
    return result.value;
}

nb::dict metadata(const reflection_metadata* entries, size_t count) {
    nb::dict items;
    for (size_t i = 0; i < count; ++i) items[entries[i].key] = convert(entries[i].value);
    return items;
}

nb::dict describe(const reflection_function& f) {
    nb::dict info;
    nb::list params;
    for (size_t i = 0; i < f.parameter_count; ++i) {
        const auto& p = f.parameters[i];
        params.append(nb::make_tuple(p.name, p.type.serial, p.default_value.type == VALUE_MISSING,
                                     convert(p.default_value)));
    }
    info["params"] = params;
    info["name"] = nb::str(f.name);
    info["id"] = nb::make_tuple(f.id.registry, f.id.serial);
    info["return"] = f.return_type.serial;
    info["variadic"] = bool(f.is_variadic);
    info["metadata"] = metadata(f.metadata, f.metadata_count);
    return info;
}

nb::dict describe(const reflection_type& t) {
    nb::dict info;
    nb::list members, methods;
    auto append = [&](const reflection_member* list, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            const auto& m = list[i];
            members.append(nb::make_tuple(m.name, m.type.serial, bool(m.writable),
                                          metadata(m.metadata, m.metadata_count)));
        }
    };
    append(t.fields, t.field_count);
    append(t.properties, t.property_count);
    for (size_t i = 0; i < t.method_count; ++i) methods.append(describe(t.methods[i]));
    info["members"] = members;
    info["methods"] = methods;
    info["id"] = t.id.serial;
    info["name"] = nb::str(t.name);
    info["kind"] = nb::str(t.kind == REFLECTION_BUILTIN ? "builtin" : t.kind == REFLECTION_ENUMERATION ? "enum"
                                                                                                       : "proxy");
    info["underlying"] = t.underlying_type.serial;
    info["metadata"] = metadata(t.metadata, t.metadata_count);
    info["values"] = metadata(t.values, t.value_count);
    return info;
}

struct Snapshot {
    nb::list items;
    std::exception_ptr error;

    template <class T>
    static void ABI_CALL append(void* user, const T* item) noexcept {
        auto& self = *static_cast<Snapshot*>(user);
        if (self.error) return;
        try {
            self.items.append(describe(*item));
        } catch (...) {
            self.error = std::current_exception();
        }
    }
};

void refresh(nb::handle module) {
    const auto& api = reflection_service();
    Snapshot types, functions;
    if (api.visit_types(Snapshot::append<reflection_type>, &types) != ABI_OK ||
        api.visit_functions(Snapshot::append<reflection_function>, &functions) != ABI_OK)
        throw std::runtime_error("failed to enumerate reflection descriptors");
    if (types.error) std::rethrow_exception(types.error);
    if (functions.error) std::rethrow_exception(functions.error);
    auto state = nb::borrow<nb::dict>(module.attr("_reflection"));
    auto result = state["_build"](module, types.items, functions.items, state["exports"], state["classes"]);
    state["exports"] = result[0];
    state["unpack"] = result[1];
    state["classes"] = result[2];
}
}  // namespace

nb::object read_signal_value(const reflection_value& value) { return convert(value); }

void settle_signal(const plugin_host_api& host, void* token, uint64_t id, bool ok, nb::handle result) {
    Arguments storage;
    auto value = storage.encode(result, 1);
    host.signal_settle(token, id, ok ? 1 : 0, &value);
}

nb::object call_dynamic(const std::string& name, nb::tuple arguments) {
    auto result = dispatch(arguments, [&](const reflection_api& api, auto args, auto size, Result* out) {
        return api.invoke(name.c_str(), args, size, receive, out);
    });
    if (!nb::isinstance<nb::tuple>(result)) return result;
    return nb::module_::import_("CoronaEngine").attr("_reflection")["unpack"](result);
}

void install_dynamic_bindings(nb::module_& module) {
    module.def("dynamic_call", [](const std::string& name, nb::args args) { return call_dynamic(name, args); }, nb::arg("name"), nb::arg("args"));
    module.def("dynamic_functions", &dynamic_names);

    nb::dict state;
    state["__name__"] = module.attr("__name__");
    // PyEval_EvalCode does not insert this key for nested imports.
    state["__builtins__"] = nb::module_::import_("builtins").attr("__dict__");
    state["exports"] = nb::dict();
    state["classes"] = nb::dict();
    state["_invoke_id"] = nb::cpp_function([](uint64_t registry, uint64_t serial, nb::tuple args) {
        return dispatch(args, [&](const reflection_api& api, auto data, auto count, Result* out) {
            return api.invoke_id({registry, serial}, data, count, receive, out);
        });
    });
    state["_method"] = nb::cpp_function([](nb::handle obj, const std::string& name, nb::tuple args) {
        return dispatch(args, [&](const reflection_api& api, auto data, auto count, Result* out) {
            return api.invoke_method(native_value(obj).handle, name.c_str(), data, count, receive, out);
        });
    });
    state["_get"] = nb::cpp_function([](nb::handle obj, const std::string& name) {
        return dispatch(nb::make_tuple(), [&](const reflection_api& api, auto, auto, Result* out) {
            return api.get(native_value(obj).handle, name.c_str(), receive, out);
        });
    });
    state["_set"] = nb::cpp_function([](nb::handle obj, const std::string& name, nb::object value) {
        return dispatch(nb::make_tuple(value), [&](const reflection_api& api, auto data, auto, Result* out) {
            if (value.is_none()) data->type = VALUE_NULL;
            return api.set(native_value(obj).handle, name.c_str(), data, receive, out);
        });
    }, nb::arg("object"), nb::arg("field"), nb::arg("value").none());
    nb::exec(factory_source, state);
    module.attr("_reflection") = state;
    refresh(module);
}

void refresh_dynamic_bindings() {
    if (!Py_IsInitialized()) return;
    nb::gil_scoped_acquire gil;
    if (auto* module = PyDict_GetItemString(PyImport_GetModuleDict(), "CoronaEngine"))
        refresh(nb::handle(module));
}

}  // namespace Corona::Script::Python
