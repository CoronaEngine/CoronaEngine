#include "dynamic_bindings.h"

#include "runtime_context.h"

#include <boost/pfr/core.hpp>
#include <boost/pfr/core_name.hpp>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/pair.h>
#include <nanobind/eval.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <cstdint>
#include <exception>
#include <bindings/reflection_binding.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace Corona::Script::Python {
namespace {

namespace nb = nanobind;
namespace Binding = Corona::Abi::Binding;
using Binding::OwnedValue;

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
    return Binding::checked(api);
}

using Snapshot = std::shared_ptr<const Binding::Snapshot>;

Snapshot snapshot() {
    return std::make_shared<Binding::Snapshot>(reflection_service());
}

const reflection_value& native_value(nb::handle capsule) {
    if (!PyCapsule_IsValid(capsule.ptr(), capsule_name))
        throw std::invalid_argument("expected a reflected value");
    auto* owned = static_cast<OwnedValue*>(PyCapsule_GetPointer(capsule.ptr(), capsule_name));
    if (owned->source != &reflection_service()) throw std::invalid_argument("foreign reflection handle");
    return owned->value;
}

struct PythonOutput {
    using Value = nb::object;
    static auto null() { return nb::none(); }
    static auto scalar(auto value) { return nb::cast(value); }
    static auto text(const char* data, size_t size) { return nb::str(data, size); }
    static auto list() { return nb::list(); }
    static auto map() { return nb::dict(); }
    static void append(nb::list& list, nb::object item) { list.append(item); }

    static nb::object reflected(const reflection_value& v) {
        auto owner = std::make_unique<OwnedValue>(reflection_service(), v);
        nb::capsule capsule(owner.get(), capsule_name, [](void* ptr) noexcept {
            delete static_cast<OwnedValue*>(ptr);
        });
        owner.release();
        return nb::make_tuple(reflection_key(v.type_id), capsule, v.type == VALUE_ENUM ? v.scalar.unsigned_integer : 0);
    }
};

nb::object convert(const reflection_value& v) {
    return Binding::project(v, PythonOutput{});
}

// Borrow UTF-8 from the live Python arguments. Array storage is stable through
// recursion and lasts until the synchronous host invocation returns.
struct Arguments : Binding::Frame {
    using Binding::Frame::Frame;

    reflection_value encode(nb::handle argument, unsigned depth = 0) {
        if (depth > 64) throw std::invalid_argument("value nesting exceeds 64");
        reflection_value value{};
        if (argument.is_none()) {
            value.type = VALUE_NULL;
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
            Py_ssize_t size{};
            auto text = PyUnicode_AsUTF8AndSize(argument.ptr(), &size);
            if (!text) nb::raise_python_error();
            return Binding::string_value({text, static_cast<size_t>(size)});
        } else if (nb::isinstance<nb::dict>(argument)) {
            return collection(true, [&](auto& items, auto& keys) {
                for (auto [key, item] : nb::borrow<nb::dict>(argument)) {
                    if (!nb::isinstance<nb::str>(key)) throw nb::type_error("map keys must be strings");
                    keys.push_back(encode(key, depth + 1));
                    items.push_back(encode(item, depth + 1));
                }
            });
        } else if (nb::isinstance<nb::list>(argument) || nb::isinstance<nb::tuple>(argument)) {
            return collection(false, [&](auto& items, auto&) {
                for (auto item : argument) items.push_back(encode(item, depth + 1));
            });
        } else {
            value = native_value(nb::getattr(argument, "_native", nb::none()));
        }
        return value;
    }
};

nb::object dispatch(auto operation) {
    try {
        return convert(operation());
    } catch (const Binding::ArgumentError& e) {
        throw nb::type_error(e.what());
    } catch (const Binding::Error& e) {
        if (e.status == ABI_STALE_HANDLE) {
            PyErr_SetString(PyExc_ReferenceError, e.what());
            nb::raise_python_error();
        }
        if (e.status == ABI_NOT_FOUND || e.status == ABI_INVALID_ARGUMENT)
            throw std::invalid_argument(e.what());
        throw;
    }
}

