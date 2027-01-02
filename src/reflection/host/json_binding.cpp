#include "json_binding.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <charconv>
#include <cmath>
#include <abi/bindings/reflection_binding.h>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace Corona::Host::JsonBinding {
namespace {
namespace Binding = Corona::Abi::Binding;
using Data = ScriptValue;
using namespace std::string_view_literals;

constexpr size_t max_batch = 64;
constexpr uint64_t safe_integer = 9007199254740991ULL;

void require(bool ok, const char* error = "Invalid reflection argument") {
    if (!ok) throw std::runtime_error(error);
}

std::string lower(std::string name) {
    for (auto& c : name) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return name;
}

using Binding::method;
using Binding::method_name;
using Binding::named;
using Binding::string_value;

const reflection_value* metadata(const auto& declaration, std::string_view key) {
    for (const auto& item : std::span(declaration.metadata, declaration.metadata_count))
        if (key == item.key) return &item.value;
    return nullptr;
}

bool flag(const auto& declaration, std::string_view key, bool fallback = false) {
    auto* value = metadata(declaration, key);
    return value ? value->type == VALUE_BOOL && value->scalar.boolean : fallback;
}

struct Snapshot : Binding::Snapshot {
    Policy access;
    const bool full;
    Snapshot(const reflection_api& api, Policy policy, bool full_api)
        : Binding::Snapshot(api), access(std::move(policy)), full(full_api) {
        if (!full && access.exposure.empty()) return;
        for (const auto& fn : functions())
            if (full || flag(fn, access.exposure)) access.globals.emplace(fn.name);
        for (const auto& t : all_types()) {
            if (t.kind != REFLECTION_OBJECT || (!full && !flag(t, access.exposure))) continue;
            auto [it, inserted] = access.objects.try_emplace(t.name);
            if (!inserted) continue;  // An explicit grant always takes precedence.
            for (const auto& p : std::span(t.properties, t.property_count))
                if (full || flag(p, access.exposure, true)) it->second.properties.emplace(p.name);
            for (const auto& fn : std::span(t.methods, t.method_count))
                if (full || flag(fn, access.exposure, true)) it->second.methods.emplace(method_name(fn.name));
        }
    }

    const char* collect(Data& schema, reflection_id id) const {
        const auto& t = type(id);
        if (t.kind == REFLECTION_STRUCTURE && !schema["structures"].contains(t.name)) {
            auto& fields = schema["structures"][t.name] = Data::object();
            for (const auto& field : std::span(t.fields, t.field_count)) {
                const auto* name = collect(schema, field.type);
                fields[field.name] = name;
                if (flag(t, "tuple")) schema["tuples"][t.name].push_back(name);
            }
        } else if (t.kind == REFLECTION_ENUMERATION) {
            auto& values = schema["enums"][t.name] = Data::array();
            for (const auto& item : std::span(t.values, t.value_count)) values.push_back(lower(item.key));
        } else if (t.kind == REFLECTION_LIST || t.kind == REFLECTION_OPTIONAL || t.kind == REFLECTION_MAP) {
            collect(schema, t.underlying_type);
        }
        return t.name;
    }

    Data describe() const {
        Data schema = {{"tuples", Data::object()}, {"structures", Data::object()}, {"enums", Data::object()},
                       {"types", Data::object()}, {"functions", Data::object()}};
        auto signature = [&](const reflection_function& fn) {
            auto params = Data::array();
            for (const auto& p : std::span(fn.parameters, fn.parameter_count))
                params.push_back({{"name", p.name}, {"type", collect(schema, p.type)},
                                  {"required", p.default_value.type == VALUE_MISSING}});
            return Data{{"parameters", std::move(params)}, {"returnType", collect(schema, fn.return_type)}};
        };
        for (const auto& fn : functions())
            if (access.globals.contains(fn.name)) schema["functions"][fn.name] = signature(fn);
        for (const auto& t : all_types()) {
            if (t.kind == REFLECTION_STRUCTURE || t.kind == REFLECTION_ENUMERATION) {
                if (full || (!access.exposure.empty() && flag(t, access.exposure))) collect(schema, t.id);
                continue;
            }
            auto policy = access.objects.find(t.name);
            if (policy == access.objects.end()) continue;
            auto& row = schema["types"][t.name];
            row = {{"methods", Data::object()}, {"properties", Data::object()}};
            for (const auto& p : std::span(t.properties, t.property_count))
                if (policy->second.properties.contains(p.name))
                    row["properties"][p.name] = {{"type", collect(schema, p.type)}, {"writable", p.set != nullptr}};
            for (const auto& fn : std::span(t.methods, t.method_count))
                if (policy->second.methods.contains(method_name(fn.name)))
                    row["methods"][std::string(method_name(fn.name))] = signature(fn);
        }
        return schema;
    }
};

// Only session-local references are accepted from clients.
struct Session : Snapshot {
    using Snapshot::Snapshot;
    std::map<uint64_t, Binding::OwnedValue> refs;
    inline static std::atomic<uint64_t> next{1};

