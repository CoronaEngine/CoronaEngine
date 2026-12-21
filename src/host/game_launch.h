#pragma once

#include <utils/path_utils.h>
#include <utils/runtime_paths.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <system_error>

namespace Corona::GameLaunch {

inline void set_environment(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

inline std::string environment(const char* name) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::string{} : std::string{value};
}

inline std::string trim(std::string value) {
    const auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(), value.end());
    return value;
}

inline bool apply_command_line(int argc, char* argv[], std::string& error) {
    std::filesystem::path project;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index] == nullptr ? std::string{} : argv[index];
        if (argument == "--game") {
            if (index + 1 >= argc || argv[index + 1] == nullptr) {
                error = "--game requires a project directory";
                return false;
            }
            project = Utils::utf8_to_path(std::string(argv[++index]));
        } else if (argument.rfind("--game=", 0) == 0) {
            project = Utils::utf8_to_path(argument.substr(7));
        }
    }
    if (project.empty()) {
        return true;
    }

    std::error_code ec;
    project = std::filesystem::absolute(project, ec);
    if (ec) {
        error = "cannot resolve the --game project path: " + ec.message();
        return false;
    }
    project = std::filesystem::weakly_canonical(project, ec);
    if (ec) {
        project = project.lexically_normal();
    }
    if (!std::filesystem::is_regular_file(project / "project.json", ec)) {
        error = "--game does not point at a project directory (project.json missing): " +
                Utils::path_to_utf8(project);
        return false;
    }
    set_environment("CORONA_GAME_PROJECT", Utils::path_to_utf8(project));
    return true;
}

inline std::filesystem::path game_project_directory() {
    const std::string value = trim(environment("CORONA_GAME_PROJECT"));
    return value.empty() ? std::filesystem::path{} : Utils::utf8_to_path(value);
}

inline std::string sanitize_component(const std::string& value) {
    std::string result;
    result.reserve(value.size());
    for (const unsigned char ch : value) {
        if (std::isalnum(ch) || ch == '.' || ch == '_' || ch == '-') {
            result.push_back(static_cast<char>(ch));
        } else {
            result.push_back('_');
        }
    }
    while (!result.empty() && (result.front() == '.' || result.front() == '_' ||
                               result.front() == '-')) {
        result.erase(result.begin());
    }
    while (!result.empty() && (result.back() == '.' || result.back() == '_' ||
                               result.back() == '-')) {
        result.pop_back();
    }
    return result.empty() ? "game" : result;
}

inline std::string project_game_id(const std::filesystem::path& project) {
    std::ifstream input(project / "project.json", std::ios::binary);
    if (input) {
        const std::string content((std::istreambuf_iterator<char>(input)),
                                  std::istreambuf_iterator<char>());
        std::smatch match;
        static const std::regex id_pattern(R"re("id"\s*:\s*"([^"]+)")re");
        if (std::regex_search(content, match, id_pattern)) {
            return sanitize_component(match[1].str());
        }
    }
    return sanitize_component(Utils::path_to_utf8(project.filename()));
}

inline std::filesystem::path user_data_root() {
#ifdef _WIN32
    for (const char* name : {"LOCALAPPDATA", "APPDATA"}) {
        const std::string value = trim(environment(name));
        if (!value.empty()) {
            return Utils::utf8_to_path(value);
        }
    }
    const char* profile = std::getenv("USERPROFILE");
    if (profile == nullptr) {
        profile = std::getenv("HOME");
    }
    if (profile != nullptr) {
        return Utils::utf8_to_path(std::string(profile)) / "AppData" / "Local";
    }
    std::error_code ec;
    return std::filesystem::temp_directory_path(ec);
#else
    const std::string xdg = trim(environment("XDG_DATA_HOME"));
    if (!xdg.empty()) {
        return Utils::utf8_to_path(xdg);
    }
    const std::string home = trim(environment("HOME"));
    if (!home.empty()) {
        return Utils::utf8_to_path(home) / ".local" / "share";
    }
    std::error_code ec;
    return std::filesystem::temp_directory_path(ec);
#endif
}

// Writable per-game location shared by the host logger and the Python game
// session. Returns an empty path outside game mode.
inline std::filesystem::path user_data_directory() {
    const auto project = game_project_directory();
    if (project.empty()) {
        return {};
    }
    const std::string override_dir = trim(environment("CORONA_GAME_USER_DIR"));
    if (!override_dir.empty()) {
        return Utils::utf8_to_path(override_dir);
    }
    return user_data_root() / "CoronaEngine" / "Games" / project_game_id(project);
}

// Game mode prefers the page owned by the project, then the Player Runtime's
// neutral shell, and only then the editor frontend.
inline std::filesystem::path frontend_index_path() {
    const auto project = game_project_directory();
    if (!project.empty()) {
        const auto game_page = project / "ui" / "index.html";
        std::error_code ec;
        if (std::filesystem::is_regular_file(game_page, ec)) {
            return game_page;
        }
    }
    const auto player_page = Utils::executable_directory() / "web" / "index.html";
    std::error_code ec;
    if (std::filesystem::is_regular_file(player_page, ec)) {
        return player_page;
    }
    return Utils::editor_directory() / "Frontend" / "dist" / "index.html";
}

}  // namespace Corona::GameLaunch
