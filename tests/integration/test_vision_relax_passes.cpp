#include "relax_test_fixture.h"
#include "render_core/denoiser/ReLAX/utils.h"
#include <iostream>
#include <limits>

static void check_packed_layers(relax_test::Fixture &shared);

void check_relax_layers(ocarina::Device &device, ocarina::Stream &stream) {
    using namespace relax_test;
    Fixture f(device, stream, make_uint2(8u), 3u);
    const size_t scratch_bytes = f.n * (sizeof(vision::relax::Guide) + sizeof(vision::relax::TemporalData) + 6u * sizeof(float4));
    const size_t layer_bytes = f.n * (sizeof(vision::relax::GeometryHistory) + sizeof(vision::relax::PersistentHistory));
    expect(f.filter.allocated_bytes() == scratch_bytes + 3u * layer_bytes,
           "RELAX allocation accounting must include each owned buffer exactly once");
    f.filter.settings.diffuse_prepass = f.filter.settings.specular_prepass = 0.f;
    f.filter.settings.history_fix_frames = 0.f;
    auto select_layer = [&](uint identity, float value) {
        for (auto &g : f.guides) g.identity = make_uint4(identity, 2u, identity + 10u, 1u);
        for (auto &d : f.d) d = make_float4(value, 0.f, 0.f, 2.f);
        for (auto &s : f.s) s = make_float4(0.f, value, 0.f, 2.f);
    };
    auto stored = [&](uint layer) {
        std::vector<vision::relax::PersistentHistory> h(f.n);
        stream << f.filter.persistent_history(layer).download(h.data()) << synchronize() << commit();
        return h.front();
    };
    for (uint frame = 0; frame < 6u; ++frame) for (uint layer = 0; layer < 3u; ++layer) {
        select_layer(layer + 1u, float(1u << layer)); f.run(frame, layer);
        auto h = stored(layer);
        expect(std::abs(h.diffuse.x - float(1u << layer)) < 1e-4f && std::abs(h.length_hit.x - float(frame + 1u)) < 1e-4f,
               "each RELAX layer must retain independent color and history age");
    }
    select_layer(2u, 2.f); f.run(6u, 0u);
    expect(stored(0u).length_hit.x == 1.f, "exchanging layer slots must reject the previous branch");
    select_layer(1u, 1.f); f.run(6u, 1u);
    expect(stored(1u).length_hit.x == 1.f, "layer-slot exchange must reject both previous owners");
    for (auto &g : f.guides) g.identity.w = 0u;
    f.run(6u, 2u); f.run(7u, 2u);
    expect(f.got_d[0].x == 0.f && stored(2u).length_hit.x == 0.f, "empty layers must clear output and age");
    select_layer(3u, 4.f); f.run(8u, 2u);
    expect(stored(2u).length_hit.x == 1.f, "reappearing layers must begin a fresh history");
    f.run(9u, 2u); expect(stored(2u).length_hit.x == 2.f, "consecutive frames must reuse history");
    f.run(9u, 2u); expect(stored(2u).length_hit.x == 1.f, "repeated frame indices must not reuse history");
    f.run(12u, 2u); expect(stored(2u).length_hit.x == 1.f, "skipped frames must reject history");
    f.filter.reset(); f.run(13u, 2u);
    expect(stored(2u).length_hit.x == 1.f, "explicit invalidation must reject history");
    f.filter.prepare(device, f.size, 1u); f.filter.prepare(device, f.size, 3u); f.run(14u, 2u);
    expect(stored(2u).length_hit.x == 1.f, "turning layers off and on must discard retired histories");
    uint passes = 0u; f.param.frame = 15u;
    auto remaining = f.filter.dispatch(f.param, 2u, [&](CommandBatch commands, string_view) {
        ++passes; stream << commands << synchronize() << commit();
    });
    stream << f.output_d.download(f.got_d.data()) << synchronize() << commit();
    expect(remaining.empty() && passes == 10u && std::abs(f.got_d[0].x - 4.f) < 1e-4f,
           "synchronized profiling must execute the identical RELAX pass graph");
    // Exercise a partial 8x4 tile, an occupied miss and an absent branch.
    // The shared path stores motion in the factor w components. The old
    // motion column instead holds tile occupancy, which is nonzero here.
    Fixture shared(device, stream, make_uint2(13u, 7u));
    shared.filter.prepare(device, shared.size, 3u, true);
    shared.filter.settings.atrous_iterations = 2u;
    shared.filter.settings.diffuse_prepass = shared.filter.settings.specular_prepass = 0.f;
    shared.param.shared_planes = shared.param.compose = 1u;
    shared.param.base_radiance = shared.output_s.descriptor();
    shared.param.composite = shared.output_d.descriptor();
    for (auto &g : shared.guides) {
        g.diffuse_factor.w = g.specular_factor.w = 0.f;
        g.motion = make_float2(1.f, 0.f);
    }
    std::vector<float4> base(shared.n, make_float4(2.f));
    stream << shared.output_s.upload(base.data()) << shared.output_d.upload(base.data()) << commit();
    shared.guides[0].position = make_float4(0.f);
    shared.guides[1].position = make_float4(1.f, 0.f, 0.f, 0.f);
    shared.run(0u, 1u);
    expect(shared.got_d.front().x == 2.f && std::abs(shared.got_d[1].x - 3.2f) < 1e-4f &&
           std::abs(shared.got_d.back().x - 3.2f) < 1e-4f, "shared RELAX must compose sky and filtered lobes exactly once");
    const auto previous = shared.guides;
    for (auto &g : shared.guides) {
        g.position = make_float4(0.f);
        g.motion = make_float2(0.f); // Empty occupancy map, including the partial tile.
    }
    shared.run(1u, 1u);
    shared.guides = previous;
    for (auto &d : shared.d) d.x = 4.f;
    shared.filter.settings.anti_firefly = 1u;
    shared.run(2u, 1u);
    expect(std::abs(shared.got_d.back().x - 7.f) < 1e-3f,
           "an empty shared plane must invalidate its old packed history");

    // An unrotated split footprint reaches 2 * 1.5 pixels on this row.
    // A moving split residual may gather its peer, but not an unrelated surface.
    shared.filter.settings.history_fix_frames = 0.f;
    shared.filter.settings.anti_firefly = 0u;
    shared.filter.settings.antilag_reset = 0.f;
    constexpr uint center = 3u * 13u + 5u, peer = center + 3u;
    for (auto &g : shared.guides) g.position = make_float4(0.f);
    for (uint i : {center, peer}) {
        shared.guides[i] = previous[i];
        shared.guides[i].diffuse_factor.w = 2.f;
        shared.guides[i].identity.w |= vision::relax::SplitResidual;
    }
    shared.d[center].x = 0.f;
    shared.d[peer].x = 8.f;
    shared.run(0u);
    expect(std::abs(shared.got_d[center].x - 7.f) < 1e-3f, "split residual must average compatible samples");
    shared.guides[peer].identity.x++;
    shared.run(0u);
    expect(std::abs(shared.got_d[center].x - 3.f) < 1e-3f, "split residual must reject a different instance");

    // At the prefix limit the 3x3 footprint reaches one pixel. Inspect
    // the clamped slow signal before spatial mixing with its adjacent peer.
    auto slow_center = [&] {
        shared.run(0u);
        stream << shared.filter.packed_diffuse().download(shared.got_d.data()) << synchronize() << commit();
        return shared.got_d[center].x;
    };
    shared.guides[peer].position = make_float4(0.f);
    shared.guides[center].identity.w = 1u | vision::relax::TruncatedSuffix;
    shared.guides[center + 1u] = shared.guides[center];
    shared.d[center + 1u].x = 8.f;
    expect(std::abs(slow_center() - 4.f) < 1e-3f, "truncated suffix must gather a compatible peer");
    shared.guides[center + 1u].identity.w = 1u | vision::relax::SplitResidual;
    expect(std::abs(slow_center() - 0.f) < 1e-3f, "primary and truncated residuals must stay separate");

    shared.guides = previous;
    check_packed_layers(shared);
    std::cout << "PASS: RELAX layer isolation, slot exchange, disappearance and frame invalidation\n";
}

