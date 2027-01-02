#pragma once

#include <CoronaEngine.h>
#include <host/game_launch.h>
#include <charconv>
#include <nlohmann/json.hpp>
#ifndef _WIN32
#include <signal.h>
#endif
#include <cstdio>
#include <stdexcept>
#include <string_view>

#if CORONA_CLI_EDITOR && CORONA_ENABLE_UI
#include <reflection/host/editor_reflection.h>
#endif

namespace Corona::Host::Cli {

struct Options {
    bool headless{}, smoke{}, schema{}, mcp{}, game{};
    int frames{}, port{};
    std::string provider, script, expression, project;
    bool script_command() const { return !provider.empty(); }
    bool needs_plugin() const { return script_command() || mcp || !project.empty(); }
};

// Only enabled modules that opted into script_cli get command-line switches.
template<class F>
inline void for_each_script_provider(F visit) {
#if CORONA_CLI_EDITOR
    std::string_view names = CORONA_SCRIPT_PLUGINS;
    while (!names.empty()) {
        const auto comma = names.find(',');
        visit(std::string(names.substr(0, comma)));
        if (comma == names.npos) break;
        names.remove_prefix(comma + 1);
    }
#endif
}

inline void help() {
    std::puts("CoronaEngine " CORONA_CLI_VERSION R"(
Usage: corona_engine [options]
  -h, --help                 Show this help without starting the engine
  --version                  Print version
  --game DIR                 Launch a game containing project.json
  --headless, --background   Geometry + mechanics only, no window or plugins
  --frames N                 Run N headless SDK ticks then exit (default 1)
  --smoke-test               Test scene, actor, transform and deletion headlessly)"
#if CORONA_CLI_EDITOR && CORONA_ENABLE_UI
              R"(
  --api-schema               Print the editor reflection schema as JSON)"
#endif
#if CORONA_CLI_EDITOR
              R"(
Editor options:
  --mcp                      Start the editor with MCP (http://127.0.0.1:8765/mcp)
  --mcp-status               List local HTTP MCP instances as JSON without starting the engine
  --mcp-port PORT            Enable MCP on a specific port (1-65535)
  --project DIR              Open an editor project containing project.json)"
#endif
              R"(
Exit codes: 0 success, 1 runtime/test failure, 2 invalid arguments.
Examples:
  corona_engine --smoke-test --frames 30
  corona_engine --headless --frames 120)"
    );
    for_each_script_provider([](const std::string& name) {
        std::printf("  --%s FILE         Run a trusted script headlessly\n"
                    "  --%s-expr CODE    Run code headlessly\n", name.c_str(), name.c_str());
    });
}

inline int number(std::string_view value, int limit, std::string_view key) {
    int n{};
    auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), n);
    if (ec != std::errc{} || end != value.data() + value.size() || n < 1 || n > limit)
        throw std::invalid_argument(std::string(key) + " expects an integer from 1 to " + std::to_string(limit));
    return n;
}

inline std::string file_path(std::string_view value, bool project) {
    auto path = std::filesystem::absolute(Utils::utf8_to_path(std::string(value)));
    if (!std::filesystem::is_regular_file(project ? path / "project.json" : path))
        throw std::invalid_argument("Missing " + std::string(project ? "project.json in " : "script ") + std::string(value));
    return Utils::path_to_utf8(path);
}

inline std::filesystem::path discovery_directory() {
    return GameLaunch::user_data_root() / "CoronaEngine" / "mcp" / "instances";
}

// Read only metadata published by live processes. Do not connect to advertised URLs.
inline void collect_instances(const std::filesystem::path& directory, nlohmann::json& instances) {
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
        if (entry.path().extension() != ".json" || entry.is_symlink(ec) ||
            !entry.is_regular_file(ec) || entry.file_size(ec) > 4096) continue;
        auto stem = entry.path().stem().string();
        int pid{};
        auto [ptr, err] = std::from_chars(stem.data(), stem.data() + stem.size(), pid);
        if (err != std::errc{} || ptr != stem.data() + stem.size() || pid <= 0) continue;
#ifdef _WIN32
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
        if (!process) continue;
        const bool alive = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
        CloseHandle(process);
        if (!alive) continue;
#else
        if (::kill(pid, 0) != 0) continue;
#endif
        std::ifstream input(entry.path());
        if (!input) continue;
        auto item = nlohmann::json::parse(input, nullptr, false);
        if (item.is_object() && item.contains("pid") && item["pid"] == pid &&
            item["url"].is_string() && item["transport"] == "http")
            instances.push_back({{"pid", pid}, {"url", item["url"]}, {"transport", "http"}});
    }
}

inline std::filesystem::path local_instances() {
    return Utils::executable_directory() / "logs" / "mcp";
}

inline void list_instances() {
    auto instances = nlohmann::json::array();
    collect_instances(discovery_directory(), instances);
    collect_instances(local_instances(), instances);
    std::puts(instances.dump().c_str());
}

