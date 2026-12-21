#include <services/dynamic_binding/dynamic_binding.h>

#include <cmath>
#include <utility>

namespace Corona::DynamicBinding {

namespace {

std::mutex& event_sink_mutex() {
    static std::mutex mutex;
    return mutex;
}

DynamicEventSink& event_sink() {
    static DynamicEventSink sink;
    return sink;
}

}  // namespace

const char* to_string(ValType type) {
    switch (type) {
        case ValType::Any:
            return "any";
        case ValType::Bool:
            return "bool";
        case ValType::Int:
            return "int";
        case ValType::Double:
            return "double";
        case ValType::String:
            return "string";
        case ValType::Json:
            return "json";
    }
    return "unknown";
}

bool matches_type(const DynamicValue& value, ValType type) {
    if (type == ValType::Any) {
        return true;
    }
    switch (value.index()) {
        case 1:  // bool
            return type == ValType::Bool;
        case 2:  // int64
            return type == ValType::Int || type == ValType::Double;
        case 3:  // double
            if (type == ValType::Double) return true;
            if (type == ValType::Int) {
                // V8 has no int64: integers outside INT32 range arrive as doubles.
                const double number = std::get<double>(value);
                return std::isfinite(number) && std::trunc(number) == number;
            }
            return false;
        case 4:  // string
            return type == ValType::String;
        case 5:  // JsonText
            return type == ValType::Json;
        default:
            return false;
    }
}

std::optional<DynamicArgs> prepare_arguments(const DynamicFuncDesc& desc,
                                             const std::vector<std::optional<DynamicValue>>& raw,
                                             std::string& error) {
    DynamicArgs args;
    args.reserve(raw.size());

    const std::size_t declared = desc.params.size();
    const std::size_t supplied = raw.size();

    for (std::size_t index = 0; index < declared; ++index) {
        const ParamSpec& spec = desc.params[index];
        const bool present = index < supplied && raw[index].has_value();

        if (present) {
            const DynamicValue& value = *raw[index];
            if (!matches_type(value, spec.type)) {
                error = "parameter '" + spec.name + "' expects " + to_string(spec.type);
                return std::nullopt;
            }
            args.push_back(value);
            continue;
        }

        if (spec.optional) {
            args.push_back(spec.default_value);
            continue;
        }

        error = "missing required parameter '" + spec.name + "'";
        return std::nullopt;
    }

    if (supplied > declared) {
        if (!desc.is_variadic) {
            error = "too many arguments (expected at most " + std::to_string(declared) + ")";
            return std::nullopt;
        }
        for (std::size_t index = declared; index < supplied; ++index) {
            if (!raw[index].has_value()) {
                error = "argument " + std::to_string(index) + " is undefined";
                return std::nullopt;
            }
            args.push_back(*raw[index]);
        }
    }

    return args;
}

DynamicFunctionRegistry& DynamicFunctionRegistry::instance() {
    static DynamicFunctionRegistry registry;
    return registry;
}

bool DynamicFunctionRegistry::add(DynamicFuncDesc desc) {
    if (desc.name.empty() || !desc.callback) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    functions_[desc.name] = std::move(desc);
    return true;
}

bool DynamicFunctionRegistry::remove(const std::string& name) {
    std::lock_guard<std::mutex> lock(mutex_);
    return functions_.erase(name) > 0;
}

std::optional<DynamicFuncDesc> DynamicFunctionRegistry::find(const std::string& name) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = functions_.find(name);
    if (found == functions_.end()) {
        return std::nullopt;
    }
    return found->second;
}

std::vector<DynamicFuncDesc> DynamicFunctionRegistry::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DynamicFuncDesc> result;
    result.reserve(functions_.size());
    for (const auto& entry : functions_) {
        result.push_back(entry.second);
    }
    return result;
}

std::size_t DynamicFunctionRegistry::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return functions_.size();
}

void DynamicFunctionRegistry::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    functions_.clear();
}

bool register_dynamic_function(DynamicFuncDesc desc) {
    return DynamicFunctionRegistry::instance().add(std::move(desc));
}

bool unregister_dynamic_function(const std::string& name) {
    return DynamicFunctionRegistry::instance().remove(name);
}

std::size_t dynamic_function_count() {
    return DynamicFunctionRegistry::instance().size();
}

void set_dynamic_event_sink(DynamicEventSink sink) {
    std::lock_guard lock(event_sink_mutex());
    event_sink() = std::move(sink);
}

void publish_dynamic_event(const std::string& name, const std::string& json) {
    DynamicEventSink sink;
    {
        std::lock_guard lock(event_sink_mutex());
        sink = event_sink();
    }
    if (sink) {
        sink(name, json);
    }
}

}  // namespace Corona::DynamicBinding
