#include "rendering.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <span>
#include <stdexcept>
#include <utility>

namespace vision::papers {
namespace {
#include "paper_shaders.inl"

using Program = ComputePipeline<>;
using Use = HardwareExecutor::Descriptor::Use;
using Buffer = HardwareBuffer;

struct alignas(16) Root {
    uint32_t slots[12]{};
    uint32_t width{}, height{}, flags{}, steps{};
    Vec4 a{}, b{}, c{}, d{};
};
static_assert(sizeof(Root) == 128 && offsetof(Root, a) == 64);

struct AtmosphereTables {
    HardwareBuffer transmittance, multiple_scattering, sky_view, aerial_perspective;
    Extent sky_size;
    uint32_t slices{};
};

struct Bind {
    uint32_t slot;
    const Buffer& buffer;
    Use usage = Use::Read;
};

void require(bool ok, const char* message) {
    if (!ok) throw std::invalid_argument(message);
}

Program program(std::span<const uint32_t> code) {
    return Program{Program::RuntimeShader{{code.begin(), code.end()}, "main", sizeof(Root), 0}};
}

void append(Commands& list, const Program& prog, const Root& root, ktm::uvec3 groups,
            std::initializer_list<Bind> bindings) {
    std::vector<Program::Binding> args;
    args.reserve(bindings.size());
    for (const auto& [slot, b, use] : bindings) {
        if (!b) continue;  // Optional tables are behind uniform shader branches.
        auto desc = use == Use::Write       ? b.storeWriteDescriptor()
                    : use == Use::ReadWrite ? b.storeReadWriteDescriptor()
                                            : b.storeReadDescriptor();
        args.push_back({std::move(desc), Program::Target::Push, slot * 4u, 0, true});
    }
    list.push_back(prog.dispatch(groups, std::as_bytes(std::span{&root, 1}), args));
}

ktm::uvec3 groups(Extent size, uint32_t slices = 1) {
    return ktm::uvec3{(size.width + 7) / 8, (size.height + 7) / 8, slices};
}
Buffer allocate(uint32_t count, uint32_t stride = 16) {
    return Buffer::deviceLocal(count, stride, Buffer::Usage::StorageBuffer);
}
void check(const Buffer& b, uint32_t pixels, uint32_t stride = 16) {
    require(b && b.getElementSize() * b.getElementCount() >= uint64_t(pixels) * stride,
            "Insufficient GPU buffer capacity");
}
void checkFrame(const Frame& frame) {
    check(frame.color, frame.size.pixels());
    check(frame.guides, frame.size.pixels());
}
Vec3 unit(Vec3 v) {
    float length = std::hypot(v[0], v[1], v[2]);
    require(std::isfinite(length) && length > 1e-6f, "Invalid view or sun direction");
    for (auto& c : v) c /= length;
    return v;
}
Vec4 vec4(Vec3 v, float w) {
    return {v[0], v[1], v[2], w};
}
bool valid(float v) {
    return std::isfinite(v) && v >= 0.f;
}
bool positive(float v) {
    return valid(v) && v > 0.f;
}

void validate(const AtmosphereParameters& p, const SkyView& v) {
    require(positive(p.ground_km) && positive(p.top_km) && p.top_km > p.ground_km + 0.002f &&
                positive(p.rayleigh_height_km) && positive(p.mie_height_km),
            "Invalid atmosphere geometry");
    require(valid(p.mie) && valid(p.mie_absorption) && std::abs(p.anisotropy) < 1.f && valid(p.ground_albedo) &&
                p.ground_albedo <= 1.f && std::ranges::all_of(p.rayleigh, valid) &&
                std::ranges::all_of(p.ozone, valid),
            "Invalid atmosphere material");
    require(valid(v.altitude_km) && positive(v.tan_half_fov_y) && valid(v.illuminance) && positive(v.aerial_km) &&
                positive(v.km_per_unit) && v.march_steps >= 1 && v.march_steps <= 1024 &&
                (!v.solar_irradiance || std::ranges::all_of(*v.solar_irradiance, valid)),
            "Invalid atmosphere view");
}

}  // namespace

uint32_t Extent::pixels() const {
    require(width && height && uint64_t(width) * height <= UINT32_MAX / 16 && width <= 65535u * 8 &&
                height <= 65535u * 8,
            "Invalid rendering extent");
    return width * height;
}
Extent Extent::scaled(uint32_t factor) const {
    require(factor > 0 && factor <= 2, "Supported scales are 1 and 2");
    (void)pixels();
    Extent s{width * factor, height * factor};
    (void)s.pixels();
    return s;
}

struct Atmosphere::State {
    Program trans = program(shader::transmittance), multi = program(shader::multipleScattering);
    Program sky = program(shader::skyView), aerial = program(shader::aerialPerspective);
    Program composite = program(shader::compositeSky);
    Buffer params = allocate(9);
    Vec3 disk{};
    AtmosphereTables tables;
    AtmosphereParameters material;
    Root prior;
    bool material_valid{}, sky_valid{}, ap_valid{};
};

Atmosphere::Atmosphere() : state_(std::make_unique<State>()) {}
Atmosphere::~Atmosphere() = default;
void Atmosphere::record(Commands& cmds, const AtmosphereParameters& p, const SkyView& view, Extent size,
                        const Buffer& output, const Frame* surface, const SunShadow* shadow) {
    validate(p, view);
    check(output, size.pixels());
    if (surface) {
        checkFrame(*surface);
        require(surface->size == size && !view.panorama && output != surface->color && output != surface->guides,
                "Invalid aerial perspective surface");
    }
    if (shadow) {
        check(shadow->depth, shadow->size.pixels(), 4);
        require(!view.panorama && valid(shadow->bias), "Invalid shadow view");
    }
    auto& s = *state_;
    auto& t = s.tables;
    Root root;
    root.width = size.width;
    root.height = size.height;
    root.flags = uint32_t(view.mobile) | (view.multiple_scattering ? 2u : 0u) | (view.sun_disk ? 4u : 0u) |
                 (view.panorama ? 8u : 0u) | (view.ray_march ? 16u : 0u) | (surface ? 32u : 0u) |
                 (shadow ? 64u : 0u);
    root.steps = view.march_steps;
    root.a = vec4(unit(view.sun), view.altitude_km);
    const auto f = unit(view.forward);
    auto r = view.right;
    const float dot = f[0] * r[0] + f[1] * r[1] + f[2] * r[2];
    for (size_t i = 0; i < 3; ++i) r[i] -= dot * f[i];
    root.b = vec4(f, view.tan_half_fov_y);
    require(std::isfinite(view.projection_aspect), "Invalid projection aspect");
    root.c = vec4(unit(r), view.projection_aspect == 0 ? float(size.width) / size.height : view.projection_aspect);
    root.d = {view.aerial_km, view.illuminance, view.km_per_unit, 0};

    const bool changed = !s.material_valid || p != s.material;
    const Vec3 disk = view.solar_irradiance.value_or(Vec3{view.illuminance, view.illuminance, view.illuminance});
    if (changed || shadow || disk != s.disk) {
        std::array<Vec4, 9> data{{{p.ground_km, p.top_km, p.rayleigh_height_km, p.mie_height_km},
                                  vec4(p.rayleigh, p.mie),
                                  vec4(p.ozone, p.mie_absorption),
                                  {p.anisotropy, p.ground_albedo, 0, 0}}};
        if (shadow) {
            std::copy(shadow->projection.begin(), shadow->projection.end(), data.begin() + 4);
            data[7] = {float(shadow->size.width), float(shadow->size.height), shadow->bias, 0};
        }
        data[8] = vec4(disk, 0);
        cmds.push_back(Buffer::upload(sizeof(data), data.data()).copyTo(s.params));
        s.disk = disk;
    }
    if (!t.transmittance) {
        t.transmittance = allocate(256 * 64);
        t.multiple_scattering = allocate(32 * 32);
    }
    if (changed) {
        append(cmds, s.trans, root, groups({256, 64}), {{0, t.transmittance, Use::Write}, {7, s.params}});
        append(cmds, s.multi, root, ktm::uvec3{32, 32, 1},
               {{0, t.transmittance}, {1, t.multiple_scattering, Use::Write}, {7, s.params}});
        s.material = p;
        s.material_valid = true;
    }
    const bool per_pixel = view.ray_march || shadow || view.altitude_km >= p.top_km - p.ground_km;
    const bool sun_changed = changed || s.prior.a != root.a || ((s.prior.flags ^ root.flags) & 3u);
    if (sun_changed) s.sky_valid = s.ap_valid = false;
    if (s.prior.b != root.b || s.prior.c != root.c || s.prior.d[0] != root.d[0]) s.ap_valid = false;

    if (!per_pixel && !s.sky_valid) {
        const Extent sky = view.mobile ? Extent{96, 50} : Extent{200, 100};
        if (sky != t.sky_size) {
            t.sky_view = allocate(sky.pixels());
            t.sky_size = sky;
        }
        append(cmds, s.sky, root, groups(sky),
               {{0, t.transmittance}, {1, t.multiple_scattering}, {2, t.sky_view, Use::Write}, {7, s.params}});
        s.sky_valid = true;
    }
    if (!per_pixel && surface && !s.ap_valid) {
        uint32_t slices = view.mobile ? 16u : 32u;
        if (t.slices != slices) {
            t.aerial_perspective = allocate(32 * 32 * slices);
            t.slices = slices;
        }
        append(cmds, s.aerial, root, groups({32, 32}, slices),
               {{0, t.transmittance},
                {1, t.multiple_scattering},
                {3, t.aerial_perspective, Use::Write},
                {7, s.params}});
        s.ap_valid = true;
    }
    Buffer none;
    append(cmds, s.composite, root, groups(size),
           {{0, t.transmittance},
            {1, t.multiple_scattering},
            {2, t.sky_view},
            {3, t.aerial_perspective},
            {4, output, Use::Write},
            {5, surface ? surface->color : none},
            {6, surface ? surface->guides : none},
            {7, s.params},
            {8, shadow ? shadow->depth : none}});
    s.prior = root;
}

struct MobFGSR::State {
    Program z = program(shader::splatDepth), owner = program(shader::splatOwner);
    Program refine = program(shader::refineMotion), warp = program(shader::reconstruct);
    Program sr = program(shader::superResolve);
    Frame frames[2]{};
    Buffer sr_frames[2];
    Buffer lut, z_buffer, winners, motion;
    MobOptions options;
    Extent input{};
    uint32_t current{}, count{};
    bool velocity_valid[2]{};

