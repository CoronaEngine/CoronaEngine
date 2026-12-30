#pragma once

#include <cstdlib>

namespace Corona::Systems::UI {

// Player 默认关闭 SDL 文本输入，游戏脚本可在需要时显式开启。
// 菜单模式、编辑器和独立副窗仍支持文本与预编辑。
inline bool game_mode_enabled() {
    const char* project = std::getenv("CORONA_GAME_PROJECT");
    return project != nullptr && project[0] != '\0';
}

}  // namespace Corona::Systems::UI
