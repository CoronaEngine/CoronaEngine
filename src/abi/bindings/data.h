#pragma once

#include <CoronaEngineC.h>
#include <nlohmann/json.hpp>
#include <deque>
#include <stdexcept>
#include <vector>

namespace Corona::Abi {

// Internal adapter only. No serializer, allocator or C++ type crosses the ABI.
using Data = nlohmann::json;

inline std::string string_value(const reflection_value& value) {
    if (value.type != VALUE_STRING || (!value.text && value.text_size))
        throw std::invalid_argument("invalid string view");
    return {value.text ? value.text : "", value.text_size};
}

inline Data read(const reflection_value& value, unsigned depth = 0) {
    if (depth > 64) throw std::invalid_argument("value nesting exceeds 64");
    switch (value.type) {
        case VALUE_NULL: return nullptr;
        case VALUE_INT: return value.scalar.integer;
        case VALUE_UINT: return value.scalar.unsigned_integer;
        case VALUE_DOUBLE: return value.scalar.number;
        case VALUE_BOOL: return value.scalar.boolean != 0;
        case VALUE_STRING: return string_value(value);
        case VALUE_LIST:
        case VALUE_MAP: break;
        default: throw std::invalid_argument("unsupported nested value");
    }
    bool map = value.type == VALUE_MAP;
    if (value.count && (!value.items || (map && !value.keys)))
        throw std::invalid_argument("missing container storage");
    Data out = map ? Data::object() : Data::array();
    for (size_t i = 0; i < value.count; ++i) {
        if (map) {
            auto key = string_value(value.keys[i]);
            if (out.contains(key)) throw std::invalid_argument("duplicate map key");
            out[key] = read(value.items[i], depth + 1);
        } else {
            out.push_back(read(value.items[i], depth + 1));
        }
    }
    return out;
}

inline std::string settings(const reflection_value& value) {
    if (value.type == VALUE_NULL) return {};
    if (value.type != VALUE_MAP) throw std::invalid_argument("expected settings map");
    return read(value).dump();
}

// Source strings must outlive the view. Each array is stable during recursion.
class Views {
    std::deque<std::vector<reflection_value>> arrays_;

    static reflection_value text(const std::string& str) {
        reflection_value v{};
        v.type = VALUE_STRING;
        v.text = str.data();
        v.text_size = str.size();
        return v;
    }

   public:
    reflection_value encode(const Data& data, unsigned depth = 0) {
        if (depth > 64) throw std::invalid_argument("value nesting exceeds 64");
        reflection_value v{};
        if (data.is_null()) return v;
        if (data.is_string()) return text(data.get_ref<const std::string&>());
        if (data.is_boolean()) {
            v.type = VALUE_BOOL;
            v.scalar.boolean = data.get<bool>();
        } else if (data.is_number_unsigned()) {
            v.type = VALUE_UINT;
            v.scalar.unsigned_integer = data.get<uint64_t>();
        } else if (data.is_number_integer()) {
            v.type = VALUE_INT;
            v.scalar.integer = data.get<int64_t>();
        } else if (data.is_number_float()) {
            v.type = VALUE_DOUBLE;
            v.scalar.number = data.get<double>();
        } else if (data.is_object() || data.is_array()) {
            v.type = data.is_object() ? VALUE_MAP : VALUE_LIST;
            v.count = data.size();
            auto& items = arrays_.emplace_back(v.count);
            auto* keys = data.is_object() ? arrays_.emplace_back(v.count).data() : nullptr;
            size_t i = 0;
            for (auto it = data.begin(); it != data.end(); ++it, ++i) {
                if (keys) keys[i] = text(it.key());
                items[i] = encode(it.value(), depth + 1);
            }
            v.items = items.data();
            v.keys = keys;
        } else {
            throw std::invalid_argument("unsupported data type");
        }
        return v;
    }
};
}  // namespace Corona::Abi