    void drop(uint64_t key) { refs.erase(key); }
};

template<class T>
T integer(const std::string& text) {
    T value{};
    auto end = text.data() + text.size();
    auto parsed = std::from_chars(text.data(), end, value);
    require(parsed.ec == std::errc{} && parsed.ptr == end);
    return value;
}

struct Call : Binding::Frame {
    Session& session;
    std::map<std::vector<Lookup>, reflection_value> resolved;

    explicit Call(Session& owner) : Binding::Frame(owner), session(owner) {}

    reflection_value input(reflection_id id, const Data& data, reflection_value current = {}) {
        const auto& t = session.type(id);
        reflection_value v{};
        if (t.kind == REFLECTION_OBJECT) {
            require(data.is_object() && data.contains("$ref"), "Object reference required");
            auto ref = target(data);
            require(ref.type_id.registry == id.registry && ref.type_id.serial == id.serial,
                    "Object argument type mismatch");
            return ref;
        }
        if (t.kind == REFLECTION_OPTIONAL)
            return data.is_null() ? v : input(t.underlying_type, data, current);
        if (t.kind == REFLECTION_ENUMERATION) {
            for (const auto& item : std::span(t.values, t.value_count))
                if (data == lower(item.key)) return item.value;
            throw std::runtime_error("Invalid enum constant");
        }
        if (t.kind == REFLECTION_LIST || t.kind == REFLECTION_MAP) {
            bool map = t.kind == REFLECTION_MAP;
            require(map ? data.is_object() : data.is_array());
            return collection(map, [&](auto& items, auto& keys) {
                for (const auto& [key, item] : data.items()) {
                    if (map) keys.push_back(string_value(key));
                    items.push_back(input(t.underlying_type, item));
                }
            });
        }
        if (t.kind == REFLECTION_STRUCTURE) {
            bool tuple = flag(t, "tuple");
            require(tuple ? data.is_array() && data.size() == t.field_count : data.is_object());
            if (current.type == VALUE_NULL) {
                if (const auto* prototype = metadata(t, "prototype")) {
                    require(prototype->type == VALUE_STRUCT && &session.type(prototype->type_id) == &t);
                    current = *prototype;
                } else {
                    const auto* factory = metadata(t, "constructor");
                    require(factory && factory->type == VALUE_STRING && factory->text, "No reflected structure constructor");
                    const auto& fn = session.global({factory->text, factory->text_size});
                    require(&session.type(fn.return_type) == &t);
                    current = invoke(fn);
                }
            }
            size_t index = 0;
            for (const auto& [key, item] : data.items()) {
                const auto& f = tuple ? t.fields[index++] : named(t.fields, t.field_count, key);
                auto nested = item.is_object() && !item.contains("$int") ? get(f, current) : reflection_value{};
                current = set(f, current, input(f.type, item, nested));
            }
            return current;
        }
        if (data.is_boolean()) {
            v.type = VALUE_BOOL;
            v.scalar.boolean = data.get<bool>();
        } else if (data.is_string()) {
            return string_value(data.get_ref<const std::string&>());
        } else if (data.is_number()) {
            double n = data.get<double>();
            require(std::isfinite(n));
            if (t.name == "float"sv || t.name == "double"sv) {
                v.type = VALUE_DOUBLE;
                v.scalar.number = n;
            } else {
                require(std::trunc(n) == n && std::abs(n) <= double(safe_integer));
                v.type = VALUE_INT;
                v.scalar.integer = static_cast<int64_t>(n);
            }
        } else {
            require(data.is_object() && data.size() == 1 && data.contains("$int"));
            const auto& text = data.at("$int").get_ref<const std::string&>();
            if (t.name[0] == 'u') {
                v.type = VALUE_UINT;
                v.scalar.unsigned_integer = integer<uint64_t>(text);
            } else {
                v.type = VALUE_INT;
                v.scalar.integer = integer<int64_t>(text);
            }
        }
        return v;
    }

    const reflection_member& property(const reflection_type& t, std::string_view name) {
        require(session.access.objects.at(t.name).properties.contains(name), "Member unavailable to this script");
        return named(t.properties, t.property_count, name);
    }

    void check_fields(reflection_id id, const Data& fields) {
        if (fields.is_null()) return;
        require(fields.is_array() && fields.size() <= max_batch);
        auto t = &session.type(id);
        while (t->kind == REFLECTION_LIST || t->kind == REFLECTION_OPTIONAL)
            t = &session.type(t->underlying_type);
        require(t->kind == REFLECTION_OBJECT);
        for (const auto& key : fields) property(*t, key.get_ref<const std::string&>());
    }

