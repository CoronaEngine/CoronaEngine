#pragma once

#include <Horizon.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>

namespace Corona::Offscreen {
using Compute = ComputePipeline<>;
using Raster = RasterPipeline<>;
using Image = HardwareImage;
using Buffer = HardwareBuffer;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;
constexpr uint32_t w = 127, h = 73;

inline std::vector<uint32_t> read_words(const fs::path& file, size_t expected = 0) {
    const auto bytes = fs::file_size(file);
    std::vector<uint32_t> data(bytes / 4);
    if (!bytes || bytes % 4 || (expected && bytes != expected) ||
        !std::ifstream(file, std::ios::binary).read(reinterpret_cast<char*>(data.data()), bytes))
        throw std::runtime_error("Invalid input " + file.string());
    return data;
}

inline void save(const fs::path& file, const Buffer& buffer) {
    std::vector<uint32_t> data(buffer.getElementCount() * buffer.getElementSize() / 4);
    if (!buffer.copyToData(data) ||
        !std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(data.data()), data.size() * 4))
        throw std::runtime_error("Could not save GPU readback " + file.string());
}

inline Image layer() {
    return Image(w, h, Image::Format::RGBA16_FLOAT, Image::Usage::SampledStorageImage);
}

// Keep the timing window and readback order identical for both consumers.
inline void capture(Clock::time_point start, const fs::path& out, HardwareExecutor& gpu,
                    std::span<const HardwareExecutor::Command> frame, const Image& ui, const Image& warped,
                    const Image& optics, const Image& linear, const Image& srgb, const Buffer& packed) {
    const auto milliseconds = [](auto since) {
        return std::chrono::duration<double, std::milli>(Clock::now() - since).count();
    };
    std::ofstream timings(out / "frames.csv");
    timings << "frame,record_ms,submit_ms,wait_ms,total_ms\n";
    auto submit = [&](int index) {
        const auto begin = Clock::now();
        for (const auto& cmd : frame) gpu << cmd;
        const auto recorded = Clock::now();
        gpu.commit();
        const auto submitted = Clock::now();
        gpu.wait();
        const auto finished = Clock::now();
        using Ms = std::chrono::duration<double, std::milli>;
        const double total = Ms(finished - begin).count();
        timings << index << ',' << Ms(recorded - begin).count() << ',' << Ms(submitted - recorded).count()
                << ',' << Ms(finished - submitted).count() << ',' << total << '\n';
        return total;
    };
    submit(0);
    std::ofstream(out / "first_frame_ms.txt") << milliseconds(start) << '\n';
    std::array<double, 5> elapsed;
    for (int i = 0; i < static_cast<int>(elapsed.size()); ++i) elapsed[i] = submit(i + 1);
    std::sort(elapsed.begin(), elapsed.end());
    std::ofstream(out / "submit_wait_ms.txt") << elapsed[elapsed.size() / 2] << '\n';

    const auto readback = Buffer::readback(w * h * 8);
    const auto capture = [&](const Image& image, const char* name) {
        (gpu << image.copyTo(readback)).commit().wait();
        save(out / name, readback);
    };
    capture(ui, "ui.rgba16f");
    capture(warped, "warp.rgba16f");
    capture(optics, "optics.rgba16f");
    capture(linear, "display_linear.rgba16f");
    capture(srgb, "display_srgb.rgba16f");
    save(out / "screenshot.rgba8", packed);
}
}  // namespace Corona::Offscreen
