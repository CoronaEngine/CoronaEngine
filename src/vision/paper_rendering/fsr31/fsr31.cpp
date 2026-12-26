#include "fsr31.h"

#include "../dispatch.h"
#include "jitter.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>

namespace vision::papers {
using namespace detail;
namespace {
#include "fsr31_shaders.inl"

using Clock = std::chrono::steady_clock;
constexpr auto write = Use::Write;
constexpr auto update = Use::ReadWrite;
constexpr uint32_t flow_levels = 7;
constexpr uint32_t histogram_bins = 9 * 256;

uint32_t divUp(uint32_t n, uint32_t d) { return (n + d - 1) / d; }

Extent blocks(Extent size, uint32_t step) {
    return {divUp(size.width, step), divUp(size.height, step)};
}

ktm::uvec3 grid(Extent size, uint32_t x, uint32_t y) {
    return {divUp(size.width, x), divUp(size.height, y), 1};
}

uint32_t mipCount(Extent size) {
    return std::min(12u, static_cast<uint32_t>(std::bit_width(std::max(size.width, size.height)) - 1));
}

uint32_t mipPixels(Extent size, uint32_t levels) {
    uint32_t pixels = 0;
    for (uint32_t i = 0; i < levels; ++i) {
        size = {std::max(1u, size.width / 2), std::max(1u, size.height / 2)};
        pixels += size.pixels();
    }
    return pixels;
}

using Pair = std::array<Buffer, 2>;
Pair allocatePair(uint32_t count, uint32_t stride = 16) {
    return {allocate(count, stride), allocate(count, stride)};
}

struct UpscaleBuffers {
    // Exposure, jitter pair, SPD and frame interpolation counters.
    Buffer info = allocate(3);
    Buffer dilated, reconstructed, far_mip, pyramid, shading, reactive, locks;
    Pair luma, accumulation, luma_history, color_history, real;

    UpscaleBuffers(Extent input, Extent display) {
        const auto n = input.pixels(), m = display.pixels();
        dilated = allocate(n);
        reconstructed = allocate(n, 4);
        far_mip = allocate(mipPixels(input, 1), 4);
        pyramid = allocate(mipPixels(input, 3), 8);
        shading = allocate(n, 4);  // Rebound as luma instability after prepareReactivity.
        reactive = allocate(n);
        locks = allocate(m, 4);
        luma = allocatePair(n, 4);
        accumulation = allocatePair(n, 4);
        luma_history = allocatePair(n);
        color_history = allocatePair(m);
        real = allocatePair(m);
    }
};

struct Upscaler {
    Program begin = program(shader::beginFrame), prepare = program(shader::prepareInputs);
    Program luma = program(shader::lumaPyramid), shading = program(shader::shadingPyramid);
    Program change = program(shader::shadingChange), reactivity = program(shader::prepareReactivity);
    Program instability = program(shader::lumaInstability), resolve = program(shader::accumulate);

    void record(Commands& cmds, Root root, const Frame& frame, Extent display, const UpscaleBuffers& b,
                uint32_t current) const {
        const auto prev = 1 - current;
        const auto input = frame.size;
        const auto src = groups(input), dst = groups(display), spd = grid(input, 64, 64);
        const bool reset = root.steps == 0;
        append(cmds, begin, root, reset ? dst : src,
               {{0, b.info, update}, {3, b.color_history[prev], write}, {4, frame.guides},
                {5, b.reconstructed, write}, {8, b.locks, write}, {9, b.accumulation[prev], write},
                {10, b.luma_history[prev], write}, {11, b.luma[prev], write}});
        append(cmds, prepare, root, src,
               {{1, b.dilated, write}, {2, b.luma[current], write}, {3, frame.color}, {4, frame.guides},
                {5, b.reconstructed, update}});

        // Reduce the complete 64x64 tiles in SPD's final workgroup.
        root.flags = std::clamp<uint32_t>(std::bit_width(std::max(input.width, input.height) - 1), 7, 12);
        append(cmds, luma, root, spd,
               {{0, b.info, update}, {1, b.dilated}, {2, b.luma[current]}, {3, b.pyramid, update},
                {4, b.far_mip, write}});
        // The shading change pass reads only the first three levels.
        root.flags = 3;
        append(cmds, shading, root, spd,
               {{0, b.info, update}, {1, b.dilated}, {2, b.luma[current]}, {3, b.pyramid, update},
                {11, b.luma[prev]}});
        append(cmds, change, root, groups({input.width / 2, input.height / 2}),
               {{0, b.info}, {3, b.pyramid}, {6, b.shading, write}});
        append(cmds, reactivity, root, src,
               {{0, b.info}, {1, b.dilated}, {2, b.luma[current]}, {5, b.reconstructed}, {6, b.shading},
                {7, b.reactive, write}, {8, b.locks, update}, {9, b.accumulation[prev]},
                {10, b.accumulation[current], write}});
        append(cmds, instability, root, src,
               {{0, b.info}, {1, b.dilated}, {2, b.luma[current]}, {4, b.far_mip}, {6, b.shading, write},
                {7, b.reactive}, {9, b.luma_history[prev]}, {10, b.luma_history[current], write}});
        append(cmds, resolve, root, dst,
               {{0, b.info}, {1, b.dilated}, {2, b.luma[current]}, {3, frame.color}, {4, b.far_mip},
                {5, b.real[current], write}, {6, b.shading}, {7, b.reactive}, {8, b.locks, update},
                {9, b.color_history[prev]}, {10, b.color_history[current], write}});
    }
};

struct OpticalFlow {
    Program prepare = program(shader::flowLuma), reduce = program(shader::flowPyramid);
    Program histogram = program(shader::flowHistogram), divergence = program(shader::sceneChange);
    Program search = program(shader::searchFlow), filter = program(shader::filterFlow);
    Program scale = program(shader::scaleFlow);
    Pair luma, vectors, histograms = allocatePair(2 * histogram_bins, 4);
    Buffer scene = allocate(6, 4);

