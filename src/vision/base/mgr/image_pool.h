//
// Created by Zero on 26/09/2022.
//

#pragma once

#include "gpu_runtime/runtime.h"
#include "base/import/node_desc.h"
#include "core/image/image.h"
#include "base/using.h"
#include <set>

namespace vision {
class AtmosphericSky;
class Pipeline;
class ImagePool {
public:
    // Source-scoped CPU images. Descriptor hashes include decoding options;
    // separate source revisions use separate caches even for identical paths.
    using SourceCache = map<uint64_t, SP<const Image>>;

private:
    map<uint64_t, RegistrableTexture3D> textures_;
    std::set<uint64_t> compressed_textures_;
    SP<SourceCache> source_cache_;
    SP<AtmosphericSky> atmospheric_sky_;
    static ImagePool *s_image_pool;
    ImagePool(const ImagePool &) = delete;
    ImagePool(ImagePool &&) = delete;
    ImagePool operator=(const ImagePool &) = delete;
    ImagePool operator=(ImagePool &&) = delete;

public:
    ImagePool() = default;
    void set_source_cache(SP<SourceCache> cache) { source_cache_ = ocarina::move(cache); }
    // Engine bridges may supply already decoded images from their resource cache.
    void register_source(const ShaderNodeDesc& desc, Image image);
    [[nodiscard]] DataWrap atmospheric_sky_slot(Pipeline &pipeline, float3 toward_sun);
    static ImagePool &instance();
    static void destroy_instance();
    [[nodiscard]] RegistrableTexture3D load_texture(const ShaderNodeDesc &desc,
                                                    GpuBindlessArray &bindless_array,
                                                    Device &device) noexcept;
    [[nodiscard]] RegistrableTexture3D &obtain_texture(const ShaderNodeDesc &desc,
                                                       GpuBindlessArray &bindless_array,
                                                       Device &device) noexcept;
    void prepare(Stream &stream) noexcept;
    [[nodiscard]] bool is_contain(uint64_t hash) const noexcept { return textures_.contains(hash); }
    [[nodiscard]] bool is_compressed_texture(uint64_t hash) const noexcept { return compressed_textures_.contains(hash); }
    [[nodiscard]] size_t size() const noexcept { return textures_.size(); }
};

}// namespace vision