nb::object invoke(const Binding::Snapshot& view, const reflection_function& f,
                  uint64_t instance, nb::tuple args, nb::dict kwargs,
                  std::span<const std::string> aliases, size_t limit, std::string_view binary) {
    Arguments storage(view);
    std::vector<std::string> keywords;
    for (auto [key, value] : kwargs) {
        Py_ssize_t size{};
        const char* text = PyUnicode_AsUTF8AndSize(key.ptr(), &size);
        if (!text) nb::raise_python_error();
        keywords.emplace_back(text, static_cast<size_t>(size));
    }
    auto encode = [&](reflection_id type, nb::handle arg, std::string_view name) {
        // Legacy non-optional arguments treat None as an omitted default.
        if (arg.ptr() == Py_Ellipsis || (arg.is_none() &&
            (!type.serial || view.type(type).kind != REFLECTION_OPTIONAL)))
            return reflection_value{VALUE_MISSING};
        // Borrow exactly the byte count, including embedded NULs. All other
        // strings follow the normal UTF-8 conversion in Arguments::encode.
        if (!binary.empty() && name == binary) {
            if (!nb::isinstance<nb::bytes>(arg)) throw nb::type_error("expected bytes");
            return Binding::string_value({PyBytes_AS_STRING(arg.ptr()),
                                          static_cast<size_t>(PyBytes_GET_SIZE(arg.ptr()))});
        }
        if (nb::isinstance<nb::bytes>(arg)) throw nb::type_error("unexpected bytes argument");
        return storage.encode(arg);
    };
    return dispatch([&] {
        auto values = Binding::bind_arguments(f, args.size(), keywords,
            [&](reflection_id type, size_t i) {
                return encode(type, args[i], i < aliases.size() ? std::string_view(aliases[i]) : std::string_view{});
            },
            [&](reflection_id type, const std::string& key) { return encode(type, kwargs[key.c_str()], key); },
            aliases, limit);
        return storage.invoke(f, instance, values);
    });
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
    info["bind"] = nb::cpp_function([view, fn = &f](std::vector<std::string> names, size_t limit, std::string binary) {
        return nb::cpp_function([view, fn, names = std::move(names), limit, binary = std::move(binary)]
                                (nb::handle obj, nb::tuple args, nb::dict kwargs) {
            return invoke(*view, *fn, obj.is_none() ? 0 : native_value(obj).handle, args, kwargs, names, limit, binary);
        }, nb::arg("instance").none(), nb::arg("args"), nb::arg("kwargs"));
    });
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
                const auto& instance = native_value(obj);
                Arguments storage(*view);
                if (!args.size()) return dispatch([&] { return storage.get(*field, instance); });
                if (args.size() != 1) throw nb::type_error("invalid member write");
                return dispatch([&] { return storage.set(*field, instance, storage.encode(args[0])); });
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

// Run only side-effect-free projections. Never unwind Python exceptions through C.
nb::object read_consistent(nb::callable project) {
    const auto& api = reflection_service();
    if (api.header.size < sizeof(reflection_api) || !api.read_consistent)
        throw std::runtime_error("reflection service lacks consistent reads");
    struct Call {
        nb::callable project;
        nb::object result;
        std::exception_ptr error;
    };
    for (int attempt = 0; attempt < 3; ++attempt) {
        Call call{project, {}, {}};
        const auto status = api.read_consistent([](void* context) noexcept -> abi_status {
            auto& call = *static_cast<Call*>(context);
            try {
                call.result = call.project();
                return ABI_OK;
            } catch (...) {
                call.error = std::current_exception();
                return ABI_INTERNAL;
            }
        }, &call);
        if (status == ABI_NOT_READY) continue;
        if (call.error) std::rethrow_exception(call.error);
        if (status != ABI_OK) throw std::runtime_error("reflection read failed");
        return call.result;
    }
    throw std::runtime_error("scene changed repeatedly during read");
}

template<class Service>
void project_service(nb::handle context, const Service& service) {
    boost::pfr::for_each_field(service, [&](auto callback, auto index) {
        constexpr auto name = boost::pfr::get_name<decltype(index)::value, Service>();
        if (nb::hasattr(context, name.data())) throw std::logic_error("duplicate runtime service name");
        context.attr(name.data()) = nb::cpp_function(callback, nb::name(name.data()));
    });
}

void refresh(nb::handle module) {
    auto view = snapshot();
    nb::list types, functions;
    for (const auto& type : view->all_types()) types.append(describe(view, type));
    for (const auto& fn : view->functions()) functions.append(describe(view, fn));
    auto state = nb::borrow<nb::dict>(module.attr("_reflection"));
    auto result = state["_build"](module, types, functions, state["exports"], state["classes"]);
    state["exports"] = result[0];
    state["classes"] = result[1];
}
}  // namespace

void install_dynamic_bindings(nb::module_& module) {
    auto context = nb::module_::import_("types").attr("SimpleNamespace")();
    std::apply([&](const auto&... services) { (project_service(context, services), ...); }, runtime_context());
    module.attr("_context") = context;

    nb::dict state;
    state["__name__"] = module.attr("__name__");
    // PyEval_EvalCode does not insert this key for nested imports.
    state["__builtins__"] = nb::module_::import_("builtins").attr("__dict__");
    state["read_consistent"] = nb::cpp_function(&read_consistent);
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
