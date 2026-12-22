#include "edsl_nrd_common.h"
#include "dsl/api/external.h"
#include OCARINA_SLANG(nrd_arithmetic.slang)

namespace vision::reblur::edsl {
using MathProxy = ocarina::shader_library::corona_reblur_math;

Float nrd_round_mul(const Float &a, const Float &b) {
    return MathProxy::nrd_round_mul(a, b);
}

Float nrd_round_add(const Float &a, const Float &b) {
    return MathProxy::nrd_round_add(a, b);
}

Float3 nrd_reflect(const Float3 &incident, const Float3 &normal) {
    return MathProxy::nrd_reflect(incident, normal);
}

Float3 nrd_basis_mul(const Float3x3 &basis, const Float3 &ray) {
    return MathProxy::to_local(basis, ray);
}
} // namespace vision::reblur::edsl
