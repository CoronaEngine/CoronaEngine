#include <abi/bindings/data.h>
#include <host/plugin_host/plugin_host.h>
#include <host/startup_config.h>
#include <reflection/host/json_binding.h>

#include <core/engine.h>
#include <core/engine_extensions.h>
#include <kernel/system/system_base.h>
#include <kernel/system/i_system_manager.h>
#include "../reflection_ping.h"
#include <services/host_services/host_commands.h>
#include <services/host_services/input_queue.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

std::filesystem::path plugin_path(const char* file_name) {
    return std::filesystem::path(CORONA_TEST_PLUGIN_DIR) / file_name;
}

std::string read_log(const std::filesystem::path& path) {
    std::ifstream input(path);
    return std::string{(std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>()};
}

Corona::Startup::PluginConfig make_config(std::string name, const char* file_name,
                                          const std::filesystem::path& log_path) {
    Corona::Startup::PluginConfig config;
    config.name = std::move(name);
    config.path = plugin_path(file_name).string();
    config.options = nlohmann::json{{"log", log_path.string()}}.dump();
    return config;
}

struct ProviderTrace {
    std::vector<std::string> events;

    bool has(std::string_view event) const {
        return std::find(events.begin(), events.end(), event) != events.end();
    }
};

ProviderTrace* trace_from(void* state) {
    return static_cast<ProviderTrace*>(state);
}

extern "C" void* ABI_CALL trace_create(void* userdata) {
    auto* trace = static_cast<ProviderTrace*>(userdata);
    trace->events.emplace_back("create");
    return trace;
}

extern "C" void ABI_CALL trace_destroy(void* state) {
    if (state != nullptr) {
        trace_from(state)->events.emplace_back("destroy");
    }
}

extern "C" abi_status ABI_CALL trace_initialize(void* state) {
    trace_from(state)->events.emplace_back("initialize");
    return ABI_OK;
}

extern "C" void ABI_CALL trace_update(void* state) {
    trace_from(state)->events.emplace_back("update");
}

extern "C" void ABI_CALL trace_stop(void* state) {
    trace_from(state)->events.emplace_back("stop");
}

extern "C" void ABI_CALL trace_shutdown(void* state) {
    trace_from(state)->events.emplace_back("shutdown");
}

extern "C" void ABI_CALL trace_pump_update(void* state) {
    trace_from(state)->events.emplace_back("pump_update");
}

extern "C" int ABI_CALL trace_pump_is_running(void* state) {
    return state != nullptr ? 1 : 0;
}

extern "C" void ABI_CALL trace_pump_stop(void* state) {
    trace_from(state)->events.emplace_back("pump_stop");
}

struct DynamicOutcome {
    int call_count = 0;
    abi_status status = ABI_INTERNAL;
    bool has_result = false;
    uint32_t result_type = VALUE_NULL;
    int64_t integer_value = 0;
    uint64_t unsigned_value = 0;
    bool boolean_value = false;
    double double_value = 0.0;
    std::string text;
    std::string error;
};

abi_status collect_names(const reflection_api* api, std::vector<std::string>& names) {
    const reflection_snapshot* view = nullptr;
    auto status = api->acquire_snapshot(&view);
    if (status != ABI_OK) return status;
    for (size_t i = 0; i < view->function_count; ++i) names.emplace_back(view->functions[i].name);
    api->release_snapshot(view);
    return ABI_OK;
}

void collect_dynamic_result(DynamicOutcome* outcome, abi_status status,
                            const reflection_value* result, const char* error) {
    ++outcome->call_count;
    outcome->status = status;
    outcome->error = error == nullptr ? "" : error;
    if (result == nullptr) {
        return;
    }
    outcome->has_result = true;
    outcome->result_type = result->type;
    switch (result->type) {
        case VALUE_BOOL:
            outcome->boolean_value = result->scalar.boolean != 0;
            break;
        case VALUE_INT:
            outcome->integer_value = result->scalar.integer;
            break;
        case VALUE_UINT:
            outcome->unsigned_value = result->scalar.unsigned_integer;
            break;
        case VALUE_DOUBLE:
            outcome->double_value = result->scalar.number;
            break;
        case VALUE_MAP:
            outcome->text = Corona::Abi::read(*result).dump();
            break;
        case VALUE_STRING:
            outcome->text.assign(result->text == nullptr ? "" : result->text, result->text_size);
            break;
        default:
            break;
    }
}

reflection_value make_int(int64_t value) {
    reflection_value value_out{};
    value_out.type = VALUE_INT;
    value_out.scalar.integer = value;
    return value_out;
}

reflection_value make_bool(bool value) {
    reflection_value value_out{};
    value_out.type = VALUE_BOOL;
    value_out.scalar.boolean = value ? 1 : 0;
    return value_out;
}

reflection_value make_double(double value) {
    reflection_value value_out{};
    value_out.type = VALUE_DOUBLE;
    value_out.scalar.number = value;
    return value_out;
}

reflection_value make_text(uint32_t type, std::string_view value) {
    reflection_value value_out{};
    value_out.type = type;
    value_out.text = value.data();
    value_out.text_size = value.size();
    return value_out;
}

abi_status invoke_reflected(const plugin_host_api* api, void* token, const char* name,
                       const std::vector<reflection_value>& args, DynamicOutcome& outcome) {
    auto* service = api->get_reflection_api(token, ABI_VERSION);
    const reflection_snapshot* view = nullptr;
    auto status = service->acquire_snapshot(&view);
    if (status != ABI_OK) return status;
    const reflection_result* out = nullptr;
    status = ABI_NOT_FOUND;
    for (size_t i = 0; i < view->function_count; ++i) {
        const auto& f = view->functions[i];
        if (std::string_view(f.name) != name) continue;
        status = f.invoke(&f, 0, args.data(), args.size(), &out);
        break;
    }
    service->release_snapshot(view);
    collect_dynamic_result(&outcome, status, status == ABI_OK ? &out->value : nullptr,
                           out ? out->error : "unknown function");
    service->release_result(out);
    return status;
}

struct InputObservation {
    int count = 0;
    std::string kind;
    std::string archive_session;
    std::string scene_id;
    std::string camera_id;
    std::string code;
    std::string key;
    std::string modifiers;
    std::string event;
    std::string button;
    double x = 0;
    double y = 0;
    double dx = 0;
    double dy = 0;
    double viewport_x = 0;
    double viewport_y = 0;
    double viewport_width = 0;
    double viewport_height = 0;
};

extern "C" void ABI_CALL collect_input(void* user, const input_event* event) {
    auto* observation = static_cast<InputObservation*>(user);
    ++observation->count;
    if (event == nullptr) {
        return;
    }
    observation->kind = event->kind == nullptr ? "" : event->kind;
    observation->archive_session = event->archive_session == nullptr ? "" : event->archive_session;
    observation->scene_id = event->scene_id == nullptr ? "" : event->scene_id;
    observation->camera_id = event->camera_id == nullptr ? "" : event->camera_id;
    observation->code = event->code == nullptr ? "" : event->code;
    observation->key = event->key == nullptr ? "" : event->key;
    observation->modifiers = event->modifiers == nullptr ? "" : event->modifiers;
    observation->event = event->event == nullptr ? "" : event->event;
    observation->button = event->button == nullptr ? "" : event->button;
    observation->x = event->x;
    observation->y = event->y;
    observation->dx = event->dx;
    observation->dy = event->dy;
    observation->viewport_x = event->viewport_x;
    observation->viewport_y = event->viewport_y;
    observation->viewport_width = event->viewport_width;
    observation->viewport_height = event->viewport_height;
}

bool has_name(const std::vector<std::string>& names, std::string_view name) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

system_provider make_trace_provider(ProviderTrace* trace) {
    system_provider provider{};
    provider.header.size = sizeof(system_provider);
    provider.header.version = ABI_VERSION;
    provider.bit = SYSTEM_SCRIPT;
    provider.name = "PluginScript";
    provider.priority = 55;
    provider.target_fps = 60;
    provider.userdata = trace;
    provider.create = &trace_create;
    provider.destroy = &trace_destroy;
    provider.initialize = &trace_initialize;
    provider.update = &trace_update;
    provider.stop = &trace_stop;
    provider.shutdown = &trace_shutdown;
    provider.pump_update = &trace_pump_update;
    provider.pump_is_running = &trace_pump_is_running;
    provider.pump_stop = &trace_pump_stop;
    return provider;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace Corona::Host;
    const std::string_view mode = argc == 2 ? argv[1] : "";
    if (mode == "--stall-shutdown" || mode == "--stall-legacy-stop") {
        PluginHost host;
        std::string error;
        auto config = make_config("test_ok", "corona_test_plugin_ok", {});
        config.options = mode == "--stall-shutdown"
            ? R"({"stall_shutdown":true})"
            : R"({"register_provider":true,"stall_legacy_stop":true})";
        if (!host.load({config}, &error)) return 2;
        if (mode == "--stall-legacy-stop") {
            auto system = Corona::create_engine_system(SYSTEM_SCRIPT, nullptr);
            if (!system || !system->initialize(nullptr)) return 2;
            system->start();
            system->stop();
        }
        host.shutdown();
        return 0;
    }

    // The context exposes a well-formed host API table even before any plugin is loaded.
    {
        PluginContext context("context-test");
        const plugin_host_api* api = context.api();
        check(api != nullptr && context.token() != nullptr, "context exposes api and token");
        if (api != nullptr) {
            check(api->header.size == sizeof(plugin_host_api), "host API size");
            check(api->header.version == ABI_VERSION, "host API version");
            check(api->log != nullptr && api->register_system_provider != nullptr &&
                      api->get_reflection_api != nullptr &&
                      api->input_drain != nullptr && api->set_game_input_mode != nullptr &&
                      api->game_input_mode != nullptr && api->request_show_window != nullptr,
                  "host API table is complete");
            int foreign = 0;
            check(api->report_failure &&
                  api->report_failure(nullptr, "error") == ABI_INVALID_ARGUMENT &&
                  api->report_failure(&foreign, "error") == ABI_INVALID_ARGUMENT &&
                  api->report_failure(context.token(), nullptr) == ABI_INVALID_ARGUMENT &&
                  api->report_failure(context.token(), "") == ABI_INVALID_ARGUMENT,
                  "failure reports require a valid token and a reason");
        }
    }

    // Host API system provider registration: validates the descriptor, maps
    // callbacks into a Kernel system, exposes the optional presentation pump,
    // rejects duplicates, and unregisters on PluginContext destruction.
    Corona::clear_engine_system_providers();
    {
        ProviderTrace trace;
        PluginContext context("provider-test");
        std::string transient_name = "PluginScript";
        auto provider = make_trace_provider(&trace);
        provider.name = transient_name.c_str();
        // Simulate a pre-timeout ABI v7 module. The original provider prefix
        // must still be accepted without reading the optional callback.
        provider.header.size = offsetof(system_provider, on_stop_timeout);
        --provider.header.size;
        check(context.api()->register_system_provider(context.token(), &provider) == ABI_INVALID_ARGUMENT,
              "truncated provider rejected");
        ++provider.header.size;
        check(context.api()->register_system_provider(context.token(), &provider) == ABI_OK,
              "provider registration succeeds");
        std::string().swap(transient_name);
        provider.name = "duplicate";
        check(context.api()->register_system_provider(context.token(), &provider) ==
                  ABI_INVALID_ARGUMENT,
              "duplicate provider registration is rejected");
        check(Corona::has_engine_system_provider(Corona::kEngineSystemScript),
              "provider is visible after registration");

        Corona::PresentationPump pump;
        auto system = Corona::create_engine_system(Corona::kEngineSystemScript, &pump);
        check(system != nullptr, "provider creates an engine system");
        if (system != nullptr) {
            check(system->get_name() == std::string_view("PluginScript"), "system name");
            check(system->get_priority() == 55, "system priority");
            check(system->get_target_fps() == 60, "system target fps");
            check(system->initialize(nullptr), "system initialize maps ABI_OK");
            system->start_inline();
            system->update();
            check(pump.update != nullptr, "pump update exposed");
            if (pump.update != nullptr) {
                pump.update();
            }
            check(pump.is_running != nullptr && pump.is_running(), "pump running callback");
            if (pump.stop != nullptr) {
                pump.stop();
            }
            system->stop();
            system->shutdown();
            check(trace.has("initialize") && trace.has("update") && trace.has("pump_update") &&
                      trace.has("pump_stop") && trace.has("stop") && trace.has("shutdown"),
                  "provider lifecycle callbacks ran");
            system.reset();
            check(trace.has("destroy"), "system destruction releases plugin state");
        }
    }
    check(!Corona::has_engine_system_provider(Corona::kEngineSystemScript),
          "context destruction unregisters the provider");

    // Dynamic-function enumeration/call and host service bridges.
    {
        using namespace Corona::Reflection;
        auto& registry = runtime_registry();
        auto ping = Corona::Tests::register_ping(registry);
        check(ping.ok(), "register host ping");
        Registration batch{Access::Api};
        batch.function("sum", +[](std::int64_t a, std::int64_t b) { return a + b; })
            .param("a").param("b", std::int64_t{10});
        batch.function("echo_data", +[](Data value) { return value; })
            .param("value");
        batch.function("flip", +[](bool value) { return !value; })
            .param("value");
        batch.function("half", +[](double value) { return value / 2.0; })
            .param("value");
        batch.function("boom", +[] { throw std::runtime_error("boom"); });
        batch.function("internal", +[] { return true; }).internal();
        batch.function("small", +[] { return std::uint32_t{42}; });
        auto functions = registry.commit(std::move(batch));
        check(functions.ok(), "register test functions");
        auto info = registry.find_function("ping");
        check(info && info->params.size() == 1 && info->params[0].name == "message" &&
                  info->return_type == registry.find_type("string")->id,
              "test ping signature is reflected");

        PluginContext context("dynamic-test");
        const plugin_host_api* api = context.api();
        std::vector<std::string> names;
        const auto* reflection = api->get_reflection_api(context.token(), ABI_VERSION);
        check(reflection && reflection->header.version == ABI_VERSION &&
                  reflection->header.size >= sizeof(reflection_api), "reflection ABI version and size");
        check(collect_names(reflection, names) == ABI_OK,
              "visit reflected functions");
        check(has_name(names, "ping") && has_name(names, "sum") &&
                  has_name(names, "echo_data"),
              "dynamic names are enumerated");

        {
            DynamicOutcome outcome;
            check(invoke_reflected(api, context.token(), "ping",
                               {make_text(VALUE_STRING, "hi")}, outcome) == ABI_OK,
                  "string dynamic call delivers a result");
            check(outcome.call_count == 1 && outcome.status == ABI_OK && outcome.has_result &&
                      outcome.result_type == VALUE_STRING && outcome.text == "pong: hi",
                  "string dynamic round trip");
        }
        {
            DynamicOutcome outcome;
            (void)invoke_reflected(api, context.token(), "sum", {make_int(5)}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_OK &&
                      outcome.result_type == VALUE_INT && outcome.integer_value == 15,
                  "int dynamic call applies the default argument");
        }
        {
            DynamicOutcome outcome;
            check(invoke_reflected(api, context.token(), "ping", {}, outcome) == ABI_INVALID_ARGUMENT,
                  "missing-argument call is delivered");
            check(outcome.call_count == 1 && outcome.status == ABI_INVALID_ARGUMENT &&
                      !outcome.error.empty(),
                  "missing required dynamic argument is diagnosed");
        }
        {
            DynamicOutcome outcome;
            (void)invoke_reflected(api, context.token(), "sum",
                               {make_text(VALUE_STRING, "5")}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_INVALID_ARGUMENT &&
                      !outcome.error.empty(),
                  "typed dynamic argument mismatch is diagnosed");
        }
        {
            DynamicOutcome outcome;
            (void)invoke_reflected(api, context.token(), "does_not_exist", {}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_NOT_FOUND &&
                      !outcome.error.empty(),
                  "unknown dynamic function is diagnosed");
        }
        {
            DynamicOutcome outcome;
            Corona::Abi::Views views;
            const auto data = Corona::Abi::Data::parse(R"({"a":1})");
            (void)invoke_reflected(api, context.token(), "echo_data",
                               {views.encode(data)}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_OK &&
                      outcome.result_type == VALUE_MAP && outcome.text == R"({"a":1})",
                  "typed map round trip");
        }
        {
            DynamicOutcome outcome;
            (void)invoke_reflected(api, context.token(), "flip", {make_bool(true)}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_OK &&
                      outcome.result_type == VALUE_BOOL && !outcome.boolean_value,
                  "bool dynamic round trip");
        }
        {
            DynamicOutcome outcome;
            (void)invoke_reflected(api, context.token(), "half", {make_double(7.5)}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_OK &&
                      outcome.result_type == VALUE_DOUBLE && outcome.double_value == 3.75,
                  "double dynamic round trip");
        }
        {
            DynamicOutcome outcome;
            check(invoke_reflected(api, context.token(), "boom", {}, outcome) == ABI_INTERNAL,
                  "throwing dynamic call is delivered");
            check(outcome.call_count == 1 && outcome.status == ABI_INTERNAL &&
                      outcome.error == "boom",
                  "dynamic callback exceptions are contained");
        }
        {
            check(!api->get_reflection_api(nullptr, ABI_VERSION), "null plugin token is rejected");
            int foreign_token = 0;
            check(!api->get_reflection_api(&foreign_token, ABI_VERSION), "foreign token is rejected");
            check(!api->get_reflection_api(context.token(), 1), "v1 reflection ABI is rejected");
            api->log(&foreign_token, LOG_LEVEL_INFO, "foreign token log");
            InputObservation observation;
            check(api->input_drain(&foreign_token, &collect_input, &observation) == 0 &&
                      observation.count == 0, "foreign token service call is rejected");
        }

        Corona::Host::InputEvent input_event;
        input_event.kind = "keyDown";
        input_event.archive_session = "session";
        input_event.scene_id = "scene";
        input_event.camera_id = "camera";
        input_event.code = "KeyW";
        input_event.key = "w";
        input_event.modifiers = "shift";
        input_event.event = "keyDown";
        input_event.button = "left";
        input_event.x = 12.5;
        input_event.y = 34.5;
        input_event.dx = 1.0;
        input_event.dy = 2.0;
        input_event.viewport_x = 3.0;
        input_event.viewport_y = 4.0;
        input_event.viewport_width = 800.0;
        input_event.viewport_height = 600.0;
        PluginContext peer("input-peer");
        InputObservation second;
        peer.api()->input_drain(peer.token(), &collect_input, &second);
        Corona::Host::enqueue_input_event(input_event);
        InputObservation input;
        check(api->input_drain(context.token(), &collect_input, &input) == 1,
              "input_drain forwards queued input");
        check(input.count == 1 && input.kind == "keyDown" &&
                  input.archive_session == "session" && input.scene_id == "scene" &&
                  input.camera_id == "camera" && input.code == "KeyW" && input.key == "w" &&
                  input.modifiers == "shift" && input.event == "keyDown" &&
                  input.button == "left" && input.x == 12.5 && input.y == 34.5 &&
                  input.dx == 1.0 && input.dy == 2.0 && input.viewport_x == 3.0 &&
                  input.viewport_y == 4.0 && input.viewport_width == 800.0 &&
                  input.viewport_height == 600.0,
              "input callback receives all fields");
        check(api->input_drain(context.token(), &collect_input, &input) == 0,
              "input queue is drained");
        check(Corona::Host::drain_input_events().size() == 1, "script queue is independent");
        check(peer.api()->input_drain(peer.token(), &collect_input, &second) == 1 &&
              second.code == "KeyW", "second plugin retains its event");
        Corona::Host::enqueue_input_event(input_event, [] { return false; });
        check(!peer.api()->input_drain(peer.token(), &collect_input, &second), "expired events are filtered");
        plugin_session(peer.token())->retire();
        Corona::Host::enqueue_input_event(input_event);
        check(!peer.api()->input_drain(peer.token(), &collect_input, &second), "retired token cannot drain");
        check(api->input_drain(context.token(), &collect_input, &input) == 1, "active plugin still receives input");
        Corona::Host::drain_input_events();

        const int previous_mode = Corona::Host::game_input_mode();
        peer.api()->set_game_input_mode(peer.token(), previous_mode == 2 ? 0 : 2);
        check(Corona::Host::game_input_mode() == previous_mode, "retired plugin cannot change input mode");
        api->set_game_input_mode(context.token(), 2);
        check(Corona::Host::game_input_mode() == 2 && api->game_input_mode(context.token()) == 2,
              "game input mode round trip");
        api->set_game_input_mode(context.token(), previous_mode);

        int show_window_calls = 0;
        Corona::Host::set_show_window_handler([&show_window_calls] { ++show_window_calls; });
        api->request_show_window(context.token());
        check(show_window_calls == 1, "show-window request reaches the host handler");
        Corona::Host::set_show_window_handler({});

        api->log(context.token(), LOG_LEVEL_INFO, "host API log test");
        {
            reflection_value malformed{};
            malformed.type = VALUE_STRING;
            malformed.text_size = 1;
            DynamicOutcome outcome;
            (void)invoke_reflected(api, context.token(), "unknown", {malformed}, outcome);
            check(outcome.status == ABI_NOT_FOUND && outcome.call_count == 1,
                  "unknown function takes precedence over invalid argument payload");
        }
        check(!has_name(names, "internal"), "internal function is hidden from plugins");
        DynamicOutcome hidden;
        (void)invoke_reflected(api, context.token(), "internal", {}, hidden);
        check(hidden.status == ABI_NOT_FOUND, "hidden name cannot be invoked");
        DynamicOutcome small;
        (void)invoke_reflected(api, context.token(), "small", {}, small);
        check(small.result_type == VALUE_UINT && small.unsigned_value == 42, "typed uint32 result");
        ping.reset();
        names.clear();
        collect_names(reflection, names);
        check(!has_name(names, "ping") && has_name(names, "sum"), "unregister only this batch");
        DynamicOutcome removed;
        (void)invoke_reflected(api, context.token(), "ping", {}, removed);
        check(removed.call_count == 1 && removed.status == ABI_NOT_FOUND, "removed ping unavailable");
        check(info && !registry.invoke(info->id, {Value("hi")}).ok(), "old ping id invalid");
    }

    const auto log_path = std::filesystem::temp_directory_path() / "corona_plugin_host_test.log";
    std::error_code ec;
    std::filesystem::remove(log_path, ec);

    // Only UI owns a presentation pump. It must not start a second worker loop.
    {
        ProviderTrace trace;
        PluginContext context("ui-test");
        auto provider = make_trace_provider(&trace);
        provider.bit = SYSTEM_UI;
        provider.name = "PluginUI";
        const auto publish = context.api()->register_system_provider;
        abi_status result = ABI_OK;
        std::thread worker([&] { result = publish(context.token(), &provider); });
        worker.join();
        check(result == ABI_WRONG_THREAD, "providers must register on the lifecycle thread");
        check(publish(context.token(), &provider) == ABI_OK, "UI provider slot available");
        Corona::PresentationPump pump;
        auto ui = Corona::create_engine_system(SYSTEM_UI, &pump);
        if (ui && pump.update && pump.is_running) {
            ui->start();
            pump.update();
            ui->stop();
            check(pump.is_running() && trace.has("pump_update") && !trace.has("update"),
                  "UI uses the main-thread pump");
        } else {
            check(false, "UI must provide a pump");
        }
        provider.bit = SYSTEM_PRESENTATION;
        provider.name = "PluginHTML";
        provider.pump_update = nullptr;
        provider.pump_is_running = nullptr;
        provider.pump_stop = nullptr;
        check(publish(context.token(), &provider) == ABI_OK, "HTML provider slot available");
    }
    check(!Corona::has_engine_system_provider(SYSTEM_UI) &&
          !Corona::has_engine_system_provider(SYSTEM_PRESENTATION), "presentation slots reclaimed");

    // Extension names are independent of the singleton Script/UI/HTML slots.
    {
        PluginContext context("extension-test");
        ProviderTrace trace;
        auto provider = make_trace_provider(&trace);
        auto publish = context.api()->register_system_provider;
        provider.bit = SYSTEM_MECHANICS;
        check(publish(context.token(), &provider) == ABI_UNSUPPORTED, "built-ins are protected");
        provider.bit = SYSTEM_EXTENSION;
        provider.pump_update = nullptr;
        provider.pump_is_running = nullptr;
        provider.pump_stop = nullptr;
        provider.name = "extension.first";
        check(publish(context.token(), &provider) == ABI_OK, "add named system");
        check(publish(context.token(), &provider) != ABI_OK, "reject duplicate system");
        provider.bit = SYSTEM_PRESENTATION;
        check(publish(context.token(), &provider) != ABI_OK, "reject a name reused in another slot");
        provider.bit = SYSTEM_EXTENSION;
        provider.name = "extension.second";
        check(publish(context.token(), &provider) == ABI_OK, "add second named system");
        auto providers = Corona::engine_extension_providers();
        check(providers.size() == 2 && providers.front().create()->get_name() == "extension.first",
              "named factories retain registration order");
    }
    check(Corona::engine_extension_providers().empty(), "context removes all its extensions");

    {
        PluginHost host;
        std::string error;
        auto producer = make_config("test_ok", "corona_test_plugin_ok", log_path);
        auto consumer = make_config("consumer", "corona_test_plugin_consumer", log_path);
        consumer.dependencies = {"test_ok"};
        auto disabled = producer;
        disabled.enabled = false;
        check(!host.load({consumer}, &error) && error.find("missing") != std::string::npos,
              "reject missing dependency");
        check(!host.load({consumer, disabled}, &error) && error.find("disabled") != std::string::npos,
              "reject disabled dependency");
        check(!host.load({producer, producer}, &error), "reject duplicate plugin name");
        producer.dependencies = {"consumer"};
        check(!host.load({producer, consumer}, &error) && error.find("cycle") != std::string::npos,
              "reject dependency cycle");
        check(read_log(log_path).empty(), "invalid graphs execute no plugin code");
        producer.dependencies.clear();

        const int value = 7;
        check(host.provide_service("host.value", 2, &value, sizeof(value)), "publish host service");
        check(!host.provide_service("host.value", 2, &value, sizeof(value)), "no service replacement");
        check(host.load({consumer, producer}, &error), "dependencies load before consumer");
        const auto* info = host.find_plugin("test_ok");
        check(info && info->state == PluginState::Active && info->version == "1.0", "version and state");
        check(!host.find_plugin("unknown"), "absent plugin");
        check(host.get_service("fixture.value", 1, sizeof(int)) &&
              !host.get_service("fixture.value", 2, sizeof(int)) &&
              !host.get_service("fixture.value", 1, sizeof(int) + 1), "service table version and size");
        check(!host.load({producer}, &error) && host.plugin_count() == 2, "no duplicate session");
        host.shutdown();
        host.shutdown();
        check(read_log(log_path) == "init\nconsumer.init\nconsumer.shutdown\nshutdown\n",
              "reverse shutdown retains provider until consumer is gone");
        check(!host.get_service("fixture.value", 1, 1), "no stale plugin service");
        check(host.get_service("host.value", 2, 1) == &value, "external service survives shutdown");

        auto options = nlohmann::json::parse(consumer.options);
        options["fail_init"] = true;
        options["register_provider"] = true;
        consumer.options = options.dump();
        check(!host.load({consumer, producer}, &error), "consumer initialization can fail");
        check(host.plugin_count() == 0 && !host.get_service("fixture.value", 1, 1) &&
              !host.get_service("consumer.value", 1, 1) &&
              !Corona::has_engine_system_provider(Corona::kEngineSystemScript),
              "rollback removes both modules' services and system registrations");
        const auto* failed = host.find_plugin("consumer");
        const auto* stopped = host.find_plugin("test_ok");
        check(failed && failed->state == PluginState::Failed &&
              stopped && stopped->state == PluginState::Stopped, "rollback status");
        consumer = make_config("consumer", "corona_test_plugin_consumer", log_path);
        check(!host.load({producer, consumer}, &error), "undeclared dependency cannot borrow service");
        check(host.load({disabled}, &error) && host.find_plugin("test_ok") &&
              host.find_plugin("test_ok")->state == PluginState::Disabled,
              "disabled state is queryable");
    }
    std::filesystem::remove(log_path, ec);

    // Optional failures isolate the affected branch and never leave registrations behind.
    {
        PluginHost host;
        std::string error;
        auto good = make_config("test_ok", "corona_test_plugin_ok", log_path);
        auto bad = make_config("absent", "missing_optional_module", log_path);
        bad.required = false;
        auto child = make_config("consumer", "corona_test_plugin_consumer", log_path);
        child.required = false;
        child.dependencies = {"absent"};
        auto leaf = make_config("leaf", "must_not_be_loaded", log_path);
        leaf.required = false;
        leaf.dependencies = {"consumer"};
        check(host.load({leaf, child, bad, good}, &error) && error.empty() &&
              host.plugin_count() == 1, "optional failure preserves independent provider");
        check(host.find_plugin("absent")->state == PluginState::Failed &&
              host.find_plugin("consumer")->state == PluginState::Blocked &&
              host.find_plugin("leaf")->state == PluginState::Blocked &&
              host.find_plugin("leaf")->error.find("consumer") != std::string::npos,
              "transitive startup dependency failures");
        check(read_log(log_path) == "init\n", "blocked plugin code never executed");
        host.shutdown();
        check(host.load({child}, &error) && host.find_plugin("consumer")->state == PluginState::Blocked,
              "optional missing dependency is isolated");
        bad.enabled = false;
        check(host.load({bad, child}, &error) && host.find_plugin("consumer")->state == PluginState::Blocked,
              "optional disabled dependency is isolated");
        bad.enabled = true;
        leaf.required = true;
        check(!host.load({good, leaf, child, bad}, &error) && host.plugin_count() == 0 &&
              host.find_plugin("leaf")->state == PluginState::Blocked &&
              host.find_plugin("test_ok")->state == PluginState::Stopped,
              "required transitive consumer rolls back already loaded providers");
        child.dependencies = {"test_ok"};
        const int marker = 7;
        host.provide_service("host.value", 2, &marker, sizeof(marker));
        child.options = R"({"register_provider":true,"fail_init":true})";
        check(host.load({good, child}, &error) && error.empty() &&
              host.find_plugin("consumer")->state == PluginState::Failed &&
              !host.get_service("consumer.value", 1, 1) && !Corona::has_engine_system_provider(SYSTEM_SCRIPT) &&
              host.get_service("fixture.value", 1, 1), "optional partial initialization rolls back only its registrations");
        host.shutdown();
    }
    std::filesystem::remove(log_path, ec);

    // An optional system is skippable unless a mandatory consumer needs it.
    {
        PluginHost host;
        std::string error;
        const int marker = 7;
        host.provide_service("host.value", 2, &marker, sizeof(marker));
        auto producer = make_config("test_ok", "corona_test_plugin_ok", log_path);
        producer.required = false;
        producer.options = R"({"register_provider":true,"fail_system":true})";
        auto child = make_config("consumer", "corona_test_plugin_consumer", log_path);
        child.dependencies = {"test_ok"};
        for (bool mandatory : {false, true}) {
            child.required = mandatory;
            check(host.load({producer, child}, &error), "load before provider failure");
            auto system = Corona::create_engine_system(SYSTEM_SCRIPT, nullptr);
            check(system && system->initialize(nullptr) == !mandatory, "mandatory consumer promotes its provider");
            if (system && !mandatory) {
                system->start();
                system->update();
                system->stop();
                system->shutdown();
            }
            auto failures = host.take_failures();
            check(failures.size() == 2 && failures.back().required == mandatory &&
                  !host.has_system(SYSTEM_SCRIPT) && !host.get_service("consumer.value", 1, 1),
                  "system failure hides a dependent service before use");
            system.reset();
            host.shutdown();
        }
    }
    std::filesystem::remove(log_path, ec);

    {
        PluginHost host;
        std::string error;
        auto producer = make_config("test_ok", "corona_test_plugin_ok", log_path);
        auto consumer = make_config("consumer", "corona_test_plugin_consumer", log_path);
        consumer.dependencies = {"test_ok"};
        consumer.dependency_versions["test_ok"] = ">=1.1";
        check(!host.load({consumer, producer}, &error) && error.find("found 1.0") != std::string::npos &&
              !host.plugin_count(), "strict version mismatch rolls back provider");
        consumer.required = false;
        check(host.load({consumer, producer}, &error) && host.plugin_count() == 1 &&
              host.find_plugin("consumer")->state == PluginState::Blocked, "optional version mismatch isolated");
        host.shutdown();
    }
    std::filesystem::remove(log_path, ec);

    // Runtime failure is delivered once per affected node, including service-only dependents.
    {
        PluginHost host;
        std::string error;
        const int marker = 7;
        host.provide_service("host.value", 2, &marker, sizeof(marker));
        auto producer = make_config("test_ok", "corona_test_plugin_ok", log_path);
        producer.required = false;
        producer.options = R"({"register_provider":true})";
        auto consumer = make_config("consumer", "corona_test_plugin_consumer", log_path);
        consumer.required = true;
        consumer.dependencies = {"test_ok"};
        consumer.dependency_versions["test_ok"] = ">=1.0.0";
        auto legacy = make_config("legacy", "corona_test_plugin_legacy", log_path);
        legacy.dependencies = {"consumer"};
        legacy.required = false;
        check(host.load({consumer, legacy, producer}, &error) && host.has_system(SYSTEM_SCRIPT | SYSTEM_EXTENSION),
              "legacy ABI and active capabilities");
        PluginContext reader("observer");
        DynamicOutcome reply;
        check(invoke_reflected(reader.api(), reader.token(), "test_ok.echo", {make_int(42)}, reply) == ABI_OK &&
              reply.integer_value == 42, "plugin function is callable through the shared ABI");
        const auto& abi = *reader.api()->get_reflection_api(reader.token(), ABI_VERSION);
        auto js = Corona::Host::JsonBinding::bind_reflection(abi);
        auto schema = js("describe", {});
        check(schema["functions"].contains("test_ok.echo") && schema["types"].contains("test_ok.Counter") &&
              schema["enums"].contains("test_ok.Mode") && schema["structures"].contains("test_ok.Nested"),
              "public JS session discovers plugin API without a list");
        Corona::Host::JsonBinding::Policy restricted;
        restricted.exposure = "editor";
        auto limited = Corona::Host::JsonBinding::bind_reflection(abi, restricted);
        auto subset = limited("describe", {});
        check(!subset["functions"].contains("test_ok.echo") && !subset["types"].contains("test_ok.Counter"),
              "unmarked plugin API is unavailable in restricted sessions");
        auto echo = [&] { return js("invoke", {{"name", "test_ok.echo"}, {"args", {42}}}); };
        check(echo() == 42, "public JavaScript binding invokes plugin function");
        auto copy_settings = [&](nlohmann::json item) {
            return js("invoke", {{"name", "test_ok.copy_settings"}, {"args", nlohmann::json::array({item})}});
        };
        const nlohmann::json config{{"config", {{"mode", "up"}, {"label", "demo"}, {"count", 42}}}};
        check(copy_settings(config) == config, "nested plugin structures survive JS round trip");
        const nlohmann::json defaults{{"config", {{"mode", "down"}, {"label", ""}, {"count", 0}}}};
        check(copy_settings(nlohmann::json::object()) == defaults, "prototype stays immutable");
        bool bad_mode = false;
        try { js("invoke", {{"name", "test_ok.bad_mode"}}); } catch (const std::exception&) { bad_mode = true; }
        check(bad_mode, "undeclared plugin enum result rejected");
        auto make_counter = [&] { return js("invoke", {{"name", "test_ok.create_Counter"}, {"args", {21}}}); };
        auto counter = make_counter();
        auto other = make_counter();
        auto destroyed = static_cast<const int*>(host.get_service("fixture.destroyed", 1, sizeof(int)));
        js("set", {{"target", counter}, {"name", "value"}, {"value", 42}});
        check(js("invoke", {{"target", counter}, {"name", "read"}}) == 42 &&
              js("get", {{"target", other}, {"name", "value"}}) == 21, "plugin instances are independent");
        auto alias = js("invoke", {{"name", "test_ok.alias"}, {"args", {other}}});
        bool invalid_alias = false;
        try { js("invoke", {{"name", "test_ok.bad_alias"}, {"args", {other}}}); }
        catch (const std::exception&) { invalid_alias = true; }
        check(invalid_alias, "cannot relabel a live instance");
        js("release", {{"target", other}});
        check(destroyed && *destroyed == 0 && js("get", {{"target", alias}, {"name", "value"}}) == 21,
              "returning an existing object retains its lifetime");
        js("release", {{"target", alias}});
        check(destroyed && *destroyed == 1, "last handle release destroys one instance");
        auto& registry = Corona::Reflection::runtime_registry();
        auto first_type = registry.find_type("test_ok.Counter");
        auto second_type = registry.find_type("test_ok.Other");
        check(first_type && second_type && first_type->id != second_type->id, "runtime types have distinct ids");
        auto held = registry.invoke("test_ok.create_Other", {Corona::Reflection::Value(int64_t{7})});
        check(held.ok(), "second type constructor");
        check(held.ok() && !registry.invoke("test_ok.alias", {held.value()}).ok(),
              "wrong argument type is rejected before calling the plugin");
        if (held.ok() && first_type && !first_type->methods.empty()) {
            auto ref = held.value().get<Corona::Reflection::ObjectRef>();
            check(registry.invoke(ref, first_type->methods.front().id, {}, {}).code() ==
                  Corona::Reflection::ErrorCode::Object, "reject method from another runtime type");
        }
        const auto before = host.plugins();
        auto extensions = Corona::engine_extension_providers();
        auto extension = extensions.empty() ? nullptr : extensions.front().create();
        check(extension && extension->initialize(nullptr), "legacy extension initializes");
        if (extension) extension->start();
        auto system = Corona::create_engine_system(SYSTEM_SCRIPT, nullptr);
        check(system != nullptr, "reporting system available");
        if (system) system->update();
        auto failures = host.take_failures();
        check(failures.size() == 3 && !failures.front().required && failures[1].required &&
              failures[1].name == "consumer" && failures.back().name == "legacy" &&
              host.take_failures().empty(), "transitive runtime dependency escalation");
        check(extension && extension->get_state() == Corona::Kernel::SystemState::stopped &&
              !host.has_system(SYSTEM_EXTENSION), "dependent worker stopped on the owner thread");
        if (extension) extension->shutdown();
        extension.reset();
        check(host.find_plugin("consumer")->state == PluginState::Blocked &&
              !host.has_system(SYSTEM_SCRIPT) && !host.get_service("fixture.value", 1, 1) &&
              !host.get_service("consumer.value", 1, 1) && host.get_service("host.value", 2, 1),
              "failed capabilities are hidden, host services survive");
        check(!Corona::Reflection::runtime_registry().find_function("test_ok.echo"),
              "runtime failure retires reflected functions before shutdown");
        bool rejected = false;
        try { echo(); } catch (const std::exception&) { rejected = true; }
        check(rejected, "JavaScript cannot invoke a retired plugin");
        check(!registry.find_type("test_ok.Mode") && !registry.find_type("test_ok.Nested"),
              "plugin value types withdrawn on fault");
        rejected = false;
        try { js("get", {{"target", counter}, {"name", "value"}}); } catch (const std::exception&) { rejected = true; }
        check(rejected && !registry.find_type("test_ok.Counter") && destroyed && *destroyed == 3,
              "retirement invalidates handles and destroys live objects");
        js("release", {{"target", counter}});
        check(destroyed && *destroyed == 3, "late release does not double destroy");
        system.reset();
        host.shutdown();
        check(host.find_plugin("consumer")->state == PluginState::Blocked &&
              before.size() == 3 && before.front().name == "consumer" &&
              before.front().dependencies == consumer.dependencies &&
              before.front().state == PluginState::Active && before.front().services.size() == 1,
              "diagnostic snapshot owns its data across shutdown");
    }
    std::filesystem::remove(log_path, ec);

    // Normal load: no suffix in the configured path, lifecycle callbacks run.
    {
        PluginHost host;
        std::string error;
        check(host.load({make_config("test_ok", "corona_test_plugin_ok", log_path)}, &error),
              "valid plugin loads");
        check(error.empty(), "valid plugin has no error");
        check(host.plugin_count() == 1, "valid plugin count");
        check(read_log(log_path).find("init") != std::string::npos, "plugin initialize ran");

        host.shutdown();
        check(host.plugin_count() == 0, "shutdown clears loaded plugins");
        check(read_log(log_path).find("shutdown") != std::string::npos, "plugin shutdown ran");
    }

    // Worker reports own their message, never run shutdown on the worker,
    // and survive a concurrent report until the host consumes them.
    {
        PluginHost host;
        std::string error;
        auto config = make_config("test_ok", "corona_test_plugin_ok", log_path);
        config.options = R"({"register_provider":true})";
        check(host.load({config}, &error), "load failing worker fixture");
        auto system = Corona::create_engine_system(SYSTEM_SCRIPT, nullptr);
        check(system != nullptr, "fixture system available");
        if (system) {
            std::thread worker([&] { system->update(); });
            std::thread peer([&] { system->update(); });
            worker.join();
            peer.join();
            const auto failures = host.take_failures();
            check(failures.size() == 1 && failures[0].name == "test_ok" &&
                  failures[0].systems == SYSTEM_SCRIPT &&
                  failures[0].message == "fixture worker stopped", "first worker failure retained");
            system->update();
            check(host.take_failures().empty(), "terminal failure delivered only once");
            check(host.find_plugin("test_ok")->state == PluginState::Failed &&
                  host.plugin_count() == 1, "failed plugin retained for shutdown");
            system.reset();
        }
        host.shutdown();
        check(!Corona::has_engine_system_provider(SYSTEM_SCRIPT), "failed provider removed");
        const auto* failed = host.find_plugin("test_ok");
        check(failed && failed->state == PluginState::Failed &&
              failed->error == "fixture worker stopped" && failed->systems == SYSTEM_SCRIPT,
              "consuming and closing retain the original failure");
        check(host.load({config}, &error) && host.take_failures().empty() &&
              host.find_plugin("test_ok")->state == PluginState::Active &&
              host.find_plugin("test_ok")->error.empty(), "new session has no stale failure");
        auto late = Corona::create_engine_system(SYSTEM_SCRIPT, nullptr);
        if (late) late->update();
        late.reset();
        check(!host.shutdown(), "unpolled mandatory failures affect shutdown");
        check(host.find_plugin("test_ok")->state == PluginState::Failed &&
              host.find_plugin("test_ok")->error == "fixture worker stopped",
              "shutdown preserves a report even without a final poll");
    }

    // Disabled plugins are skipped without touching the file system.
    {
        PluginHost host;
        std::string error;
        auto config = make_config("disabled", "does-not-exist", log_path);
        config.enabled = false;
        check(host.load({config}, &error), "disabled plugin is skipped");
        check(host.plugin_count() == 0, "disabled plugin is not counted");
    }

    // Missing files, bad ABI and missing entry symbols fail with an error and load nothing.
    {
        PluginHost host;
        std::string error;
        check(!host.load({make_config("missing", "does-not-exist", log_path)}, &error),
              "missing plugin fails");
        check(!error.empty(), "missing plugin reports an error");
        check(host.plugin_count() == 0, "missing plugin is not counted");
    }
    {
        PluginHost host;
        std::string error;
        check(!host.load({make_config("test_bad", "corona_test_plugin_bad_abi", log_path)}, &error),
              "bad ABI fails");
        check(!error.empty(), "bad ABI reports an error");
    }
    {
        PluginHost host;
        std::string error;
        check(!host.load({make_config("test_no_entry", "corona_test_plugin_no_entry", log_path)},
                         &error),
              "missing entry symbol fails");
        check(!error.empty(), "missing entry symbol reports an error");
    }

    // A fixture plugin can register a provider through the host API during
    // initialize; shutdown must unregister it with the plugin context.
    {
        Corona::clear_engine_system_providers();
        PluginHost host;
        std::string error;
        auto config = make_config("test_ok", "corona_test_plugin_ok", log_path);
        auto options = nlohmann::json::parse(config.options);
        options["register_provider"] = true;
        config.options = options.dump();
        check(host.load({config}, &error), "provider fixture plugin loads");
        check(Corona::has_engine_system_provider(Corona::kEngineSystemScript),
              "fixture provider registered during initialize");
        host.shutdown();
        check(!Corona::has_engine_system_provider(Corona::kEngineSystemScript),
              "shutdown unregisters fixture provider");
    }

    // Configured name must match the plugin's own descriptor name.
    {
        PluginHost host;
        std::string error;
        check(!host.load({make_config("wrong-name", "corona_test_plugin_ok", log_path)}, &error),
              "name mismatch fails");
        check(!error.empty(), "name mismatch reports an error");
    }

    // A failed initialize is a load failure and leaves no loaded plugin.
    {
        PluginHost host;
        std::string error;
        auto config = make_config("test_ok", "corona_test_plugin_ok", log_path);
        auto options = nlohmann::json::parse(config.options);
        options["fail_init"] = true;
        config.options = options.dump();
        check(!host.load({config}, &error), "failed initialize fails the load");
        check(!error.empty(), "failed initialize reports an error");
        check(host.find_plugin("test_ok") && host.find_plugin("test_ok")->error == error,
              "failed initialize records the loader diagnostic");
        check(host.plugin_count() == 0, "failed initialize is not counted");
        check(!Corona::Reflection::runtime_registry().find_function("test_ok.echo"),
              "failed initialization rolls back reflected functions");
        check(!Corona::Reflection::runtime_registry().find_type("test_ok.Counter") &&
              !Corona::Reflection::runtime_registry().find_function("test_ok.create_Counter"),
              "failed initialization rolls back type and constructor together");
    }

    // The consumer has higher priority and is registered first. Dependencies
    // still govern initialization and shutdown, without any frame DAG.
    {
        std::filesystem::remove(log_path, ec);
        PluginHost host;
        std::string error;
        const int marker = 7;
        host.provide_service("host.value", 2, &marker, sizeof(marker));
        auto producer = make_config("test_ok", "corona_test_plugin_ok", log_path);
        auto consumer = make_config("consumer", "corona_test_plugin_consumer", log_path);
        consumer.dependencies = {"test_ok"};
        auto options = nlohmann::json::parse(producer.options);
        options["register_provider"] = true;
        options["trace_system"] = true;
        producer.options = consumer.options = options.dump();
        check(host.load({consumer, producer}, &error), "load lifecycle order fixtures");
        auto manager = Corona::Kernel::create_system_manager();
        for (const auto& provider : Corona::engine_extension_providers())
            manager->register_system(provider.create());
        if (auto system = Corona::create_engine_system(SYSTEM_SCRIPT, nullptr))
            manager->register_system(system);
        check(manager->initialize_all(), "initialize plugin systems");
        manager->shutdown_all();
        check(read_log(log_path) == "init\nconsumer.init\ntest_ok\nconsumer\nconsumer\ntest_ok\n",
              "system order respects plugin dependencies ahead of priority");
    }
    std::filesystem::remove(log_path, ec);

    // A plugin shutdown failure is reported but must not prevent host cleanup.
    {
        PluginHost host;
        std::string error;
        auto config = make_config("test_ok", "corona_test_plugin_ok", log_path);
        auto options = nlohmann::json::parse(config.options);
        options["fail_shutdown"] = true;
        config.options = options.dump();
        config.required = true;
        check(host.load({config}, &error), "shutdown-failure fixture loads");
        check(!host.shutdown(), "mandatory shutdown errors reach the host");
        check(host.plugin_count() == 0, "shutdown failure still clears the loaded plugin");
        check(host.find_plugin("test_ok")->state == PluginState::Failed &&
              host.find_plugin("test_ok")->error.starts_with("shutdown failed"),
              "shutdown failure is queryable");

        config.required = false;
        check(host.load({config}, &error) && host.shutdown(), "optional shutdown keeps a successful exit");
        config.options = R"({"register_provider":true,"fail_shutdown":true})";
        check(host.load({config}, &error) && !host.shutdown(SYSTEM_SCRIPT),
              "game mode requires clean shutdown of an optional script provider");
        config.required = true;
        config.options = R"({"report_shutdown":true})";
        check(host.load({config}, &error) && !host.shutdown(), "late failure reports affect shutdown");
        check(host.find_plugin("test_ok")->error == "shutdown report", "late failure message retained");

        const int marker = 7;
        host.provide_service("host.value", 2, &marker, sizeof(marker));
        auto consumer = make_config("consumer", "corona_test_plugin_consumer", log_path);
        consumer.required = true;
        consumer.dependencies = {"test_ok"};
        config.required = false;
        check(host.load({consumer, config}, &error) && !host.shutdown(),
              "mandatory consumer requires clean shutdown of its provider");
    }

    Corona::clear_engine_system_providers();
    std::filesystem::remove(log_path, ec);
    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    return 0;
}
