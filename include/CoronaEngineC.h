#pragma once

#ifndef CORONA_ENGINE_C_H
#define CORONA_ENGINE_C_H

/* CoronaEngine C ABI v7. Rebuild clients and plugins together. */
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#    if defined(ABI_API_BUILD)
#        define ABI_API __declspec(dllexport)
#    elif defined(ABI_SHARED)
#        define ABI_API __declspec(dllimport)
#    else
#        define ABI_API
#    endif
#    define ABI_CALL __cdecl
#else
#    if defined(ABI_API_BUILD)
#        define ABI_API __attribute__((visibility("default")))
#    elif defined(ABI_SHARED)
#        define ABI_API __attribute__((visibility("default")))
#    else
#        define ABI_API
#    endif
#    define ABI_CALL
#endif

#if defined(_WIN32)
#    define PLUGIN_EXPORT __declspec(dllexport)
#else
#    define PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* base_types */
#define ABI_VERSION 7u
#define STRUCT_VERSION 1u

typedef uint32_t abi_status;
enum {
    ABI_OK = 0,
    ABI_INVALID_ARGUMENT = 1,
    ABI_WRONG_THREAD = 2,
    ABI_STALE_HANDLE = 3,
    ABI_NOT_FOUND = 4,
    ABI_UNSUPPORTED = 5,
    ABI_IO_ERROR = 6,
    ABI_OUT_OF_MEMORY = 7,
    ABI_SHUTTING_DOWN = 8,
    ABI_INTERNAL = 9,
    ABI_NOT_READY = 10,
    ABI_BUFFER_TOO_SMALL = 11
};

typedef struct struct_header {
    uint32_t size;
    uint32_t version;
} struct_header;

enum {
    VALUE_NULL = 0,
    VALUE_BOOL = 1,
    VALUE_INT = 2,
    VALUE_DOUBLE = 3,
    VALUE_STRING = 4,
    VALUE_LIST = 5, VALUE_MAP = 12,
    VALUE_MISSING = 6, VALUE_VOID = 7, VALUE_UINT = 8,
    VALUE_OBJECT = 9, VALUE_STRUCT = 10, VALUE_ENUM = 11
};

typedef struct reflection_id {
    uint64_t registry, serial;
} reflection_id;

/* Initialize unused fields to zero. VALUE_OBJECT, VALUE_STRUCT and VALUE_ENUM
 * carry type_id and handle. Pass those values back unchanged. An enum also
 * reports its underlying integer converted to uint64_t in scalar.unsigned_integer.
 * Strings are length-delimited and may contain embedded NUL bytes.
 * LIST and MAP borrow count items, recursively composed of null, scalars,
 * strings, lists and maps. MAP also borrows count unique VALUE_STRING keys.
 * Empty containers may use NULL arrays. Maximum nesting depth is 64. */
typedef struct reflection_value {
    uint32_t type;
    uint32_t reserved;
    union {
        int32_t boolean;
        int64_t integer;
        uint64_t unsigned_integer;
        double number;
    } scalar;
    const char* text;
    size_t text_size;
    reflection_id type_id;
    uint64_t handle;
    const struct reflection_value* items;
    const struct reflection_value* keys;
    size_t count;
} reflection_value;

#define SYSTEM_GEOMETRY  (1u << 0)
#define SYSTEM_MECHANICS (1u << 1)
#define SYSTEM_OPTICS    (1u << 2)
#define SYSTEM_DISPLAY   (1u << 3)
#define SYSTEM_ACOUSTICS (1u << 4)
#define SYSTEM_SCRIPT    (1u << 5)
#define SYSTEM_NETWORK   (1u << 6)
#define SYSTEM_UI        (1u << 7)
#define SYSTEM_PRESENTATION      (1u << 8)
/* Multiple named systems may share this flag. They run on normal system
 * threads, not on the UI pump. Use a unique, plugin-qualified name. */
#define SYSTEM_EXTENSION (1u << 9)
#define SYSTEMS_SCENE \
    (SYSTEM_GEOMETRY | SYSTEM_MECHANICS | SYSTEM_OPTICS | SYSTEM_ACOUSTICS)

typedef struct engine_desc {
    struct_header header;
    uint32_t systems;
    uint32_t tick_rate;
} engine_desc;

typedef struct reflection_metadata {
    const char* key;
    reflection_value value;
} reflection_metadata;

typedef struct reflection_parameter {
    const char* name;
    reflection_id type;
    reflection_value default_value; /* VALUE_MISSING when required */
} reflection_parameter;

/* Descriptors and their nested data are borrowed from the snapshot.
 * Pass the descriptor itself as the first argument. Use instance 0 for globals.
 * Retired registrations cannot be called through an old snapshot. */
typedef struct reflection_result {
    reflection_value value;
    const char* error;
} reflection_result;

typedef struct reflection_function {
    const char* name;
    reflection_id id, owner, return_type;
    const reflection_parameter* parameters;
    size_t parameter_count;
    const reflection_metadata* metadata;
    size_t metadata_count;
    uint32_t is_variadic, is_const, thread_bound;
    abi_status (ABI_CALL* invoke)(const struct reflection_function* self, uint64_t instance,
        const reflection_value* args, size_t count, const reflection_result** out);
} reflection_function;

