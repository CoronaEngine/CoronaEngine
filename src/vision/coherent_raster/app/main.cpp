#include "arguments.h"
#include "viewer.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using namespace vision::coherent;

namespace {

void help() {
#ifdef CR_VISION_DRIVER
    std::cout << "corona_coherent_vision";
#else
    std::cout << "corona_coherent_raster";
#endif
    std::cout << R"( --ply FILE [options]
  --width W --height H --views N       default 640 x 360 x 71
  --map FILE                           raw H x W x 3 uint8 view indices
  --period L --tilt RAD --offset K --reverse   lens model when no map is supplied
  --eye X Y Z --target X Y Z --up X Y Z --fov-y DEG --arc DEG
  --near Z --far Z --parallel --fx-fy RATIO --orbit-up
  --cluster N [--no-remap]             default 8
  --background R G B --batch K --max-pairs N
  --mode interlace|view [--index J]    zero-based view index, default center
  --output FILE.ppm|FILE.f32           RGB, top row first, default interlaced
  --views-dir DIR [--view-step N]      export numbered float32 RGB views
)";
#ifdef _WIN32
    std::cout << "  --interactive                        default without file export, Space toggles interlacing\n";
#endif
}

void write_image(const fs::path &path, const Panel &panel, const std::vector<float> &rgb) {
    if (rgb.size() != size_t(panel.width) * panel.height * 3) throw std::runtime_error("Incomplete RGB frame");
    if (path.has_parent_path()) fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    if (path.extension() == ".f32") {
        file.write(reinterpret_cast<const char *>(rgb.data()), rgb.size() * sizeof(float));
    } else {
        file << "P6\n" << panel.width << ' ' << panel.height << "\n255\n";
        std::vector<unsigned char> bytes(rgb.size());
        std::transform(rgb.begin(), rgb.end(), bytes.begin(), [](float v) {
            return static_cast<unsigned char>(std::clamp(v, 0.f, 1.f) * 255 + .5f);
        });
        file.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    }
    file.close();
}

void run(app::Arguments a) {
#ifdef CR_VISION_DRIVER
    const auto draw = app::vision_driver(a.ply, a.map, a.panel, a.rig, a.options);
#else
    if (!a.map.empty()) a.panel.indices = load_map(a.map, a.panel);
    Renderer renderer(load_ply(a.ply), a.panel, a.options);
    const app::Draw draw = [&](const Rig &rig, bool interlaced, unsigned view, std::vector<float> &rgb) {
        const auto cams = make_cameras(a.panel, rig);
        return interlaced ? renderer.render(cams, &rgb) : renderer.view(cams, view, &rgb);
    };
#endif
#ifdef _WIN32
    if (a.interactive) {
        app::show_viewer(draw, a.panel, a.rig, a.index, a.interlaced, a.options.cluster_size);
        return;
    }
#endif
    std::vector<float> rgb;
    auto save = [&](const fs::path &path, bool interlaced, unsigned view) {
        draw(a.rig, interlaced, view, rgb);
        write_image(path, a.panel, rgb);
    };
    if (!a.output.empty()) save(a.output, a.interlaced, a.index);
    if (!a.views_dir.empty()) {
        for (unsigned j = 0; j < a.panel.views; j += a.step)
            save(a.views_dir / (std::to_string(j) + ".f32"), false, j);
    }
}

} // namespace

#ifdef _MSC_VER
int wmain(int argc, wchar_t **argv) try {
#else
int main(int argc, char **argv) try {
#endif
    if (argc < 2 || fs::path(argv[1]) == "--help") {
        help();
        return 0;
    }
    const std::vector<fs::path> args(argv + 1, argv + argc);
    run(app::parse(args));
    return 0;
} catch (const std::exception &e) {
    std::cerr << "CoherentRaster: " << e.what() << '\n';
    return 1;
}