void check_relax_spatial(ocarina::Device &device, ocarina::Stream &stream) {
    using namespace relax_test;
    Fixture shared(device, stream, make_uint2(1920u, 1080u));
    shared.param.shared_planes = 1u;
    shared.filter.prepare(device, shared.size, 3u, true);
    check_packed_layers(shared);

    // Check the wire format independently of the filtering result. In particular
    // -0 has a nonzero bit pattern, unlike the +0 sentinel for an occupied miss.
    Kernel check = [](BufferVar<uint4> result) {
        $if(dispatch_id() != 0u) { $return(); };
        using Codec = FieldCodec<vision::relax::Spatial>;
        vision::relax::SpatialVar input;
        input.normal_roughness = make_float4(0.f, 0.f, -1.f, 1.f);
        input.depth = as<float>(Uint{0x80000000u});
        Uint2 bits = Codec::encode(input);
        auto sample = Codec::decode(bits);
        auto sky = Codec::decode(make_uint2(1u, 0u));
        auto empty = Codec::decode(make_uint2(0u));
        result.write(0u, make_uint4(bits.x, as<uint>(sample.depth), as<uint>(sample.normal_roughness.w),
                                    cast<uint>(sample->has_depth() && sky->missing() &&
                                               all(Codec::encode(sky) == make_uint2(1u, 0u)) &&
                                               all(Codec::encode(empty) == make_uint2(0u)))));
    };
    auto verify = device.compile(check, "RELAX-test-spatial-codec");
    auto output = device.create_buffer<uint4>(1u, "RELAX spatial codec bits");
    uint4 bits{};
    stream << verify(output.descriptor()).dispatch(shared.size) << output.download(&bits) << synchronize() << commit();
    expect(bits.x == (512u | (512u << 10u) | (1023u << 20u)) && bits.y == 0x80000000u &&
           bits.z == std::bit_cast<uint>(1.f) && bits.w == 1u, "spatial codec must preserve the packed guide format");
}