typedef struct reflection_member {
    const char* name;
    reflection_id type;
    const reflection_metadata* metadata;
    size_t metadata_count;
    reflection_id owner;
    size_t index;
    abi_status (ABI_CALL* get)(const struct reflection_member* self, uint64_t instance,
        const reflection_result** out);
    /* NULL for read-only members. Field writes return a new struct, property writes return void. */
    abi_status (ABI_CALL* set)(const struct reflection_member* self, uint64_t instance,
        const reflection_value* value, const reflection_result** out);
} reflection_member;

enum { REFLECTION_BUILTIN, REFLECTION_STRUCTURE, REFLECTION_ENUMERATION, REFLECTION_OBJECT,
       REFLECTION_LIST, REFLECTION_MAP, REFLECTION_OPTIONAL };
typedef struct reflection_type {
    const char* name;
    /* Follow underlying_type for enum bases, list elements, UTF-8 map values
     * and optional payloads. Optional null is VALUE_NULL, not VALUE_MISSING. */
    reflection_id id, underlying_type;
    uint32_t kind;
    const reflection_member* fields;
    size_t field_count;
    const reflection_member* properties;
    size_t property_count;
    const reflection_function* methods;
    size_t method_count;
    const reflection_metadata* values; /* enum constants */
    size_t value_count;
    const reflection_metadata* metadata;
    size_t metadata_count;
} reflection_type;

typedef struct reflection_snapshot {
    const reflection_function* functions;
    size_t function_count;
    const reflection_type* types;
    size_t type_count;
} reflection_snapshot;

/* Calls return operation status directly. Release every non-NULL result, even
 * on error. Result data lives independently of the snapshot. Retain borrowed
 * handles before releasing their owner. Retained object references stay weak.
 * VALUE_MISSING selects a default. VALUE_VOID is only valid as a result. */
typedef struct reflection_api {
    struct_header header;
    abi_status (ABI_CALL* acquire_snapshot)(const reflection_snapshot** out);
    void (ABI_CALL* release_snapshot)(const reflection_snapshot* snapshot);
    void (ABI_CALL* release_result)(const reflection_result* result);
    abi_status (ABI_CALL* retain)(uint64_t borrowed, uint64_t* owned);
    abi_status (ABI_CALL* release)(uint64_t owned);
    /* Synchronously run a read-only projection on this thread. Discard the
     * result on ABI_NOT_READY (a participating source changed during the read).
     * The callback is invoked once and must not throw across the ABI. */
    abi_status (ABI_CALL* read_consistent)(abi_status (ABI_CALL* read)(void*), void* context);
} reflection_api;

/* Initialize and shut down on the host thread. Acquire a fresh snapshot
 * after initialization or registration changes. last_error is thread-local. */
typedef struct engine_api {
    struct_header header;
    const reflection_api* reflection;
    const char* (ABI_CALL* status_string)(abi_status status);
    const char* (ABI_CALL* last_error)(void);
    void (ABI_CALL* desc_default)(engine_desc* desc, size_t size);
    abi_status (ABI_CALL* initialize)(const engine_desc* desc);
    abi_status (ABI_CALL* shutdown)(void);
    uint8_t (ABI_CALL* initialized)(void);
    abi_status (ABI_CALL* tick)(double delta_seconds);
    void (ABI_CALL* request_exit)(void);
    uint8_t (ABI_CALL* should_exit)(void);
} engine_api;

/* Returns NULL on version mismatch. Tables live until the library is unloaded. */
ABI_API const engine_api* ABI_CALL get_engine_api(uint32_t version);

/* -----------------------------------------------------------------------------
 * Plugin host ABI
 *
 * A plugin is a same-process dynamic module exporting exactly the C symbol
 * `plugin_entry` with type plugin_entry_fn. The host calls it with
 * ABI_VERSION and the capacity of out_plugin in bytes, then validates the returned descriptor header (size/version).
 *
 * The host passes a plugin_host_api function table and a plugin_environment to
 * the plugin's initialize callback. Strings and arrays borrowed through a call
 * or callback are UTF-8 and remain valid only until that call/callback returns;
 * the plugin copies data it needs to keep. Plugin-owned system state is opaque
 * to the host and is released by the plugin's destroy/shutdown callbacks.
 *
 * Headers use {size, version}: the producer sets size to the number of bytes it
 * wrote and version to ABI_VERSION; a consumer reads only the prefix covered
 * by size. Unknown ABI versions are rejected.
 * -------------------------------------------------------------------------- */


enum {
    LOG_LEVEL_TRACE = 0,
    LOG_LEVEL_DEBUG = 1,
    LOG_LEVEL_INFO = 2,
    LOG_LEVEL_WARNING = 3,
    LOG_LEVEL_ERROR = 4,
    LOG_LEVEL_CRITICAL = 5
};