    struct Output {
        using Value = Data;
        Call& call;
        const Data& fields;

        static Data null() { return nullptr; }
        static Data scalar(bool value) { return value; }
        static Data scalar(double value) { return value; }
        static Data scalar(int64_t n) {
            if (n < -int64_t(safe_integer) || n > int64_t(safe_integer)) return {{"$int", std::to_string(n)}};
            return n;
        }
        static Data scalar(uint64_t n) {
            if (n > safe_integer) return {{"$int", std::to_string(n)}};
            return n;
        }
        static std::string text(const char* data, size_t size) { return std::string(data, size); }
        static Data list() { return Data::array(); }
        static Data map() { return Data::object(); }
        static void append(Data& list, Data item) { list.push_back(std::move(item)); }
        Data reflected(const reflection_value& v) const { return call.reflected(v, fields); }
    };

    Data output(const reflection_value& v, const Data& fields = nullptr) {
        return Binding::project(v, Output{*this, fields});
    }

    Data reflected(const reflection_value& v, const Data& fields) {
        const auto& t = session.type(v.type_id);
        if (v.type == VALUE_ENUM) {
            for (const auto& item : std::span(t.values, t.value_count))
                if (item.value.scalar.unsigned_integer == v.scalar.unsigned_integer) return lower(item.key);
            throw std::runtime_error("Unknown enum value");
        }
        if (v.type == VALUE_STRUCT) {
            bool tuple = flag(t, "tuple");
            auto result = tuple ? Data::array() : Data::object();
            for (const auto& field : std::span(t.fields, t.field_count)) {
                auto item = get(field, v);
                if (tuple) result.push_back(output(item));
                else if (item.type != VALUE_NULL) result[field.name] = output(item);
            }
            return result;
        }
        require(v.type == VALUE_OBJECT && session.access.objects.contains(t.name));
        if (!fields.is_null()) {
            auto result = Data::object();
            for (const auto& key : fields) {
                const auto& name = key.get_ref<const std::string&>();
                result[name] = output(get(property(t, name), v));
            }
            return result;
        }
        require(session.refs.size() < 2048, "Release unused references or select fields");
        auto key = Session::next++;
        session.refs.try_emplace(key, session.abi, v);
        return {{"$ref", std::to_string(key)}, {"$type", t.name}};
    }

    reflection_value target(const Data& data) {
        require(data.is_object());
        if (data.contains("$ref")) {
            auto key = integer<uint64_t>(data.at("$ref").get_ref<const std::string&>());
            auto it = session.refs.find(key);
            require(it != session.refs.end() && data.at("$type") == session.type(it->second.value.type_id).name,
                    "Unknown or released reference");
            return it->second.value;
        }
        require(session.access.resolve != nullptr, "Object reference required");
        auto path = session.access.resolve(data);
        require(!path.empty(), "Invalid object selection");
        if (auto it = resolved.find(path); it != resolved.end()) return it->second;
        reflection_value obj{};
        for (const auto& step : path) {
            const auto& fn = callable(obj, step.function);
            reflection_value arg{VALUE_INT};
            arg.scalar.integer = step.id;
            obj = invoke(fn, obj.handle, {&arg, 1});
            require(obj.type == VALUE_OBJECT && session.access.objects.contains(session.type(obj.type_id).name),
                    "Selected object is unavailable");
        }
        resolved.emplace(std::move(path), obj);
        return obj;
    }

    const reflection_function& callable(reflection_value obj, const std::string& name) const {
        const auto& access = session.access;
        if (!obj.handle) {
            require(access.globals.contains(name), "Member unavailable to this script");
            return session.global(name);
        }
        const auto& type = session.type(obj.type_id);
        require(access.objects.at(type.name).methods.contains(name), "Member unavailable to this script");
        return method(type, name);
    }

