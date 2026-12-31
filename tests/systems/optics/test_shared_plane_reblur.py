"""Exercise the production ReSTIR + ReBLUR route and lobe math with scalar CPU types."""
from unittest import SkipTest

from _restir_cpu import ROOT, body, compile_run

INTEGRATOR = ROOT / 'src/vision/render_core/integrator'


def test_shared_raw_radiance_policy():
    source = (INTEGRATOR / 'rt.cpp').read_text(encoding='utf-8-sig')
    policy = ''.join(body(source, 'bool retain_raw_radiance('))
    requests = ''.join(body(source, 'bool raw_lobes_requested('))
    program = r'''
#include <iostream>
#include <string>
std::string enabled;
const char *env(const char *key) { return enabled == key ? "1" : nullptr; }
__REQUESTS__
__POLICY__
int main() {
    if (retain_raw_radiance(true, true)) return 1;
    if (!retain_raw_radiance(false, true) || !retain_raw_radiance(true, false) ||
        !retain_raw_radiance(false, false)) return 2;
    for (auto key : {"VISION_EVAL_DEBUG_DIR", "VISION_EVAL_DEBUG_FRAME", "VISION_EVAL_DEBUG_FRAMES",
                     "VISION_EVAL_GI_STORAGE_DEBUG", "VISION_GI_EXPORT_COST"}) {
        enabled = key;
        if (!retain_raw_radiance(true, true)) return 3;
    }
    std::cout << "PASS shared raw radiance policy\n";
}
'''
    program = program.replace('__REQUESTS__', requests).replace('__POLICY__', policy)
    compile_run(program.replace('std::getenv', 'env'), 'shared-raw-radiance')


def test_reblur_guide_scratch_preserves_current_receivers():
    gi = (INTEGRATOR / 'restir/gi/restir_gi.h').read_text(encoding='utf-8-sig')
    scratch = ''.join(body(gi, 'ocarina::ByteBuffer native_reblur_guide_scratch('))
    program = r'''
#include <cstddef>
#include <iostream>
using uint = unsigned;
namespace reblur { struct CompactGuide { float values[8]; }; }
namespace ocarina { struct ByteBuffer {
    unsigned id;
    size_t start, bytes;
    ByteBuffer descriptor() const { return *this; }
}; }
struct Buffer {
    unsigned id;
    size_t words, stride;
    size_t size() const { return words; }
    auto view(size_t offset, size_t count) const {
        return ocarina::ByteBuffer{id, offset * stride, count * stride};
    }
};
struct Fixture {
    static constexpr uint pixels = 1920u * 1080u;
    Buffer surfaces_{1, 0, 4}, reservoirs_{2, 0, 32};
    const Fixture *pipeline() const { return this; }
    uint pixel_num() const { return pixels; }
    size_t di_region_size() const { return pixels + 16u; }
    __SCRATCH__
};
int main() {
    Fixture f;
    for (uint stride : {72u, 88u}) for (uint frame : {0u, 1u, 2u, 3u}) {
        size_t slice = size_t(stride) * f.pixels;
        f.surfaces_.words = 2 * slice / 4;
        auto primary = f.native_reblur_guide_scratch(frame, false);
        auto secondary = f.native_reblur_guide_scratch(frame, true);
        size_t live = (frame % 2 == 0) ? slice : 0;
        if (primary.id == secondary.id || secondary.id != 1) return 1;
        if (secondary.bytes != f.pixels * sizeof(reblur::CompactGuide) || primary.bytes != secondary.bytes) return 2;
        if (secondary.start + secondary.bytes > 2 * slice) return 3;
        if (secondary.start < live + slice && secondary.start + secondary.bytes > live) return 4;
    }
    std::cout << "PASS REBLUR secondary guides leave live receiver history intact\n";
}
'''
    compile_run(program.replace('__SCRATCH__', scratch), 'shared-reblur-scratch')


