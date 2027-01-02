#include <abi/reflection/api_internal.h>
#include <abi/services/plugin_reflection.h>
#include <host/plugin_host/plugin_host.h>

#include <deque>
#include <set>
#include <mutex>
#include <map>
#include <stdexcept>
#include <string_view>

namespace Corona::Host {
struct PluginInstance;
struct PluginType final : PluginSession::Resource {
    struct Entry {
        PluginType* type;
        std::weak_ptr<PluginInstance> instance;
    };
    struct Store {
        std::mutex mutex;
        std::map<void*, Entry> live;
    };
    std::shared_ptr<Store> store;
    std::weak_ptr<PluginSession> session;
    std::string name;
    std::shared_ptr<const Reflection::TypeInfo> value_type;
    std::optional<Reflection::Value> initial;
    size_t depth{};
    std::type_index native() const {
        return value_type ? typeid(Reflection::RuntimeValue) : typeid(Reflection::ObjectRef);
    }
    corona_plugin_destroy destroy{};
    Reflection::RegistrationResult result;

    void dispose(void* ptr) noexcept {
        try { destroy(ptr); } catch (...) {}
    }
    void release(void* ptr) noexcept {
        PluginSession::Call guard(session.lock());
        if (!guard) return;
        {
            std::lock_guard lock(store->mutex);
            if (!store->live.erase(ptr)) return;
        }
        dispose(ptr);
    }
    void cancel() noexcept override {
        result.reset();
        if (value_type) return;
        // Retirement has drained all admitted calls, including concurrent releases.
        for (auto it = store->live.begin(); it != store->live.end();) {
            if (it->second.type != this) { ++it; continue; }
            auto ptr = it->first;
            it = store->live.erase(it);
            dispose(ptr);
        }
    }
};

struct PluginInstance final : Reflection::detail::RuntimeInstance {
    std::shared_ptr<PluginType> pool;
    void* ptr{};
    ~PluginInstance() override { if (ptr) pool->release(ptr); }
};

namespace {
using namespace Reflection;
struct RegistrationOwner final : PluginSession::Resource {
    RegistrationResult result;
    void cancel() noexcept override { result.reset(); }
};

std::type_index native_type(uint32_t type) {
    switch (type) {
        case VALUE_BOOL: return typeid(bool);
        case VALUE_INT: return typeid(int64_t);
        case VALUE_UINT: return typeid(uint64_t);
        case VALUE_DOUBLE: return typeid(double);
        case VALUE_STRING: return typeid(std::string);
        case VALUE_VOID: return typeid(void);
        default: throw std::invalid_argument("unsupported plugin value type");
    }
}

constexpr uint32_t first_type = 0x10000;
using Pool = std::shared_ptr<PluginType>;

uint32_t ABI_CALL object_type(void* token, const char* name) noexcept {
    try {
        auto session = plugin_session(token, true);
        if (!name || !session || !session->active) return 0;
        auto full = session->name + "." + name;
        for (size_t i = 0; i < session->plugin_types.size(); ++i)
            if (auto pool = session->plugin_types[i].lock(); pool && !pool->value_type && pool->name == full)
                return first_type + static_cast<uint32_t>(i);
    } catch (...) {}
    return 0;
}

Pool resolve(const PluginSession& session, uint32_t type, const Pool& self) {
    if (type < first_type) return {};
    if (type == CORONA_PLUGIN_SELF && self) return self;
    size_t index = type - first_type;
    if (index < session.plugin_types.size())
        if (auto pool = session.plugin_types[index].lock()) return pool;
    throw std::invalid_argument("unknown plugin type");
}

// Allocate the wrapper before transferring ownership. A shared store prevents
// re-adopting an instance under a different type in the same plugin.
std::optional<Value> adopt(const Pool& pool, void* ptr, bool allow_alias) {
    auto instance = std::make_shared<PluginInstance>();
    instance->pool = pool;
    using Handle = std::shared_ptr<Reflection::detail::RuntimeInstance>;
    Value result{Handle(instance)};
    std::shared_ptr<PluginInstance> alias;
    {
        std::lock_guard lock(pool->store->mutex);
        auto [it, inserted] = pool->store->live.try_emplace(ptr, PluginType::Entry{pool.get(), instance});
        if (inserted) {
            instance->ptr = ptr;
            return result;
        }
        if (allow_alias && it->second.type == pool.get()) alias = it->second.instance.lock();
    }
    if (alias) return Value{Handle(alias)};
    return {};
}

Value scalar(const reflection_value& v) {
    switch (v.type) {
        case VALUE_BOOL: return v.scalar.boolean != 0;
        case VALUE_INT: return v.scalar.integer;
        case VALUE_UINT: return v.scalar.unsigned_integer;
        case VALUE_DOUBLE: return v.scalar.number;
        case VALUE_STRING: return Abi::string_value(v);
        default: throw std::invalid_argument("expected scalar");
    }
}

Value unpack_value(const TypeInfo& type, const reflection_value& v) {
    if (type.kind == TypeKind::Builtin) {
        if (native_type(v.type) != type.native) throw std::invalid_argument("wrong field type");
        return scalar(v);
    }
    if ((v.type_id.serial || v.type_id.registry) &&
        TypeId{v.type_id.registry, v.type_id.serial} != type.id)
        throw std::invalid_argument("wrong plugin value type");
    if (type.kind == TypeKind::Enumeration && v.type == VALUE_ENUM) {
        for (const auto& [_, constant] : type.values)
            if (type.enum_bits(constant) == v.scalar.unsigned_integer) return constant;
        throw std::invalid_argument("undeclared enum value");
    }
    if (type.kind != TypeKind::Structure || v.type != VALUE_STRUCT || !v.items || v.count != type.fields.size())
        throw std::invalid_argument("invalid structure");
    RuntimeValue result{type.id, 0, {}};
    for (size_t i = 0; i < v.count; ++i) {
        auto field = runtime_registry().find_type(type.fields[i].type);
        if (!field) throw std::invalid_argument("field type expired");
        result.fields.push_back(unpack_value(*field, v.items[i]));
    }
    return result;
}

struct Reply {
    uint32_t type;
    std::optional<Value> value;
    bool invalid{};
    Pool result_pool;
    static abi_status ABI_CALL emit_object(void* sink, void* ptr) noexcept {
        if (!sink) return ABI_INVALID_ARGUMENT;
        auto& reply = *static_cast<Reply*>(sink);
        if (!reply.invalid && !reply.value && reply.result_pool && !reply.result_pool->value_type && ptr) {
            try {
                reply.value = adopt(reply.result_pool, ptr, true);
                if (reply.value) return ABI_OK;
            } catch (...) { reply.invalid = true; return ABI_INTERNAL; }
        }
        reply.invalid = true;
        return ABI_INVALID_ARGUMENT;
    }
    static abi_status ABI_CALL emit(void* sink, const reflection_value* v) noexcept {
        auto& reply = *static_cast<Reply*>(sink);
        if (reply.invalid || reply.value || !v) {
            reply.invalid = true;
            return ABI_INVALID_ARGUMENT;
        }
        try {
            if (reply.result_pool && reply.result_pool->value_type)
                reply.value = unpack_value(*reply.result_pool->value_type, *v);
            else if (!reply.result_pool && v->type == reply.type)
                reply.value = scalar(*v);
            else
                throw std::invalid_argument("wrong return type");
            return ABI_OK;
        } catch (...) { reply.invalid = true; return ABI_INVALID_ARGUMENT; }
    }
};


bool valid_name(std::string_view name) {
    return !name.empty() && !name.starts_with("__") && name != "_native" &&
           !(name.front() >= '0' && name.front() <= '9') &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == name.npos;
}

std::vector<Parameter> signature(const PluginSession& session, const corona_plugin_parameter* params, size_t count, const Pool& self = {}) {
    if (count && !params) throw std::invalid_argument("missing parameters");
    std::vector<Parameter> result;
    for (size_t i = 0; i < count; ++i) {
        const auto& p = params[i];
        if (!p.name || !*p.name || p.type == VALUE_VOID) throw std::invalid_argument("invalid parameter");
        if (auto pool = resolve(session, p.type, self))
            result.push_back({p.name, pool->native(), {}, pool->name});
        else
            result.push_back({p.name, native_type(p.type)});
    }
    return result;
}

struct ArgumentsView {
    Reflection::detail::ValueViews views;
    std::vector<reflection_value> values;
    std::deque<std::vector<reflection_value>> records;
    reflection_value encode(const Value& input) {
        auto value = views.encode(input);
        if (auto runtime = input.get_if<RuntimeValue>(); runtime && value.type == VALUE_STRUCT) {
            auto& fields = records.emplace_back();
            for (const auto& field : runtime->fields) fields.push_back(encode(field));
            value.items = fields.data();
            value.count = fields.size();
        }
        return value;
    }
    // A nested callback must not borrow an outer call's arguments.
    static inline thread_local const ArgumentsView* current = nullptr;
    const ArgumentsView* previous = current;
    const std::vector<Value>& original;
    explicit ArgumentsView(const std::vector<Value>& args) : original(args) {
        values.reserve(args.size());
        for (const auto& arg : args) values.push_back(encode(arg));
        current = this;
    }
    ~ArgumentsView() { current = previous; }
    static void* ABI_CALL borrow(const reflection_value* arg) noexcept {
        if (!current || !arg) return nullptr;
        for (size_t i = 0; i < current->values.size(); ++i) {
            if (&current->values[i] != arg) continue;
            auto ref = current->original[i].get_if<ObjectRef>();
            if (!ref) return nullptr;
            auto instance = dynamic_cast<PluginInstance*>(ref->runtime_instance().get());
            return instance ? instance->ptr : nullptr;
        }
        return nullptr;
    }
};

Value invoke_plugin(corona_plugin_call call, void* user, uint32_t type, const std::vector<Value>& args, const std::weak_ptr<PluginType>& result) {
    ArgumentsView input(args);
    Reply reply{type, {}, false, result.lock()};
    if (call(user, input.values.data(), input.values.size(), Reply::emit, &reply) != ABI_OK ||
        reply.invalid || (!reply.value && type != VALUE_VOID))
        throw std::runtime_error("plugin call failed or returned an invalid result");
    return reply.value ? *reply.value : Value::void_result();
}

Reflection::detail::Invoker member(corona_plugin_call call, uint32_t type, std::weak_ptr<PluginType> result = {}) {
    if (!call) throw std::invalid_argument("missing member callback");
    return [call, type, result](void* self, const std::vector<Value>& args) {
        auto& instance = static_cast<PluginInstance&>(*static_cast<Reflection::detail::RuntimeInstance*>(self));
        PluginSession::Call guard(instance.pool->session.lock());
        if (!guard) throw std::runtime_error("plugin has stopped");
        return invoke_plugin(call, instance.ptr, type, args, result);
    };
}

Pool make_type(const std::shared_ptr<PluginSession>& session, const char* name) {
    auto pool = std::make_shared<PluginType>();
    pool->session = session;
    pool->name = session->name + "." + name;
    pool->store = session->plugin_types.empty() ? std::make_shared<PluginType::Store>()
                                                : session->plugin_types.front().lock()->store;
    return pool;
}

abi_status publish_type(PluginSession& session, const Pool& pool, Registration batch,
                        uint32_t* code = nullptr, const char* first = nullptr) {
    session.plugin_types.reserve(session.plugin_types.size() + 1);
    pool->result = runtime_registry().commit(std::move(batch));
    if (!pool->result.ok()) return ABI_INVALID_ARGUMENT;
    if (code) {
        pool->value_type = runtime_registry().find_type(pool->name);
        const auto& info = *pool->value_type;
        pool->initial = first ? info.values.at(first) : info.metadata.at("prototype");
    }
    if (!session.own(pool)) return ABI_NOT_READY;
    if (code) *code = first_type + static_cast<uint32_t>(session.plugin_types.size());
    session.plugin_types.push_back(pool);
    return ABI_OK;
}

abi_status ABI_CALL register_enum(void* token, const char* name, const corona_plugin_constant* constants,
                                   size_t count, int blueprint, uint32_t* code) noexcept {
    if (code) *code = 0;
    try {
        if (!name || !valid_name(name) || !constants || !count || !code) return ABI_INVALID_ARGUMENT;
        auto session = plugin_session(token, true);
        if (!session || !session->active) return ABI_NOT_READY;
        std::map<std::string, int64_t> values;
        std::set<int64_t> numbers;
        std::set<std::string> labels;
        for (size_t i = 0; i < count; ++i) {
            auto [key, number] = constants[i];
            if (!key || !valid_name(key) || (key[0] == '_' && std::string_view(key).ends_with('_')) ||
                !numbers.insert(number).second) return ABI_INVALID_ARGUMENT;
            std::string label(key);
            for (char& c : label) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (!labels.insert(label).second) return ABI_INVALID_ARGUMENT;
            values.emplace(key, number);
        }
        auto pool = make_type(session, name);
        Registration batch{Access::Api};
        batch.runtime_enum(pool->name, values).meta("plugin", session->name).meta("default_key", constants[0].name)
            .meta("blueprint", blueprint != 0).meta("mcp", false);
        return publish_type(*session, pool, std::move(batch), code, constants[0].name);
    } catch (...) { return ABI_INTERNAL; }
}

abi_status ABI_CALL register_struct(void* token, const char* name, const corona_plugin_parameter* fields,
                                     size_t count, int blueprint, uint32_t* code) noexcept {
    if (code) *code = 0;
    try {
        if (!name || !valid_name(name) || !fields || !count || !code) return ABI_INVALID_ARGUMENT;
        auto session = plugin_session(token, true);
        if (!session || !session->active) return ABI_NOT_READY;
        auto params = signature(*session, fields, count);
        size_t depth = 1;
        for (size_t i = 0; i < count; ++i) {
            if (!valid_name(params[i].name)) return ABI_INVALID_ARGUMENT;
            if (auto pool = resolve(*session, fields[i].type, {})) {
                if (!pool->initial || pool->depth >= 64) return ABI_INVALID_ARGUMENT;
                if (depth <= pool->depth) depth = pool->depth + 1;
                params[i].default_value = pool->initial;
            } else {
                reflection_value zero{};
                zero.type = fields[i].type;
                params[i].default_value = scalar(zero);
            }
        }
        auto pool = make_type(session, name);
        pool->depth = depth;
        Registration batch{Access::Api};
        batch.runtime_struct(pool->name, std::move(params)).meta("plugin", session->name)
            .meta("blueprint", blueprint != 0).meta("mcp", false);
        return publish_type(*session, pool, std::move(batch), code);
    } catch (const std::invalid_argument&) { return ABI_INVALID_ARGUMENT; }
    catch (...) { return ABI_INTERNAL; }
}

abi_status ABI_CALL register_type(void* token, const corona_plugin_type* desc) noexcept {
    try {
        if (!desc || !desc->name || !valid_name(desc->name) || !desc->create || !desc->destroy ||
            (desc->method_count && !desc->methods) || (desc->property_count && !desc->properties))
            return ABI_INVALID_ARGUMENT;
        auto session = plugin_session(token, true);
        if (!session || !session->active) return ABI_NOT_READY;
        auto pool = make_type(session, desc->name);
        pool->destroy = desc->destroy;
        auto factory = [weak = std::weak_ptr(pool), create = desc->create, user = desc->user]
                       (const std::vector<Value>& args) -> Value {
            auto owner = weak.lock();
            PluginSession::Call guard(owner ? owner->session.lock() : nullptr);
            if (!guard) throw std::runtime_error("plugin has stopped");
            ArgumentsView input(args);
            void* ptr = nullptr;
            if (create(user, input.values.data(), input.values.size(), &ptr) != ABI_OK || !ptr)
                throw std::runtime_error("plugin constructor failed");
            try {
                if (auto value = adopt(owner, ptr, false)) return *value;
            } catch (...) { owner->dispose(ptr); throw; }
            throw std::runtime_error("constructor reused a live object");
        };
        Registration batch{Access::Api};
        const auto name = session->name + "." + desc->name;
        batch.runtime_object(name, session->name + ".create_" + desc->name, std::move(factory),
                             signature(*session, desc->parameters, desc->count, pool))
            .meta("plugin", session->name).meta("plugin_type", name)
            .meta("blueprint", desc->blueprint != 0).meta("mcp", false);
        for (size_t i = 0; i < desc->method_count; ++i) {
            const auto& m = desc->methods[i];
            if (!m.name || !valid_name(m.name)) return ABI_INVALID_ARGUMENT;
            auto result = resolve(*session, m.result_type, pool);
            batch.runtime_method(m.name, member(m.call, m.result_type, result),
                                 signature(*session, m.parameters, m.count, pool),
                                 result ? result->native() : native_type(m.result_type))
                .runtime_result(result ? result->name : "");
        }
        for (size_t i = 0; i < desc->property_count; ++i) {
            const auto& p = desc->properties[i];
            if (!p.name || !valid_name(p.name) || p.type == VALUE_VOID) return ABI_INVALID_ARGUMENT;
            auto result = resolve(*session, p.type, pool);
            batch.runtime_property(p.name, result ? result->native() : native_type(p.type), member(p.get, p.type, result),
                                   p.set ? member(p.set, VALUE_VOID) : Reflection::detail::Invoker{},
                                   result ? result->name : "");
        }
        return publish_type(*session, pool, std::move(batch));
    } catch (const std::invalid_argument&) { return ABI_INVALID_ARGUMENT; }
    catch (...) { return ABI_INTERNAL; }
}

abi_status ABI_CALL register_function(void* token, const corona_plugin_function* fn) noexcept {
    try {
        if (!fn || !fn->call || !fn->name || !*fn->name ||
            std::string_view(fn->name).find('.') != std::string_view::npos) return ABI_INVALID_ARGUMENT;
        auto session = plugin_session(token, true);
        if (!session || !session->active) return ABI_NOT_READY;
        auto parameters = signature(*session, fn->parameters, fn->count);
        auto result = resolve(*session, fn->result_type, {});
        auto invoke = [weak = std::weak_ptr(session), call = fn->call, user = fn->user,
                       type = fn->result_type, output = std::weak_ptr(result)](const std::vector<Value>& args) -> Value {
            PluginSession::Call guard(weak.lock());
            if (!guard) throw std::runtime_error("plugin has stopped");
            return invoke_plugin(call, user, type, args, output);
        };
        Registration batch{Access::Api};
        batch.function(session->name + "." + fn->name, std::move(invoke), std::move(parameters),
                       false, result ? result->native() : native_type(fn->result_type))
            .runtime_result(result ? result->name : "")
            .meta("plugin", session->name).meta("blueprint", fn->blueprint != 0).meta("mcp", false);
        auto resource = std::make_shared<RegistrationOwner>();
        resource->result = runtime_registry().commit(std::move(batch));
        if (!resource->result.ok()) return ABI_INVALID_ARGUMENT;
        return session->own(resource) ? ABI_OK : ABI_NOT_READY;
    } catch (const std::invalid_argument&) { return ABI_INVALID_ARGUMENT; }
    catch (...) { return ABI_INTERNAL; }
}
}  // namespace

void publish_plugin_reflection(PluginHost& host) {
    static const corona_plugin_reflection api{register_function, register_type, object_type, ArgumentsView::borrow, Reply::emit_object,
                                               register_enum, register_struct};
    host.provide_service(CORONA_PLUGIN_REFLECTION, 1, &api, sizeof(api));
}
}  // namespace Corona::Host