static void check_packed_layers(relax_test::Fixture &shared) {
    using namespace relax_test;
    auto &device = shared.device;
    auto &stream = shared.stream;
    const auto &previous = shared.guides;
    shared.filter.settings.atrous_iterations = 2u;
    shared.filter.settings.diffuse_prepass = shared.filter.settings.specular_prepass = 0.f;
    shared.filter.settings.anti_firefly = 0u;
    shared.filter.settings.history_fix_frames = shared.filter.settings.antilag_reset = 0.f;
    const size_t before = shared.filter.allocated_bytes();
    shared.filter.prepare(device, shared.size, 3u, true, true);
    const size_t packed_geometry = sizeof(float4) + sizeof(uint) + sizeof(uint2);
    const size_t saved = 4u * shared.n * (sizeof(float4) + sizeof(vision::relax::GeometryHistory) - packed_geometry);
    expect(shared.filter.allocated_bytes() + saved == before, "compact scratch and spatial memory");
    expect(shared.filter.spatial_storage().pixel_storage() == PixelStorage::UINT2, "integer spatial format");
    shared.filter.reset();
    shared.filter.settings.antilag_acceleration = 0.f;
    shared.filter.settings.diffuse_fast_history = shared.filter.settings.diffuse_history;
    shared.param.compose = 0u;
    Kernel pack = [](BufferVar<float4> geometry, BufferVar<float4> identity, Texture2DVar spatial) {
        Uint i = dispatch_id(), n = dispatch_dim().x * dispatch_dim().y;
        Uint4 id = as<uint4>(geometry.read(n + i));
        Float4 nr = geometry.read(i);
        Uint4 a = vision::relax::write_spatial(spatial, id, make_float4(nr.xyz(), 1.f), nr.w);
        identity.write(i, select(geometry.read(i).w > 0.f, as<float4>(a), make_float4(0.f)));
    };
    auto encode = device.compile(pack, "RELAX-test-compact-geometry");
    std::vector<float4> geometry(2u * shared.n);
    // Diffuse = (1, 2, 3), specular = (4, 5, 6), motion = (0, 0).
    std::vector<uint> factors(4u * shared.n);
    for (uint i = 0; i < shared.n; ++i) {
        factors[i] = 0x40003c00u;
        factors[shared.n + i] = 0x44004200u;
        factors[2u * shared.n + i] = 0x46004500u;
    }
    std::vector<half4> signal(shared.n);
    uint branch = 3u;
    auto run_packed = [&](uint frame, uint layer, float value, bool present = true) {
        for (uint i = 0; i < shared.n; ++i) {
            geometry[i] = previous[i].normal_roughness;
            geometry[i].w = present ? previous[i].position.w : 0.f;
            auto id = previous[i].identity;
            id.z = branch;
            geometry[shared.n + i] = std::bit_cast<float4>(id);
            shared.guide_columns[5u * shared.n + i] = make_float4(present ? 1.f : 0.f);
            signal[i] = make_half4(value, value, value, 1.f);
        }
        auto guide = shared.filter.guide_storage();
        stream << guide.view(0u, geometry.size()).upload(geometry.data())
               << encode(guide, shared.filter.geometry_storage(), shared.filter.spatial_storage()).dispatch(shared.size)
               << guide.upload(shared.guide_columns.data())
               << guide.view(3u * shared.n, shared.n).view_as<uint>().upload(factors.data())
               << shared.filter.prepass_diffuse().view_as<half4>().view(0u, shared.n).upload(signal.data())
               << shared.filter.prepass_specular().view_as<half4>().view(0u, shared.n).upload(signal.data());
        shared.param.frame = frame;
        stream << shared.filter.dispatch(shared.param, layer)
               << shared.output_d.download(shared.got_d.data()) << shared.output_s.download(shared.got_s.data())
               << synchronize() << commit();
        return shared.got_d.back().x;
    };
    expect(std::abs(run_packed(0u, 0u, 1.f) - 1.f) < .002f, "packed partial tile lost its last pixel");
    for (uint c = 0u; c < 3u; ++c) {
        expect(std::abs(shared.got_d.back()[c] - float(c + 1)) < .002f &&
               std::abs(shared.got_s.back()[c] - float(c + 4)) < .002f, "compact RGB factors must survive remodulation");
    }
    run_packed(0u, 1u, 8.f);
    expect(std::abs(run_packed(1u, 0u, 3.f) - 2.f) < .002f, "packed layers must preserve independent history");
    branch |= 256u;
    expect(std::abs(run_packed(2u, 0u, 9.f) - 9.f) < .002f, "compact history must compare all nine branch bits");
    run_packed(3u, 0u, 0.f, false);
    expect(std::abs(run_packed(4u, 0u, 5.f) - 5.f) < .002f, "missing geometry must reject old packed history");

    shared.filter.settings.atrous_iterations = 5u;
    shared.filter.settings.anti_firefly = 1u;
    shared.filter.reset();
    expect(std::abs(run_packed(0u, 0u, 7.f) - 7.f) < .002f, "five steps must preserve the final partial tile");
    expect(std::abs(run_packed(1u, 0u, 3.f) - 5.f) < .002f, "anti-firefly must publish independent slow history");

    shared.filter.settings.diffuse_prepass = 1.f;
    shared.filter.prepare(device, shared.size, 3u, true, true);
    expect(!shared.filter.compact() && shared.filter.allocated_bytes() == before,
           "enabling prepass must restore independent scratch");
    shared.filter.settings.diffuse_prepass = 0.f;
    shared.filter.prepare(device, shared.size, 3u, true, true);
    expect(std::abs(run_packed(2u, 0u, 9.f) - 9.f) < .002f, "storage changes must discard incompatible history");
}