typedef struct input_event {
    const char* kind;
    const char* archive_session;
    const char* scene_id;
    const char* camera_id;
    const char* code;
    const char* key;
    const char* modifiers;
    const char* event;
    const char* button;
    double x, y;
    double dx, dy;
    double viewport_x, viewport_y, viewport_width, viewport_height;
    /* Borrowed for the duration of input_event_fn. Zero means no physical key. */
    uint32_t scancode_id;
    const char* scancode;
    const char* text; /* UTF-8 commit for kind "text", never IME pre-edit */
    uint64_t timestamp_ns;
    uint32_t window_id, device_id, modifier_mask, clicks;
    int repeat;
    const char* source;
    double scale_x, scale_y;
} input_event;

/* Borrowed settings. Custom cursor pixels are tightly packed RGBA8. */
typedef struct game_mouse_settings {
    int relative, visible, confined;
    const char* cursor;
    const unsigned char* rgba;
    uint32_t width, height, hot_x, hot_y;
} game_mouse_settings;

typedef struct plugin_environment {
    struct_header header;
    const char* executable_directory;
    const char* runtime_root;
    const char* editor_directory;
    const char* plugin_directory;
    const reflection_value* config; /* optional borrowed map */
} plugin_environment;

typedef struct system_provider {
    struct_header header;
    uint32_t bit;
    const char* name;
    int32_t priority;
    int32_t target_fps;
    void* userdata;
    void* (ABI_CALL* create)(void* userdata);
    void (ABI_CALL* destroy)(void* state);
    abi_status (ABI_CALL* initialize)(void* state);
    void (ABI_CALL* update)(void* state);
    void (ABI_CALL* stop)(void* state);
    void (ABI_CALL* shutdown)(void* state);
    void (ABI_CALL* pump_update)(void* state);
    int (ABI_CALL* pump_is_running)(void* state);
    void (ABI_CALL* pump_stop)(void* state);
    /* Optional v7 tail. A provider opting in must make stop() signal-only.
     * The host bounds the worker join and calls this diagnostic hook on the
     * lifecycle thread if the worker is stuck. Never wait for the worker here. */
    void (ABI_CALL* on_stop_timeout)(void* state);
} system_provider;

typedef void (ABI_CALL* input_event_fn)(void* user, const input_event* event);

typedef struct input_queue_stats {
    uint64_t capacity, queue_size, queue_peak;
    uint64_t events_received, events_processed, events_merged, events_dropped, overflow_resets;
    double latency_ms;
} input_queue_stats;

typedef struct plugin_host_api {
    struct_header header;
    void (ABI_CALL* log)(void* plugin_token, uint32_t level, const char* message);
    abi_status (ABI_CALL* register_system_provider)(
        void* plugin_token, const system_provider* provider);
    const reflection_api* (ABI_CALL* get_reflection_api)(void* plugin_token, uint32_t version);
    size_t (ABI_CALL* input_drain)(
        void* plugin_token, input_event_fn on_event, void* user);
    void (ABI_CALL* set_game_input_mode)(void* plugin_token, int mode);
    int (ABI_CALL* game_input_mode)(void* plugin_token);
    void (ABI_CALL* request_show_window)(void* plugin_token);
    void (ABI_CALL* set_game_text_input)(void* plugin_token, int enabled);
    void (ABI_CALL* set_game_mouse)(void* plugin_token, const game_mouse_settings* settings);
    void (ABI_CALL* warp_game_mouse)(void* plugin_token, double x, double y);
    void (ABI_CALL* get_input_stats)(void* plugin_token, input_queue_stats* output);
    /* Optional v7 tail. Check header.size before accessing these fields.
     * Register a borrowed immutable function table during initialize only.
     * A consumer must list the publishing plugin in its dependencies. The
     * table remains valid through the consumer's shutdown, never beyond it.
     * Service versions are exact, independent of the host ABI version. */
    abi_status (ABI_CALL* register_service)(void* plugin_token, const char* name,
        uint32_t version, const void* table, size_t size);
    const void* (ABI_CALL* get_service)(void* plugin_token, const char* name,
        uint32_t version, size_t minimum_size);
    /* Borrowed version of a currently initialized plugin, or NULL. */
    const char* (ABI_CALL* plugin_version)(void* plugin_token, const char* name);
    /* Optional v7 tail. Report a terminal runtime failure from any thread.
     * The host copies the first nonempty UTF-8 message per plugin session.
     * Repeated reports are idempotent. Only the host decides whether to exit.
     * During initialization return a failure status instead. */
    abi_status (ABI_CALL* report_failure)(void* plugin_token, const char* message);
} plugin_host_api;

typedef struct plugin_desc {
    struct_header header;
    const char* name;
    const char* version;
    void* state;
    abi_status (ABI_CALL* initialize)(
        void* state, const plugin_host_api* host, void* plugin_token,
        const plugin_environment* environment);
    abi_status (ABI_CALL* shutdown)(
        void* state, const plugin_host_api* host, void* plugin_token);
} plugin_desc;

typedef abi_status (ABI_CALL* plugin_entry_fn)(
    uint32_t host_abi_version, plugin_desc* out_plugin, uint32_t capacity);

#ifdef __cplusplus
}
#endif

#endif /* CORONA_ENGINE_C_H */
