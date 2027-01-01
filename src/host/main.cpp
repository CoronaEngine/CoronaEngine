#include <CoronaEngine.h>
#include <diagnostics/verbose_logging.h>
#include <host/host_modules.h>
#include <host/single_process.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <horizon/core/logging.h>
#include <quill/sinks/ConsoleSink.h>
#include <utils/path_utils.h>
#include <host/game_launch.h>
#include <host/cli.h>
#include <host/startup_config.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

// 全局引擎实例指针，用于信号处理。引擎本身由 SDK 持有，这里只是取地址。
static Corona::Sdk::Engine* g_engine = nullptr;

static void ABI_CALL command_success(void* user) {
    static_cast<std::atomic<bool>*>(user)->store(true);
}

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
    if (!Corona::Host::enforce_single_process()) return EXIT_FAILURE;
    Corona::Host::Cli::Options cli;
    try {
        if (!Corona::Host::Cli::parse(argc, argv, cli)) return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "CoronaEngine: %s\n", e.what());
        return 2;
    }
    std::string launch_error;
    if (cli.game && !Corona::GameLaunch::apply_command_line(argc, argv, launch_error)) {
        std::fprintf(stderr, "CoronaEngine: %s\n", launch_error.c_str());
        return 2;
    }

#if CORONA_CLI_EDITOR && CORONA_ENABLE_UI
    if (cli.schema) {
        try {
            if (!Corona::Host::register_modules(&launch_error, false)) throw std::runtime_error(launch_error);
            auto schema = Corona::Host::editor_reflection()("describe", Corona::Host::ScriptValue::object());
            std::puts(schema.dump().c_str());
            Corona::Host::shutdown_plugins();
            return 0;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "CoronaEngine schema: %s\n", e.what());
            return 1;
        }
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
        if (ec) std::fprintf(stderr, "CoronaEngine: cannot create log directory: %s\n", ec.message().c_str());
        if (!ec) {
            log_directory = candidate;
        }
    }
    horizon::core::LoggingOptions logging_options;
    logging_options.file_path = log_directory / log_filename.str();
    logging_options.install_signal_handlers = true;
    logging_options.configure_utf8_console = true;
    logging_options.level = horizon::core::LogLevel::Debug;
    try {
        horizon::core::initialize_logging(logging_options);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "CoronaEngine: cannot open log file: %s\n", error.what());
        logging_options.file_path.clear();
        horizon::core::initialize_logging(logging_options);
    }
    // Keep renderer compilation and cache diagnostics in the file. Only the
    // interactive console needs a higher threshold during normal operation.
    if (!Corona::Diagnostics::verbose_logging_enabled()) {
        for (const auto& sink : horizon::core::get_quill_logger()->get_sinks()) {
            if (auto* console = dynamic_cast<quill::ConsoleSink*>(sink.get())) {
                console->set_log_level_filter(quill::LogLevel::Notice);
            }
        }
    }

    Corona::Startup::StartupConfig startup;
    try {
        startup = Corona::Startup::read_startup_config(
            cli.headless || cli.needs_plugin()
                ? Corona::Utils::executable_directory() / "CoronaEngine.json"
                : Corona::Startup::default_startup_config_path(), std::getenv("CORONA_SWITCH_PROFILE"));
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

    // A windowed host: the composition decides which optional modules (UI, Script)
    // and which dynamic-operations bridge (scene only, or scene + editor) are present.
    Corona::Sdk::EngineDesc desc{};
    Corona::Sdk::corona_engine_desc_default(&desc);
    desc.tick_rate = 120;

    g_engine = &engine;

    // Service storage outlives the workers and shutdown_plugins().
    std::atomic<bool> command_succeeded{false};
    const corona_script_command command{
        cli.provider.c_str(), cli.script.empty() ? nullptr : cli.script.c_str(),
        cli.expression.empty() ? nullptr : cli.expression.c_str(), &command_succeeded,
        command_success};
    std::string plugin_error;
    if (cli.headless) {
        Corona::Startup::select_headless_plugins(startup, cli.provider);
    }
    if (!Corona::Host::register_modules(&plugin_error, !cli.headless) ||
        !Corona::Host::load_plugins(startup, &plugin_error, argc, argv,
                                   cli.script_command() ? &command : nullptr)) {
        CFW_LOG_ERROR("[Main] Failed to register host modules or load plugins: {}", plugin_error);
        CFW_LOG_FLUSH();
        Corona::Host::shutdown_plugins();
#ifdef _WIN32
        ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(EXIT_FAILURE));
#else
        std::_Exit(EXIT_FAILURE);
#endif
        return EXIT_FAILURE;
    }

    desc.systems = Corona::Host::engine_system_mask();
    // Keep --game configuration relative to its working directory. Both
    // explicit game launches and packaged projects need a live script system.
    const bool game_session = cli.game || !Corona::GameLaunch::game_project_directory().empty();
    if ((cli.needs_plugin() || game_session) &&
        !Corona::Host::has_plugin_system(Corona::Sdk::kSystemScript, cli.provider)) {
        std::fprintf(stderr, "CoronaEngine: this option requires a script provider\n");
        Corona::Host::shutdown_plugins();
        std::_Exit(EXIT_FAILURE);
    }
    if (cli.headless) {
        desc.systems &= Corona::Sdk::kSystemMechanics | Corona::Sdk::kSystemGeometry |
                        Corona::Sdk::kSystemScript | Corona::Sdk::kSystemExtension;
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
        Corona::Host::shutdown_plugins();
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
    // SystemsThread advances the scene independently. The window pump owns
    // event-driven wakeups and presentation pacing. A headless host still
    // needs to yield and observe shutdown events.
    CFW_LOG_INFO("[Main] Starting single-process host loop");
    int result = 0;
    // Only the graphical editor can remain interactive without its script loop.
    const bool script_required = !CORONA_CLI_EDITOR || cli.headless || game_session ||
        !(desc.systems & Corona::Sdk::kSystemUi);
    auto consume_failures = [&] {
        const auto failed = Corona::Host::poll_plugin_failures();
        const bool script_failed = (failed.systems & Corona::Sdk::kSystemScript) != 0;
        if (!failed.required && !script_failed) return false;
        if (!failed.required && !script_required && !cli.needs_plugin()) {
            CFW_LOG_ERROR("[Main] Script runtime stopped. Editor remains open without scripting.");
            return false;
        }
        result = EXIT_FAILURE;
        return true;
    };
    if (cli.headless && !cli.script_command()) {
        try {
            Corona::Host::Cli::run_native(engine, cli);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "CoronaEngine: %s\n", e.what());
            result = 1;
        }
    } else {
        while (!engine.should_exit()) {
            if (consume_failures()) {
                engine.request_exit();
                break;
            }
            engine.poll_host();
            if (engine.should_exit()) break;
            if (cli.headless || !engine.pump_ui()) std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
    }

    // ========================================
    // 3. 关闭引擎
    // ========================================
    CFW_LOG_INFO("[Main] Shutting down engine...");

    engine.shutdown();
    // A concurrent exit request can win the race with a worker failure. Check
    // once more after joining workers, before accepting the script result.
    consume_failures();
    if (cli.script_command() && !command_succeeded.load()) result = EXIT_FAILURE;
    std::fflush(nullptr);
    g_engine = nullptr;
    const auto required_systems = script_required || cli.needs_plugin() ? Corona::Sdk::kSystemScript : 0u;
    if (!Corona::Host::shutdown_plugins(required_systems)) result = EXIT_FAILURE;

    CFW_LOG_NOTICE(
        "[Main] Engine shutdown complete\n"
        "\n"
        "+==================================================================+\n"
        "|                Thank you for using CoronaEngine!                 |\n"
        "+==================================================================+\n");

    CFW_LOG_FLUSH();

    // 跳过 atexit、静态析构与 DLL detach。
    // Windows 上用 TerminateProcess：ExitProcess / return 0 在 DLL detach 时会被
    // 插件依赖库 的全局析构/DllMain 阻塞，导致僵尸进程。
    // POSIX 上用 _Exit，语义相同（不跑 atexit 与静态析构对象）。
    // GPU 设备须已在 engine.shutdown() 中显式释放；若驱动 I/O 已阻塞，
    // 终止请求本身不能保证 GPU 上下文立即回收。
#if defined(_WIN32)
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(result));
#else
    std::_Exit(result);
#endif

    // 永远不会执行到这里，但保留以消除编译器警告
    return 0;
}
