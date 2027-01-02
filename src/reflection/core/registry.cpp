#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <stdexcept>

#include "detail/state.h"

namespace Corona::Reflection {

Registration& Registration::runtime_enum(std::string name, const std::map<std::string, int64_t>& constants) {
    declare<RuntimeValue>(std::move(name), TypeKind::Enumeration);
    auto& t = types_.back();
    t.underlying = typeid(int64_t);
    t.info.enum_bits = [](const Value& v) { return static_cast<uint64_t>(v.get<RuntimeValue>().number); };
    for (const auto& [key, number] : constants)
        t.info.values.emplace(key, RuntimeValue{{}, number, {}});
    return *this;
}

Registration& Registration::runtime_struct(std::string name, std::vector<Parameter> fields) {
    declare<RuntimeValue>(std::move(name), TypeKind::Structure);
    auto& t = types_.back();
    RuntimeValue prototype{};
    for (auto& item : fields) {
        const auto index = t.info.fields.size();
        t.field_types.push_back(item.type);
        t.runtime_fields.push_back(std::move(item.runtime_type));
        auto& field = t.info.fields.emplace_back();
        field.name = std::move(item.name);
        field.read = [index](const Value& v) { return v.get<RuntimeValue>().fields.at(index); };
        field.write = [index](Value& v, const Value& value) {
            auto copy = v.get<RuntimeValue>();
            copy.fields.at(index) = value;
            v = std::move(copy);
        };
        select(field, DeclarationKind::Field);
        if (!item.default_value) error_ = "missing prototype field";
        else prototype.fields.push_back(*item.default_value);
    }
    select(t.info, DeclarationKind::Type);
    return meta("prototype", std::move(prototype));
}

namespace {
std::atomic<uint64_t> next_instance{};

template <class T>
void builtin(detail::State& state, detail::Batch& batch, const char* name) {
    auto type = std::make_shared<TypeInfo>();
    type->id = {state.instance, ++state.next};
    type->native = typeid(T);
    type->name = name;
    type->access = Access::All;
    batch.types.emplace(typeid(T), std::move(type));
}

void unique_name(std::set<std::string>& names, const std::string& name, const std::string& scope) {
    if (name.empty() || !names.insert(name).second)
        throw std::invalid_argument(scope + ": empty or duplicate name '" + name + "'");
}

// A candidate only refers to its own types or already published batches.
// Dependencies therefore form a DAG ordered by commit sequence.
struct Resolver {
    detail::State& state;
    detail::Batch& batch;

    // Keep only imported descriptors and the field types reachable from them.
    // Their original batch can then release all executable callbacks immediately.
    void retain(const detail::Batch& source, std::type_index key, const std::shared_ptr<const TypeInfo>& type) {
        if (!batch.dependencies.emplace(key, type).second) return;
        auto retain_child = [&](TypeId id) {
            if (!id.serial) return;
            for (auto index : {&source.types, &source.dependencies})
                for (const auto& [child, info] : *index)
                    if (info->id == id) retain(source, child, info);
        };
        retain_child(type->underlying_type);
        for (const auto& field : type->fields) retain_child(field.type);
    }

    const TypeInfo* lookup(std::type_index key) {
        if (auto it = batch.types.find(key); it != batch.types.end()) return it->second.get();
        if (key == typeid(detail::RuntimeInstance) || key == typeid(RuntimeValue)) return nullptr;
        if (auto it = batch.dependencies.find(key); it != batch.dependencies.end()) return it->second.get();
        for (auto& [id, existing] : state.batches) {
            for (auto index : {&existing->types, &existing->dependencies}) {
                auto found = index->find(key);
                if (found == index->end()) continue;
                if (id) retain(*existing, key, found->second);
                return found->second.get();
            }
        }
        return nullptr;
    }

    void container(detail::ContainerDraft& draft, std::set<std::string>& names) {
        auto& info = draft.info;
        if (auto existing = lookup(info.native)) {
            if (existing->kind != info.kind) throw std::invalid_argument("conflicting container type");
            return;
        }
        auto child = lookup(draft.element);
        if (!child || (child->kind == TypeKind::Object) != bool(info.wrap_element) ||
            child->native == typeid(Value) ||
            child->native == typeid(ObjectRef) || child->native == typeid(Data))
            throw std::invalid_argument("container requires a concrete value type or a weak object reference");
        if (info.kind == TypeKind::Optional && child->kind == TypeKind::Optional)
            throw std::invalid_argument("nested optional has ambiguous null semantics");
        auto prefix = info.kind == TypeKind::List ? "list<" :
                      info.kind == TypeKind::Map ? "map<string," : "optional<";
        info.name = prefix + child->name + ">";
        unique_name(names, info.name, "container");
        info.id = {state.instance, ++state.next};
        info.underlying_type = child->id;
        info.access = child->access;
        auto key = info.native;
        batch.types.emplace(key, std::make_shared<TypeInfo>(std::move(info)));
    }

