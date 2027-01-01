#pragma once
#include <CoronaEngineC.h>

/* Resolve through get_service(name, version, sizeof(corona_presentation_api)).
 * v1 uses fixed payload layouts. Callbacks run on the native owner thread.
 * All text and callback arguments are borrowed for the call unless noted. */
#define CORONA_PRESENTATION_SERVICE "corona.presentation"
#define CORONA_PRESENTATION_VERSION 1u

typedef struct corona_window {
    uint32_t id;
    uint64_t generation;
} corona_window;

typedef struct corona_window_info {
    corona_window key;
    void* native;
    int32_t primary, visible;
    int32_t width, height, pixel_width, pixel_height, screen_x, screen_y;
} corona_window_info;

enum {
    CORONA_FOCUS, CORONA_CAPTURE_LOST, CORONA_MOVE, CORONA_CLICK, CORONA_WHEEL,
    CORONA_KEY, CORONA_TEXT, CORONA_COMPOSITION
};
enum { CORONA_LEFT, CORONA_RIGHT, CORONA_MIDDLE };
typedef struct corona_window_input {
    uint32_t kind;
    uint8_t shift, control, alt, command, caps_lock, num_lock, left, right, middle;
    int32_t x, y, dx, dy, button, count;
    int32_t focused, leave, released, pressed, repeat;
    int32_t virtual_key, native_code;
    uint16_t character;
    const char* utf8;
    size_t length;
    int32_t composition_start, composition_length, utf16_offsets;
} corona_window_input;

enum {
    CORONA_CURSOR_DEFAULT, CORONA_CURSOR_TEXT, CORONA_CURSOR_LINK, CORONA_CURSOR_MOVE,
    CORONA_CURSOR_CROSSHAIR, CORONA_CURSOR_WAIT, CORONA_CURSOR_NS, CORONA_CURSOR_EW,
    CORONA_CURSOR_HIDDEN
};
enum { CORONA_CARET, CORONA_CURSOR, CORONA_RESET_INPUT, CORONA_REQUEST_CLOSE };
typedef struct corona_window_feedback {
    uint32_t kind, cursor;
    int32_t x, y, width, height;
} corona_window_feedback;

/* Complete, tightly packed, top-left, premultiplied BGRA8. submit consumes
 * a valid release callback even on rejection. Release can run on any thread,
 * including after window retirement. It must only retire this buffer. */
typedef struct corona_surface_frame {
    uint64_t sequence;
    int32_t width, height;
    const uint8_t* pixels;
    size_t bytes;
    void* lease;
    void (ABI_CALL* release)(void* lease);
} corona_surface_frame;

typedef struct corona_presentation_client {
    void* user;
    abi_status (ABI_CALL* prepare)(void*);
    void (ABI_CALL* activate)(void*);
    void (ABI_CALL* stop)(void*);
    void (ABI_CALL* opened)(void*, const corona_window_info*);
    void (ABI_CALL* changed)(void*, const corona_window_info*);
    /* Return zero on backpressure. The host resets input to avoid stuck keys. */
    int (ABI_CALL* input)(void*, corona_window, const corona_window_input*);
    /* Return zero for deferred teardown, then call closed from a later pump. */
    int (ABI_CALL* closing)(void*, corona_window);
    void (ABI_CALL* pump)(void*);
    /* Return maximum sleep in ms. Call wake from any thread for earlier work. */
    uint32_t (ABI_CALL* prepare_wait)(void*, uint32_t limit_ms);
} corona_presentation_client;

typedef struct corona_presentation_api {
    void* host;
    /* During plugin initialization only. The host copies the client table.
     * The resulting handle is valid until stop returns. Join workers in stop. */
    abi_status (ABI_CALL* subscribe)(void* host, const corona_presentation_client*, void** handle);
    void (ABI_CALL* wake)(void* handle);
    /* One overlay slot per native window in v1. Binding creates a fresh
     * mailbox. Unbind is automatic on window close. Sequence starts at 1. */
    abi_status (ABI_CALL* bind)(void* handle, corona_window, int32_t order);
    abi_status (ABI_CALL* unbind)(void* handle, corona_window);
    abi_status (ABI_CALL* submit)(void* handle, corona_window, const corona_surface_frame*);
    abi_status (ABI_CALL* feedback)(void* handle, corona_window, const corona_window_feedback*);
    abi_status (ABI_CALL* closed)(void* handle, corona_window);
} corona_presentation_api;
