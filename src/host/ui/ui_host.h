#pragma once

#include <host/panels/panel_content.h>

#include <memory>

namespace Corona::Systems::UI {

/// Register the UI system provider and its main-thread presentation pump with
/// the core engine extensions. Must be called before engine.initialize().
bool register_engine_module(std::unique_ptr<Panels::PanelContent> content = {});

}  // namespace Corona::Systems::UI
