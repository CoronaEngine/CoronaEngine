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

nb::tuple reflection_key(reflection_id id) {
    return nb::make_tuple(id.registry, id.serial);
}

constexpr char capsule_name[] = "CoronaEngine.reflection_value";
constexpr char factory_source[] =
#include "reflection_bindings.inc"
    ;

const reflection_api& reflection_service() {
    const auto* host = Plugin::host_api();
    void* token = Plugin::plugin_token();
    const auto* api = host && token && host->get_reflection_api
                          ? host->get_reflection_api(token, ABI_VERSION)
                          : nullptr;
    if (!api || api->header.version != ABI_VERSION || api->header.size < sizeof(reflection_api) ||
        !api->acquire_snapshot || !api->release_snapshot || !api->release_result ||
        !api->retain || !api->release) {
        throw std::runtime_error("host reflection service is unavailable");
    }
    return *api;
}

using Snapshot = std::shared_ptr<const reflection_snapshot>;

Snapshot snapshot() {
    const auto& api = reflection_service();
    const reflection_snapshot* view = nullptr;
    if (api.acquire_snapshot(&view) != ABI_OK || !view)
        throw std::runtime_error("cannot acquire reflection snapshot");
    return Snapshot(view, api.release_snapshot);
}

std::vector<std::string> dynamic_names() {
    auto view = snapshot();
    std::vector<std::string> names;
    for (size_t i = 0; i < view->function_count; ++i) names.emplace_back(view->functions[i].name);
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

// Text is copied and handles are retained while the snapshot or result still owns the view.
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
            return nb::make_tuple(reflection_key(v.type_id), capsule, v.type == VALUE_ENUM ? v.scalar.unsigned_integer : 0);
        }
        default:
            throw std::runtime_error("unknown reflection value");
    }
}

// Borrow UTF-8 from the live Python arguments. Array storage is stable through
// recursion and lasts until the synchronous host invocation returns.
struct Arguments {
    bool allow_handles = true;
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
            if (!allow_handles) throw nb::type_error("cannot embed reflected handles in signal data");
            value = native_value(nb::getattr(argument, "_native", nb::none()));
        }
        return value;
    }
};

template <class Operation>
nb::object dispatch(Operation operation) {
    const auto& api = reflection_service();
    const reflection_result* out = nullptr;
    auto status = operation(&out);
    std::unique_ptr<const reflection_result, decltype(api.release_result)> result(out, api.release_result);
    const char* error = out && out->error ? out->error : "reflection call failed";
    if (status == ABI_STALE_HANDLE) {
        PyErr_SetString(PyExc_ReferenceError, error);
        nb::raise_python_error();
    }
    if (status == ABI_NOT_FOUND || status == ABI_INVALID_ARGUMENT) throw std::invalid_argument(error);
    if (status != ABI_OK || !out) throw std::runtime_error(error);
    return convert(out->value);
}

nb::object invoke(const reflection_snapshot& view, const reflection_function& f,
                  uint64_t instance, nb::tuple arguments) {
    Arguments storage;
    std::vector<reflection_value> values;
    values.reserve(arguments.size());
    for (auto arg : arguments) {
        reflection_value value{};
        if (arg.ptr() == Py_Ellipsis) {
            value.type = VALUE_MISSING;
        } else {
            value = storage.encode(arg);
            // Legacy non-optional arguments treat None as an omitted default.
            if (arg.is_none() && values.size() < f.parameter_count) {
                const auto id = f.parameters[values.size()].type;
                for (size_t i = 0; i < view.type_count; ++i) {
                    const auto& type = view.types[i];
                    if (type.id.registry == id.registry && type.id.serial == id.serial) {
                        if (type.kind == REFLECTION_OPTIONAL) value.type = VALUE_NULL;
                        break;
                    }
                }
            }
        }
        values.push_back(value);
    }
    return dispatch([&](auto out) { return f.invoke(&f, instance, values.data(), values.size(), out); });
}

nb::dict metadata(const reflection_metadata* entries, size_t count) {
    nb::dict items;
    for (size_t i = 0; i < count; ++i) items[entries[i].key] = convert(entries[i].value);
    return items;
}

