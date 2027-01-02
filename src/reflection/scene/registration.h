#pragma once

namespace Corona::Reflection {
class Registry;
}

namespace Corona::Sdk::SceneReflection {

bool install();
bool install(Reflection::Registry& registry);
void uninstall();

}  // namespace Corona::Sdk::SceneReflection