    explicit OpticalFlow(Extent display)
        : luma(allocatePair(display.pixels() + mipPixels(display, flow_levels - 1), 4)),
          vectors(allocatePair(blocks(display, 8).pixels(), 8)) {}

    void record(Commands& cmds, Root root, Extent display, const Pair& images, uint32_t current) const {
        const auto prev = 1 - current;
        root.flags = 0;
        root.steps = flow_levels;
        append(cmds, prepare, root, grid(display, 32, 32),
               {{0, images[current]}, {1, luma[current], write}, {3, scene, update}, {4, histograms[current], update}});
        append(cmds, reduce, root, grid(display, 64, 64), {{1, luma[current], update}});
        append(cmds, histogram, root, ktm::uvec3{divUp(display.width / 3, 128), 16, 9},
               {{1, luma[current]}, {4, histograms[current], update}});
        append(cmds, divergence, root, ktm::uvec3{9, 3, 1},
               {{3, scene, update}, {4, histograms[current], update}, {5, histograms[prev], update}});
        if (root.c[0] == 0) return;  // Only prime history until two real images are available.

        // Each 64-thread search group processes four 8x8 flow blocks. Alternate
        // the two vector buffers at every refinement level, ending in vectors[0].
        for (uint32_t level = flow_levels; level-- > 0;) {
            root.flags = level;
            const auto size = blocks(display, 8u << level);
            const auto& a = vectors[level & 1u];
            const auto& b = vectors[1 - (level & 1u)];
            append(cmds, search, root, grid(size, 2, 2),
                   {{1, luma[current]}, {2, luma[prev]}, {3, scene}, {6, a}, {7, b, write}});
            append(cmds, filter, root, grid(size, 16, 4), {{6, b}, {7, a, write}});
            if (level) {
                const auto next = blocks(display, 8u << (level - 1));
                append(cmds, scale, root, grid(next, 4, 4),
                       {{1, luma[current]}, {2, luma[prev]}, {3, scene}, {6, a}, {7, b, write}});
            }
        }
    }
};

struct FrameGenerator {
    Program setup = program(shader::setupInterpolation), depth = program(shader::reconstructDepth);
    Program motion = program(shader::gameMotionField), fill_motion = program(shader::motionPyramid);
    Program optical = program(shader::opticalFlowField), disocclusion = program(shader::disocclusionMask);
    Program blend = program(shader::interpolateFrame), fill_color = program(shader::colorPyramid);
    Program inpaint = program(shader::inpaint);
    OpticalFlow flow;
    Buffer mid_depth, game_field, flow_field, mask, pyramid, midpoint;

    FrameGenerator(Extent input, Extent display)
        : flow(display), mid_depth(allocate(input.pixels(), 4)), game_field(allocate(input.pixels(), 8)),
          flow_field(allocate(blocks(display, 8).pixels(), 8)), mask(allocate(input.pixels(), 8)),
          pyramid(allocate(mipPixels(display, mipCount(display)))), midpoint(allocate(display.pixels())) {}

