#pragma once

#include <cstdint>

namespace Corona::Html {

void probe_cef_shared_texture(std::uintptr_t raw_handle, int coded_width, int coded_height);

}  // namespace Corona::Html
