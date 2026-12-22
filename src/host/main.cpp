#include <CoronaEngine.h>
#include <host/editor_bridge/editor_host.h>
#include <host/scene_bridge/scene_bridge.h>
#include <services/dynamic_binding/dynamic_binding.h>
#include <horizon/core/logging.h>
#if CORONA_ENABLE_CEF
#include <host/ui/cef/cef_runtime.h>
#if defined(__APPLE__)
#include <wrapper/cef_library_loader.h>
#endif
#endif
#include <utils/path_utils.h>
#include <host/game_launch.h>
#if CORONA_ENABLE_PYTHON
#include <host/script/script_host.h>
#endif
#include <host/startup_config.h>
#if CORONA_ENABLE_CEF
#include <host/ui/ui_host.h>
#endif

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

// 全局引擎实例指针，用于信号处理。引擎本身由 SDK 持有，这里只是取地址。
static Corona::Sdk::Engine* g_engine = nullptr;

#ifdef _WIN32
void log_signal_stack_trace() {
    void* frames[64] = {};
    const USHORT frame_count = CaptureStackBackTrace(0, 64, frames, nullptr);
    CFW_LOG_WARNING("[Signal] Captured {} stack frame(s)", static_cast<unsigned>(frame_count));
    for (USHORT i = 0; i < frame_count; ++i) {
        CFW_LOG_WARNING("[Signal] stack[{}]=0x{:x}",
                        static_cast<unsigned>(i),
                        reinterpret_cast<std::uintptr_t>(frames[i]));
    }
}
#endif

/**
 * @brief 信号处理函数
 *
 * 捕获 Ctrl+C 等中断信号，优雅退出引擎
 */
void signal_handler(int signal) {
    auto signal_name = "Unknown";
    switch (signal) {
        case SIGINT:
            signal_name = "SIGINT (Ctrl+C)";
            break;
        case SIGTERM:
            signal_name = "SIGTERM";
            break;
        case SIGABRT:
            signal_name = "SIGABRT";
            break;
        case SIGSEGV:
            signal_name = "SIGSEGV (Segmentation Fault)";
            break;
        case SIGFPE:
            signal_name = "SIGFPE (Floating Point Exception)";
            break;
        case SIGILL:
            signal_name = "SIGILL (Illegal Instruction)";
            break;
#ifdef SIGBREAK
        case SIGBREAK:
            signal_name = "SIGBREAK (Ctrl+Break)";
            break;
#endif
        default:
            break;
    }

    CFW_LOG_WARNING("[Signal] Received signal {}: {}, requesting engine shutdown...", signal, signal_name);
#ifdef _WIN32
    log_signal_stack_trace();
#endif
    CFW_LOG_FLUSH();

    // A segfault/abort leaves the process in an undefined state: continue only for
    // interactive signals. Fatal ones exit immediately after the log is flushed.
    switch (signal) {
        case SIGSEGV:
        case SIGABRT:
        case SIGFPE:
        case SIGILL:
            std::_Exit(EXIT_FAILURE);
        default:
            break;
    }

    if (g_engine) {
        g_engine->request_exit();
    }
}

/**
 * @brief CoronaEngine 主程序
 *
 * 功能：
 * 1. 初始化 CoronaEngine
 * 2. 注册信号处理器
 * 3. 启动主循环
 * 4. 优雅关闭引擎
 */
