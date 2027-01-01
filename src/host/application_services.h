#pragma once
#include <host/script_binding.h>
namespace Corona::Host {
class PluginHost;
bool publish_application_services(PluginHost&, int argc, char** argv, PageBindings bindings);
bool publish_presentation(PluginHost&);
bool install_presentation();
void release_presentation();
}  // namespace Corona::Host
