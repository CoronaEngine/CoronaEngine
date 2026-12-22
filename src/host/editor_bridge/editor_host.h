#pragma once

namespace Corona::Host::Editor {

/// Register the editor-only dynamic functions (editor.signal, editor.results).
/// Repeated calls are idempotent.
bool register_editor_bridge();

/// Remove the editor-only dynamic functions.
void unregister_editor_bridge();

}  // namespace Corona::Host::Editor