int main(int argc, char* argv[]) {
    std::string launch_error;
    if (!Corona::GameLaunch::apply_command_line(argc, argv, launch_error)) {
        std::fprintf(stderr, "CoronaEngine: %s\n", launch_error.c_str());
        return EXIT_FAILURE;
    }

#if CORONA_ENABLE_CEF && defined(__APPLE__)
    // The macOS CEF distribution resolves every C API entry point through the
    // framework it loads at run time (libcef_dll_dylib.cc trampolines). Load it
    // before the first CEF call -- the dispatch below and the settings built in
    // the UI system both go through those trampolines.
    static CefScopedLibraryLoader cef_library_loader;
    const bool cef_child = Corona::Systems::UI::is_cef_child_process(argc, argv);
    if (!(cef_child ? cef_library_loader.LoadInHelper() : cef_library_loader.LoadInMain())) {
        std::fprintf(stderr, "Failed to load the CEF framework.\n");
        return EXIT_FAILURE;
    }
#endif

#if CORONA_ENABLE_CEF
    if (const auto exit_code =
            Corona::Systems::UI::execute_cef_subprocess_if_needed(argc, argv);
        exit_code.has_value()) {
        return *exit_code;
    }
#endif

    // Horizon now leaves output configuration to the application.
    const auto now = std::time(nullptr);
    std::tm local_time{};
#ifdef _WIN32
    localtime_s(&local_time, &now);
#else
    localtime_r(&now, &local_time);
#endif
    std::ostringstream log_filename;
    log_filename << std::put_time(&local_time, "%Y-%m-%d_%H-%M-%S") << "_corona.log";
    std::filesystem::path log_directory = "logs";
    const auto game_data = Corona::GameLaunch::user_data_directory();
    if (!game_data.empty()) {
        std::error_code ec;
        const auto candidate = game_data / "logs";
        std::filesystem::create_directories(candidate, ec);
        if (!ec) {
            log_directory = candidate;
        }
    }
    horizon::core::LoggingOptions logging_options;
    logging_options.file_path = log_directory / log_filename.str();
    logging_options.install_signal_handlers = true;
    logging_options.configure_utf8_console = true;
    horizon::core::initialize_logging(logging_options);
    Corona::Kernel::CoronaLogger::set_log_level(Corona::Kernel::LogLevel::debug);

    try {
        const auto startup = Corona::Startup::read_startup_config(
            Corona::Startup::default_startup_config_path(), std::getenv("CORONA_SWITCH_PROFILE"));
        Corona::Startup::apply_startup_config(startup);
        CFW_LOG_INFO("[Startup] Configuration: {} ({})",
                     Corona::Utils::path_to_utf8(startup.path),
                     startup.file_loaded ? "loaded" : "missing; using defaults");
        CFW_LOG_INFO("[Startup] Switch profiler: {} (source: {})",
                     startup.switch_profile ? "enabled" : "disabled",
                     startup.from_environment ? "environment" : "configuration/default");
    } catch (const std::exception& error) {
        CFW_LOG_ERROR("[Startup] {}", error.what());
        CFW_LOG_FLUSH();
        return EXIT_FAILURE;
    }

    CFW_LOG_NOTICE(
        "\n"
        "    +==================================================================+\n"
        "    |                                                                  |\n"
        "    |                      CoronaEngine v0.5.0                         |\n"
        "    |                                                                  |\n"
        "    |              A Modern Game EngineRuntime Framework                      |\n"
        "    |                                                                  |\n"
        "    +==================================================================+\n");

    // 引擎由 SDK 持有：宿主不再创建第二个 EngineRuntime，进程级服务只有一个 owner。
    Corona::Sdk::Engine& engine = Corona::Sdk::Engine::instance();

    // A windowed host: the scene stack (including Optics, the renderer) plus Display, Script,
    // Network and UI. The UI owns the presented surface; Optics renders the active camera into
    // it, which is why a scene shows up behind the transparent frontend.
    Corona::Sdk::EngineDesc desc{};
    Corona::Sdk::corona_engine_desc_default(&desc);
    desc.systems = Corona::Sdk::kSystemGeometry | Corona::Sdk::kSystemMechanics |
                   Corona::Sdk::kSystemAcoustics | Corona::Sdk::kSystemOptics |
                   Corona::Sdk::kSystemDisplay | Corona::Sdk::kSystemNetwork;
#if CORONA_ENABLE_PYTHON
    desc.systems |= Corona::Sdk::kSystemScript;
#endif
#if CORONA_ENABLE_CEF
    desc.systems |= Corona::Sdk::kSystemUi;
#endif
    desc.tick_rate = 120;

    g_engine = &engine;

#if CORONA_ENABLE_PYTHON
    if (!Corona::Script::Python::register_engine_module()) {
        CFW_LOG_ERROR("[Main] Failed to register the script host module");
    }
#endif
#if CORONA_ENABLE_CEF
    if (!Corona::Systems::UI::register_engine_module()) {
        CFW_LOG_ERROR("[Main] Failed to register the UI host module");
    }
#endif

    // 场景 SDK 的全部接口注册成 window.coronaNative.*，页面加载时自动注入。
    Corona::Sdk::Bridge::register_scene_bridge();
    Corona::Host::Editor::register_editor_bridge();

    // 运行时动态接口示例：注册一个 ping，页面里 window.coronaNative.ping("hi") 即可调用。
    // 真接口由插件/宿主按同样方式注册，不需要为每个函数手写 V8 绑定。
    {
        Corona::DynamicBinding::DynamicFuncDesc ping;
        ping.name = "ping";
        ping.params = {
            Corona::DynamicBinding::param<std::string>("message"),
        };
        ping.callback = [](const Corona::DynamicBinding::DynamicArgs& args)
            -> Corona::DynamicBinding::DynamicValue {
            return "pong: " + std::get<std::string>(args[0]);
        };
        Corona::DynamicBinding::register_dynamic_function(std::move(ping));
    }

    // 注册信号处理器
    std::signal(SIGINT, signal_handler);   // Ctrl+C
    std::signal(SIGTERM, signal_handler);  // 终止请求
    std::signal(SIGABRT, signal_handler);  // 异常终止
    std::signal(SIGSEGV, signal_handler);  // 段错误
    std::signal(SIGFPE, signal_handler);   // 浮点异常
    std::signal(SIGILL, signal_handler);   // 非法指令
#ifdef SIGBREAK
    std::signal(SIGBREAK, signal_handler);  // Windows Ctrl+Break
#endif

    // ========================================
    // 1. 初始化引擎
    // ========================================
    CFW_LOG_INFO("[Main] Initializing engine...");

    const Corona::Sdk::Status status = engine.initialize(desc);
    if (status != Corona::Sdk::Status::Ok) {
        CFW_LOG_ERROR("[Main] Failed to initialize engine: {}", Corona::Sdk::to_string(status));
        CFW_LOG_FLUSH();
#ifdef _WIN32
        // 初始化失败时进程处于"半初始化"状态：实测 CefInitialize 失败后，即使正常从 main
        // 返回也会卡死在进程退出阶段（工作线程全部被挂起、主线程阻塞在 LPC 等待，60s 不退出）。
        // 此时没有需要保存的运行时数据，直接终止进程以跳过析构与 DLL 分离流程。
        ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(EXIT_FAILURE));
#endif
        return -1;
    }

    CFW_LOG_INFO("[Main] Engine initialized successfully");

    // ========================================
    // 2. 启动主循环（在主线程中运行）
    // ========================================
    // 注意：SDL/ImGui/CEF 必须在创建窗口的同一线程中处理事件。UI 泵与帧步进是分开的：
    // `pump_ui()` 只能在 initialize() 的线程上调用（`engine` 装配了 UI 系统），`tick()` 负责
    // DAG 步进与节流，可以从别的单线程驱动。这个示例两者都放在主线程上，每帧先泵 UI。
    CFW_LOG_INFO("[Main] Starting engine main loop...");
    CFW_LOG_INFO("[Main] Press Ctrl+C to exit");

    constexpr double frame_seconds = 1.0 / 60.0;
    while (!engine.should_exit()) {
        engine.pump_ui();
        engine.tick(frame_seconds);
    }

    // ========================================
    // 3. 关闭引擎
    // ========================================
    CFW_LOG_INFO("[Main] Shutting down engine...");

    engine.shutdown();
    g_engine = nullptr;

    CFW_LOG_NOTICE(
        "[Main] Engine shutdown complete\n"
        "\n"
        "+==================================================================+\n"
        "|                Thank you for using CoronaEngine!                 |\n"
        "+==================================================================+\n");

    CFW_LOG_FLUSH();

    // 跳过 atexit、静态析构与 DLL detach。
    // Windows 上用 TerminateProcess：ExitProcess / return 0 在 DLL detach 时会被
    // python313.dll 或 libcef.dll 的全局析构/DllMain 阻塞，导致僵尸进程。
    // POSIX 上用 _Exit，语义相同（不跑 atexit 与静态析构对象）。
    // GPU 设备须已在 engine.shutdown() 中显式释放；若驱动 I/O 已阻塞，
    // 终止请求本身不能保证 GPU 上下文立即回收。
#if defined(_WIN32)
    TerminateProcess(GetCurrentProcess(), 0);
#else
    std::_Exit(0);
#endif

    // 永远不会执行到这里，但保留以消除编译器警告
    return 0;
}