    Buffer record(Commands& cmds, Root root, Extent input, Extent display, const UpscaleBuffers& b,
                  uint32_t current, bool previous) const {
        root.c[0] = previous ? 1.f : 0.f;
        flow.record(cmds, root, display, b.real, current);
        const auto src = groups(input), dst = groups(display);
        const auto& from = b.real[1 - current];
        const auto& to = b.real[current];
        root.flags = mipCount(input);
        root.steps = 0;
        append(cmds, setup, root, src,
               {{0, b.info, update}, {3, mid_depth, write}, {6, game_field, write}, {7, flow_field, write},
                {8, mask, write}, {10, flow.scene}});
        if (!previous) return {};

        append(cmds, depth, root, src, {{1, b.dilated}, {3, mid_depth, update}});
        append(cmds, motion, root, src,
               {{1, b.dilated}, {4, from}, {5, to}, {6, game_field, update}});
        append(cmds, fill_motion, root, grid(input, 64, 64),
               {{0, b.info, update}, {6, game_field}, {9, pyramid, update}});
        append(cmds, optical, root, groups(blocks(display, 8)),
               {{4, from}, {5, to}, {7, flow_field, update}, {10, flow.vectors[0]}});
        append(cmds, disocclusion, root, src,
               {{1, b.dilated}, {2, b.reconstructed}, {3, mid_depth}, {6, game_field},
                {8, mask, write}, {9, pyramid}});
        append(cmds, blend, root, dst,
               {{0, b.info}, {4, from}, {5, to}, {6, game_field}, {7, flow_field}, {8, mask},
                {9, pyramid}, {11, midpoint, write}});
        root.flags = mipCount(display);
        root.steps = 1;
        append(cmds, fill_color, root, grid(display, 64, 64),
               {{0, b.info, update}, {9, pyramid, update}, {11, midpoint}});
        append(cmds, inpaint, root, dst,
               {{5, to}, {9, pyramid}, {10, flow.scene}, {11, midpoint, update}});
        return midpoint;
    }
};
}  // namespace

struct Fsr31::State {
    Upscaler upscaler;
    std::unique_ptr<UpscaleBuffers> buffers;
    std::unique_ptr<FrameGenerator> generator;
    Extent input{}, display{};
    uint32_t frame{}, index{};
    bool paired{};
    Clock::time_point last{};
};

Fsr31::Fsr31() : state_(std::make_unique<State>()) {}
Fsr31::~Fsr31() = default;

Fsr31Output Fsr31::record(Commands& cmds, const Frame& frame, Extent display, const Fsr31View& view) {
    checkFrame(frame);
    const auto input = frame.size;
    require(input.width >= 2 && input.height >= 2 && input.width <= display.width && input.height <= display.height,
            "Invalid FSR 3.1 render or output dimensions");
    require(view.tan_half_fov_y > 0 && view.aspect > 0 && std::isfinite(view.tan_half_fov_y * view.aspect),
            "Invalid FSR 3.1 camera projection");

    auto& s = *state_;
    const bool resize = s.input != input || s.display != display;
    if (resize) {
        s.generator.reset();
        s.buffers = std::make_unique<UpscaleBuffers>(input, display);
        s.input = input;
        s.display = display;
    }
    const auto now = Clock::now();
    const bool reset = resize || view.reset;
    const float elapsed = reset ? 0.f : std::chrono::duration<float>(now - s.last).count();
    s.last = now;
    s.frame = reset ? 0u : std::min(s.frame + 1, 0xFFFFFFu);
    s.index ^= 1;
    // z_device = A + B / z_view. A finite far plane keeps sky reprojection finite.
    const float zn = std::max(1e-4f, view.near_plane);
    const float zf = std::isfinite(view.far_plane) && view.far_plane > zn ? view.far_plane : zn + 1e5f;
    Root root{};
    root.width = input.width;
    root.height = input.height;
    root.steps = s.frame;
    root.a = {float(display.width), float(display.height), view.tan_half_fov_y * view.aspect, view.tan_half_fov_y};
    root.b = {-zn / (zf - zn), zn * zf / (zf - zn), std::clamp(elapsed, 0.f, 1.f), float(kFsr31Phases)};
    s.upscaler.record(cmds, root, frame, display, *s.buffers, s.index);

    Fsr31Output output{s.buffers->real[s.index], {}};
    if (view.interpolate) {
        if (!s.generator) s.generator = std::make_unique<FrameGenerator>(input, display);
        output.midpoint = s.generator->record(cmds, root, input, display, *s.buffers, s.index, s.paired && !reset);
    }
    s.paired = view.interpolate;
    return output;
}

}  // namespace vision::papers
