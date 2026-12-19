#pragma once

// Editor-side host bridge: editor.signal / editor.results and the editor mailbox callback
// boundary. This target does not link the engine SDK; it owns editor state and services.

namespace Corona::Host::EditorBridge {

void install();
void uninstall();

}  // namespace Corona::Host::EditorBridge