nb::dict describe(const Snapshot& view, const reflection_function& f) {
    nb::dict info;
    nb::list params;
    for (size_t i = 0; i < f.parameter_count; ++i) {
        const auto& p = f.parameters[i];
        params.append(nb::make_tuple(p.name, reflection_key(p.type), p.default_value.type == VALUE_MISSING,
                                     convert(p.default_value)));
    }
    info["invoke"] = nb::cpp_function([view, fn = &f](nb::handle obj, nb::tuple args) {
        return invoke(*view, *fn, obj.is_none() ? 0 : native_value(obj).handle, args);
    }, nb::arg("instance").none(), nb::arg("args"));
    info["params"] = params;
    info["name"] = nb::str(f.name);
    info["id"] = reflection_key(f.id);
    info["owner"] = reflection_key(f.owner);
    info["return"] = reflection_key(f.return_type);
    info["variadic"] = bool(f.is_variadic);
    info["is_const"] = bool(f.is_const);
    info["thread_bound"] = bool(f.thread_bound);
    info["metadata"] = metadata(f.metadata, f.metadata_count);
    return info;
}

nb::dict describe(const Snapshot& view, const reflection_type& t) {
    nb::dict info;
    nb::list members, methods;
    auto append = [&](const reflection_member* list, size_t count, const char* kind) {
        for (size_t i = 0; i < count; ++i) {
            const auto& m = list[i];
            auto access = nb::cpp_function([view, field = &m](nb::handle obj, nb::tuple args) {
                auto instance = native_value(obj).handle;
                if (!args.size())
                    return dispatch([&](auto out) { return field->get(field, instance, out); });
                if (!field->set || args.size() != 1) throw nb::type_error("invalid member write");
                Arguments storage;
                auto value = storage.encode(args[0]);
                if (args[0].is_none()) value.type = VALUE_NULL;
                return dispatch([&](auto out) { return field->set(field, instance, &value, out); });
            });
            members.append(nb::make_tuple(m.name, kind, reflection_key(m.owner), reflection_key(m.type), bool(m.set),
                                          metadata(m.metadata, m.metadata_count), access));
        }
    };
    append(t.fields, t.field_count, "field");
    append(t.properties, t.property_count, "property");
    for (size_t i = 0; i < t.method_count; ++i) methods.append(describe(view, t.methods[i]));
    info["members"] = members;
    info["methods"] = methods;
    info["id"] = reflection_key(t.id);
    info["name"] = nb::str(t.name);
    switch (t.kind) {
        case REFLECTION_BUILTIN: info["kind"] = nb::str("builtin"); break;
        case REFLECTION_ENUMERATION: info["kind"] = nb::str("enum"); break;
        case REFLECTION_STRUCTURE: info["kind"] = nb::str("structure"); break;
        case REFLECTION_OBJECT: info["kind"] = nb::str("object"); break;
        case REFLECTION_LIST: info["kind"] = nb::str("list"); break;
        case REFLECTION_MAP: info["kind"] = nb::str("map"); break;
        case REFLECTION_OPTIONAL: info["kind"] = nb::str("optional"); break;
        default: throw std::runtime_error("unknown reflection type kind");
    }
    info["underlying"] = reflection_key(t.underlying_type);
    info["metadata"] = metadata(t.metadata, t.metadata_count);
    info["values"] = metadata(t.values, t.value_count);
    return info;
}

void refresh(nb::handle module) {
    auto view = snapshot();
    nb::list types, functions;
    for (size_t i = 0; i < view->type_count; ++i) types.append(describe(view, view->types[i]));
    for (size_t i = 0; i < view->function_count; ++i) functions.append(describe(view, view->functions[i]));
    auto state = nb::borrow<nb::dict>(module.attr("_reflection"));
    auto result = state["_build"](module, types, functions, state["exports"], state["classes"]);
    state["exports"] = result[0];
    state["unpack"] = result[1];
    state["classes"] = result[2];
}
}  // namespace

nb::object read_signal_value(const reflection_value& value) { return convert(value); }

void settle_signal(const plugin_host_api& host, void* token, uint64_t id, bool ok, nb::handle result) {
    Arguments storage;
    storage.allow_handles = false;
    auto value = storage.encode(result, 1);
    host.signal_settle(token, id, ok ? 1 : 0, &value);
}

nb::object call_dynamic(const std::string& name, nb::tuple arguments) {
    auto view = snapshot();
    const reflection_function* fn = nullptr;
    for (size_t i = 0; i < view->function_count; ++i)
        if (name == view->functions[i].name) {
            fn = &view->functions[i];
            break;
        }
    if (!fn) throw std::invalid_argument("unknown function: " + name);
    auto result = invoke(*view, *fn, 0, arguments);
    if (!nb::isinstance<nb::tuple>(result) && !nb::isinstance<nb::list>(result) &&
        !nb::isinstance<nb::dict>(result)) return result;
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
