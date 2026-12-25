#include "reflection_binding.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <charconv>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace Corona::Host::JavaScript {
namespace {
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

template<class T>
const T& named(const T* entries, size_t count, std::string_view name) {
    for (const auto& item : std::span(entries, count))
        if (item.name == name) return item;
    throw std::runtime_error("Unknown reflected member: " + std::string(name));
}

// ABI method descriptors use qualified names. JS methods are already scoped by their owner.
std::string_view method_name(std::string_view name) {
    return name.substr(name.rfind('.') + 1);
}

const reflection_function& method(const reflection_type& type, std::string_view name) {
    for (const auto& fn : std::span(type.methods, type.method_count))
        if (method_name(fn.name) == name) return fn;
    throw std::runtime_error("Unknown reflected method: " + std::string(name));
}

struct Snapshot {
    const reflection_api abi;
    const Policy access;
    std::unique_ptr<const reflection_snapshot, decltype(abi.release_snapshot)> view{nullptr, abi.release_snapshot};
    std::map<std::pair<uint64_t, uint64_t>, const reflection_type*> types;

    Snapshot(const reflection_api& api, Policy policy) : abi(api), access(std::move(policy)) {
        const reflection_snapshot* data = nullptr;
        auto status = abi.acquire_snapshot(&data);
        view.reset(data);
        require(status == ABI_OK && data, "Reflection unavailable");
        for (const auto& t : std::span(data->types, data->type_count))
            types.emplace(std::pair{t.id.registry, t.id.serial}, &t);
    }

    const reflection_type& type(reflection_id id) const {
        return *types.at({id.registry, id.serial});
    }

    const reflection_function& global(std::string_view name) const {
        return named(view->functions, view->function_count, name);
    }

