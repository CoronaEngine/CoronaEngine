"""Execute the shared PT segment-selection code with a cached GI camera hit."""
from _restir_cpu import ROOT, compile_run


def test_gi_reuses_only_the_physical_camera_segment():
    source = (ROOT / 'src/vision/base/integral/integrator.cpp').read_text(encoding='utf-8-sig')
    init_start = source.index('optional<Bool> camera_hit_pending;')
    init_end = source.index('auto mis_bsdf =', init_start)
    query_start = source.index('auto trace_segment =', init_end)
    query_end = source.index('if (hc.path_capture && hc.path_capture->on_signal', query_start)
    fill = (ROOT / 'src/vision/render_core/integrator/restir/gi/restir_gi.cpp').read_text(encoding='utf-8-sig')
    fill = fill[fill.index('PTPathCapture capture;'):]
    assert 'capture.reuse_camera_hit = true;' in fill[:fill.index('integrator()->Li(')]
    link = fill[:fill.index('integrator()->Li(')]
    assert 'frame_buffer().rays().read(index)->to_ray_state()' in link
    assert 'cur_visibility_buffer_var(frame_index).read(index)' in link
    assert 'context.hit = &camera_hit' in link
    assert 'context.complete_terminal_direct = true;' in link
    program = r'''
#include <cassert>
#include <iostream>
#include <optional>
using std::optional;
using Bool = bool;
#define $if if
#define $else else

struct Capture { bool reuse_camera_hit; };
struct Counters { struct { unsigned x{}; } trace; };
struct Context { Capture* path_capture; Counters* work_counters; int medium_events{}; int *hit{}; };
struct RayState { int ray; };
struct Geometry {
    int closest{}, media{};
    int trace_closest(int ray) { ++closest; return 100 + ray; }
    int trace_transport(int, int, int, RayState rs, int&, int&, int) { ++media; return 200 + rs.ray; }
};
struct FrameBuffer {
    int frame{}, pixel{}, hit{}, reads{};
    FrameBuffer& cur_visibility_buffer_var(int f) { assert(frame == f); return *this; }
    int read(int p) { assert(pixel == p); ++reads; return hit; }
};
struct RenderEnv { int frame; int frame_index() const { return frame; } };

void check_path(Capture* capture, bool use_media, int stored_hit, bool terminal_first, int frame) {
    Counters counts{};
    Context hc{capture, &counts};
    Geometry geometry;
    RenderEnv render_env{frame};
    FrameBuffer fb{frame, 37, stored_hit};
    auto frame_buffer = [&]() -> FrameBuffer& { return fb; };
    int camera_hit = 0;
    if (capture && capture->reuse_camera_hit && !use_media) {
        camera_hit = frame_buffer().cur_visibility_buffer_var(render_env.frame_index()).read(37);
        hc.hit = &camera_hit;
    }
    auto scene = [] { return 0; };
    RayState rs{};
    int hit{}, sampler{}, swl{}, it{}, throughput{};
    __PENDING_STATE__
    auto segment = [&](int ray, unsigned bounces, bool inner) {
        rs.ray = ray;
        __SELECT_OR_TRACE__
        return hit;
    };
    const bool reuse = capture && capture->reuse_camera_hit && !use_media;
    const int traced = use_media ? 200 : 100;
    int queries = 0;
    if (terminal_first) {
        // Even with a pending hit, the direct-light supplement traces its own ray.
        assert(segment(9, 0, false) == traced + 9);
        ++queries;
    }
    assert(segment(1, 0, true) == (reuse ? stored_hit : traced + 1));
    queries += !reuse;
    if (stored_hit >= 0) {
        // A material-free boundary restarts bounce zero with a new origin.
        assert(segment(2, 0, true) == traced + 2);
        assert(segment(3, 1, true) == traced + 3);
        assert(segment(4, 2, false) == traced + 4);
        queries += 3;
    }
    assert(fb.reads == int(reuse));
    assert(geometry.closest == (use_media ? 0 : queries));
    assert(geometry.media == (use_media ? queries : 0));
    assert(counts.trace.x == unsigned(queries));
}
int main() {
    Capture enabled{true}, disabled{false};
    for (int frame : {0, 1, 8, 191}) {
        check_path(&enabled, false, -1, false, frame);
        check_path(&enabled, false, 70, false, frame);
        check_path(&enabled, false, 70, true, frame);
        check_path(&enabled, true, 70, false, frame);
        check_path(&disabled, false, 70, false, frame);
        check_path(nullptr, false, 70, true, frame);
    }
    std::cout << "PASS GI first query, miss, boundary restart, secondary/terminal rays, PT and media\n";
}
'''
    compile_run(program.replace('__PENDING_STATE__', source[init_start:init_end])
                .replace('__SELECT_OR_TRACE__', source[query_start:query_end]), 'gi-camera-hit')


