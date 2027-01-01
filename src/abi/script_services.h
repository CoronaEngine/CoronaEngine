#pragma once

#include <CoronaEngineC.h>

// Internal host service, v1. Borrowed until plugin shutdown. Exactly one of
// file and expression is non-null. Only the named provider handles the request.
#define CORONA_SCRIPT_COMMAND_SERVICE "corona.script_command"

typedef struct corona_script_command {
    const char* provider;
    const char* file;
    const char* expression;
    void* user;
    // Report success after normal script completion. A later runtime failure wins.
    void (ABI_CALL* succeeded)(void* user);
} corona_script_command;

// Only graphical sessions publish this service. The host copies the UTF-8
// endpoint before returning. An empty string revokes the endpoint.
#define CORONA_UI_RPC_SERVICE "corona.ui_rpc"
typedef struct corona_ui_rpc_api {
    abi_status (ABI_CALL* publish)(const char* endpoint);
} corona_ui_rpc_api;