inline void set_option(const char* name, const std::string& value) {
#ifdef _WIN32
    if (_wputenv_s(Utils::utf8_to_path(std::string_view(name)).c_str(), Utils::utf8_to_path(value).c_str()) != 0)
        throw std::runtime_error("Cannot set editor option");
#else
    GameLaunch::set_environment(name, value);
#endif
}

// Handle informational commands before CEF, logs, configuration and plugin loading.
inline bool parse(int argc, char** argv, Options& out) {
    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        const auto eq = arg.find('=');
        const auto key = arg.substr(0, eq);
        auto value = [&]() -> std::string_view {
            const std::string_view v = eq != arg.npos ? arg.substr(eq + 1) :
                i + 1 < argc ? std::string_view(argv[++i]) : std::string_view{};
            if (v.empty()) throw std::invalid_argument("Missing value for " + std::string(key));
            return v;
        };
        if (arg == "--help" || arg == "-h") { help(); return false; }
        if (arg == "--version") { std::puts("CoronaEngine " CORONA_CLI_VERSION); return false; }
        if (arg == "--headless" || arg == "--background") out.headless = true;
        else if (arg == "--smoke-test") out.smoke = true;
        else if (key == "--frames") out.frames = number(value(), 2147483647, key);
        else if (key == "--game") { value(); out.game = true; }
#if CORONA_CLI_EDITOR && CORONA_ENABLE_UI
        else if (arg == "--api-schema") out.schema = true;
#endif
#if CORONA_CLI_EDITOR
        else if (arg == "--mcp-status") { list_instances(); return false; }
        else if (arg == "--mcp") out.mcp = true;
        else if (key == "--mcp-port") { out.port = number(value(), 65535, key); out.mcp = true; }
        else if (key == "--project") out.project = file_path(value(), true);
#endif
        else {
            bool matched = false;
            for_each_script_provider([&](const std::string& name) {
                const auto flag = "--" + name;
                if (key != flag && key != flag + "-expr") return;
                if (out.script_command()) throw std::invalid_argument("Choose one script command");
                out.provider = name;
                if (key == flag) out.script = file_path(value(), false);
                else out.expression = value();
                matched = true;
            });
            if (!matched) throw std::invalid_argument("Unknown option: " + std::string(arg) + " (see --help)");
        }
    }
    if (out.script_command() && (out.frames || out.smoke))
        throw std::invalid_argument("Scripts control their own lifetime. Omit --frames and --smoke-test");
    out.headless |= out.smoke || out.frames || out.script_command();
    const bool editor = out.mcp || !out.project.empty();
    if (int(out.game) + int(editor) + int(out.headless) + int(out.schema) > 1)
        throw std::invalid_argument("Choose one mode: game, editor, headless or schema");
    if (!out.frames) out.frames = 1;
    set_option("CORONA_CLI_PROJECT", out.project);
    if (!out.headless && !out.schema && !out.game) {
        set_option("CORONA_MCP_DISCOVERY", Utils::path_to_utf8(discovery_directory()));
        set_option("CORONA_MCP_DISCOVERY_LOCAL", Utils::path_to_utf8(local_instances()));
    }
    if (out.mcp) {
        GameLaunch::set_environment("CORONA_MCP", "1");
        GameLaunch::set_environment("CORONA_MCP_TRANSPORT", "http");
        if (out.port) GameLaunch::set_environment("CORONA_MCP_PORT", std::to_string(out.port));
    }
    return true;
}

inline void run_native(Sdk::Engine& engine, const Options& options) {
    using namespace Sdk;
    auto tick = [&] {
        for (int i = 0; i < options.frames; ++i) {
            if (engine.should_exit()) throw std::runtime_error("Interrupted before completing ticks");
            engine.tick(1.0 / 120.0);
        }
    };
    if (options.smoke) {
        auto created = engine.create_scene();
        if (!created) throw std::runtime_error("create_scene failed");
        auto scene = std::move(created).value();
        ActorDesc desc{};
        corona_actor_desc_default(&desc);
        desc.name = "cli-smoke";
        auto result = scene.create_actor(desc);
        if (!result) throw std::runtime_error("create_actor failed");
        auto actor = std::move(result).value();
        auto pose = actor.transform();
        pose.position.x = 1.25f;
        if (actor.set_transform(pose) != Status::Ok) throw std::runtime_error("set_transform failed");
        if (scene.actor_count() != 1 || actor.transform().position.x != 1.25f)
            throw std::runtime_error("transform readback failed");
        tick();
        if (scene.destroy_actor(actor) != Status::Ok || scene.actor_count() != 0)
            throw std::runtime_error("destroy_actor failed");
    } else {
        tick();
    }
    std::printf("CoronaEngine %s passed: ticks=%d\n", options.smoke ? "smoke-test" : "headless", options.frames);
}

}  // namespace Corona::Host::Cli
