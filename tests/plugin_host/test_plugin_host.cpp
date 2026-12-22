#include <abi/data.h>
#include <host/plugin_host/plugin_host.h>
#include <host/startup_config.h>

#include <core/engine.h>
#include <core/engine_extensions.h>
#include <kernel/system/system_base.h>
#include <host/host_dynamic.h>
#include <services/host_services/host_commands.h>
#include <services/host_services/input_queue.h>
#include <services/host_services/signal_mailbox.h>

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

abi_status call_dynamic(const plugin_host_api* api, void* token, const char* name,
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

struct SignalObservation {
    uint64_t id = 0;
    std::string name;
    std::string payload;
    int taken = 0;
};

extern "C" void ABI_CALL collect_signal(void* user, uint64_t id, const char* name,
                                       const reflection_value* payload) {
    auto* observation = static_cast<SignalObservation*>(user);
    observation->id = id;
    observation->name = name == nullptr ? "" : name;
    observation->payload = Corona::Abi::read(*payload).dump();
    ++observation->taken;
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

int main() {
    using namespace Corona::Host;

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
                      api->signal_take != nullptr && api->signal_settle != nullptr &&
                      api->input_drain != nullptr && api->set_game_input_mode != nullptr &&
                      api->game_input_mode != nullptr && api->request_show_window != nullptr,
                  "host API table is complete");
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
        auto ping = Corona::Host::register_host_dynamic_functions(registry);
        check(ping.ok(), "register host ping");
        Registration batch;
        batch.function("sum", +[](std::int64_t a, std::int64_t b) { return a + b; })
            .param("a").param("b", std::int64_t{10}).expose_to_scripts();
        batch.function("echo_data", +[](Data value) { return value; })
            .param("value").expose_to_scripts();
        batch.function("flip", +[](bool value) { return !value; })
            .param("value").expose_to_scripts();
        batch.function("half", +[](double value) { return value / 2.0; })
            .param("value").expose_to_scripts();
        batch.function("boom", +[] { throw std::runtime_error("boom"); }).expose_to_scripts();
        batch.function("internal", +[] { return true; });
        batch.function("small", +[] { return std::uint32_t{42}; }).expose_to_scripts();
        auto functions = registry.commit(std::move(batch));
        check(functions.ok(), "register test functions");
        auto info = registry.find_function("ping");
        check(info && info->params.size() == 1 && info->params[0].name == "message" &&
                  info->return_type == registry.find_type("string")->id,
              "production ping signature is reflected");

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
            check(call_dynamic(api, context.token(), "ping",
                               {make_text(VALUE_STRING, "hi")}, outcome) == ABI_OK,
                  "string dynamic call delivers a result");
            check(outcome.call_count == 1 && outcome.status == ABI_OK && outcome.has_result &&
                      outcome.result_type == VALUE_STRING && outcome.text == "pong: hi",
                  "string dynamic round trip");
        }
        {
            DynamicOutcome outcome;
            (void)call_dynamic(api, context.token(), "sum", {make_int(5)}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_OK &&
                      outcome.result_type == VALUE_INT && outcome.integer_value == 15,
                  "int dynamic call applies the default argument");
        }
        {
            DynamicOutcome outcome;
            check(call_dynamic(api, context.token(), "ping", {}, outcome) == ABI_INVALID_ARGUMENT,
                  "missing-argument call is delivered");
            check(outcome.call_count == 1 && outcome.status == ABI_INVALID_ARGUMENT &&
                      !outcome.error.empty(),
                  "missing required dynamic argument is diagnosed");
        }
        {
            DynamicOutcome outcome;
            (void)call_dynamic(api, context.token(), "sum",
                               {make_text(VALUE_STRING, "5")}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_INVALID_ARGUMENT &&
                      !outcome.error.empty(),
                  "typed dynamic argument mismatch is diagnosed");
        }
        {
            DynamicOutcome outcome;
            (void)call_dynamic(api, context.token(), "does_not_exist", {}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_NOT_FOUND &&
                      !outcome.error.empty(),
                  "unknown dynamic function is diagnosed");
        }
        {
            DynamicOutcome outcome;
            Corona::Abi::Views views;
            const auto data = Corona::Abi::Data::parse(R"({"a":1})");
            (void)call_dynamic(api, context.token(), "echo_data",
                               {views.encode(data)}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_OK &&
                      outcome.result_type == VALUE_MAP && outcome.text == R"({"a":1})",
                  "typed map round trip");
        }
        {
            DynamicOutcome outcome;
            (void)call_dynamic(api, context.token(), "flip", {make_bool(true)}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_OK &&
                      outcome.result_type == VALUE_BOOL && !outcome.boolean_value,
                  "bool dynamic round trip");
        }
        {
            DynamicOutcome outcome;
            (void)call_dynamic(api, context.token(), "half", {make_double(7.5)}, outcome);
            check(outcome.call_count == 1 && outcome.status == ABI_OK &&
                      outcome.result_type == VALUE_DOUBLE && outcome.double_value == 3.75,
                  "double dynamic round trip");
        }
        {
            DynamicOutcome outcome;
            check(call_dynamic(api, context.token(), "boom", {}, outcome) == ABI_INTERNAL,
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
            SignalObservation foreign_signal;
            check(api->signal_take(&foreign_token, &collect_signal, &foreign_signal) == 0 &&
                      foreign_signal.taken == 0,
                  "foreign token service call is rejected");
        }

        auto& mailbox = Corona::Host::SignalMailbox::instance();
        while (mailbox.take().has_value()) {
        }
        (void)mailbox.drain_results();
        (void)Corona::Host::drain_input_events();

        const std::uint64_t signal_id = mailbox.post("editor.save", {{"x", 1}});
        check(signal_id != 0, "signal mailbox accepts a request");
        SignalObservation signal;
        check(api->signal_take(context.token(), &collect_signal, &signal) == 1,
              "signal_take consumes a request");
        check(signal.taken == 1 && signal.id == signal_id && signal.name == "editor.save" &&
                  signal.payload == R"({"x":1})",
              "signal callback receives borrowed fields");
        check(api->signal_take(context.token(), &collect_signal, &signal) == 0,
              "empty signal mailbox reports no request");
        Corona::Abi::Views views;
        const auto settled = Corona::Abi::Data::parse(R"({"ok":true})");
        auto result_view = views.encode(settled);
        api->signal_settle(context.token(), signal_id, 1, &result_view);
        const auto results = mailbox.drain_results();
        check(results.size() == 1 && results[0].id == signal_id && results[0].ok &&
                  results[0].value == settled,
              "signal_settle records the result");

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

        const int previous_mode = Corona::Host::game_input_mode();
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
            (void)call_dynamic(api, context.token(), "unknown", {malformed}, outcome);
            check(outcome.status == ABI_NOT_FOUND && outcome.call_count == 1,
                  "unknown function takes precedence over invalid argument payload");
        }
        check(!has_name(names, "internal"), "internal function is hidden from plugins");
        DynamicOutcome hidden;
        (void)call_dynamic(api, context.token(), "internal", {}, hidden);
        check(hidden.status == ABI_NOT_FOUND, "hidden name cannot be invoked");
        DynamicOutcome small;
        (void)call_dynamic(api, context.token(), "small", {}, small);
        check(small.result_type == VALUE_UINT && small.unsigned_value == 42, "typed uint32 result");
        ping.reset();
        names.clear();
        collect_names(reflection, names);
        check(!has_name(names, "ping") && has_name(names, "sum"), "unregister only this batch");
        DynamicOutcome removed;
        (void)call_dynamic(api, context.token(), "ping", {}, removed);
        check(removed.call_count == 1 && removed.status == ABI_NOT_FOUND, "removed ping unavailable");
        check(info && !registry.invoke(info->id, {Value("hi")}).ok(), "old ping id invalid");
    }

    const auto log_path = std::filesystem::temp_directory_path() / "corona_plugin_host_test.log";
    std::error_code ec;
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
        check(host.plugin_count() == 0, "failed initialize is not counted");
    }

    // A plugin shutdown failure is reported but must not prevent host cleanup.
    {
        PluginHost host;
        std::string error;
        auto config = make_config("test_ok", "corona_test_plugin_ok", log_path);
        auto options = nlohmann::json::parse(config.options);
        options["fail_shutdown"] = true;
        config.options = options.dump();
        check(host.load({config}, &error), "shutdown-failure fixture loads");
        host.shutdown();
        check(host.plugin_count() == 0, "shutdown failure still clears the loaded plugin");
    }

    Corona::clear_engine_system_providers();
    std::filesystem::remove(log_path, ec);
    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    return 0;
}
