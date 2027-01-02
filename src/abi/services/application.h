#pragma once
#include <CoronaEngineC.h>

/* Optional application services, separate from the engine ABI. Strings
 * are UTF-8. Application metadata is valid through plugin shutdown. */
#define CORONA_APPLICATION_SERVICE "corona.application"
#define CORONA_EDITOR_SERVICE "corona.editor"
typedef struct corona_application_api {
    int argc;
    char** argv; /* read-only process arguments */
    const char* entry;
    const char* (ABI_CALL* rpc_endpoint)(void); /* valid until next call on this thread */
} corona_application_api;

/* Published only for editor sessions. JSON is borrowed during callbacks.
 * One session per document. A call synchronously delivers one result or error.
 * On successful subscribe, release(user) follows the final notification. */
typedef void (ABI_CALL* corona_json_fn)(void* user, const char* json);
typedef struct corona_editor_api {
    const char* file_dialog;
    void* (ABI_CALL* open)(void);
    void (ABI_CALL* close)(void* session);
    abi_status (ABI_CALL* call)(void* session, const char* operation, const char* params,
                                corona_json_fn result, void* user);
    void* (ABI_CALL* subscribe)(int64_t scene, corona_json_fn notify, void* user,
                                void (ABI_CALL* release)(void*));
    void (ABI_CALL* unsubscribe)(void* subscription);
    /* Queue a serialized drain on the host background pool. Never run inline.
     * The host drains admitted work before releasing plugin code. */
    int (ABI_CALL* post_background)(void (ABI_CALL* task)(void));
    /* Optional tail. The host cancels pending work and drains active calls
     * before shutdown. Release successful handles even after cancellation. */
    void* (ABI_CALL* subscribe_owned)(void* plugin_token, int64_t scene, corona_json_fn notify,
                                     void* user, void (ABI_CALL* release)(void*));
    void (ABI_CALL* unsubscribe_owned)(void* subscription);
    int (ABI_CALL* post_owned)(void* plugin_token, void (ABI_CALL* task)(void));
} corona_editor_api;