def test_direct_pack_lifetime():
    """Check the lifetimes of shared secondary inputs and paired Direct radiance."""
    source = (INTEGRATOR.parent / 'denoiser/ReBLUR/reblur_dispatch.cpp').read_text(encoding='utf-8-sig')
    start = source.index('const bool secondary_plane =')
    sparse = source[start:source.index('if (secondary)', start)]
    start = source.index('if (layer == 0u) r.primary_pack_range')
    reuse = source[start:source.index('parameters.reuse_invalid_inputs', start)]
    start = source.rindex('if (layer == 0u)', start, source.index('const bool consume_direct'))
    bind = source[start:source.index('parameters.outputs[2]', start)]
    restore = ''.join(body(source[source.index('commands << ocarina::retain_until_complete(resources)'):],
                           'if (consume_direct)'))
    program = r'''
#include <iostream>
#include <utility>
using uint = unsigned;
namespace reblur_cpu { enum class Format { RGBA16_SFLOAT }; }
struct Image { struct { uint x; } size; uint descriptor() const { return size.x; } };
int main() {
    for (uint mask = 0; mask < 64; ++mask) {
        bool cache_primary = mask & 1, shared_io = mask & 2, diagnostic = mask & 4;
        struct { bool stacked_lobes; } inputs{bool(mask & 8)};
        auto restir = &inputs;
        struct { float primary_pack_range; uint frames[4]; bool paired_direct;
                 Image input_d, input_s, output_d, output_s; } r{};
        r.input_d = {1}; r.input_s = {2};
        uint images = 2;
        auto allocate = [&](uint, reblur_cpu::Format) { return Image{++images}; };
        const bool paired = cache_primary && shared_io && !diagnostic && inputs.stacked_lobes;
        const bool same_frame = !(mask & 16), same_range = !(mask & 32);
        for (uint layer = 0; layer < 4; ++layer) {
            struct { uint frame, size; } p{layer == 3 && !same_frame ? 6u : 5u, 1u};
            struct { float denoising_range; } camera{layer == 3 && !same_range ? 50.f : 100.f};
            struct { uint sparse_secondary, reuse_primary_guide, paired_direct, outputs[8]; } parameters{};
            __SPARSE__
            const bool skip_signals = shared_io && cache_primary && !diagnostic && (layer == 1 || layer == 2);
            if (parameters.sparse_secondary != skip_signals) return 6;
            __REUSE__
            __BIND__
            const bool produce = paired && layer == 0;
            const bool consume = paired && same_frame && same_range && layer == 3;
            if (parameters.paired_direct != (produce || consume)) return 1;
            if (produce && (parameters.outputs[6] != 3 || parameters.outputs[7] != 4)) return 2;
            if (parameters.outputs[0] != (consume ? 3 : 1) || parameters.outputs[1] != (consume ? 4 : 2)) return 3;
            __RESTORE__
            if (r.input_d.descriptor() != 1 || r.input_s.descriptor() != 2) return 4;
            r.frames[layer] = p.frame;
        }
        if (images != (paired ? 4 : 2)) return 5;
    }
    std::cout << "PASS Direct Pack lifetime\n";
}
'''
    program = program.replace('__SPARSE__', sparse).replace('__REUSE__', reuse)
    compile_run(program.replace('__BIND__', bind).replace('__RESTORE__', restore),
                'direct-pack-lifetime')


def test_shared_reblur_settings():
    source = (INTEGRATOR / 'rt.cpp').read_text(encoding='utf-8-sig')
    constants = (ROOT / 'src/vision/base/scattering/interaction.h').read_text(encoding='utf-8-sig')
    plane_count = next(line for line in constants.splitlines() if 'constexpr uint StablePlaneCount =' in line)
    requested = ''.join(body(source, 'bool shared_plane_denoising_requested() const'))
    jitter = ''.join(body(source, '[[nodiscard]] bool jitter_primary_samples() const noexcept override'))
    base = (ROOT / 'src/vision/base/integral/integrator.h').read_text(encoding='utf-8-sig')
    set_sr = ''.join(body(base, 'void set_super_resolution_enabled('))
    getter = ''.join(body(source, 'DataWrap reblur_context_settings() const override'))
    program = r'''
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
using DataWrap = nlohmann::json;
using uint = unsigned;
__PLANE_COUNT__
struct Node {
    bool active = true;
    std::string type = "ReBLUR";
    DataWrap settings;
    bool open() const { return active; }
    bool enabled() const { return active; }
    std::string impl_type() const { return type; }
    DataWrap reblur_settings() const { return settings; }
};
struct Fixture {
    Node di, gi, filter;
    Node *di_settings_ = &di, *indirect_ = &gi, *denoiser_ = &filter;
    bool super_resolution_{}, accumulating{};
    const Fixture &frame_buffer() const { return *this; }
    bool enable_accumulation() const { return accumulating; }
    const char *override_value{};
    const char *env(const char *) const { return override_value; }
    __SET_SR__
    __JITTER__
    bool disabled = false;
    bool denoiser_runtime_disabled() const { return disabled; }
    __REQUESTED__
    __GETTER__
};
int main() {
    Fixture f;
    for (bool sr : {false, true, false}) {
        f.set_super_resolution_enabled(sr);
        if (f.jitter_primary_samples() != sr) return 1;
        f.filter.active = false;
        if (f.jitter_primary_samples()) return 2;
        f.filter.active = true;
        f.accumulating = true;
        if (!f.jitter_primary_samples()) return 3;
        f.accumulating = false;
        f.override_value = sr ? "0" : "1";
        if (f.jitter_primary_samples() == sr) return 4;
        f.override_value = nullptr;
    }
    auto check = [&](const DataWrap &expected) {
        if (f.reblur_context_settings() != expected)
            throw std::runtime_error("Unexpected shared ReBLUR context: " + f.reblur_context_settings().dump());
    };
    for (float radius : {3.f, 30.f}) {
        const DataWrap parent{{"diffuse_prepass", 15.f}, {"specular_prepass", 40.f},
            {"min_radius", 1.f}, {"max_radius", radius}, {"max_history", 63.f}, {"anti_firefly", true}};
        f.filter.settings = parent;
        const DataWrap expected{{"policy", "shared-stable-planes-v1"},
                                {"planes", {{"count", 3u}, {"settings", parent}}}};
        check(expected);
        check(expected);
        if (parent != f.filter.settings) throw std::runtime_error("Context read changed the denoiser settings");
        f.filter.settings["direct"] = {{"max_radius", 7.f}};
        auto split = expected;
        split["policy"] = "split-stable-planes-v1";
        split["direct"] = f.filter.settings["direct"];
        check(split);
        check(split);
    }
    for (auto *node : {&f.di, &f.gi, &f.filter}) {
        node->active = false;
        check(DataWrap::object());
        node->active = true;
    }
    f.disabled = true;
    check(DataWrap::object());
    f.disabled = false;
    f.filter.type = "ReLAX";
    if (!f.shared_plane_denoising_requested()) return 1;
    check(DataWrap::object());
    f.denoiser_ = nullptr;
    check(DataWrap::object());
    std::cout << "PASS ReBLUR shared context, user settings and inactive routes\n";
}
'''.replace('__REQUESTED__', requested).replace('__GETTER__', getter.replace(' override', '', 1))
    program = program.replace('__SET_SR__', set_sr).replace(
        '__JITTER__', jitter.replace(' override', '', 1).replace('std::getenv', 'env'))
    compile_run(program.replace('__PLANE_COUNT__', plane_count), 'shared-reblur-settings',
                [ROOT / 'third_party/nlohmann_json/single_include'])


