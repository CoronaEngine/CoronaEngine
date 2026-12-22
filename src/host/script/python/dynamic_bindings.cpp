#include "dynamic_bindings.h"

#include <host/script/plugin_runtime.h>

#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <cctype>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace Corona::Script::Python {
namespace {

namespace nb = nanobind;

// 故意不析构：Python 解释器 finalize 之后再释放 nb::object 会踩到已销毁的运行时。
nb::object* g_module = nullptr;

// The namespace attributes created by the last refresh, so a function group that disappears can
// be removed from the module instead of leaving a stale `CoronaEngine.scene` behind.
std::vector<std::string> g_namespace_groups;

nb::object json_module() {
    return nb::module_::import_("json");
}

nb::object dump_json(nb::handle value) {
    return json_module().attr("dumps")(value);
}

nb::object load_json(const std::string& text) {
    return json_module().attr("loads")(text);
}

std::string to_utf8(nb::handle value) {
    Py_ssize_t length = 0;
    const char* data = PyUnicode_AsUTF8AndSize(value.ptr(), &length);
    if (data == nullptr) {
        PyErr_Clear();
        throw std::runtime_error("expected a string argument");
    }
    return std::string{data, static_cast<std::size_t>(length)};
}

struct DynamicCallOutcome {
    bool called = false;
    abi_status status = ABI_INTERNAL;
    uint32_t type = VALUE_NULL;
    bool boolean = false;
    std::int64_t integer = 0;
    std::uint64_t unsigned_integer = 0;
    double number = 0.0;
    std::string text;
    std::string error;
};

extern "C" void ABI_CALL collect_dynamic_result(void* user, abi_status status,
                                               const reflection_value* result, const char* error) {
    auto* outcome = static_cast<DynamicCallOutcome*>(user);
    outcome->called = true;
    outcome->status = status;
    outcome->error = error == nullptr ? "" : error;
    if (result == nullptr) {
        return;
    }
    outcome->type = result->type;
    switch (result->type) {
        case VALUE_BOOL:
            outcome->boolean = result->scalar.boolean != 0;
            break;
        case VALUE_INT:
            outcome->integer = result->scalar.integer;
            break;
        case VALUE_UINT:
            outcome->unsigned_integer = result->scalar.unsigned_integer;
            break;
        case VALUE_DOUBLE:
            outcome->number = result->scalar.number;
            break;
        case VALUE_STRING:
        case VALUE_JSON:
            outcome->text.assign(result->text == nullptr ? "" : result->text, result->text_size);
            break;
        default:
            break;
    }
}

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
        !api->visit_functions || !api->invoke) {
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

std::vector<reflection_value> from_python_args(nb::tuple arguments, std::vector<std::string>& storage) {
    storage.clear();
    storage.reserve(static_cast<std::size_t>(arguments.size()));
    std::vector<reflection_value> values;
    values.reserve(static_cast<std::size_t>(arguments.size()));

    for (nb::handle argument : arguments) {
        reflection_value value{};
        if (argument.is_none()) {
            value.type = VALUE_MISSING;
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
            storage.push_back(to_utf8(argument));
            value.type = VALUE_STRING;
            value.text = storage.back().data();
            value.text_size = storage.back().size();
        } else if (nb::isinstance<nb::dict>(argument) || nb::isinstance<nb::list>(argument)) {
            storage.push_back(to_utf8(dump_json(argument)));
            value.type = VALUE_JSON;
            value.text = storage.back().data();
            value.text_size = storage.back().size();
        } else {
            throw std::invalid_argument("unsupported argument type");
        }
        values.push_back(value);
    }
    return values;
}

nb::object to_python(const DynamicCallOutcome& outcome) {
    if (!outcome.called) {
        throw std::runtime_error("host dynamic call did not return a result");
    }
    if (outcome.status != ABI_OK) {
        if (outcome.status == ABI_NOT_FOUND || outcome.status == ABI_INVALID_ARGUMENT) {
            throw std::invalid_argument(outcome.error);
        }
        throw std::runtime_error(outcome.error);
    }
    switch (outcome.type) {
        case VALUE_VOID:
        case VALUE_NULL:
            return nb::none();
        case VALUE_BOOL:
            return nb::bool_(outcome.boolean);
        case VALUE_INT:
            return nb::int_(outcome.integer);
        case VALUE_UINT:
            return nb::int_(outcome.unsigned_integer);
        case VALUE_DOUBLE:
            return nb::float_(outcome.number);
        case VALUE_JSON:
            return load_json(outcome.text);
        case VALUE_STRING:
            return nb::str(outcome.text.data(), outcome.text.size());
        default:
            throw std::runtime_error("host returned an unsupported dynamic value");
    }
}

nb::object dispatch(const std::string& name, nb::tuple arguments) {
    const auto& api = reflection_service();
    std::vector<std::string> storage;
    const auto values = from_python_args(arguments, storage);
    DynamicCallOutcome outcome;
    const abi_status status = api.invoke(
        name.c_str(), values.empty() ? nullptr : values.data(), values.size(),
        &collect_dynamic_result, &outcome);
    if (status != ABI_OK) {
        throw std::runtime_error("host dynamic call failed");
    }
    return to_python(outcome);
}

bool is_identifier(const std::string& name) {
    if (name.empty()) {
        return false;
    }
    for (std::size_t i = 0; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (i == 0) {
            if (std::isalpha(c) == 0 && c != '_') {
                return false;
            }
        } else if (std::isalnum(c) == 0 && c != '_') {
            return false;
        }
    }
    return true;
}

}  // namespace

