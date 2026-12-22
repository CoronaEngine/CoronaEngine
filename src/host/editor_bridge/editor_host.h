#pragma once

namespace Corona::Reflection {
class Registry;
}

namespace Corona::Host::Editor {

/// Register the editor-only dynamic functions (editor.signal, editor.results).
/// Returns false on registration conflicts.
bool register_editor_bridge();
bool register_editor_bridge(Reflection::Registry& registry);

/// Remove the editor-only dynamic functions.
void unregister_editor_bridge();

}  // namespace Corona::Host::Editor
