#include "render_core/integrator/restir/reuse_math.h"
#include "gpu_runtime/runtime.h"

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

int main() {
    try {
        using namespace ocarina;
        Env::set_valid_check(false);
        Device device;
        auto stream = device.create_stream();
        const std::array positions{
            make_float2(.5f, -.5f), make_float2(-1.5f, 1.5f), make_float2(2.5f, -2.5f),
            make_float2(-3.5f, 3.5f), make_float2(.25f, -.75f),
            make_float2(std::nextafter(.5f, 0.f), std::nextafter(-.5f, 0.f)),
            make_float2(std::nextafter(.5f, 1.f), std::nextafter(-.5f, -1.f)),
            make_float2(8388607.5f, -8388607.5f)};
        const std::array expected{
            make_int2(0, 0), make_int2(-2, 2), make_int2(2, -2), make_int2(-4, 4),
            make_int2(0, -1), make_int2(0, 0), make_int2(1, -1), make_int2(8388608, -8388608)};
        constexpr std::array masks{0u, 1u, 0x80000000u, 0x80000001u,
                                   0x40088004u, 0xaaaaaaaau, 0x55555555u, 0xffffffffu};
        constexpr uint lanes = masks.size();
        static_assert(positions.size() == lanes && expected.size() == lanes);
        auto coords = device.create_buffer<float2>(lanes);
        auto bits = device.create_buffer<uint>(lanes);
        auto pixels = device.create_buffer<int2>(lanes);
        auto order = device.create_buffer<uint>(lanes * 33u);
        Kernel probe = [](BufferVar<float2> points, BufferVar<uint> accepted,
                          BufferVar<int2> rounded, BufferVar<uint> visits) {
            configure_block(8u);
            Uint lane = dispatch_id();
            rounded.write(lane, vision::restir_di::reprojected_pixel(points.read(lane)));
            Uint mask = accepted.read(lane);
            Uint count = 0u;
            vision::restir_gi::visit_accepted_neighbors(mask, [&](const Uint &i) {
                visits.write(lane * 33u + count, i);
                ++count;
            });
            visits.write(lane * 33u + 32u, count);
        };
        auto shader = device.compile(probe, "ReSTIR-reuse-math");
        std::array<int2, lanes> actual{};
        std::array<uint, lanes * 33u> visits{};
        stream << coords.upload(positions.data()) << bits.upload(masks.data())
               << shader(coords, bits, pixels, order).dispatch(lanes)
               << pixels.download(actual.data()) << order.download(visits.data()) << synchronize() << commit();
        for (uint lane = 0; lane < lanes; ++lane) {
            if (actual[lane].x != expected[lane].x || actual[lane].y != expected[lane].y)
                throw std::runtime_error("DI pixel rounding mismatch in lane " + std::to_string(lane));
            uint count = 0;
            for (uint i = 0; i < 32u; ++i) {
                if ((masks[lane] & (1u << i)) && visits[lane * 33u + count++] != i)
                    throw std::runtime_error("GI neighbor order mismatch in lane " + std::to_string(lane));
            }
            if (visits[lane * 33u + 32u] != count)
                throw std::runtime_error("GI neighbor count mismatch in lane " + std::to_string(lane));
        }
        std::cout << "PASS: ReSTIR DI ties to even and GI ascending bit traversal on GPU\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
