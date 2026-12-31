#include "filter.h"
#include "utils.h"

namespace vision::relax {
void Filter::compile_modulation(Device &device) {
    Kernel pack = [](Var<FilterParam> p) {
        Uint i = dispatch_id();
        auto g = load_guide(p, i);
        Float4 d = make_float4(0.f), s = make_float4(0.f);
        $if(g.identity.w != 0u && g.position.w > 0.f) {
            d = pack_signal(field2d_view(p.raw_diffuse).read_at(i), g.diffuse_factor.xyz());
            s = pack_signal(field2d_view(p.raw_specular).read_at(i), g.specular_factor.xyz());
        };
        field2d_view(p.dst_diffuse).write_at(i, d); field2d_view(p.dst_specular).write_at(i, s);
    };
    pack_ = device.compile(pack, "RELAX-Pack");
}
}