def test_split_reblur_defaults_and_overrides():
    reblur = INTEGRATOR.parent / 'denoiser/ReBLUR'

    def extract(file, token):
        return ''.join(body((reblur / file).read_text(encoding='utf-8-sig'), token))

    program = r'''
#include <algorithm>
#include <cmath>
#include <iostream>
#include <nlohmann/json.hpp>
using DataWrap = nlohmann::json;
using uint = unsigned;
''' + extract('params.h', 'enum class HitDistanceReconstructionMode') + ';\n' + (
        extract('filter.h', 'struct Settings {') + ';\n' +
        extract('reblur.cpp', 'Settings read_settings(')
    ) + r'''
struct ReBLUR {
    struct Filter { Settings settings; } filter;
    Filter *filter_ = &filter;
    Settings indirect_settings_, direct_settings_;
    DataWrap scene_settings_ = DataWrap::object();
    void apply_settings(const DataWrap &);
};
''' + extract('reblur.cpp', 'void ReBLUR::apply_settings(') + r'''
int main() {
    ReBLUR r;
    r.apply_settings(DataWrap::object());
    if (r.filter.settings.max_radius != 30 || r.filter.settings.max_history != 50 ||
        r.indirect_settings_.max_radius != 12 || r.indirect_settings_.min_radius != .6f ||
        r.indirect_settings_.max_history != 46 || r.indirect_settings_.fast_history != 8 ||
        r.indirect_settings_.moving_fast_history != 6 || r.direct_settings_.moving_fast_history != 2 ||
        r.indirect_settings_.antilag_sigma != 1 || r.indirect_settings_.antilag_sensitivity != 1 ||
        r.direct_settings_.antilag_sigma != 1 || r.direct_settings_.antilag_sensitivity != 1 ||
        r.filter.settings.antilag_sigma != 4 || r.filter.settings.antilag_sensitivity != 3 ||
        r.direct_settings_.max_radius != 7 || r.direct_settings_.max_history != 28 ||
        r.direct_settings_.fast_history != 5 || !r.filter.settings.anti_firefly ||
        r.indirect_settings_.anti_firefly || r.direct_settings_.anti_firefly) return 1;
    r.scene_settings_ = {{"max_radius", 30}, {"diffuse_prepass", 0}};
    r.apply_settings({{"specular_prepass", 0}, {"max_history", 3}, {"anti_firefly", true}});
    for (auto s : {r.filter.settings, r.indirect_settings_, r.direct_settings_}) {
        if (s.max_radius != 30 || s.diffuse_prepass || s.specular_prepass ||
            s.fast_history != 3 || s.max_history != 3 || !s.anti_firefly) return 2;
    }
    r.apply_settings(DataWrap::object());
    if (r.indirect_settings_.specular_prepass != 10 || r.direct_settings_.specular_prepass != 4) return 3;
    r.apply_settings({{"direct", {{"max_history", 17}, {"moving_fast_history", 1}}},
                      {"indirect", {{"fast_history", 6}, {"moving_max_history", 19}, {"moving_fast_history", 3}}}});
    if (r.direct_settings_.max_history != 17 || r.direct_settings_.fast_history != 5 ||
        r.direct_settings_.moving_fast_history != 1 || r.direct_settings_.moving_max_history != 28 ||
        r.indirect_settings_.max_history != 46 || r.indirect_settings_.fast_history != 6 ||
        r.indirect_settings_.moving_max_history != 19 || r.indirect_settings_.moving_fast_history != 3 ||
        r.filter.settings.max_history != 50) return 4;
    std::cout << "PASS split ReBLUR settings and explicit overrides\n";
}
'''
    compile_run(program, 'split-reblur-settings', [ROOT / 'third_party/nlohmann_json/single_include'])