    TypeId resolve(std::type_index key, const Declaration& decl, std::string where, bool object = false) {
        const auto* type = lookup(key);
        if (!type || (type->kind == TypeKind::Object) != object)
            throw std::invalid_argument(where + (object ? ": unknown or non-object type" : ": unknown or non-value type"));
        if (!type->visible({decl.access}))
            throw std::invalid_argument(where + ": hidden type " + type->name);
        return type->id;
    }

    TypeId runtime_type(const std::string& name, const Declaration& decl) const {
        auto find = [&](const detail::Batch& source) -> TypeId {
            for (const auto& [key, type] : source.types)
                if ((key == typeid(detail::RuntimeInstance) || key == typeid(RuntimeValue)) &&
                    type->name == name && type->visible({decl.access})) return type->id;
            return {};
        };
        if (auto id = find(batch); id.serial) return id;
        for (const auto& [_, existing] : state.batches)
            if (auto id = find(*existing); id.serial) return id;
        throw std::invalid_argument("unknown runtime type " + name);
    }

    FunctionInfo bind(detail::FunctionDraft& f, detail::TypeDraft* owner = nullptr) {
        auto& info = f.info;
        if (owner) {
            info.owner = owner->info.id;
            info.restrict_to(owner->info);
            info.name = owner->info.name + "." + info.name;
        }
        if (!f.invoke || f.owner != (owner ? owner->type : std::type_index(typeid(void))))
            throw std::invalid_argument(info.name + ": invalid callable");
        info.id = {state.instance, ++state.next};
        info.return_type = f.runtime_result.empty() ? resolve(f.result, info, info.name, f.wrap_object != nullptr)
                                                    : runtime_type(f.runtime_result, info);
        if (f.wrap_object) {
            // Bind to the declaring registry and registration, even for isolated registries.
            f.invoke = [invoke = std::move(f.invoke), wrap = f.wrap_object, type = info.return_type](
                           void* self, const std::vector<Value>& args) {
                return wrap(invoke(self, args), type);
            };
        }
        std::set<std::string> names;
        for (auto& p : f.params) {
            auto where = info.name + " parameter " + std::to_string(info.params.size()) + " " + p.name;
            unique_name(names, p.name, where);
            if (p.type == typeid(void)) throw std::invalid_argument(where + ": void parameter");
            auto id = p.runtime_type.empty() ? resolve(p.type, info, where) : runtime_type(p.runtime_type, info);
            if (p.default_value) {
                auto value = detail::convert(*p.default_value, p.type, {});
                if (!value) throw std::invalid_argument(where + ": invalid default");
                p.default_value = std::move(value);
            }
            info.params.push_back({p.name, id, p.default_value});
        }
        auto snapshot = std::make_shared<const FunctionInfo>(info);
        if (!owner) batch.globals.emplace(info.name, snapshot);
        batch.calls.emplace(info.id.serial, std::make_shared<detail::Entry>(
                                                detail::Entry{snapshot, std::move(f.params), std::move(f.invoke), owner ? owner->alive : nullptr}));
        return info;
    }

