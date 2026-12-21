#pragma once

#include <cstdlib>

namespace Corona::Systems::UI {

// 游戏模式（由 CORONA_GAME_PROJECT 标识）不启用 SDL 文本输入：Windows 中文输入法会先把
// 按键变成组合事件，页面收不到 keydown，蓝图里的"当按下键"就永远不触发。编辑器仍需文本
// 输入（页面输入框、IME），所以只在游戏启动时关掉。
inline bool game_mode_enabled() {
    const char* project = std::getenv("CORONA_GAME_PROJECT");
    return project != nullptr && project[0] != '\0';
}

}  // namespace Corona::Systems::UI
