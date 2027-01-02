#pragma once

#include <CoronaEngineC.h>

#include <algorithm>
#include <cstddef>
#include <deque>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// Shared by the standalone Python plugin and the JSON host adapter. Only C ABI types
// cross the engine boundary. Language objects never enter the snapshot.
namespace Corona::Abi::Binding {

struct Error : std::runtime_error {
    abi_status status;
    Error(abi_status code, const std::string& message)
        : std::runtime_error(message), status(code == ABI_OK ? ABI_INTERNAL : code) {}
};

inline const reflection_api& checked(const reflection_api* api) {
    if (!api || api->header.version != ABI_VERSION || api->header.size < offsetof(reflection_api, read_consistent) ||
        !api->acquire_snapshot || !api->release_snapshot || !api->release_result || !api->retain || !api->release)
        throw Error(ABI_NOT_READY, "Invalid reflection API");
    return *api;
}

// Older hosts end at release. Do not copy beyond the advertised prefix.
inline reflection_api copy_api(const reflection_api& source) {
    const auto& api = checked(&source);
    return {api.header, api.acquire_snapshot, api.release_snapshot, api.release_result,
            api.retain, api.release,
            api.header.size >= offsetof(reflection_api, read_consistent) + sizeof(api.read_consistent)
                ? api.read_consistent : nullptr};
}

template<class T>
inline const T& named(const T* entries, size_t count, std::string_view name) {
    for (const auto& item : std::span(entries, count))
        if (item.name == name) return item;
    throw Error(ABI_NOT_FOUND, "Unknown reflected member: " + std::string(name));
}

inline std::string_view method_name(std::string_view name) {
    return name.substr(name.rfind('.') + 1);
}

inline const reflection_function& method(const reflection_type& type, std::string_view name) {
    for (const auto& fn : std::span(type.methods, type.method_count))
        if (method_name(fn.name) == name) return fn;
    throw std::runtime_error("Unknown reflected method: " + std::string(name));
}

struct Snapshot {
    const reflection_api abi;
    std::unique_ptr<const reflection_snapshot, decltype(abi.release_snapshot)> view{nullptr, abi.release_snapshot};
    std::map<std::pair<uint64_t, uint64_t>, const reflection_type*> types;
    // Both keys and descriptors borrow storage from view for this snapshot only.
    std::unordered_map<std::string_view, const reflection_function*> globals;

    explicit Snapshot(const reflection_api& api) : abi(copy_api(api)) {
        const reflection_snapshot* data = nullptr;
        auto status = abi.acquire_snapshot(&data);
        view.reset(data);
        if (status != ABI_OK || !data) throw Error(status, "Reflection unavailable");
        globals.reserve(data->function_count);
        for (const auto& fn : functions()) globals.emplace(fn.name, &fn);
        for (const auto& t : std::span(data->types, data->type_count))
            types.emplace(std::pair{t.id.registry, t.id.serial}, &t);
    }

    auto all_types() const { return std::span(view->types, view->type_count); }
    auto functions() const { return std::span(view->functions, view->function_count); }

    const reflection_type& type(reflection_id id) const {
        return *types.at({id.registry, id.serial});
    }

    const reflection_function& global(std::string_view name) const {
        auto it = globals.find(name);
        if (it == globals.end()) throw Error(ABI_NOT_FOUND, "Unknown reflected member: " + std::string(name));
        return *it->second;
    }
};

// Retained values outlive the call and may outlive their originating snapshot.
struct OwnedValue {
    const reflection_api* source;
    decltype(reflection_api::release) release;
    reflection_value value;