    const char* collect(Data& schema, reflection_id id) const {
        const auto& t = type(id);
        if (t.kind == REFLECTION_STRUCTURE && !schema["structures"].contains(t.name)) {
            auto& fields = schema["structures"][t.name] = Data::object();
            for (const auto& field : std::span(t.fields, t.field_count)) {
                const auto* name = collect(schema, field.type);
                fields[field.name] = name;
                if (access.tuples.contains(t.name)) schema["tuples"][t.name].push_back(name);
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
        for (const auto& fn : std::span(view->functions, view->function_count))
            if (access.globals.contains(fn.name)) schema["functions"][fn.name] = signature(fn);
        for (const auto& t : std::span(view->types, view->type_count)) {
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

// The FIFO worker owns one session per document. No native handle is accepted from JS.
struct Session : Snapshot {
    using Snapshot::Snapshot;
    std::map<uint64_t, reflection_value> refs;
    inline static std::atomic<uint64_t> next{1};

    void drop(uint64_t key) {
        abi.release(refs.at(key).handle);
        refs.erase(key);
    }
    ~Session() {
        while (!refs.empty()) drop(refs.begin()->first);
    }
};

template<class T>
T integer(const std::string& text) {
    T value{};
    auto end = text.data() + text.size();
    auto parsed = std::from_chars(text.data(), end, value);
    require(parsed.ec == std::errc{} && parsed.ptr == end);
    return value;
}

reflection_value string_value(const std::string& text) {
    reflection_value v{VALUE_STRING};
    v.text = text.data();
    v.text_size = text.size();
    return v;
}

// Borrow results until all projections and nested field replacements have finished.
struct Call {
    Session& session;
    using Result = std::unique_ptr<const reflection_result, decltype(reflection_api::release_result)>;
    std::vector<Result> results;
    std::deque<std::vector<reflection_value>> buffers;
    std::map<std::vector<Lookup>, reflection_value> resolved;

    reflection_value run(auto operation) {
        const reflection_result* raw = nullptr;
        auto status = operation(&raw);
        Result result(raw, session.abi.release_result);
        require(status == ABI_OK && raw, raw && raw->error ? raw->error : "Reflection call failed");
        results.push_back(std::move(result));
        return raw->value;
    }

    reflection_value invoke(const reflection_function& fn, uint64_t handle = 0,
                            std::span<const reflection_value> args = {}) {
        return run([&](auto out) { return fn.invoke(&fn, handle, args.data(), args.size(), out); });
    }

    reflection_value get(const reflection_member& field, reflection_value obj) {
        return run([&](auto out) { return field.get(&field, obj.handle, out); });
    }

    reflection_value set(const reflection_member& field, reflection_value obj, reflection_value v) {
        require(field.set != nullptr, "Read-only member");
        return run([&](auto out) { return field.set(&field, obj.handle, &v, out); });
    }

    reflection_value input(reflection_id id, const Data& data, reflection_value current = {}) {
        const auto& t = session.type(id);
        reflection_value v{};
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
            v.type = map ? VALUE_MAP : VALUE_LIST;
            v.count = data.size();
            auto& items = buffers.emplace_back();
            auto& keys = buffers.emplace_back();
            for (const auto& [key, item] : data.items()) {
                if (map) keys.push_back(string_value(key));
                items.push_back(input(t.underlying_type, item));
            }
            v.items = items.data();
            v.keys = keys.data();
            return v;
        }
        if (t.kind == REFLECTION_STRUCTURE) {
            bool tuple = session.access.tuples.contains(t.name);
            require(tuple ? data.is_array() && data.size() == t.field_count : data.is_object());
            if (current.type == VALUE_NULL) {
                const auto& fn = session.global(session.access.factories.at(t.name));
                require(&session.type(fn.return_type) == &t);
                current = invoke(fn);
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

    Data output(reflection_value v, const Data& fields = nullptr) {
        switch (v.type) {
            case VALUE_NULL:
            case VALUE_VOID: return nullptr;
            case VALUE_BOOL: return v.scalar.boolean != 0;
            case VALUE_INT: {
                auto n = v.scalar.integer;
                if (n < -int64_t(safe_integer) || n > int64_t(safe_integer)) return {{"$int", std::to_string(n)}};
                return n;
            }
            case VALUE_UINT:
                if (v.scalar.unsigned_integer > safe_integer) return {{"$int", std::to_string(v.scalar.unsigned_integer)}};
                return v.scalar.unsigned_integer;
            case VALUE_DOUBLE: return v.scalar.number;
            case VALUE_STRING: return std::string(v.text ? v.text : "", v.text_size);
            case VALUE_LIST: {
                auto list = Data::array();
                for (const auto& item : std::span(v.items, v.count)) list.push_back(output(item, fields));
                return list;
            }
            case VALUE_MAP: {
                auto map = Data::object();
                for (size_t i = 0; i < v.count; ++i)
                    map[std::string(v.keys[i].text, v.keys[i].text_size)] = output(v.items[i]);
                return map;
            }
        }
        const auto& t = session.type(v.type_id);
        if (v.type == VALUE_ENUM) {
            for (const auto& item : std::span(t.values, t.value_count))
                if (item.value.scalar.unsigned_integer == v.scalar.unsigned_integer) return lower(item.key);
            throw std::runtime_error("Unknown enum value");
        }
        if (v.type == VALUE_STRUCT) {
            bool tuple = session.access.tuples.contains(t.name);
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
        auto& ref = session.refs.emplace(key, v).first->second;
        if (session.abi.retain(v.handle, &ref.handle) != ABI_OK) {
            session.refs.erase(key);
            throw std::runtime_error("Object expired");
        }
        return {{"$ref", std::to_string(key)}, {"$type", t.name}};
    }

    reflection_value target(const Data& data) {
        require(data.is_object());
        if (data.contains("$ref")) {
            auto key = integer<uint64_t>(data.at("$ref").get_ref<const std::string&>());
            auto it = session.refs.find(key);
            require(it != session.refs.end() && data.at("$type") == session.type(it->second.type_id).name,
                    "Unknown or released reference");
            return it->second;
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
            require(args.is_array() && kwargs.is_object() && args.size() <= fn.parameter_count);
            size_t used = 0;
            std::vector<reflection_value> values(fn.parameter_count);
            for (size_t i = 0; i < values.size(); ++i) {
                const auto& p = fn.parameters[i];
                if (i < args.size()) values[i] = input(p.type, args[i]);
                else if (kwargs.contains(p.name)) {
                    values[i] = input(p.type, kwargs.at(p.name));
                    ++used;
                } else {
                    require(p.default_value.type != VALUE_MISSING, "Missing argument");
                    values[i].type = VALUE_MISSING;
                }
            }
            require(used == kwargs.size(), "Duplicate or unknown argument");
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

    Data execute(std::string_view op, const Data& params) {
        if (op == "describe") return session.describe();
        if (op != "batch") return single(op, params);
        const auto& calls = params.at("calls");
        require(calls.is_array() && calls.size() <= max_batch, "Invalid batch size");
        auto result = Data::array();
        for (const auto& item : calls)
            result.push_back(single(item.at("op").get_ref<const std::string&>(), item));
        return result;
    }
};
}  // namespace

ScriptBinding bind_reflection(const reflection_api& api, Policy policy) {
    require(api.header.version == ABI_VERSION && api.header.size >= sizeof(reflection_api) &&
            api.acquire_snapshot && api.release_snapshot && api.release_result && api.retain && api.release,
            "Invalid reflection API");
    return [session = std::make_shared<Session>(api, std::move(policy))](std::string_view op, const Data& params) {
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
}  // namespace Corona::Host::JavaScript
