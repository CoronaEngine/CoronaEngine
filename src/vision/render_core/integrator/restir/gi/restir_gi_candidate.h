#pragma once

#include "reservoir.h"
#include "base/scattering/interaction.h"

namespace vision {
class ReSTIRGI;

// Fresh samples have age zero. The proposal carries the endpoint position
// for a hit or the sampled direction for a miss (zero normal).
struct ReSTIRGICandidate {
    array<float, 3> ng{}, Lo{};
};
static_assert(sizeof(ReSTIRGICandidate) + sizeof(float4) == 40u);
}// namespace vision

OC_STRUCT(vision, ReSTIRGICandidate, ng, Lo) {};

namespace vision::restir_gi {
struct CandidateTraceResult {
    ReSTIRGICandidateVar sample;
    // PDF -1 counts a rejected draw, 0 means no draw.
    Float4 proposal{make_float4(0.f, 0.f, 0.f, -1.f)};

    CandidateTraceResult() noexcept {
        sample.ng.set(Float3{make_float3(0.f)});
        sample.Lo.set(Float3{make_float3(0.f)});
    }

    void set(const GISampleVar &source, const Float4 &draw) noexcept {
        sample.ng.set(source.sp->normal());
        sample.Lo.set(source.Lo.as_vec3());
        Float3 point = select(source.sp->valid(), source.sp->position(), draw.xyz());
        proposal = make_float4(point, draw.w);
    }
};
}// namespace vision::restir_gi