void check_relax_atrous(ocarina::Device &device, ocarina::Stream &stream) {
    using namespace relax_test;
    for (auto size : {make_uint2(1u), make_uint2(127u, 73u)}) {
        Fixture constant(device, stream, size);
        for (auto &g : constant.guides) {
            g.diffuse_factor = make_float4(.25f, .5f, 2.f, 0.f);
            g.specular_factor = make_float4(.1f, .01f, 4.f, 0.f);
        }
        constant.filter.settings.diffuse_prepass = constant.filter.settings.specular_prepass = 0.f;
        for (uint iterations : {2u, 5u, 8u}) {
            constant.filter.settings.atrous_iterations = iterations;
            constant.filter.reset(); constant.run(iterations);
            for (uint i = 0; i < constant.n; ++i) {
                expect(std::abs(constant.got_d[i].x - .2f) < 1e-4f && std::abs(constant.got_s[i].z - .1f) < 1e-4f,
                       "every Atrous iteration count must preserve a constant signal and partial tiles");
                expect(constant.got_d[i].w >= 0.f && constant.got_d[i].w < 1e-4f,
                       "Atrous must convert the constant signal's second moment to zero variance");
            }
        }
    }
    Fixture impulse(device, stream, make_uint2(32u));
    auto &settings = impulse.filter.settings;
    settings.diffuse_prepass = settings.specular_prepass = 0.f;
    settings.history_fix_frames = 0.f; settings.diffuse_fast_history = settings.diffuse_history;
    settings.antilag_acceleration = settings.antilag_reset = 0.f;
    for (auto &d : impulse.d) d = make_float4(0.f, 0.f, 0.f, 7.f);
    impulse.d[528] = make_float4(.2f, .2f, .2f, 7.f);
    std::vector<vision::relax::PersistentHistory> stored(impulse.n);
    float two_pass = 0.f;
    for (uint iterations : {2u, 5u, 8u}) {
        settings.atrous_iterations = iterations;
        impulse.filter.reset(); impulse.run(iterations);
        stream << impulse.filter.persistent_history().download(stored.data()) << synchronize() << commit();
        std::cout << "Atrous " << iterations << ": history=" << stored[528].diffuse.x << ',' << stored[528].diffuse.w
                  << ", output=" << impulse.got_d[528].x << ',' << impulse.got_d[528].w << '\n';
        expect(std::abs(stored[528].diffuse.x - .2f) < 1e-5f && std::abs(stored[528].diffuse.w - .04f) < 1e-5f,
               "spatially filtered output must not feed back into slow illumination or moment history");
        for (auto c : impulse.got_d) expect(std::isfinite(c.x) && std::isfinite(c.w) && c.w >= 0.f,
                                         "Atrous RGB and propagated variance must remain finite");
        if (iterations == 2u) {
            two_pass = impulse.got_d[528].x;
            expect(std::abs(two_pass - .008f) < 1e-5f,
                   "short-history spatial estimation must average the 5x5 impulse before step-two filtering");
            expect(std::abs(impulse.got_d[528].w - .000378558618439f) < 1e-7f,
                   "Atrous variance must propagate with squared normalized filter weights");
        } else expect(impulse.got_d[528].x < two_pass - 1e-4f, "larger Atrous steps must execute additional spatial reuse");
    }
    std::cout << "PASS: RELAX 2/5/8 Atrous iterations, variance propagation and independent display output\n";
}