    void members(detail::TypeDraft& t) {
        auto& type = t.info;
        std::set<std::string> names;
        if (type.kind == TypeKind::Enumeration)
            type.underlying_type = resolve(t.underlying, type, type.name);
        for (size_t i = 0; i < type.fields.size(); ++i) {
            auto& field = type.fields[i];
            unique_name(names, field.name, type.name);
            field.restrict_to(type);
            field.type = !t.runtime_fields.empty() && !t.runtime_fields[i].empty()
                ? runtime_type(t.runtime_fields[i], field)
                : resolve(t.field_types[i], field, type.name + "." + field.name);
        }
        for (auto& f : t.methods) {
            unique_name(names, f.info.name, type.name);
            type.methods.push_back(bind(f, &t));
        }
        for (auto& p : t.properties) {
            auto& info = p.info;
            info.restrict_to(type);
            unique_name(names, info.name, type.name);
            if (!p.getter.params.empty() || p.getter.result == typeid(void) ||
                (p.setter && (p.setter->params.size() != 1 || p.setter->result != typeid(void) ||
                              p.setter->params.front().type != p.getter.result)))
                throw std::invalid_argument(type.name + "." + info.name + ": invalid accessors");
            auto accessor = [&](detail::FunctionDraft& f) {
                f.info.access = info.access;
                return bind(f, &t);
            };
            auto getter = accessor(p.getter);
            info.getter = getter.id;
            info.type = getter.return_type;
            if (p.setter) info.setter = accessor(*p.setter).id;
            type.properties.push_back(std::move(info));
        }
    }
};

}  // namespace

struct detail::Lease {
    std::weak_ptr<detail::State> state;
    uint64_t id{};
    ~Lease() {
        if (auto s = state.lock()) s->retire(id);
    }
};

bool RegistrationResult::ok() const {
    if (!owner_) return false;
    auto state = owner_->state.lock();
    if (!state) return false;
    std::lock_guard lock(state->mutex);
    return state->batches.contains(owner_->id);
}

Registry::Registry() : state_(std::make_shared<detail::State>()) {
    state_->instance = ++next_instance;
    auto base = std::make_shared<detail::Batch>();
    builtin<void>(*state_, *base, "void");
    builtin<Value>(*state_, *base, "any");
    builtin<bool>(*state_, *base, "bool");
    builtin<int8_t>(*state_, *base, "int8");
    builtin<uint8_t>(*state_, *base, "uint8");
    builtin<int16_t>(*state_, *base, "int16");
    builtin<uint16_t>(*state_, *base, "uint16");
    builtin<int32_t>(*state_, *base, "int32");
    builtin<uint32_t>(*state_, *base, "uint32");
    builtin<int64_t>(*state_, *base, "int64");
    builtin<uint64_t>(*state_, *base, "uint64");
    builtin<float>(*state_, *base, "float");
    builtin<double>(*state_, *base, "double");
    builtin<std::string>(*state_, *base, "string");
    builtin<Data>(*state_, *base, "data");
    builtin<ObjectRef>(*state_, *base, "object");
    state_->batches.emplace(0, std::move(base));
}

Registry::~Registry() { close(); }

RegistrationResult Registry::commit(Registration&& input) {
    Registration batch(std::move(input));
    // Respect explicit aliases, mapped fields and previously published types. Run
    // user policies outside the lock. Publication below revalidates dependencies.
    if (!batch.pending_.empty()) {
        std::set<std::type_index> known;
        {
            std::lock_guard lock(state_->mutex);
            for (const auto& [id, b] : state_->batches)
                for (const auto* index : {&b->types, &b->dependencies})
                    for (const auto& [key, info] : *index) known.insert(key);
        }
        for (const auto& t : batch.types_) known.insert(t.type);
        while (!batch.pending_.empty()) {
            auto [key, reflect] = batch.pending_.front();
            batch.pending_.pop_front();
            if (known.insert(key).second) reflect(batch);
        }
    }
    RegistrationResult result;
    auto candidate = std::make_shared<detail::Batch>();
    std::lock_guard lock(state_->mutex);
    try {
        if (state_->closed) throw std::invalid_argument("registry closed");
        if (!batch.error_.empty()) throw std::invalid_argument(batch.error_);
        std::set<std::string> names;
        std::set<std::type_index> keys;
        for (auto& [id, b] : state_->batches) {
            for (auto index : {&b->types, &b->dependencies})
                for (auto& [key, type] : *index) {
                    names.insert(type->name);
                    keys.insert(key);
                }

            for (auto& [name, f] : b->globals) names.insert(name);
        }
        for (auto& t : batch.types_) {
            unique_name(names, t.info.name, "type");
            if (candidate->types.contains(t.type) ||
                (t.type != typeid(detail::RuntimeInstance) && t.type != typeid(RuntimeValue) &&
                 !keys.insert(t.type).second))
                throw std::invalid_argument(t.info.name + ": duplicate C++ type");
            t.info.native = t.type;
            t.info.id = {state_->instance, ++state_->next};
            if (t.type == typeid(RuntimeValue)) {
                auto stamp = [&](Value& value) {
                    auto copy = value.get<RuntimeValue>();
                    copy.type = t.info.id;
                    value = std::move(copy);
                };
                if (t.info.kind == TypeKind::Structure) stamp(t.info.metadata.at("prototype"));
                for (auto& [_, value] : t.info.values) stamp(value);
            }
            candidate->types.emplace(t.type, std::make_shared<TypeInfo>(t.info));
        }
        Resolver resolver{*state_, *candidate};
        for (auto& container : batch.containers_) resolver.container(container, names);
        for (auto& t : batch.types_) {
            resolver.members(t);
            candidate->types.at(t.type) = std::make_shared<TypeInfo>(std::move(t.info));
        }
        for (auto& f : batch.functions_) {
            unique_name(names, f.info.name, "function");
            resolver.bind(f);
        }
        auto lease = std::make_shared<detail::Lease>();
        lease->id = ++state_->next;
        state_->batches.emplace(lease->id, candidate);
        lease->state = state_;
        result.owner_ = std::move(lease);
    } catch (const std::invalid_argument& e) {
        result.error_ = e.what();
    }
    return result;
}

void detail::State::retire(uint64_t id) {
    // The extracted node drops user captures after the lock guard is destroyed.
    decltype(batches)::node_type removed;
    std::lock_guard lock(mutex);
    removed = batches.extract(id);
}

namespace {
template <class Visitor>
void visit_visible_types(detail::State& state, CallContext ctx, Visitor visitor) {
    std::lock_guard lock(state.mutex);
    for (const auto& [id, batch] : state.batches)
        for (auto index : {&batch->types, &batch->dependencies})
            for (const auto& [key, type] : *index)
                if (type->visible(ctx)) visitor(type);
}

std::shared_ptr<const TypeInfo> filter_type(std::shared_ptr<const TypeInfo> snapshot, CallContext ctx) {
    if (!snapshot || ctx.access == Access::Internal ||
        (snapshot->fields.empty() && snapshot->properties.empty() && snapshot->methods.empty()))
        return snapshot;
    auto filtered = std::make_shared<TypeInfo>(*snapshot);
    auto hidden = [ctx](const Declaration& d) { return !d.visible(ctx); };
    std::erase_if(filtered->methods, hidden);
    std::erase_if(filtered->properties, hidden);
    std::erase_if(filtered->fields, hidden);
    return filtered;
}

template <class Predicate>
std::shared_ptr<const TypeInfo> find_visible_type(detail::State& state, CallContext ctx, Predicate matches) {
    std::shared_ptr<const TypeInfo> snapshot;
    visit_visible_types(state, ctx, [&](const auto& type) {
        if (matches(*type)) snapshot = type;
    });
    return filter_type(std::move(snapshot), ctx);
}
}  // namespace

RegistrySnapshot Registry::snapshot(CallContext ctx) const {
    RegistrySnapshot result;
    {
        std::lock_guard lock(state_->mutex);
        for (const auto& [id, batch] : state_->batches) {
            for (const auto& [name, info] : batch->globals)
                if (info->visible(ctx)) result.functions.emplace(name, info);
            for (auto index : {&batch->types, &batch->dependencies})
                for (const auto& [key, type] : *index)
                    if (type->visible(ctx)) result.types.emplace(type->name, type);
        }
    }
    for (auto& [name, type] : result.types) type = filter_type(std::move(type), ctx);
    return result;
}


std::shared_ptr<const TypeInfo> Registry::find_type(std::string_view name, CallContext ctx) const {
    return find_visible_type(*state_, ctx, [&](const TypeInfo& type) { return type.name == name; });
}

std::shared_ptr<const TypeInfo> Registry::find_type(TypeId id, CallContext ctx) const {
    return find_visible_type(*state_, ctx, [&](const TypeInfo& type) { return type.id == id; });
}

std::shared_ptr<const TypeInfo> Registry::type_of(const Value& value, CallContext ctx) const {
    if (auto* ref = value.get_if<ObjectRef>()) return find_type(ref->type_id(), ctx);
    if (auto* runtime = value.get_if<RuntimeValue>()) return find_type(runtime->type, ctx);
    return find_visible_type(*state_, ctx, [&](const TypeInfo& type) { return type.native == value.type(); });
}

std::vector<std::string> Registry::type_names(CallContext ctx) const {
    std::set<std::string> names;
    visit_visible_types(*state_, ctx, [&](const auto& type) { names.insert(type->name); });
    return {names.begin(), names.end()};
}

std::shared_ptr<const FunctionInfo> Registry::find_function(std::string_view name, CallContext ctx) const {
    std::lock_guard lock(state_->mutex);
    for (auto& [id, b] : state_->batches) {
        auto it = b->globals.find(name);
        if (it != b->globals.end() && it->second->visible(ctx)) return it->second;
    }
    return {};
}

std::vector<std::string> Registry::names(CallContext ctx) const {
    std::vector<std::string> result;
    std::lock_guard lock(state_->mutex);
    for (auto& [id, b] : state_->batches) {
        for (auto& [name, info] : b->globals)
            if (info->visible(ctx)) result.push_back(name);
    }
    std::sort(result.begin(), result.end());
    return result;
}

TypeId Registry::object_type(std::type_index type) const {
    std::lock_guard lock(state_->mutex);
    for (auto& [id, b] : state_->batches) {
        auto it = b->types.find(type);
        if (it != b->types.end() && it->second->kind == TypeKind::Object) return it->second->id;
    }
    return {};
}

void Registry::close() {
    auto state = state_;
    decltype(state->batches) garbage;
    std::unique_lock lock(state->mutex);
    state->closed = true;
    garbage.swap(state->batches);
    if (!state->callers.contains(std::this_thread::get_id()))
        state->idle.wait(lock, [&] { return !state->active; });
}

Registry& runtime_registry() {
    static Registry registry;
    return registry;
}

}  // namespace Corona::Reflection
