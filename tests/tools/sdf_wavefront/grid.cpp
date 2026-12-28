// Standalone dynamic grid benchmark. See README.md for the fixture layout.
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>
#include <fstream>
#include <iostream>
#include <thread>

#include "software_dynamic.h"
using namespace ocarina;
using BenchTimer = std::chrono::steady_clock;
double elapsed(BenchTimer::time_point t) { return std::chrono::duration<double, std::milli>(BenchTimer::now() - t).count(); }

int main(int argc, char** argv) try {
    if (argc != 6) throw std::runtime_error("grid input.pose actor_count repeats pause_ms order.map");
    std::ifstream file(argv[1], std::ios::binary);
    auto read = [&](auto& v) {
        file.read(reinterpret_cast<char*>(v.data()), v.size() * sizeof(v[0]));
        if (!file) throw std::runtime_error("Incomplete pose fixture");
    };
    std::array<uint32_t, 3> h;
    read(h);
    // The fixture header stores vertex, triangle and motion counts.
    if (!h[0] || !h[1] || !h[2] || h[1] > (std::numeric_limits<uint32_t>::max() - 2u) / 4u)
        throw std::runtime_error("Invalid pose header");
    std::vector<std::array<uint32_t, 3>> indices(h[1]);
    read(indices);
    indices.resize((4u * h[1] + 2u) / 3u);
    std::ifstream schedule(argv[5], std::ios::binary);
    schedule.read(reinterpret_cast<char*>(indices.data() + h[1]), 4u * h[1]);
    if (!schedule) throw std::runtime_error("schedule");
    auto storage = HardwareBuffer::Usage::StorageBuffer;
    HardwareBuffer index(indices, storage, false);
    HardwareExecutor gpu;
    HardwareExecutor::TimestampPool stamps(6);
    if (!stamps.supported()) throw std::runtime_error("timestamps");
    const auto actor_count = std::stoi(argv[2]);
    if (actor_count <= 0) throw std::runtime_error("Invalid actor count");
    const auto n = static_cast<uint32_t>(actor_count);
    const uint rounds = std::stoul(argv[3]);
    const uint pause = std::stoul(argv[4]);
    for (uint32_t i = 0; i < h[2]; ++i) {
        std::vector<detail::DynamicGridSource> old, now;
        std::vector<detail::PoseGridUpdate> bounds;
        std::vector<std::vector<uint32_t>> mask(n);
        for (uint32_t k = 0; k < n; ++k) {
            detail::PoseGridUpdate update{true};
            read(update.lower);
            read(update.upper);
            mask[k].resize((h[1] + 31) / 32);
            read(mask[k]);
            bounds.emplace_back(update);
            std::vector<std::array<float, 3>> x(h[0]), y(h[0]);
            read(x);
            read(y);
            old.push_back({HardwareBuffer(x, storage, false), index, h[0], h[1], 12, 0, 12});
            now.push_back({HardwareBuffer(y, storage, false), index, h[0], h[1], 12, 0, 12});
        }
        std::vector<HardwareExecutor::Command> cmd;
        auto base = detail::update_pose_grids(cmd, old, bounds);
        for (auto& task : cmd) gpu << std::move(task);
        gpu.commit().wait();
        cmd.clear();
        std::vector<detail::PoseGridUpdate> incremental = bounds;
        for (uint32_t k = 0; k < n; ++k) {
            incremental[k].previous = &base[k];
            incremental[k].changed = mask[k];
        }
        auto snapshot = [&](auto& grids) {
            std::vector<std::vector<uint32_t>> result;
            std::vector<HardwareBuffer> bufs;
            for (auto& g : grids) {
                const auto bytes = g.data.getElementCount();
                if (bytes > std::numeric_limits<uint32_t>::max() || bytes % sizeof(uint32_t) != 0)
                    throw std::runtime_error("Invalid grid readback size");
                bufs.emplace_back(static_cast<uint32_t>(bytes), 1u, storage);
                gpu << g.data.copyTo(bufs.back());
            }
            gpu.commit().wait();
            for (auto& b : bufs) {
                auto& data = result.emplace_back(b.getElementCount() / 4);
                if (!b.copyToData(data)) throw std::runtime_error("readback");
            }
            return result;
        };
        std::vector<std::vector<uint32_t>> ref;
        std::vector<detail::DynamicGrid> live;
        for (uint32_t j = 0; j <= rounds; ++j)
            for (uint32_t k = 0; k < 3; ++k) {
                int mode = j == 0 ? k : (k + j) % 3;
                auto start = BenchTimer::now();
                auto result = mode == 0 ? detail::build_dynamic_grids(cmd, now) : detail::update_pose_grids(cmd, now, mode == 2 ? incremental : bounds);
                auto cpu = elapsed(start);
                gpu << stamps.write(0);
                uint wi = 1;
                constexpr std::array<size_t, 3> expected_passes{4, 3, 5};
                if (cmd.size() != expected_passes[mode]) throw std::runtime_error("pass count");
                for (auto& task : cmd) {
                    gpu << std::move(task) << stamps.write(wi++);
                }
                uint end = wi - 1;
                while (wi < 6) gpu << stamps.write(wi++);
                gpu.commit().wait();
                auto wall = elapsed(start);
                std::array<uint64_t, 6> ticks;
                if (!stamps.read(ticks)) throw std::runtime_error("stamps");
                auto ms = double((ticks[end] - ticks[0]) & stamps.validMask()) * stamps.periodNs() * 1e-6;
                if (j == 0 && mode == 1) ref = snapshot(result);
                if (j == 0 && mode == 2) {
                    auto parts = snapshot(result);
                    uint64_t hash = 14695981039346656037ull;
                    double ratio = 0;
                    uint fallback = 0;
                    for (uint32_t g = 0; g < n; ++g) {
                        auto& a = ref[g];
                        auto& b = parts[g];
                        auto count = ((a[4] + 3) / 4) * ((a[5] + 3) / 4) * ((a[6] + 3) / 4);
                        uint changed = 0, active = 0, secondary = 0;
                        for (auto word : mask[g]) changed += std::popcount(word);
                        for (uint ii = 0; ii < count; ++ii) {
                            active += b[16 + ii] != 0u;
                            secondary += b[16 + ii] >> 31u;
                        }
                        std::cout << "DETAIL " << i << " " << g << " " << changed << " " << count << " " << b[15] << " " << active << " " << secondary << " " << a[14] << " " << b[14] << " " << a.size() * 4 << " " << a[12] << " " << a[13] << std::endl;
                        ratio += double(b[15]) / count;
                        fallback += b[15] * 4 > count;
                        for (uint32_t p = 0; p < a[7] + 13 * h[1]; ++p) {
                            if (p == 14 || p == 15 || (p >= 8016 && p < a[13]) || (p >= a[13] + count * 64 && p < a[12]) || (p >= a[12] + count * 16 && p < a[7])) continue;
                            hash = (hash ^ a[p]) * 1099511628211ull;
                            if (a[p] != b[p]) {
                                std::cerr << "ERROR mismatch test=" << i << " grid=" << g << " at=" << p << " endOfPages=" << 8016 + 252 + count * 64 << " chart=" << a[7] << " values=" << a[p] << "/" << b[p] << std::endl;
                                throw std::runtime_error("mismatch");
                            }
                        }
                    }
                    std::cout << "CONTENT139 " << i << " " << hash << std::endl;
                    std::cout << "STABLE " << i << " " << n << " " << ratio / n << " " << fallback << std::endl;
                }
                cmd.clear();
                live = std::move(result);
                std::cout << "BUILD " << i << " " << mode << " " << j << " " << cpu << " " << ms << " " << wall;
                for (uint p = 0; p < 5; p++) std::cout << " " << (p < end ? double((ticks[p + 1] - ticks[p]) & stamps.validMask()) * stamps.periodNs() * 1e-6 : 0.0);
                std::cout << std::endl;
                std::this_thread::sleep_for(std::chrono::milliseconds(pause));
            }
    }
    return 0;
} catch (std::exception& e) {
    std::cerr << e.what() << std::endl;
    return 1;
}