void check_relax_history(ocarina::Device &device, ocarina::Stream &stream) {
    using namespace relax_test;
    Fixture fix(device, stream, make_uint2(32u));
    fix.filter.settings.diffuse_prepass = fix.filter.settings.specular_prepass = 0.f;
    fix.filter.settings.antilag_reset = 0.f;
    for (auto &d : fix.d) d = make_float4(0.f, 0.f, 0.f, 7.f);
    fix.d[528] = make_float4(100.f, 0.f, 0.f, 7.f);
    fix.run(0u);
    std::vector<vision::relax::PersistentHistory> stored(fix.n);
    stream << fix.filter.persistent_history().download(stored.data()) << synchronize() << commit();
    expect(std::abs(stored[528].diffuse.x - 4.f) < 1e-4f,
           "short-history repair must use 25 compatible taps at the reference stride");

    Fixture light(device, stream, make_uint2(32u));
    light.filter.settings.diffuse_prepass = light.filter.settings.specular_prepass = 0.f;
    for (auto &d : light.d) d = make_float4(1.f, 1.f, 1.f, 7.f);
    for (uint frame = 0; frame < 32; ++frame) light.run(frame);
    for (auto &d : light.d) d = make_float4(5.f, 5.f, 5.f, 7.f);
    light.run(32u);
    stream << light.filter.persistent_history().download(stored.data()) << synchronize() << commit();
    // Slow=35/31, fast=11/7, acceleration=288/217, reset=12/31.
    // The independently reduced reference result is 24971/6727.
    expect(std::abs(stored[528].diffuse.x - 3.71205589416f) < 1e-4f,
           "clamping and antilag must accelerate the reference uniform lighting transition");
    for (uint frame = 33; frame < 65; ++frame) light.run(frame);
    for (auto &d : light.d) d = make_float4(0.f, 0.f, 0.f, 7.f);
    light.run(65u);
    stream << light.filter.persistent_history().download(stored.data()) << synchronize() << commit();
    expect(stored[528].diffuse.x < 3.f && std::isfinite(stored[528].diffuse.w),
           "turning a light off must rapidly remove the old bright history");

    Fixture firefly(device, stream, make_uint2(16u));
    auto &settings = firefly.filter.settings;
    settings.diffuse_prepass = settings.specular_prepass = 0.f;
    settings.history_fix_frames = 0.f;
    settings.diffuse_fast_history = settings.diffuse_history;
    settings.specular_fast_history = settings.specular_history;
    settings.antilag_acceleration = settings.antilag_reset = 0.f;
    for (auto &d : firefly.d) d = make_float4(1.f, 1.f, 1.f, 7.f);
    firefly.d[136] = make_float4(100.f, 100.f, 100.f, 7.f);
    std::vector<vision::relax::PersistentHistory> bright(firefly.n);
    firefly.run(0u);
    stream << firefly.filter.persistent_history().download(bright.data()) << synchronize() << commit();
    expect(bright[136].diffuse.x == 100.f, "AntiFirefly disabled must preserve the illumination history");
    settings.anti_firefly = 1u; firefly.filter.reset(); firefly.run(1u);
    stream << firefly.filter.persistent_history().download(bright.data()) << synchronize() << commit();
    expect(bright[136].diffuse.x == 1.f, "AntiFirefly must replace an isolated high outlier from a read-only neighborhood");
    for (uint y = 7; y <= 8; ++y) for (uint x = 7; x <= 8; ++x)
        firefly.d[y * 16 + x] = make_float4(5.f, 5.f, 5.f, 7.f);
    firefly.filter.reset(); firefly.run(2u);
    stream << firefly.filter.persistent_history().download(bright.data()) << synchronize() << commit();
    expect(bright[136].diffuse.x == 5.f, "AntiFirefly must retain a supported small bright feature");
    std::cout << "PASS: RELAX short-history repair, color clamping, antilag and safe firefly suppression\n";
}