    OwnedValue(const reflection_api& api, reflection_value borrowed)
        : source(&api), release(api.release), value(borrowed) {
        value.handle = 0;
        auto status = api.retain(borrowed.handle, &value.handle);
        if (status != ABI_OK) throw Error(status, "Cannot retain reflected value");
    }
    OwnedValue(const OwnedValue&) = delete;
    OwnedValue& operator=(const OwnedValue&) = delete;
    ~OwnedValue() { if (value.handle) release(value.handle); }
};

// Visit borrowed data while the snapshot or frame is alive. Only the adapter
// decides how a native integer, a structure or an object appears in its language.
template<class Adapter>
typename Adapter::Value project(const reflection_value& v, const Adapter& adapter) {
    switch (v.type) {
        case VALUE_MISSING:
        case VALUE_NULL:
        case VALUE_VOID: return adapter.null();
        case VALUE_BOOL: return adapter.scalar(v.scalar.boolean != 0);
        case VALUE_INT: return adapter.scalar(v.scalar.integer);
        case VALUE_UINT: return adapter.scalar(v.scalar.unsigned_integer);
        case VALUE_DOUBLE: return adapter.scalar(v.scalar.number);
        case VALUE_STRING: return adapter.text(v.text ? v.text : "", v.text_size);
        case VALUE_LIST: {
            auto list = adapter.list();
            for (const auto& item : std::span(v.items, v.count))
                adapter.append(list, project(item, adapter));
            return list;
        }
        case VALUE_MAP: {
            auto map = adapter.map();
            for (size_t i = 0; i < v.count; ++i) {
                const auto& key = v.keys[i];
                map[adapter.text(key.text ? key.text : "", key.text_size)] = project(v.items[i], adapter);
            }
            return map;
        }
        case VALUE_OBJECT:
        case VALUE_STRUCT:
        case VALUE_ENUM: return adapter.reflected(v);
        default: throw Error(ABI_INTERNAL, "Unknown reflection value");
    }
}

struct ArgumentError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Names may be escaped by a language adapter. Resolve the entire call before
// converting values, so invalid keywords cannot trigger structure factories.
template<class Positional, class Keyword>
std::vector<reflection_value> bind_arguments(const reflection_function& fn, size_t count,
        std::span<const std::string> keywords, Positional positional, Keyword keyword,
        std::span<const std::string> aliases = {}, size_t positional_limit = SIZE_MAX) {
    const auto n = fn.parameter_count;
    const auto fixed = std::min({count, n, positional_limit});
    if (count > fixed && !fn.is_variadic) throw ArgumentError("Too many positional arguments");
    if (!aliases.empty() && aliases.size() != n) throw ArgumentError("Invalid parameter aliases");
    std::vector<size_t> slots(n, SIZE_MAX);
    for (size_t k = 0; k < keywords.size(); ++k) {
        size_t i = 0;
        while (i < n && keywords[k] != (aliases.empty() ? fn.parameters[i].name : aliases[i].c_str())) ++i;
        if (i == n) throw ArgumentError("Unknown argument: " + keywords[k]);
        if (i < fixed || slots[i] != SIZE_MAX) throw ArgumentError("Duplicate argument: " + keywords[k]);
        slots[i] = k;
    }
    for (size_t i = fixed; i < n; ++i)
        if (slots[i] == SIZE_MAX && fn.parameters[i].default_value.type == VALUE_MISSING)
            throw ArgumentError(std::string("Missing argument: ") + fn.parameters[i].name);

    std::vector<reflection_value> values(n + (count - fixed));
    for (size_t i = 0; i < n; ++i) {
        const auto type = fn.parameters[i].type;
        if (i < fixed) values[i] = positional(type, i);
        else if (slots[i] != SIZE_MAX) values[i] = keyword(type, keywords[slots[i]]);
        else values[i].type = VALUE_MISSING;
    }
    for (size_t i = fixed; i < count; ++i)
        values[n + (i - fixed)] = positional(reflection_id{}, i);
    return values;
}

inline reflection_value string_value(std::string_view text) {
    reflection_value v{VALUE_STRING};
    v.text = text.data();
    v.text_size = text.size();
    return v;
}

// Borrow results until all projections and nested field replacements have finished.
class Frame {
    const reflection_api& abi;
    using Result = std::unique_ptr<const reflection_result, decltype(reflection_api::release_result)>;
    std::vector<Result> results;
    std::deque<std::vector<reflection_value>> buffers;

    reflection_value run(auto operation) {
        const reflection_result* raw = nullptr;
        auto status = operation(&raw);
        Result result(raw, abi.release_result);
        if (status != ABI_OK || !raw)
            throw Error(status, raw && raw->error ? raw->error : "Reflection call failed");
        results.push_back(std::move(result));
        return raw->value;
    }

public:
    explicit Frame(const Snapshot& snapshot) : abi(snapshot.abi) {}

    reflection_value invoke(const reflection_function& fn, uint64_t handle = 0,
                            std::span<const reflection_value> args = {}) {
        return run([&](auto out) { return fn.invoke(&fn, handle, args.data(), args.size(), out); });
    }

    reflection_value get(const reflection_member& field, reflection_value obj) {
        return run([&](auto out) { return field.get(&field, obj.handle, out); });
    }

    reflection_value set(const reflection_member& field, reflection_value obj, reflection_value v) {
        if (!field.set) throw Error(ABI_INVALID_ARGUMENT, "Read-only member");
        return run([&](auto out) { return field.set(&field, obj.handle, &v, out); });
    }

    // Each nested collection gets stable storage until the frame ends.
    reflection_value collection(bool map, auto populate) {
        auto& items = buffers.emplace_back();
        auto& keys = buffers.emplace_back();
        populate(items, keys);
        reflection_value value{};
        value.type = map ? VALUE_MAP : VALUE_LIST;
        value.items = items.data();
        value.keys = map ? keys.data() : nullptr;
        value.count = items.size();
        return value;
    }
};
}  // namespace Corona::Abi::Binding
