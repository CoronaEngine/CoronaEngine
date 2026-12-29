#pragma once

#include "coherent_raster.h"

#include <charconv>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace vision::coherent::app {

struct Arguments {
    std::filesystem::path ply, map, output, views_dir;
    Panel panel{640, 360, 71};
    Rig rig;
    Options options;
    unsigned index{}, step{1};
    bool interactive{}, interlaced{};
};

inline Arguments parse(const std::vector<std::filesystem::path> &args) {
    Arguments a;
    bool has_index = false;
    std::string mode;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i == 0 && !args[i].empty() && args[i].native().front() != '-') {
            a.ply = args[i];
            continue;
        }
        const auto flag = args[i].string();
        auto next = [&]() -> const std::filesystem::path & {
            if (++i == args.size() || args[i].empty()) throw std::invalid_argument("Missing value after " + flag);
            return args[i];
        };
        auto number = [&]() {
            const auto s = next().string();
            size_t used = 0;
            const double x = std::stod(s, &used);
            if (used != s.size() || !std::isfinite(x) || std::abs(x) > std::numeric_limits<float>::max())
                throw std::invalid_argument("Invalid number for " + flag);
            return x;
        };
        auto uint_arg = [&]() {
            const auto s = next().string();
            unsigned x{};
            const auto end = s.data() + s.size();
            const auto result = std::from_chars(s.data(), end, x);
            if (result.ec != std::errc{} || result.ptr != end) throw std::invalid_argument("Invalid integer for " + flag);
            return x;
        };
        auto vec = [&]() { return Vec3{float(number()), float(number()), float(number())}; };
        if (flag == "--ply") a.ply = next();
        else if (flag == "--width") a.panel.width = uint_arg();
        else if (flag == "--height") a.panel.height = uint_arg();
        else if (flag == "--views") a.panel.views = uint_arg();
        else if (flag == "--map") a.map = next();
        else if (flag == "--period") a.panel.period = number();
        else if (flag == "--tilt") a.panel.tilt = number();
        else if (flag == "--offset") a.panel.offset = number();
        else if (flag == "--reverse") a.panel.reverse = true;
        else if (flag == "--cluster") a.options.cluster_size = uint_arg();
        else if (flag == "--batch") a.options.batch_clusters = uint_arg();
        else if (flag == "--max-pairs") a.options.max_pairs = uint_arg();
        else if (flag == "--no-remap") a.options.remap = false;
        else if (flag == "--background") a.options.background = vec();
        else if (flag == "--eye") a.rig.eye = vec();
        else if (flag == "--target") a.rig.target = vec();
        else if (flag == "--up") a.rig.up = vec();
        else if (flag == "--arc") a.rig.arc = float(number());
        else if (flag == "--near") a.rig.near_z = float(number());
        else if (flag == "--far") a.rig.far_z = float(number());
        else if (flag == "--fov-y") a.rig.fov_y = float(number());
        else if (flag == "--parallel") a.rig.parallel = true;
        else if (flag == "--fx-fy") a.rig.fx_over_fy = float(number());
        else if (flag == "--orbit-up") a.rig.orbit_about_up = true;
        else if (flag == "--mode") mode = next().string();
        else if (flag == "--index") { a.index = uint_arg(); has_index = true; }
        else if (flag == "--interactive") a.interactive = true;
        else if (flag == "--output") a.output = next();
        else if (flag == "--views-dir") a.views_dir = next();
        else if (flag == "--view-step") a.step = uint_arg();
        else throw std::invalid_argument("Unknown option " + flag);
    }

    if (a.ply.empty()) throw std::invalid_argument("A 3DGS PLY file is required");
    if (!a.step || a.index >= a.panel.views) throw std::invalid_argument("Invalid view index or step");
    if (!a.options.cluster_size || a.options.cluster_size > 256)
        throw std::invalid_argument("Expected --cluster in 1..256");
    if (!a.output.empty() && a.output.extension() != ".f32" && a.output.extension() != ".ppm")
        throw std::invalid_argument("Expected .ppm or .f32 output");
    if (a.interactive && (!a.output.empty() || !a.views_dir.empty()))
        throw std::invalid_argument("Choose either interactive viewing or file export");
    a.interactive = a.output.empty() && a.views_dir.empty();
#ifndef _WIN32
    if (a.interactive) throw std::invalid_argument("Use --output or --views-dir on this platform");
#endif
    if (!has_index) a.index = a.panel.views / 2;
    if (mode.empty()) mode = a.interactive || has_index ? "view" : "interlace";
    if (mode != "interlace" && mode != "view") throw std::invalid_argument("Expected --mode interlace or view");
    a.interlaced = mode == "interlace";
    make_cameras(a.panel, a.rig);
    return a;
}

} // namespace vision::coherent::app