void check_relax_temporal(ocarina::Device &device, ocarina::Stream &stream) {
    using namespace relax_test;
    Fixture f(device, stream, make_uint2(32u), 3u);
    f.filter.settings.diffuse_prepass = f.filter.settings.specular_prepass = 0.f;
    std::vector<vision::relax::TemporalData> history(f.n);
    stream << f.filter.history().upload(history.data()) << synchronize() << commit();
    auto download = [&] { stream << f.filter.history().download(history.data()) << synchronize() << commit(); };
    f.run(0u); download();
    expect(history[528].meta.x == 1.f, "first frame must publish one frame of RELAX history");
    for (uint frame = 1; frame < 64u; ++frame) {
        for (auto &g : f.guides) g.motion = make_float2((frame & 1u) ? .25f : -.25f, 0.f);
        f.run(frame);
    }
    download();
    expect(history[528].meta.x > 29.f && history[528].meta.x <= 31.f,
           "stationary history must grow to the ReLAX maximum plus current frame");
    expect(std::abs(f.got_d[528].x - .2f) < 1e-4f && std::abs(f.got_s[528].z - .1f) < 1e-4f,
           "temporal moments and both histories must preserve constant RGB");
    for (auto &g : f.guides) g.identity.z = 91u;
    for (auto &d : f.d) d = make_float4(4.f, 0.f, 0.f, 7.f);
    f.run(64u); download();
    expect(history[528].meta.x == 1.f && std::abs(f.got_d[528].x - 4.f) < 1e-4f,
           "changed branch must discard incompatible previous illumination");
    f.run(65u, 1u); download();
    expect(history[528].meta.x == 1.f, "a new layer must not consume another layer's history");
    f.run(68u); download();
    expect(history[528].meta.x == 1.f, "frame gaps must invalidate history");
    f.filter.reset(); f.run(69u); download();
    expect(history[528].meta.x == 1.f, "explicit camera or scene reset must discard history");
    for (auto &g : f.guides) { g.identity.w = 0u; g.position.w = 0.f; }
    f.run(70u); download();
    expect(history[528].meta.x == 0.f && f.got_d[528].x == 0.f, "empty layers must clear temporal history");

    Fixture refracted(device, stream, make_uint2(32u));
    refracted.filter.settings.diffuse_prepass = refracted.filter.settings.specular_prepass = 0.f;
    // Stable-plane virtual geometry and the depth anchor differ after refraction.
    // The stationary anchor remains at z=2 while virtual geometry is at z=4.
    for (auto &g : refracted.guides) g.position.z = 4.f;
    for (uint frame = 0; frame < 6u; ++frame) refracted.run(frame);
    std::vector<vision::relax::PersistentHistory> refracted_history(refracted.n);
    stream << refracted.filter.persistent_history().download(refracted_history.data()) << synchronize() << commit();
    std::cout << "refracted stationary history age: " << refracted_history[528].length_hit.x << '\n';
    expect(std::abs(refracted_history[528].length_hit.x - 6.f) < 1e-4f,
           "stationary refracted receivers must compare previous depth using their depth anchor");

    Fixture mirror(device, stream, make_uint2(32u));
    mirror.filter.settings.diffuse_prepass = mirror.filter.settings.specular_prepass = 0.f;
    mirror.filter.settings.history_fix_frames = 0.f;
    mirror.filter.settings.antilag_acceleration = mirror.filter.settings.antilag_reset = 0.f;
    for (uint i = 0; i < mirror.n; ++i) {
        mirror.guides[i].normal_roughness.w = 0.f;
        mirror.s[i] = make_float4(float(i % 32u), 0.f, 0.f, 5.f);
    }
    mirror.run(0u);
    for (auto &s : mirror.s) s = make_float4(0.f, 0.f, 0.f, 5.f);
    mirror.run(1u);
    expect(mirror.got_s[528].x > 10.9f && std::isfinite(mirror.got_s[528].x),
           "mirror history must use virtual reprojection instead of only the surface pixel");

    Fixture motion(device, stream, make_uint2(32u));
    motion.filter.settings.diffuse_prepass = motion.filter.settings.specular_prepass = 0.f;
    motion.filter.settings.diffuse_fast_history = 30.f;
    motion.filter.settings.history_fix_frames = 0.f;
    motion.filter.settings.antilag_acceleration = motion.filter.settings.antilag_reset = 0.f;
    for (uint i = 0; i < motion.n; ++i) motion.d[i] = make_float4(float(i % 32u), 0.f, 0.f, 7.f);
    motion.run(0u);
    for (auto &g : motion.guides) g.motion = make_float2(1.f, 0.f);
    for (auto &d : motion.d) d = make_float4(0.f, 0.f, 0.f, 7.f);
    motion.run(1u);
    std::vector<vision::relax::PersistentHistory> persistent(motion.n);
    stream << motion.filter.persistent_history().download(persistent.data()) << synchronize() << commit();
    expect(std::abs(persistent[264].diffuse.x - 3.5f) < 1e-4f,
           "positive one-pixel motion must reproject x=8 to previous x=7 with alpha one half");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (auto &h : persistent) { h.diffuse = h.specular = h.diffuse_fast = h.specular_fast = make_float4(nan); h.length_hit = make_float2(nan); }
    motion.filter.reset();
    stream << motion.filter.persistent_history().upload(persistent.data()) << synchronize() << commit();
    motion.run(2u);
    for (auto c : motion.got_s) expect(std::isfinite(c.x), "reset must not read poisoned previous illumination");
    std::cout << "PASS: RELAX slow/fast histories, virtual motion, layer identity and invalidation\n";
}

