// Included in namespace vision. Only topology, UVs and the original base
// texture's alpha participate. A pose or a world transform changes none of them.
namespace {

// Match restir_gi::detail::standard_base_texture, including the old exporter
// convention of putting an image on the left of an inline color multiplier.
const AlphaImageSource *alpha_source(const Material &material) {
    const auto &params = material.parameters();
    if (!params.alpha_masked || !params.has_base_texture.value_or(true)) return nullptr;
    const auto *color = material.input_slot("color");
    if (!color || !color->valid()) return nullptr;
    if (params.color_inline_multiply && color->node()->impl_type() == "math") {
        const auto *math = dynamic_cast<const ShaderNodeSlotSet *>(color->node());
        color = math ? math->input_slot("lhs") : nullptr;
        if (!color || !color->valid()) return nullptr;
    }
    if (color->node()->impl_type() != "image") return nullptr;
    // A connected vector slot can generate coordinates from arbitrary shader
    // expressions. Keep the candidate for GI's original evaluation instead
    // of irreversibly rejecting it using the mesh UV.
    if (const auto *slots = dynamic_cast<const ShaderNodeSlotSet *>(color->node())) {
        const auto *coordinates = slots->input_slot("vector");
        if (coordinates && coordinates->valid()) return nullptr;
    }
    return dynamic_cast<const AlphaImageSource *>(color->node());
}

uint32_t alpha_unorm8(float value) {
    return std::isfinite(value) ? uint32_t(std::clamp(value, 0.f, 1.f) * 255.f + .5f) : 255u;
}

struct CoverageSampler {
    using Transform = std::array<float, 6>;
    Transform transform{1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    uint32_t flags{};
    float cutoff{};

    CoverageSampler(const ShaderNodeDesc &desc, uint32_t threshold) {
        const auto wrap = desc["wrap"].as_string("repeat");
        const uint32_t mode = wrap == "clamp" ? 1u : wrap == "mirror" ? 2u : wrap == "black" ? 3u : 0u;
        flags = (mode << 1u) | uint32_t(desc["filter"].as_string("bilinear") == "nearest");
        if (desc.parameter_set().contains("uv_transform")) {
            const auto uv = desc["uv_transform"].as_vector<float>();
            if (uv.size() == 9) std::copy_n(uv.begin(), transform.size(), transform.begin());
        }
        // ImageNode scales alpha after interpolation. Fold this scalar into
        // the test so shared pixels stay unmodified.
        const float scale = desc["scale"].as_float(1.f);
        cutoff = scale > 0.f ? (float(threshold) / 255.f) / scale : 2.f;
    }
};

struct CoverageMesh {
    uint32_t indices{};
    std::map<CoverageSampler::Transform, uint32_t> uvs;
};

std::vector<uint32_t> collect_alpha_coverage(const vector<SP<ShapeInstance>> &instances) {
    std::vector<uint32_t> words;
    std::unordered_map<const Mesh *, CoverageMesh> meshes;
    struct AlphaMap { uint32_t offset{}, minimum{255u}; };
    std::unordered_map<const Image *, AlphaMap> masks;
    const auto append = [&](size_t count) {
        // Horizon's upload size counts bytes and the shader offsets count words.
        constexpr size_t limit = std::numeric_limits<uint32_t>::max() / sizeof(uint32_t);
        if (count > limit - words.size()) throw std::length_error("Alpha coverage exceeds the buffer limit");
        const auto offset = uint32_t(words.size());
        words.resize(words.size() + count);
        return offset;
    };
    for (size_t slot = 0; slot < instances.size(); ++slot) {
        const auto &instance = instances[slot];
        const auto material = instance->material();
        if (!material || !material->parameters().alpha_masked) continue;
        const uint32_t threshold = alpha_unorm8(material->parameters().alpha_cutoff);
        if (threshold == 0) continue;
        const auto *source = alpha_source(*material);
        if (!source) continue;
        const auto &image = source->alpha_image();
        const auto size = image.resolution();
        const auto mesh = instance->mesh();
        if (!mesh || mesh->triangles().empty() || size.x == 0 || size.y == 0 || !image.pixel_ptr()) continue;
        const auto storage = image.pixel_storage();
        if (storage != PixelStorage::BYTE4 && storage != PixelStorage::BYTE4_SRGB &&
            storage != PixelStorage::FLOAT4 && storage != PixelStorage::HALF4) continue;
        if (words.empty()) append(instances.size());
        auto [mask, fresh] = masks.try_emplace(&image);
        if (fresh) {
            const size_t pixels = size_t(size.x) * size.y;
            const uint32_t offset = append((pixels + 3u) / 4u);
            mask->second.offset = offset;
            for (size_t i = 0; i < pixels; ++i) {
                const size_t channel = 4 * i + 3;
                const uint32_t alpha = storage == PixelStorage::FLOAT4 ? alpha_unorm8(image.pixel_ptr<float>()[channel]) :
                                       storage == PixelStorage::HALF4 ? alpha_unorm8(ocarina::half_to_float(image.pixel_ptr<uint16_t>()[channel])) :
                                       image.pixel_ptr<uint8_t>()[channel];
                mask->second.minimum = std::min(mask->second.minimum, alpha);
                words[offset + i / 4] |= alpha << (8 * (i % 4));
            }
        }
        const CoverageSampler sampler{source->alpha_descriptor(), threshold};
        // Avoid filtered traversal for an effectively opaque texture. Black
        // borders still need the test even for an entirely white image.
        if ((sampler.flags >> 1u) != 3u && float(mask->second.minimum) / 255.f >= sampler.cutoff) continue;
        if (!std::all_of(sampler.transform.begin(), sampler.transform.end(),
                         [](float x) { return std::isfinite(x); })) continue;
        auto &data = meshes[mesh.get()];
        if (!data.indices) {
            const auto &triangles = mesh->triangles();
            uint32_t out = data.indices = append(3 * triangles.size());
            for (const auto &t : triangles) {
                if (std::max({t.i, t.j, t.k}) >= mesh->vertices().size())
                    throw std::out_of_range("Invalid vertex index in alpha-tested mesh");
                words[out++] = t.i;
                words[out++] = t.j;
                words[out++] = t.k;
            }
        }
        auto &uv = data.uvs[sampler.transform];
        if (!uv) {
            uint32_t out = uv = append(2 * mesh->vertices().size());
            const auto &m = sampler.transform;
            for (const auto &vertex : mesh->vertices()) {
                const auto [u, v] = vertex.uv;
                words[out++] = std::bit_cast<uint32_t>(m[0] * u + m[1] * v + m[2]);
                words[out++] = std::bit_cast<uint32_t>(m[3] * u + m[4] * v + m[5]);
            }
        }
        const uint32_t header = append(8);
        words[slot] = header;
        const uint32_t fields[]{data.indices, uint32_t(mesh->triangles().size()), uv, mask->second.offset,
                                size.x, size.y, std::bit_cast<uint32_t>(sampler.cutoff), sampler.flags};
        std::copy_n(fields, 8, words.data() + header);
    }
    if (meshes.empty()) return {};
    return words;
}

}// namespace