def test_gi_finishes_only_the_last_surviving_scatter():
    source = (ROOT / 'src/vision/base/integral/integrator.cpp').read_text(encoding='utf-8-sig')
    start = source.index('uint compiled_lobes =')
    end = source.index('Env::instance().set("bounces"', start)
    tail = source.index('if (!fuse_terminal) {', end)
    finish = source.index('if (hc.Ld_specular)', tail)
    program = r'''
#include <cassert>
#include <iostream>
using Uint = unsigned;
using Int = int;
#define $if if
#define $for for
#define $break break
enum class MISMode { EBoth, LightOnly };
using uint = unsigned;
struct Material { virtual ~Material() = default; };
namespace gi_principled {
struct ReceiverLayers : Material {
    uint lobes;
    explicit ReceiverLayers(uint n) : lobes(n) {}
    uint compiled_lobe_count() const { return lobes; }
};
}
struct Scene {
    uint lobes;
    Scene materials() const { return *this; }
    template<class Fn> void for_each_representative(Fn f) const {
        gi_principled::ReceiverLayers a{2}, b{lobes - 2};
        f(&a);
        f(&b);
    }
};
void check(Uint max_depth, Uint stop, bool enabled, MISMode mis_mode_, Uint lobes) {
    auto scene = [=] { return Scene{lobes}; };
    bool continuation_ready = false, only_direct = false;
    Uint continuation_depth = 0;
    struct { bool complete_terminal_direct, lobe_hitdist = false; } hc{enabled};
    auto select = [](bool cond, Uint a, Uint b) { return cond ? a : b; };
    Uint queries = 0, scatters = 0;
    auto mis_bsdf = [&](Uint depth, bool inner) {
        assert(depth == queries);
        assert(inner || depth == max_depth);
        ++queries;
    };
    __LOOP__
        ++scatters;
        if (scatters == stop) break; // e.g. Russian roulette on the last scatter
    __TAIL__
    assert(fuse_terminal == (enabled && mis_mode_ == MISMode::EBoth && lobes >= 9));
    bool terminal = enabled && mis_mode_ == MISMode::EBoth && max_depth > 0 && stop > max_depth;
    assert(scatters == (stop < max_depth ? stop : max_depth));
    assert(queries == scatters + terminal);
}
int main() {
    for (Uint depth = 0; depth <= 128; ++depth) {
        for (Uint stop = 1; stop <= depth + 1; ++stop) {
            for (Uint lobes : {7u, 8u, 9u, 12u}) {
                check(depth, stop, true, MISMode::EBoth, lobes);
                check(depth, stop, false, MISMode::EBoth, lobes);
                check(depth, stop, true, MISMode::LightOnly, lobes);
            }
        }
    }
    std::cout << "PASS terminal GI visibility only after the last surviving MIS scatter\n";
}
'''
    compile_run(program.replace('__LOOP__', source[start:end])
                .replace('__TAIL__', source[tail:finish]), 'gi-terminal')
