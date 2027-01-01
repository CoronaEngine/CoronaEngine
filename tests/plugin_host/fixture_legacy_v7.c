/* Frozen ABI v7 prefixes from before report_failure and on_stop_timeout.
 * Build independently of the current SDK so a layout change cannot silently
 * update both the test module and the host. */
#include <stdint.h>
#include <stddef.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

typedef struct { uint32_t size, version; } header;
typedef void (*callback)(void*);
typedef struct {
    header abi;
    uint32_t bit;
    const char* name;
    int32_t priority, fps;
    void* userdata;
    void* (*create)(void*);
    callback destroy;
    uint32_t (*initialize)(void*);
    callback update, stop, shutdown, pump;
    int (*running)(void*);
    callback pump_stop;
} provider_v7;

typedef struct {
    header abi;
    void (*log)(void*, uint32_t, const char*);
    uint32_t (*register_system)(void*, const provider_v7*);
    void (*unused[10])(void);
    const void* (*get_service)(void*, const char*, uint32_t, size_t);
    const char* (*plugin_version)(void*, const char*);
} host_v7;

typedef struct {
    header abi;
    const char* name;
    const char* version;
    void* state;
    uint32_t (*initialize)(void*, const host_v7*, void*, const void*);
    uint32_t (*shutdown)(void*, const host_v7*, void*);
} descriptor_v7;

_Static_assert(sizeof(provider_v7) == 112 && sizeof(host_v7) == 120, "64-bit v7 prefixes");
static void* create(void* user) { return user; }
static uint32_t initialize(void* state, const host_v7* host, void* token, const void* env) {
    (void)state;
    (void)env;
    if (!host || host->abi.size < sizeof(host_v7) || host->abi.version != 7) return 5;
    const int* answer = host->get_service(token, "consumer.value", 1, sizeof(int));
    if (!answer || *answer != 42 || !host->plugin_version(token, "consumer")) return 4;
    provider_v7 provider = {0};
    provider.abi.size = sizeof(provider);
    provider.abi.version = 7;
    provider.bit = 1u << 9;
    provider.name = "LegacyExtension";
    provider.fps = 30;
    provider.userdata = token;
    provider.create = create;
    return host->register_system(token, &provider);
}
static uint32_t shutdown_plugin(void* state, const host_v7* host, void* token) {
    (void)state;
    (void)host;
    (void)token;
    return 0;
}

EXPORT uint32_t plugin_entry(uint32_t version, descriptor_v7* output, uint32_t capacity) {
    if (version != 7 || !output || capacity < sizeof(*output)) return 5;
    const descriptor_v7 desc = {{sizeof(desc), 7}, "legacy", "1.0", NULL, initialize, shutdown_plugin};
    *output = desc;
    return 0;
}
