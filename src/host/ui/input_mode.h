#pragma once

#include <cstdlib>

namespace Corona::Systems::UI {

// Player 独占主窗游戏输入时关闭 SDL 文本输入，避免 IME 抢先消费按键。
// 菜单模式、编辑器和独立副窗仍支持文本与预编辑。
inline bool game_mode_enabled() {
    const char* project = std::getenv("CORONA_GAME_PROJECT");
    return project != nullptr && project[0] != '\0';
}

}  // namespace Corona::Systems::UI