def test_shared_reblur_translation_history():
    reblur = INTEGRATOR.parent / 'denoiser/ReBLUR'
    dispatch = (reblur / 'reblur_dispatch.cpp').read_text(encoding='utf-8-sig')
    plane = next(line for line in dispatch.splitlines() if 'const bool secondary_plane =' in line)

    def extract(file, token):
        return ''.join(body((reblur / file).read_text(encoding='utf-8-sig'), token))

    production = '\n'.join([
        extract('params.h', 'enum class HitDistanceReconstructionMode') + ';',
        extract('filter.h', 'struct Settings {') + ';',
        extract('reblur.cpp', 'Settings frame_settings('),
        extract('reblur_dispatch.cpp', 'reblur_cpu::ReblurSettings method_settings('),
        extract('reblur_temporal.cpp', 'inline Float axial_history_limit('),
        extract('reblur_temporal.cpp', 'inline Float axial_stabilization('),
        extract('reblur_temporal.cpp', 'inline Bool is_secondary_plane('),
        extract('reblur_temporal.cpp', 'inline Float diffuse_history_limit('),
        extract('reblur_temporal.cpp', 'inline Float diffuse_outlier_weight('),
        extract('reblur_history_fix.cpp', 'inline Float direct_diffuse_stride('),
        extract(INTEGRATOR / 'restir/di/reuse.h', 'inline Float glossy_history_limit('),
    ])
    program = r'''
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include "ReblurScheduler.h"
using uint = unsigned;
using Float = float;
using std::min;
using std::max;
float saturate(float v) { return std::clamp(v, 0.f, 1.f); }
using Bool = bool;
using Uint = unsigned;
float select(bool b, float x, float y) { return b ? x : y; }
#define $if if
struct FilterParam {
    std::array<float, 3> camera{}, prev_camera{};
    uint history_valid = 1;
};
''' + production + r'''
int main() {
    Settings base;
    FilterParam p;
    auto run = [&](bool restir = true) { return method_settings(frame_settings(base, p, restir)); };
    auto unchanged = [&](auto s) {
        return s.maxAccumulatedFrameNum == 50 && s.maxFastAccumulatedFrameNum == 6 && s.maxStabilizedFrameNum == 63 &&
               s.responsiveAccumulationRoughnessThreshold == 0.f;
    };
    p.camera[0] = .01f;
    auto moving = run();
    if (moving.maxAccumulatedFrameNum != 28 || moving.maxFastAccumulatedFrameNum != 2 ||
        moving.maxStabilizedFrameNum != 4 || moving.responsiveAccumulationRoughnessThreshold != .5f) return 1;
    if (!unchanged(run(false))) return 2;
    base.moving_max_history = 17;
    base.moving_fast_history = 3;
    if (run().maxAccumulatedFrameNum != 17 || run().maxFastAccumulatedFrameNum != 3) return 13;
    base = Settings{};
    p.history_valid = 0;
    if (!unchanged(run())) return 3;
    p.history_valid = 1;
    p.prev_camera = p.camera;
    if (!unchanged(run())) return 4;
    p.camera[2] = -.25f;
    base.fast_history = 1.f;
    base.stabilization = 0.f;
    if (run().maxFastAccumulatedFrameNum != 1 || run().maxStabilizedFrameNum != 0) return 5;
    base.fast_history = base.max_history;
    if (run().maxFastAccumulatedFrameNum != run().maxAccumulatedFrameNum) return 6;
    base.max_history += .5f;
    if (run().maxFastAccumulatedFrameNum != run().maxAccumulatedFrameNum) return 7;
    base.max_history = base.fast_history = 4.f;
    if (run().maxAccumulatedFrameNum != 4 || run().maxFastAccumulatedFrameNum != 4) return 8;
    if (axial_history_limit(28.f, 1.f, 0.f) != 28.f || axial_stabilization(.8f, 1.f, 0.f) != .8f) return 9;
    if (axial_history_limit(28.f, 2.f, .001f) != 28.f || axial_history_limit(1.f, 1.f, .1f) != 1.f) return 10;
    const auto near_limit = axial_history_limit(28.f, 1.f, .01f);
    const auto near_weight = axial_stabilization(.8f, 1.f, .01f);
    if (near_limit >= axial_history_limit(28.f, 5.f, .01f) || near_weight >= axial_stabilization(.8f, 5.f, .01f)) return 11;
    if (near_limit != axial_history_limit(28.f, 2.f, .02f) || near_weight != axial_stabilization(.8f, 2.f, .02f)) return 12;
    if (axial_stabilization(0.f, 1.f, .1f) != 0.f || axial_stabilization(.1f, 1.f, .001f) != .1f) return 13;
    for (bool low_diffuse : {false, true}) {
        if (glossy_history_limit(20.f, 0.f, low_diffuse) != 1.f || glossy_history_limit(20.f, .5f, low_diffuse) != 20.f) return 14;
        if (glossy_history_limit(0.f, 0.f, low_diffuse) != 0.f || glossy_history_limit(1.f, .08f, low_diffuse) != 1.f) return 15;
    }
    if (std::abs(glossy_history_limit(20.f, .08f, false) - 10.5f) > 1e-5f) return 16;
    if (glossy_history_limit(20.f, .316f, true) != 2.f || glossy_history_limit(20.f, .316f, false) != 20.f) return 17;
    if (std::abs(glossy_history_limit(20.f, .41f, true) - 11.f) > 1e-5f) return 18;
    if (diffuse_history_limit(28.f, near_limit, 3.f) != 4.f ||
        diffuse_history_limit(2.f, 1.f, 3.f) != 2.f ||
        diffuse_history_limit(28.f, 18.f, 3.f) != 18.f ||
        diffuse_history_limit(28.f, 1.f, 0.f) != 1.f) return 19;
    if (diffuse_outlier_weight(.7f, .02f, 2.f, true) != 1.f ||
        diffuse_outlier_weight(.7f, .02f, 1.f, true) != .7f ||
        diffuse_outlier_weight(.7f, 0.f, 3.f, true) != .7f ||
        diffuse_outlier_weight(.7f, .02f, 3.f, false) != .7f ||
        diffuse_outlier_weight(0.f, .02f, 3.f, true) != 0.f) return 20;
    base.max_radius = 12.f;
    if (frame_settings(base, p, true, true).max_radius != 9.f ||
        frame_settings(base, p, true, false).max_radius != 12.f ||
        frame_settings(base, p, false, true).max_radius != 12.f) return 21;
    base.min_radius = 11.f;
    if (frame_settings(base, p, true, true).max_radius != 11.f) return 22;
    base.specular_prepass = 10.f;
    if (frame_settings(base, p, true, true).specular_prepass != 14.f ||
        frame_settings(base, p, true, false).specular_prepass != 10.f ||
        frame_settings(base, p, false, true).specular_prepass != 10.f) return 28;
    base.specular_prepass = 0.f;
    if (frame_settings(base, p, true, true).specular_prepass != 0.f) return 29;
    base.specular_prepass = 100.f;
    if (frame_settings(base, p, true, true).specular_prepass != 100.f) return 30;
    if (direct_diffuse_stride(6.f, 1.f, 3u) != 3.f || direct_diffuse_stride(6.f, 0.f, 3u) != 6.f ||
        direct_diffuse_stride(6.f, .5f, 3u) != 6.f || direct_diffuse_stride(6.f, .75f, 3u) != 4.5f ||
        direct_diffuse_stride(6.f, 1.f, 0u) != 6.f || direct_diffuse_stride(6.f, 1.f, 2u) != 6.f ||
        direct_diffuse_stride(0.f, 1.f, 3u) != 0.f) return 23;
    if (is_secondary_plane(0u) || !is_secondary_plane(1u) ||
        !is_secondary_plane(2u) || is_secondary_plane(3u)) return 24;
    auto travel = [&](uint layer, bool restir, bool continuous) {
        struct { float world_to_view[16]{}; } camera;
        camera.world_to_view[10] = 1.f;
        struct { float axial_travel{}; } parameters;
''' + plane + '\n' + extract('reblur_dispatch.cpp', 'if (restir && continuous)') + r'''
        return parameters.axial_travel;
    };
    for (uint layer = 0; layer < 4; ++layer) {
        p.camera[2] = -.25f;
        const float expected = is_secondary_plane(layer) ? .5f : .25f;
        if (travel(layer, true, true) != expected || travel(layer, true, false) != 0.f ||
            travel(layer, false, true) != 0.f) return 25;
        p.camera[2] = .25f;
        if (travel(layer, true, true) != expected) return 26;
        p.camera[2] = 0.f;
        p.camera[0] += .5f;
        if (travel(layer, true, true) != 0.f) return 27;
    }
    std::cout << "PASS ReSTIR translation, reset, stop and history overrides\n";
}
'''
    compile_run(program, 'shared-reblur-translation', [reblur / 'scheduler/include'])


