#pragma once

#include <functional>
#include <string_view>
#include <services/reflection/value.h>

namespace Corona::Html {
// Invoke serially on the script worker. Dropping the document releases all its references.
using EditorReflection = std::function<Reflection::Data(std::string_view, const Reflection::Data&)>;
EditorReflection editor_reflection();
}  // namespace Corona::Html