nanobind::object call_dynamic(const std::string& name, nanobind::tuple arguments) {
    return dispatch(name, arguments);
}

void install_dynamic_bindings(nb::module_& module) {
    g_module = new nb::object(module);

    module.def(
        "dynamic_call",
        [](const std::string& name, nb::args arguments) { return dispatch(name, arguments); },
        nb::arg("name"), nb::arg("args"));

    module.def("dynamic_functions", []() { return dynamic_names(); });

    refresh_dynamic_bindings();
}

void refresh_dynamic_bindings() {
    if (g_module == nullptr) {
        return;
    }
    // Refresh runs at module init (GIL held) and may run later from C++ after a plugin registers
    // functions; Ensure is recursive-safe, so pay for it only when the caller does not hold it.
    const bool already_held = PyGILState_Check() != 0;
    const PyGILState_STATE gil = already_held ? PyGILState_LOCKED : PyGILState_Ensure();
    const auto release_gil = [&] {
        if (!already_held) PyGILState_Release(gil);
    };

    try {
        // Dotted names become namespaces: CoronaEngine.scene.create(...). The registry keeps the
        // names, so nothing here is handwritten per interface.
        nb::object types = nb::module_::import_("types");
        std::map<std::string, nb::object> groups;
        std::vector<std::string> group_names;
        for (const auto& function : dynamic_names()) {
            const auto dot = function.find('.');
            if (dot == std::string::npos) {
                if (!is_identifier(function)) {
                    continue;
                }
                const std::string name = function;
                (*g_module).attr(name.c_str()) = nb::cpp_function(
                    [name](nb::args arguments) { return dispatch(name, arguments); });
                continue;
            }
            const std::string group = function.substr(0, dot);
            const std::string leaf = function.substr(dot + 1);
            if (!is_identifier(group) || !is_identifier(leaf)) {
                continue;
            }
            auto it = groups.find(group);
            if (it == groups.end()) {
                it = groups.emplace(group, types.attr("SimpleNamespace")()).first;
                group_names.push_back(group);
            }
            const std::string name = function;
            it->second.attr(leaf.c_str()) = nb::cpp_function(
                [name](nb::args arguments) { return dispatch(name, arguments); },
                nb::name(leaf.c_str()));
        }

        for (auto& [group, namespace_object] : groups) {
            (*g_module).attr(group.c_str()) = namespace_object;
        }

        for (const std::string& stale : g_namespace_groups) {
            if (groups.find(stale) != groups.end()) {
                continue;
            }
            if (PyObject_DelAttrString(g_module->ptr(), stale.c_str()) != 0) {
                PyErr_Clear();
            }
        }
        g_namespace_groups = std::move(group_names);
    } catch (...) {
        release_gil();
        throw;
    }
    release_gil();
}

}  // namespace Corona::Script::Python
