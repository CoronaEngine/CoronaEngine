#pragma once

#include <host/panels/panel_content.h>

#include <memory>
#include <string>

namespace Corona::Html {

class HtmlService;

// The host chooses the frontend. HtmlSystem alone controls service lifetime.
std::unique_ptr<Panels::PanelContent> create_panel_content(std::shared_ptr<HtmlService> service,
                                                         std::string frontend_path);

}  // namespace Corona::Html