    Root parameters() const {
        const auto& opt = options;
        Root root;
        root.width = input.width;
        root.height = input.height;
        root.flags = uint32_t(opt.upscale) | (count > 1 ? 4u : 0u) | (opt.literal_eq2 ? 8u : 0u) |
                     (!velocity_valid[current ^ 1] ? 16u : 0u);
        root.a = {0, opt.td, opt.tb, opt.b};
        root.b = {opt.depth_scale, opt.a, 0, 0};
        return root;
    }
};

MobFGSR::MobFGSR() : state_(std::make_unique<State>()) {}
MobFGSR::~MobFGSR() = default;

void MobFGSR::reset() {
    state_->count = 0;
}
bool MobFGSR::ready() const {
    return state_->count >= 2;
}
Extent MobFGSR::output_size() const {
    return state_->count ? state_->input.scaled(state_->options.upscale ? 2u : 1u) : Extent{};
}
Buffer MobFGSR::push(Commands& cmds, const Frame& frame, const MobOptions& opt, bool cut) {
    checkFrame(frame);
    require(valid(opt.a) && opt.a <= 1 && valid(opt.b) && opt.b <= 1 && valid(opt.td) && valid(opt.tb) &&
                positive(opt.depth_scale),
            "Invalid Mob-FGSR parameters");
    auto& s = *state_;
    const auto n = frame.size.pixels();
    const bool resize = s.input != frame.size || s.options.upscale != opt.upscale;
    if (cut || resize || opt != s.options) reset();
    if (resize) {
        auto output = frame.size.scaled(opt.upscale ? 2 : 1);
        for (int i = 0; i < 2; ++i) {
            s.frames[i] = {frame.size, allocate(n), allocate(n)};
            s.sr_frames[i] = opt.upscale ? allocate(output.pixels()) : Buffer{};
        }
        s.z_buffer = {};
        s.winners = {};
        s.motion = {};
        s.input = frame.size;
    }
    if (!s.lut) {
        s.lut = allocate(32 * 32 * 16, 4);
        cmds.push_back(Buffer::upload(sizeof(shader::mobWeights), shader::mobWeights).copyTo(s.lut));
    }
    s.options = opt;
    s.current ^= 1;
    s.count = std::min(s.count + 1, 2u);
    const auto k = s.current;
    s.velocity_valid[k] = !cut;
    const auto& cur = s.frames[k];
    const auto& prev = s.frames[k ^ 1];
    // Vision reuses its storage on the following render. Capture both arrays
    // on the same GPU queue, including depth and motion from the same I-frame.
    cmds.push_back(frame.color.copyTo(cur.color, 0, 0, n * 16u));
    cmds.push_back(frame.guides.copyTo(cur.guides, 0, 0, n * 16u));
    if (!opt.upscale) return cur.color;
    append(cmds, s.sr, s.parameters(), groups(output_size()),
           {{1, prev.guides},
            {2, cur.color},
            {3, cur.guides},
            {8, s.lut},
            {9, s.sr_frames[k ^ 1]},
            {10, s.sr_frames[k], Use::Write}});
    return s.sr_frames[k];
}

bool MobFGSR::generate(Commands& cmds, Prediction prediction, float alpha, const Buffer& output) {
    require(state_->count > 0, "Push an I-frame before requesting a prediction");
    require(alpha > 0 && alpha < 1, "Prediction alpha must lie in (0,1)");
    const auto size = output_size();
    check(output, size.pixels());
    auto& s = *state_;
    const auto k = s.current;
    const auto& cur = s.frames[k];
    const auto& prev = s.frames[k ^ 1];
    require(
        output != cur.color && output != prev.color && output != s.sr_frames[k] && output != s.sr_frames[k ^ 1],
        "Never overwrite an I-frame with a prediction");
    if (!ready()) {
        cmds.push_back((s.options.upscale ? s.sr_frames[k] : cur.color).copyTo(output));
        return false;
    }
    if (!s.z_buffer) {
        const auto n = s.input.pixels();
        s.z_buffer = allocate(n, 4);
        s.winners = allocate(n, 4);
        s.motion = allocate(n);
    }
    Root root = s.parameters();
    root.a[0] = alpha;
    if (prediction == Prediction::Extrapolate) root.flags |= 2u;
    const auto lr = groups(s.input);
    cmds.push_back(s.z_buffer.fill(0xff));
    cmds.push_back(s.winners.fill(0xff));
    append(cmds, s.z, root, lr, {{1, prev.guides}, {3, cur.guides}, {4, s.z_buffer, Use::ReadWrite}});
    append(cmds, s.owner, root, lr,
           {{1, prev.guides}, {3, cur.guides}, {4, s.z_buffer}, {5, s.winners, Use::ReadWrite}});
    append(cmds, s.refine, root, lr,
           {{1, prev.guides}, {3, cur.guides}, {4, s.z_buffer}, {5, s.winners}, {6, s.motion, Use::Write}});
    append(cmds, s.warp, root, groups(size),
           {{0, prev.color},
            {1, prev.guides},
            {2, cur.color},
            {3, cur.guides},
            {5, s.winners},
            {6, s.motion},
            {7, output, Use::Write},
            {8, s.lut},
            {9, s.sr_frames[k ^ 1]},
            {10, s.sr_frames[k]}});
    return true;
}

}  // namespace vision::papers