    Data single(std::string_view op, const Data& params) {
        require(params.is_object());
        auto obj = params.contains("target") ? target(params.at("target")) : reflection_value{};
        if (op == "release") {
            session.drop(integer<uint64_t>(params.at("target").at("$ref").get_ref<const std::string&>()));
            return nullptr;
        }
        const auto& name = params.at("name").get_ref<const std::string&>();
        const auto fields = params.value("fields", Data(nullptr));
        const auto* t = obj.handle ? &session.type(obj.type_id) : nullptr;
        if (op == "invoke") {
            const auto& fn = callable(obj, name);
            check_fields(fn.return_type, fields);
            const auto args = params.value("args", Data::array());
            const auto kwargs = params.value("kwargs", Data::object());
            require(args.is_array() && kwargs.is_object());
            // The JSON protocol exposes only the typed portion of a variadic signature.
            if (fn.is_variadic) require(args.size() <= fn.parameter_count, "Untyped JSON arguments are unsupported");
            std::vector<std::string> keywords;
            for (auto it = kwargs.begin(); it != kwargs.end(); ++it) keywords.push_back(it.key());
            auto values = Binding::bind_arguments(fn, args.size(), keywords,
                [&](reflection_id id, size_t i) { return input(id, args[i]); },
                [&](reflection_id id, const std::string& key) { return input(id, kwargs.at(key)); });
            resolved.clear();
            return output(invoke(fn, obj.handle, values), fields);
        }
        require(t != nullptr);
        const auto& prop = property(*t, name);
        if (op == "get") {
            check_fields(prop.type, fields);
            return output(get(prop, obj), fields);
        }
        require(op == "set" && prop.set, "Invalid operation or read-only property");
        const auto& data = params.at("value");
        if (session.access.validate_write) {
            session.access.validate_write(t->name, name, data, [&](std::string_view key) {
                return output(get(property(*t, key), obj));
            });
        }
        auto current = session.type(prop.type).kind == REFLECTION_STRUCTURE ? get(prop, obj) : reflection_value{};
        set(prop, obj, input(prop.type, data, current));
        return nullptr;
    }

    Data describe(const Data& params) {
        auto schema = session.describe();
        // Arbitrary metadata can name private factories and other capabilities.
        // Restricted sessions always keep the original filtered schema.
        if (!session.full || !params.contains("includeMetadata") || params.at("includeMetadata") != true)
            return schema;

        auto annotations = [&](const auto& declaration) {
            auto result = Data::object();
            for (const auto& item : std::span(declaration.metadata, declaration.metadata_count))
                result[item.key] = output(item.value);
            return result;
        };
        auto enrich = [&](Data& signature, const reflection_function& fn) {
            signature["metadata"] = annotations(fn);
            signature["variadic"] = bool(fn.is_variadic);
            signature["isConst"] = bool(fn.is_const);
            signature["threadBound"] = bool(fn.thread_bound);
            for (size_t i = 0; i < fn.parameter_count; ++i) {
                const auto& value = fn.parameters[i].default_value;
                if (value.type != VALUE_MISSING) signature["parameters"][i]["default"] = output(value);
            }
        };
        for (const auto& fn : session.functions()) enrich(schema.at("functions").at(fn.name), fn);
        auto& info = schema["typeInfo"] = Data::object();
        for (const auto& t : session.all_types()) {
            auto& row = info[t.name];
            row["kind"] = t.kind;
            row["metadata"] = annotations(t);
            if (t.underlying_type.serial) row["underlyingType"] = session.type(t.underlying_type).name;
            for (const auto& field : std::span(t.fields, t.field_count))
                row["fields"][field.name] = {{"metadata", annotations(field)}, {"writable", field.set != nullptr}};
            for (const auto& value : std::span(t.values, t.value_count))
                row["values"][value.key] = Output::scalar(value.value.scalar.unsigned_integer);
            if (t.kind != REFLECTION_OBJECT) continue;
            auto& object = schema.at("types").at(t.name);
            for (const auto& prop : std::span(t.properties, t.property_count))
                object.at("properties").at(prop.name)["metadata"] = annotations(prop);
            for (const auto& fn : std::span(t.methods, t.method_count))
                enrich(object.at("methods").at(std::string(method_name(fn.name))), fn);
        }
        return schema;
    }

    Data execute(std::string_view op, const Data& params) {
        if (op == "describe") return describe(params);
        if (op != "batch") return single(op, params);
        const auto& calls = params.at("calls");
        require(calls.is_array() && calls.size() <= max_batch, "Invalid batch size");
        auto result = Data::array();
        for (const auto& item : calls)
            result.push_back(single(item.at("op").get_ref<const std::string&>(), item));
        return result;
    }
};
ScriptBinding bind_session(std::shared_ptr<Session> session) {
    return [session = std::move(session)](std::string_view op, const Data& params) {
        auto first = Session::next.load();
        try {
            return Call{*session}.execute(op, params);
        } catch (...) {
            // Ordered writes stand, but the caller never received these new references.
            while (!session->refs.empty() && session->refs.rbegin()->first >= first)
                session->drop(session->refs.rbegin()->first);
            throw;
        }
    };
}
}  // namespace

ScriptBinding bind_reflection(const reflection_api& api) {
    return bind_session(std::make_shared<Session>(api, Policy{}, true));
}

ScriptBinding bind_reflection(const reflection_api& api, Policy policy) {
    return bind_session(std::make_shared<Session>(api, std::move(policy), false));
}
}  // namespace Corona::Host::JsonBinding
