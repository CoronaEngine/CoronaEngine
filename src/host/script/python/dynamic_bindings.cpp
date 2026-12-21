#include "dynamic_bindings.h"

#include <services/dynamic_binding/dynamic_binding.h>

#include <nanobind/stl/string.h>

#include <cctype>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace Corona::Script::Python {
namespace {

namespace nb = nanobind;
using Corona::DynamicBinding::DynamicArgs;
using Corona::DynamicBinding::DynamicFuncDesc;
using Corona::DynamicBinding::DynamicFunctionRegistry;
using Corona::DynamicBinding::DynamicValue;
using Corona::DynamicBinding::JsonText;
using Corona::DynamicBinding::prepare_arguments;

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

/// Python str -> UTF-8. Uses the CPython API rather than a nanobind cast: the cast path
/// depends on the STL caster being visible to every translation unit that converts, and the
/// engine's UI build (where this module is compiled when CEF is on) failed it with "bad cast".
std::string to_utf8(nb::handle value) {
    Py_ssize_t length = 0;
    const char* data = PyUnicode_AsUTF8AndSize(value.ptr(), &length);
    if (data == nullptr) {
        PyErr_Clear();
        throw std::runtime_error("expected a string argument");
    }
    return std::string{data, static_cast<std::size_t>(length)};
}

/// Python 值 → DynamicValue。nullopt 表示 None/缺失；不支持的类型报错而不是静默变 None。
std::optional<DynamicValue> from_python(nb::handle value) {
    if (value.is_none()) {
        return std::nullopt;
    }
    if (nb::isinstance<nb::bool_>(value)) {
        return DynamicValue{nb::cast<bool>(value)};
    }
    if (nb::isinstance<nb::int_>(value)) {
        return DynamicValue{nb::cast<std::int64_t>(value)};
    }
    if (nb::isinstance<nb::float_>(value)) {
        return DynamicValue{nb::cast<double>(value)};
    }
    if (nb::isinstance<nb::str>(value)) {
        return DynamicValue{to_utf8(value)};
    }
    if (nb::isinstance<nb::dict>(value) || nb::isinstance<nb::list>(value)) {
        const auto text = to_utf8(dump_json(value));
        return DynamicValue{JsonText{text}};
    }
    throw std::invalid_argument("unsupported argument type");
}

nb::object to_python(const DynamicValue& value) {
    if (std::holds_alternative<std::monostate>(value)) {
        return nb::none();
    }
    if (const auto* boolean = std::get_if<bool>(&value)) {
        return nb::bool_(*boolean);
    }
    if (const auto* integer = std::get_if<std::int64_t>(&value)) {
        return nb::int_(*integer);
    }
    if (const auto* number = std::get_if<double>(&value)) {
        return nb::float_(*number);
    }
    if (const auto* text = std::get_if<JsonText>(&value)) {
        return load_json(text->text);
    }
    return nb::str(std::get<std::string>(value).c_str());
}

nb::object dispatch(const std::string& name, nb::tuple arguments) {
    const auto desc = DynamicFunctionRegistry::instance().find(name);
    if (!desc) {
        throw std::invalid_argument("unknown function: " + name);
    }

    std::vector<std::optional<DynamicValue>> raw;
    raw.reserve(static_cast<std::size_t>(arguments.size()));
    for (nb::handle argument : arguments) {
        raw.push_back(from_python(argument));
    }

    std::string error;
    const auto prepared = prepare_arguments(*desc, raw, error);
    if (!prepared) {
        throw std::invalid_argument(error);
    }
    return to_python(desc->callback(*prepared));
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

    module.def("dynamic_functions", []() {
        std::vector<std::string> names;
        for (const auto& function : DynamicFunctionRegistry::instance().snapshot()) {
            names.push_back(function.name);
        }
        return names;
    });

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
        for (const auto& function : DynamicFunctionRegistry::instance().snapshot()) {
            const auto dot = function.name.find('.');
            if (dot == std::string::npos) {
                if (!is_identifier(function.name)) {
                    continue;
                }
                const std::string name = function.name;
                (*g_module).attr(name.c_str()) = nb::cpp_function(
                    [name](nb::args arguments) { return dispatch(name, arguments); });
                continue;
            }
            const std::string group = function.name.substr(0, dot);
            const std::string leaf = function.name.substr(dot + 1);
            if (!is_identifier(group) || !is_identifier(leaf)) {
                continue;
            }
            auto it = groups.find(group);
            if (it == groups.end()) {
                it = groups.emplace(group, types.attr("SimpleNamespace")()).first;
                group_names.push_back(group);
            }
            const std::string name = function.name;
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
