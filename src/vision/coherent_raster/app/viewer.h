#pragma once

#include "coherent_raster.h"
#include <functional>

namespace vision::coherent::app {

using Draw = std::function<Stats(const Rig &, bool, unsigned, std::vector<float> &)>;

#ifdef CR_VISION_DRIVER
Draw vision_driver(const std::filesystem::path &ply, const std::filesystem::path &map,
                   const Panel &panel, const Rig &rig, const Options &options);
#endif

#ifdef _WIN32
void show_viewer(const Draw &draw, const Panel &panel, const Rig &rig,
                 unsigned index, bool interlaced, unsigned cluster);
#endif

} // namespace vision::coherent::app
