#pragma once

#include "reservoir.h"
#include "base/scattering/interaction.h"

namespace vision {
class ReSTIRGI;
}

namespace vision::restir_gi {
struct CandidateTraceResult {
    GISampleVar sample;
    // Direction in xyz. PDF -1 counts a rejected draw, 0 means no draw.
    Float4 proposal{make_float4(0.f, 0.f, 0.f, -1.f)};
    Float3 bypass_radiance{make_float3(0.f)};

    CandidateTraceResult() noexcept {
        const Float3 zero = make_float3(0.f);
        sample.sp->set_position(zero);
        sample.sp->set_normal(zero);
        sample.Lo.set(zero);
        sample.age = 0.f;
    }
};

// GI-owned transport output. Shared PT exports unweighted incident Lo; the
// reservoir owns inverse proposal PDF, and final shading applies current prefix.
}// namespace vision::restir_gi
