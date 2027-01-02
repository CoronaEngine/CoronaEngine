#pragma once
#include <CoronaEngineC.h>

/* Query with get_service(..., CORONA_PLUGIN_REFLECTION, 1, sizeof(...)).
 * Register during initialize. The host copies names and parameters and
 * publishes <plugin name>.<name>. Callbacks may run on script threads.
 * Arguments are borrowed until return. Emit exactly one result synchronously
 * (none for VALUE_VOID). The host copies the result inside emit. */
#define CORONA_PLUGIN_REFLECTION "corona.plugin_reflection"
typedef struct corona_plugin_parameter {
    const char* name;
    uint32_t type; /* scalar tag or a type code from this plugin's registration */
} corona_plugin_parameter;
typedef abi_status (ABI_CALL* corona_emit_value)(void* sink, const reflection_value* value);
typedef abi_status (ABI_CALL* corona_plugin_call)(void* user, const reflection_value* args,
    size_t count, corona_emit_value emit, void* sink);
typedef struct corona_plugin_function {
    const char* name;
    const corona_plugin_parameter* parameters;
    size_t count;
    uint32_t result_type; /* parameter types or VALUE_VOID */
    corona_plugin_call call;
    void* user;
    int blueprint; /* opt in to blueprint discovery */
} corona_plugin_function;
/* On success create transfers a unique non-null instance. The host calls destroy
 * once on last release or retirement. Calls can originate on script threads.
 * Members receive the instance as their first argument. Setters take one value
 * and return void. A null setter declares a read-only property. */
typedef abi_status (ABI_CALL* corona_plugin_create)(void* user, const reflection_value* args,
    size_t count, void** instance);
typedef void (ABI_CALL* corona_plugin_destroy)(void* instance);
typedef struct corona_plugin_method {
    const char* name;
    const corona_plugin_parameter* parameters;
    size_t count;
    uint32_t result_type;
    corona_plugin_call call;
} corona_plugin_method;
typedef struct corona_plugin_property {
    const char* name;
    uint32_t type;
    corona_plugin_call get;
    corona_plugin_call set;
} corona_plugin_property;
typedef struct corona_plugin_type {
    const char* name;
    const corona_plugin_parameter* parameters;
    size_t count;
    corona_plugin_create create;
    corona_plugin_destroy destroy;
    void* user;
    const corona_plugin_method* methods;
    size_t method_count;
    const corona_plugin_property* properties;
    size_t property_count;
    int blueprint;
} corona_plugin_type;
typedef struct corona_plugin_constant {
    const char* name;
    int64_t value;
} corona_plugin_constant;
/* In a type declaration this denotes the type being registered. */
#define CORONA_PLUGIN_SELF UINT32_MAX
typedef struct corona_plugin_reflection {
    abi_status (ABI_CALL* register_function)(void* plugin_token, const corona_plugin_function* function);
    abi_status (ABI_CALL* register_type)(void* plugin_token, const corona_plugin_type* type);
    /* During initialization, resolve a previously registered local type for
     * parameters and return types. Zero means missing. Never persist a code. */
    uint32_t (ABI_CALL* object_type)(void* plugin_token, const char* name);
    /* Only accepts &args[i] during the synchronous call. Never retain the pointer. */
    void* (ABI_CALL* borrow_object)(const reflection_value* arg);
    /* Return a borrowed instance of the declared type or transfer a new one.
     * Ownership of a new instance transfers only on ABI_OK. */
    abi_status (ABI_CALL* emit_object)(void* sink, void* instance);
    /* Returns a local signature code via out_type. Enums use VALUE_ENUM and
     * scalar.unsigned_integer (signed int64 bits). Structures use VALUE_STRUCT
     * with items/count in declaration order inside plugin callbacks only.
     * Emit fresh values with zero handle/type_id. Nested values are copied.
     * Defaults are the first declared enum constant, zero or empty string. */
    abi_status (ABI_CALL* register_enum)(void* token, const char* name, const corona_plugin_constant* constants,
                                         size_t count, int blueprint, uint32_t* out_type);
    abi_status (ABI_CALL* register_struct)(void* token, const char* name, const corona_plugin_parameter* fields,
                                           size_t count, int blueprint, uint32_t* out_type);
} corona_plugin_reflection;
