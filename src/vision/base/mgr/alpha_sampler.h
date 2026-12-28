#pragma once

#include "base/import/node_desc.h"
#include "core/image/image.h"

namespace vision {

// Optional host-only view of an image node. The decoder and the sampler
// descriptor belong to the node, even when it is supplied by a plugin.
class AlphaImageSource {
public:
    [[nodiscard]] virtual const ShaderNodeDesc &alpha_descriptor() const noexcept = 0;
    [[nodiscard]] virtual const ocarina::Image &alpha_image() const noexcept = 0;

protected:
    ~AlphaImageSource() = default;
};

}// namespace vision
