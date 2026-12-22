// Real-loader smoke for the shipped Python plugin. It deliberately sanitizes
// PATH before loading so Windows must resolve python313.dll from the plugin
// directory, and imports native extension modules such as _ssl/_ctypes to
// verify that their support DLLs are found inside python-runtime/DLLs.
#include <host/plugin_host/plugin_host.h>
#include <host/startup_config.h>

#include <core/engine.h>
#include <core/engine_extensions.h>
#include <services/dynamic_binding/dynamic_binding.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#if !defined(_WIN32)
#    error "This real-loader smoke is Windows-specific"
#else
#    include <windows.h>
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

struct PythonApi {
    using EnsureFn = int(__cdecl*)();
    using ReleaseFn = void(__cdecl*)(int);
    using RunStringFn = int(__cdecl*)(const char*, void*);
    using ErrPrintFn = void(__cdecl*)();

    EnsureFn ensure = nullptr;
    ReleaseFn release = nullptr;
    RunStringFn run_string = nullptr;
    ErrPrintFn print_error = nullptr;
};

bool resolve_python_api(PythonApi& api) {
    HMODULE module = GetModuleHandleA(CORONA_TEST_PYTHON_DLL_NAME);
    if (module == nullptr) {
        return false;
    }
    api.ensure = reinterpret_cast<PythonApi::EnsureFn>(
        GetProcAddress(module, "PyGILState_Ensure"));
    api.release = reinterpret_cast<PythonApi::ReleaseFn>(
        GetProcAddress(module, "PyGILState_Release"));
    api.run_string = reinterpret_cast<PythonApi::RunStringFn>(
        GetProcAddress(module, "PyRun_SimpleStringFlags"));
    api.print_error = reinterpret_cast<PythonApi::ErrPrintFn>(
        GetProcAddress(module, "PyErr_Print"));
    return api.ensure != nullptr && api.release != nullptr && api.run_string != nullptr &&
           api.print_error != nullptr;
}

}  // namespace

int main() {
    using namespace Corona;

    // Remove the build machine's Python directory from the loader search path.
    // The plugin must bring its own runtime.
    _putenv_s("PATH", "C:\\Windows\\System32;C:\\Windows");

    clear_engine_system_providers();
    DynamicBinding::DynamicFunctionRegistry::instance().clear();
    DynamicBinding::DynamicFuncDesc ping;
    ping.name = "ping";
    ping.params = {DynamicBinding::param<std::string>("message")};
    ping.callback = [](const DynamicBinding::DynamicArgs& args) {
        return DynamicBinding::DynamicValue{
            std::string{"pong: "} + std::get<std::string>(args[0])};
    };
    check(DynamicBinding::register_dynamic_function(std::move(ping)), "register ping");

    Host::PluginHost host;
    std::string error;
    Startup::PluginConfig config;
    config.name = "python";
    config.path = CORONA_TEST_PYTHON_PLUGIN;
    config.options = "{}";

    const bool loaded = host.load({config}, &error);
    check(loaded, "load real Python plugin");
    if (!loaded) {
        std::fprintf(stderr, "load error: %s\n", error.c_str());
        return 1;
    }
    check(has_engine_system_provider(kEngineSystemScript), "real plugin registered Script");

    PresentationPump pump;
    auto system = create_engine_system(kEngineSystemScript, &pump);
    check(system != nullptr, "create plugin Script system");
    if (system == nullptr) {
        host.shutdown();
        return 1;
    }

    bool initialized = false;
    bool called_python = false;
    if (system->initialize(nullptr)) {
        initialized = true;
        system->start_inline();
        std::thread runtime_thread([system] { system->update(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(800));

        PythonApi python;
        if (resolve_python_api(python)) {
            const std::string error_file =
                std::filesystem::path(CORONA_TEST_PYTHON_ERROR_FILE).generic_string();
            const std::string script =
                "import traceback\n"
                "try:\n"
                "    import ctypes, ssl\n"
                "    import CoronaEngine as ce\n"
                "    assert ce.dynamic_call('ping', 'hi') == 'pong: hi'\n"
                "    assert 'ping' in ce.dynamic_functions()\n"
                "except BaseException:\n"
                "    open(r'" + error_file + "', 'w', encoding='utf-8').write(traceback.format_exc())\n"
                "    raise\n";
            const int gil_state = python.ensure();
            const int result = python.run_string(script.c_str(), nullptr);
            if (result != 0) {
                python.print_error();
            }
            python.release(gil_state);
            if (result != 0) {
                std::ifstream error_input(error_file);
                std::fprintf(stderr, "%s", std::string{
                    std::istreambuf_iterator<char>(error_input),
                    std::istreambuf_iterator<char>()}.c_str());
            }
            check(result == 0, "Python extension imports and dynamic call");
            called_python = result == 0;
        } else {
            check(false, "resolve Python runtime exports after plugin load");
        }

        system->stop();
        runtime_thread.join();
    } else {
        check(false, "initialize real plugin Script system");
    }

    if (initialized) {
        system->shutdown();
    }
    system.reset();
    host.shutdown();
    clear_engine_system_providers();
    DynamicBinding::DynamicFunctionRegistry::instance().clear();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    if (!called_python) {
        return 1;
    }
    return 0;
}