void check_relax_prepass(ocarina::Device &device, ocarina::Stream &stream) {
    using namespace relax_test;
    for (auto size : {make_uint2(1u), make_uint2(8u), make_uint2(127u, 73u)}) {
        Fixture f(device, stream, size);
        f.run(0u);
        for (uint i = 0; i < f.n; ++i) {
            expect(std::abs(f.got_d[i].x - .2f) < 1e-4f && std::abs(f.got_s[i].z - .1f) < 1e-4f,
                   "prepass must preserve constant RGB, including partial tiles");
            expect(std::abs(f.prepass_d[i].w - 7.f) < 1e-4f && std::abs(f.prepass_s[i].w - 5.f) < 1e-4f,
                   "prepass must retain world-space hit distances");
        }
        f.filter.settings.diffuse_prepass = 0.f;
        f.filter.settings.specular_prepass = 0.f;
        for (uint mode = 1; mode <= 2; ++mode) {
            f.filter.settings.reconstruction = mode;
            f.d[f.n / 2] = make_float4(0.f);
            f.s[f.n / 2] = make_float4(0.f);
            f.run(mode);
            if (f.n > 1u) {
                expect(std::abs(f.prepass_d[f.n / 2].w - 7.f) < 1e-4f,
                       "missing diffuse hit distance must reconstruct from compatible neighbors");
                expect(std::abs(f.prepass_s[f.n / 2].w - 5.f) < 1e-4f,
                       "missing specular hit distance must reconstruct from compatible neighbors");
            }
            f.d[f.n / 2] = make_float4(0.f, 0.f, 0.f, 3.f);
            f.s[f.n / 2] = make_float4(0.f, 0.f, 0.f, 3.f);
            f.run(mode + 3u);
            expect(f.prepass_d[f.n / 2].w > 2.99f && f.prepass_d[f.n / 2].w < 3.1f,
                   "a valid black sample must dominate reconstruction of its own distance");
        }
        for (auto &g : f.guides) { g.identity.w = 0u; g.position.w = 0.f; }
        f.run(8u);
        for (uint i = 0; i < f.n; ++i)
            expect(f.got_d[i].x == 0.f && f.got_s[i].x == 0.f, "empty layer output must be zero");
    }
    Fixture edge(device, stream, make_uint2(32u));
    for (uint i = 0; i < edge.n; ++i) {
        bool right = i % 32u >= 16u;
        edge.guides[i].position.z = edge.guides[i].position.w = right ? 8.f : 2.f;
        edge.guides[i].depth_position = edge.guides[i].position;
        edge.guides[i].normal_roughness.w = right ? 1.f : 0.f;
        edge.d[i] = right ? make_float4(0.f, 0.f, 8.f, 7.f) : make_float4(2.f, 0.f, 0.f, 7.f);
    }
    edge.run(0u);
    expect(edge.got_d[16u * 32u + 15u].z < 1e-5f && edge.got_d[16u * 32u + 16u].x < 1e-5f,
           "prepass must reject a depth discontinuity in the same material");
    Fixture oracle(device, stream, make_uint2(5u));
    oracle.filter.settings.diffuse_prepass = 1.f;
    for (auto &d : oracle.d) d = make_float4(2.f, 0.f, 0.f, 7.f);
    oracle.d[12] = make_float4(1.f, 0.f, 0.f, 7.f);
    oracle.run(0u);
    // Eight independently rounded Poisson taps: 0/2/5 hit the center;
    // 1/3/4/6/7 hit value 2. All geometry/hit-distance weights are one.
    constexpr double r[] = {.6461146, .9542373, .5335386, .6520134, .6695386, .3149309, .8895339, .8346850};
    double sum = 1., weights = 1.;
    for (uint k = 0; k < 8; ++k) {
        double w = std::exp(-.66 * r[k] * r[k]);
        weights += w; sum += w * ((k == 0 || k == 2 || k == 5) ? 1. : 2.);
    }
    expect(std::abs(oracle.prepass_d[12].x - float(sum / weights)) < 1e-4f,
           "prepass must apply the reference Poisson locations and Gaussian weights");
    std::cout << "PASS: RELAX prepass, reconstruction, black samples, empty and partial tiles\n";
}
