//
// Created by Zero on 29/11/2022.
//

#pragma once

#include "dsl/dsl.h"
#include "math/optics.h"
#include "base/node.h"
#include "interaction.h"
#include "base/using.h"

namespace vision {

class Sampler;
template<typename T, typename Desc>
class TObject;

using TSampler = TObject<Sampler, SamplerDesc>;

class SampledWavelengths;
class ShapeGroup;
class Medium : public Node, public GUIRenderable, public Encodable {
protected:
    uint index_{InvalidUI32};
    EncodedData<float> scale_{};

public:
    using Desc = MediumDesc;

public:
    Medium() = default;
    explicit Medium(const MediumDesc &desc)
        : Node(desc),
          scale_(desc.scale["value"].as_float()) {}
    OC_ENCODABLE_FUNC(Encodable, scale_)
    ~Medium() override = default;
    bool render_UI(Widgets *widgets) noexcept override;
    void render_sub_UI(Widgets *widgets) noexcept override;
    OC_MAKE_MEMBER_GETTER_SETTER(index, )
    virtual SampledSpectrum Tr(const RayVar &ray, const SampledWavelengths &swl,
                               TSampler &sampler) const noexcept = 0;
    virtual SampledSpectrum sample(const RayState &rs, Interaction &it, TSampler &sampler,
                                   const SampledWavelengths &swl) const noexcept = 0;
};

}// namespace vision
