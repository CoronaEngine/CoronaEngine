#pragma once

namespace Corona::Html {

[[nodiscard]] bool is_cef_child_process(int argc, char* argv[]);
void prepare_cef_process(int argc, char* argv[]);

}  // namespace Corona::Html
