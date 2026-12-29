#include "coherent_raster.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace vision::coherent {

std::vector<Gaussian> load_ply(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    auto bad = [&](const std::string &why) {
        throw std::runtime_error(path.string() + ": " + why);
    };
    std::string line, key, type, name;
    if (!std::getline(in, line) || (line != "ply" && line != "ply\r")) bad("not a readable PLY");
    bool binary = false, format = false, vertices = false, done = false;
    size_t count = 0;
    std::unordered_map<std::string, unsigned> index;
    while (std::getline(in, line)) {
        if (in.tellg() > std::streamoff(1 << 20)) bad("excessive PLY header");
        std::istringstream tokens(line);
        if (!(tokens >> key)) continue;
        if (key == "end_header") {
            done = true;
            break;
        }
        if (key == "format") {
            tokens >> type >> name;
            binary = type == "binary_little_endian";
            if ((!binary && type != "ascii") || name != "1.0") bad("expected ASCII or little-endian PLY 1.0");
            format = true;
        } else if (key == "element") {
            tokens >> name;
            vertices = name == "vertex";
            if (!count && !vertices) bad("vertex must be the first element");
            if (vertices && (count || !(tokens >> count) || !count || count > 20'000'000))
                bad("invalid vertex count");
        } else if (key == "property" && vertices) {
            if (!(tokens >> type >> name) || (type != "float" && type != "float32"))
                bad("3DGS vertex properties must be float32");
            if (!index.emplace(name, unsigned(index.size())).second || index.size() > 256)
                bad("invalid or duplicate vertex property");
        }
    }
    if (!done || !count || !format) bad("missing PLY header fields");
    auto column = [&](const std::string &field) {
        const auto i = index.find(field);
        if (i == index.end()) bad("missing 3DGS property " + field);
        return i->second;
    };
    const unsigned x = column("x"), y = column("y"), z = column("z"), alpha = column("opacity");
    unsigned rotation[4], scale[3], dc[3], rest[45];
    for (int i = 0; i < 4; ++i) rotation[i] = column("rot_" + std::to_string(i));
    for (int i = 0; i < 3; ++i) {
        dc[i] = column("f_dc_" + std::to_string(i));
        scale[i] = column("scale_" + std::to_string(i));
    }
    unsigned n = 0;
    for (const auto &item : index) n += item.first.rfind("f_rest_", 0) == 0;
    if (n != 0 && n != 9 && n != 24 && n != 45) bad("SH must have degree 0, 1, 2 or 3");
    for (unsigned i = 0; i < n; ++i) rest[i] = column("f_rest_" + std::to_string(i));
    const size_t stride = index.size();
    if (binary && std::filesystem::file_size(path) < size_t(in.tellg()) + stride * count * sizeof(float))
        bad("truncated vertex data");

    constexpr size_t block = 4096;
    std::vector<float> buffer(stride * block);
    std::vector<Gaussian> result;
    if (binary) result.reserve(count);
    for (size_t start = 0; start < count; start += block) {
        const size_t rows = std::min(block, count - start);
        if (binary) {
            if (!in.read(reinterpret_cast<char *>(buffer.data()), rows * stride * sizeof(float)))
                bad("truncated vertex data");
        } else {
            for (size_t i = 0; i < rows * stride; ++i)
                if (!(in >> buffer[i])) bad("malformed vertex data");
        }
        for (size_t row = 0; row < rows; ++row) {
            const float *a = buffer.data() + row * stride;
            for (size_t k = 0; k < stride; ++k)
                if (!std::isfinite(a[k])) bad("non-finite vertex");
            Gaussian &g = result.emplace_back();
            g.position = {a[x], a[y], a[z]};
            g.opacity = 1.f / (1.f + std::exp(-a[alpha]));
            auto axis = [&](unsigned idx) {
                const float s = std::exp(a[scale[idx]]);
                if (!std::isfinite(s * s) || !(s > 0)) bad("invalid Gaussian scale");
                return s;
            };
            g.scale = {axis(0), axis(1), axis(2)};
            float norm = 0;
            for (auto i : rotation) norm += a[i] * a[i];
            if (!(norm > 0 && std::isfinite(norm))) bad("invalid quaternion");
            const float inv = 1.f / std::sqrt(norm);
            for (unsigned i = 0; i < 4; ++i) g.rotation[i] = a[rotation[i]] * inv;
            g.sh[0] = {a[dc[0]], a[dc[1]], a[dc[2]]};
            const unsigned k = n / 3;
            for (unsigned j = 0; j < k; ++j)
                g.sh[j + 1] = {a[rest[j]], a[rest[j + k]], a[rest[j + 2 * k]]};
        }
    }
    return result;
}

} // namespace vision::coherent