def test_shared_reblur_signals():
    source = (INTEGRATOR / 'restir/gi/restir_gi_denoiser.h').read_text(encoding='utf-8-sig')
    gi = (INTEGRATOR / 'restir/gi/restir_gi.cpp').read_text(encoding='utf-8-sig')
    rt = (INTEGRATOR / 'rt.cpp').read_text(encoding='utf-8-sig')
    prefix = (INTEGRATOR / 'restir/gi/restir_gi_prefix_storage.h').read_text(encoding='utf-8-sig')
    constants = next(line for line in prefix.splitlines() if 'constexpr uint PrefixInvalid =' in line)
    codec = prefix[prefix.index('constexpr uint PrefixVertexLimit ='):prefix.index('inline void pt_prefix_aux_init(')]
    compose_params = ''.join(body(rt, 'struct NativeReblurComposeParam'))
    compose = body(rt, 'Kernel compose_native =')[1]
    pack = (INTEGRATOR.parent / 'denoiser/ReBLUR/reblur.cpp').read_text(encoding='utf-8-sig')
    sparse = ''.join(body(pack, '$if(parameters.pack.sparse_secondary'))
    spatial = body(gi, 'void ReSTIRGI::compile_spatial(')[1]
    finish = ''.join(body(spatial, 'auto finish ='))
    # The scalar fixture uses a local parameter struct and a linear pixel ID.
    finish = finish.replace('Var<GIParam>', 'auto').replace('Uint2 &pixel', 'Uint &pixel')
    final = body(spatial, 'if (native_reblur)')[1]
    aux = ''.join(body(prefix, 'struct ReSTIRGIPrefixAux'))
    aux_helpers = '\n'.join(''.join(body(prefix, token)) for token in (
        'inline void pt_prefix_aux_init(', 'inline void pt_prefix_aux_store_controls(',
        'inline Uint pt_prefix_aux_plane(', 'inline Bool pt_prefix_aux_di_reflection(',
    ))
    fill = body(body(gi, 'auto export_receiver =')[1], '$if(bounce != 0u)')[1]
    storage = ''.join(body(source, 'struct NativeReblurStorage'))
    helpers = '\n'.join(''.join(body(source, token)) for token in (
        'inline Float native_reblur_combine_hit(',
        'inline Float4 native_reblur_commit(',
        'inline Float4 native_reblur_merge_direct(',
    ))
    program = r'''
#include <array>
#include <bit>
#include <cmath>
#include <iostream>
#include <stdexcept>
#define $if if
using Float = float;
using Bool = bool;
constexpr unsigned StablePlaneCount = 3;
float select(bool cond, float a, float b) { return cond ? a : b; }
using Uint = unsigned;
using uint = unsigned;
using std::abs;
struct Float3 { float x, y, z; };
struct Float4 { float x, y, z, w; Float3 xyz() const { return {x,y,z}; } };
using float4 = Float4;
Float3 make_float3(float x, float y, float z) { return {x,y,z}; }
Float3 make_float3(float v) { return {v,v,v}; }
using Bool3 = std::array<bool, 3>;
Bool3 operator!=(Float3 a, Float3 b) { return {a.x!=b.x,a.y!=b.y,a.z!=b.z}; }
bool any(Bool3 v) { return v[0] || v[1] || v[2]; }
Float4 make_float4(float v) { return {v,v,v,v}; }
Float4 make_float4(Float3 v, float w) { return {v.x,v.y,v.z,w}; }
Float3 operator+(Float3 a, Float3 b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
Float3 &operator+=(Float3 &a, Float3 b) { return a = a + b; }
Float3 operator*(Float3 a, float b) { return {a.x*b,a.y*b,a.z*b}; }
float dot(Float3 a, Float3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
template<typename T> struct GpuBuffer {
    std::array<T, 4> values{};
    mutable Uint reads{};
    Uint writes{};
    T read(Uint i) const { ++reads; return values.at(i); }
    void write(Uint i, T value) { ++writes; values.at(i) = value; }
    T read_at(Uint i) const { return read(i); }
    void write_at(Uint i, T value) { write(i, value); }
};
// The CPU fixture uses linear indices for both screen fields and prefix views.
namespace restir { template<class T> using ScreenField = GpuBuffer<T>; }
template<class Buffer> Buffer& field2d_view(Buffer& buffer) { return buffer; }
struct alignas(8) uint2 { uint x, y; };
struct uint4 { Uint x, y, z, w; };
using Uint4 = uint4;
uint2 make_uint2(uint x, uint y) { return {x,y}; }
uint4 make_uint4(uint x, uint y, uint z, uint w) { return {x,y,z,w}; }
namespace ocarina {
uint select(bool take, uint yes, uint no) { return take ? yes : no; }
}
uint2 make_uint2(uint v) { return {v, v}; }
template<class T, std::size_t N> struct array {
    T values[N];
    void set(Float3 v) { values[0] = v.x; values[1] = v.y; values[2] = v.z; }
    Float3 as_vec3() const { return {values[0], values[1], values[2]}; }
};
__AUX__;
using ReSTIRGIPrefixAuxVar = ReSTIRGIPrefixAux;
static_assert(sizeof(ReSTIRGIPrefixAux) == 24u);
namespace restir_gi {
__AUX_HELPERS__
__CONSTANTS__
__CODEC__
__STORAGE__;
__HELPERS__
// The routing cases below use only exactly representable half values.
Float4 native_reblur_half(Float4 value) { return value; }
}
void expect(Float4 actual, Float4 expected) {
    auto near = [](float a, float b) { return std::abs(a-b) < 1e-5f; };
    if (!near(actual.x, expected.x) || !near(actual.y, expected.y) ||
        !near(actual.z, expected.z) || !near(actual.w, expected.w))
        throw std::runtime_error("Incorrect lobe radiance or hit distance");
}
template<typename T> using Buffer = GpuBuffer<T>;
Uint dispatch_id() { return 0; }
__COMPOSE_PARAMS__;
void compose_pixel(NativeReblurComposeParam &p) __COMPOSE__
struct Pack { bool sparse_secondary, reuse_invalid_inputs; int clears{}; };
namespace edsl {
void clear_pack_geometry(Pack &pack, uint) { ++pack.clears; }
}
void check_sparse_pack() {
    using namespace restir_gi;
    struct { GpuBuffer<uint2> prepared_headers; } p;
    struct { Pack pack; } parameters;
    const uint i = 0;
    auto skip = [&] {
#define $return() return true
#define make_int2(...) 0u
        __SPARSE__;
#undef make_int2
#undef $return
        return false;
    };
    for (bool enabled : {false, true}) for (bool reuse : {false, true}) {
        for (uint y : {PrefixInvalid, PrefixQueued, 7u}) for (uint z : {PrefixInvalid, PrefixQueued, 9u}) {
            p.prepared_headers.write(i, pack_prefix_header(uint4{5u, y, z, 0u}));
            parameters.pack = {enabled, reuse};
            bool absent = enabled && y == PrefixInvalid && z == PrefixInvalid;
            if (skip() != absent || parameters.pack.clears != int(absent && !reuse))
                throw std::runtime_error("Incorrect sparse REBLUR input reuse");
        }
    }
}
void check_prefix_headers() {
    using namespace restir_gi;
    static_assert(sizeof(uint2) == 8u);
    // The camera root is not a transmission. Only appended lobe 1
    // counts, including paths that subsequently reflected at TIR.
    for (uint depth = 0; depth < PrefixVertexLimit; ++depth) {
        for (uint mask = 0; mask < (1u << depth); ++mask) {
            uint branch = 1u;
            for (uint k = 0; k < depth; ++k)
                branch = (branch << 2u) | ((mask & (1u << k)) ? 1u : 2u);
            for (uint plane = 0; plane < 3u; ++plane)
                if (prefix_has_transmission(branch | (plane << 24u)) != (mask != 0u))
                    throw std::runtime_error("Incorrect glass history routing");
        }
    }
    if (pt_transmissive(0.f, .1f) || pt_transmissive(.5f, 1.f) ||
        !pt_transmissive(1.f, 0.f) || !pt_transmissive(.5f, .3f) || !pt_transmissive(1.f, 1.f))
        throw std::runtime_error("Transmission classification changed");
    PrefixHeaders<GpuBuffer<uint2>> build{};
    const PrefixHeaders guide{build.packed};
    // Exhaust the nine-bit lanes, including both absent states and high branches.
    for (uint i = 0u; i < 512u; ++i) {
        uint branch = i == 511u ? PrefixInvalid : i == 510u ? PrefixQueued : i;
        for (uint w : {0u, 0x3f800001u, 0x80000002u, 0xffffffffu}) {
            for (uint p = 0u; p < 3u; ++p) {
                // Only root 1 with both children absent can omit all later visits.
                // Receiver selection and packed distance do not affect routing.
                uint4 route{p == 0 ? branch : 1u, p == 1 ? branch : PrefixInvalid,
                            p == 2 ? branch : PrefixInvalid, w};
                build.write(p, route);
                if (pt_prefix_camera_only(guide.read(p)) != (p == 0 ? branch == 1u : branch == PrefixInvalid))
                    throw std::runtime_error("Incorrect GI camera-only dispatch");
                for (bool glass : {false, true}) {
                    build.write(p, route, glass);
                    bool flag = !glass;
                    auto header = guide.read(p, &flag);
                    bool root = route.x == 1u && route.y == PrefixInvalid && route.z == PrefixInvalid;
                    if (pt_prefix_camera_only(header) != root || flag != glass)
                        throw std::runtime_error("Glass flag changed GI branch routing");
                }
                uint4 expected{p == 0 ? branch : 1u, p == 1 ? branch : 0x155u,
                               p == 2 ? branch : 0x1aau, w};
                const bool glass = p != 0u;
                build.write(p, expected, glass);
                const auto raw = build.packed.values[p];
                if (((raw.x >> (p * 9u)) & 511u) != i || raw.y != w)
                    throw std::runtime_error("Incorrect packed branch lane or distance bits");
                bool flag = !glass;
                const auto actual = guide.read(p, &flag);
                if (flag != glass) throw std::runtime_error("Incorrect packed transmission flag");
                if (actual.x != expected.x || actual.y != expected.y || actual.z != expected.z || actual.w != w)
                    throw std::runtime_error("Prefix branch, sentinel or raw w changed");
            }
        }
    }
}
void check_composition() {
    NativeReblurComposeParam p;
    p.bypass.write(0, {1,1,1,0});
    p.diffuse0.write(0, {2,0,0,0}); p.specular0.write(0, {4,0,0,0});
    p.diffuse1.write(0, {0,8,0,0}); p.specular1.write(0, {0,16,0,0});
    p.diffuse2.write(0, {0,0,32,0}); p.specular2.write(0, {0,0,64,0});
    p.direct_diffuse.write(0, {1,0,0,0}); p.direct_specular.write(0, {0,1,0,0});
    // Invalid and queued slots can still contain radiance from an earlier frame.
    for (auto absent : {restir_gi::PrefixInvalid, restir_gi::PrefixQueued}) {
        for (Uint mask = 0; mask < 4; ++mask) {
            p.headers.write(0, restir_gi::pack_prefix_header(
                uint4{5u, (mask & 1u) ? 7u : absent, (mask & 2u) ? 9u : absent, 0u}));
            for (uint split : {0u, 1u}) {
                p.split = split;
                compose_pixel(p);
                expect(p.output.read(0), {7.f + split, ((mask & 1u) ? 25.f : 1.f) + split,
                                          (mask & 2u) ? 97.f : 1.f, 1});
            }
        }
    }
}
void check_aux() {
    using namespace restir_gi;
    GpuBuffer<ReSTIRGIPrefixAux> restir_gi_prefix_aux_;
    const Uint index = 0;
    struct Spectrum { Float3 linear_srgb(Float3 v, Uint) { return v; } } rgb;
    auto spectrum = [&] { return &rgb; };
    auto sampled_wavelengths = [] { return 0u; };
    const Float3 throughput{std::bit_cast<float>(0x3f800001u), -0.f, std::bit_cast<float>(1u)};
    Float3 fresh_scale{};
    ReSTIRGIPrefixAux source;
    source.packed_motion = {~0u, ~0u};
    source.di_throughput = ~0u;
    source.prefix_throughput.set(throughput);
    pt_prefix_aux_init(source);
    pt_prefix_aux_store_controls(source, 3u, false);
    const Float3 unit = source.prefix_throughput.as_vec3();
    if (source.packed_motion.x || source.packed_motion.y != (3u << 16u) || source.di_throughput ||
        unit.x != 1.f || unit.y != 1.f || unit.z != 1.f)
        throw std::runtime_error("Uninitialized miss or receiver without motion");
    for (uint plane = 0; plane < 4; ++plane) for (bool di : {false, true}) {
        for (uint depth = 0; depth < 65536u; ++depth) {
            source.packed_motion = {0x80003c01u, 0xffff0000u | depth};
            source.di_throughput = 0xabcde123u;
            pt_prefix_aux_store_controls(source, plane, di);
            restir_gi_prefix_aux_.write(index, source);
            __FILL__
            const auto result = restir_gi_prefix_aux_.read(index);
            const auto beta = result.prefix_throughput.as_vec3();
            if (pt_prefix_aux_plane(result) != plane || pt_prefix_aux_di_reflection(result) != di ||
                result.packed_motion.x != 0x80003c01u || (result.packed_motion.y & 0xffffu) != depth ||
                result.di_throughput != 0xabcde123u || std::bit_cast<uint>(beta.x) != 0x3f800001u ||
                std::bit_cast<uint>(beta.y) != 0x80000000u || std::bit_cast<uint>(beta.z) != 1u)
                throw std::runtime_error("Fill changed prefix controls, motion or throughput bits");
        }
    }
}
void check_final(Uint dominant, Bool shaded, Bool shared, Float gi_factor = 2.f, Float4 bypass = {2,4,6,0}, bool split = false) {
    const Uint index = 0;
    struct { Uint denoiser_di_active; float denoiser_di_factor, denoiser_gi_factor; } param{shared, .5f, gi_factor};
    auto prefix_aux = [&](Uint) {
        ReSTIRGIPrefixAux aux;
        restir_gi::pt_prefix_aux_store_controls(aux, dominant, true);
        return aux;
    };
    GpuBuffer<Float4> diffuse, specular, restir_gi_prefix_stable_;
    auto native_reblur_storage = [&] { return restir_gi::NativeReblurStorage{&diffuse, &specular, nullptr, 1}; };
    struct DirectSignals { Float4 diffuse, specular, bypass; };
    const Uint frame = 5, pixel = 13;
    Uint calls = 0;
    auto shade_direct = [&](Uint f, Uint p, Uint i) {
        if (f != frame || p != pixel || i != index || ++calls != 1) throw std::runtime_error("DI pixel");
        return DirectSignals{{4,0,0,4}, {0,12,0,8}, bypass};
    };
    const Float4 stable{1,2,3,0};
    restir_gi_prefix_stable_.values[index] = stable;
    Float3 diffuse_result{shaded ? 1.f : 0.f,0,0}, specular_result{0,shaded ? 3.f : 0.f,0};
    Float hit_distance = 2.f;
    constexpr bool preserve_support = false;
    __FINISH__;
    __FINAL__
    if (calls != 1) throw std::runtime_error("missing DI shading or bypass");
    for (Uint plane = 0; plane < 3; ++plane) {
        Float4 d{}, s{};
        if (plane == dominant && shared && split) {
            if (shaded) {
                d = {gi_factor,0,0,2};
                s = {0,3.f*gi_factor,0,2};
            }
        } else if (plane == dominant && shared) {
            d = shaded ? Float4{4,0,0,3} : Float4{2,0,0,4};
            s = shaded ? Float4{0,12,0,5} : Float4{0,6,0,8};
        } else if (plane == dominant && shaded) {
            d = {1,0,0,2};
            s = {0,3,0,2};
        }
        expect(diffuse.read(plane), d);
        expect(specular.read(plane), s);
    }
    if (split) {
        const bool active = shared && dominant < StablePlaneCount;
        expect(diffuse.read(3), active ? Float4{2,0,0,4} : Float4{});
        expect(specular.read(3), active ? Float4{0,6,0,8} : Float4{});
    }
    const Uint accesses = shared && (gi_factor != 1.f || bypass.x || bypass.y || bypass.z);
    if (restir_gi_prefix_stable_.reads != accesses || restir_gi_prefix_stable_.writes != accesses)
        throw std::runtime_error("Unexpected stable emission buffer access");
    expect(restir_gi_prefix_stable_.values[index],
           shared ? make_float4(stable.xyz() * gi_factor + bypass.xyz() * .5f, 0.f) : stable);
}
int main() {
    using restir_gi::native_reblur_merge_direct;
    check_prefix_headers();
    check_sparse_pack();
    check_composition();
    check_aux();
    const Float4 gi{2,2,2,10}, di{6,6,6,3};
    // The weighted radiances are 4 and 3. Distances must not be scaled by the user factors.
    expect(native_reblur_merge_direct(gi, di, .5f, 2.f), {7,7,7,7});
    expect(native_reblur_merge_direct(gi, di, 0.f, 2.f), {4,4,4,10});
    expect(native_reblur_merge_direct(gi, di, .5f, 0.f), {3,3,3,3});
    expect(native_reblur_merge_direct(gi, {0,0,0,99}, 1.f, 1.f), gi);
    expect(native_reblur_merge_direct({}, di, 1.f, 1.f), di);
    // Different colors distinguish luminance weighting from an arithmetic mean.
    expect(native_reblur_merge_direct({1,0,0,10}, {0,1,0,3}, 1.f, 1.f),
           {1,1,0,(.2126f*10+.7152f*3)/(.2126f+.7152f)});
    for (Uint plane : {0u, 1u, 2u, 3u, 0xffffffffu}) {
        check_final(plane, true, true);
        check_final(plane, false, true); // no eligible GI reservoir, DI can still shade the receiver
        check_final(plane, true, false);
        for (bool shaded : {true, false}) for (bool active : {true, false})
            check_final(plane, shaded, active, 2.f, {2,4,6,0}, true);
    }
    check_final(0u, false, true, 1.f, {});
    check_final(0u, false, true, .5f, {});
    check_final(3u, false, true, 1.f, {2,0,0,0});
    check_final(3u, false, true, 1.f, {0,-2,0,0});
    check_final(3u, false, true, 1.f, {0,0,1e-30f,0});
    std::cout << "PASS shared ReBLUR plane selection, lobe factors, hit distance and bypass\n";
}
'''
    compile_run(program.replace('__HELPERS__', helpers).replace('__STORAGE__', storage)
                .replace('__AUX__', aux).replace('__AUX_HELPERS__', aux_helpers).replace('__FILL__', fill)
                .replace('__FINISH__', finish).replace('__FINAL__', final)
                .replace('__CONSTANTS__', constants).replace('__CODEC__', codec)
                .replace('__SPARSE__', sparse)
                .replace('__COMPOSE_PARAMS__', compose_params).replace('__COMPOSE__', compose),
                'shared-reblur-signals')


if __name__ == '__main__':
    try:
        test_shared_raw_radiance_policy()
        test_reblur_guide_scratch_preserves_current_receivers()
        test_direct_pack_lifetime()
        test_shared_reblur_settings()
        test_split_reblur_defaults_and_overrides()
        test_shared_reblur_signals()
    except SkipTest as reason:
        print(reason)
        raise SystemExit(77)
