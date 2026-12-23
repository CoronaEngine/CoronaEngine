//
// Alias-table sampling distributions.
//

#include "base/alias_table.h"
#include "base/mgr/pipeline.h"

#include <numeric>

namespace vision {

AliasTable::AliasTable()
    : table_(pipeline()->bindless_array()),
      func_(pipeline()->bindless_array()) {}

AliasTable::AliasTable(GpuBindlessArray &bindless_array)
    : table_(bindless_array),
      func_(bindless_array) {}

void AliasTable::clear() noexcept {
    table_.clear();
    func_.clear();
}

void AliasTable::allocate(uint num) noexcept {
    table_.device_buffer() = pipeline()->device().create_buffer<AliasEntry>(num, "AliasTable::table_");
    func_.device_buffer() = pipeline()->device().create_buffer<float>(num, "AliasTable::func_");
    table_.register_single();
    func_.register_single();
}

void AliasTable::upload_immediately() noexcept {
    table_.upload_immediately();
    func_.upload_immediately();
}

void AliasTable::prepare() noexcept {
    table_.reset_device_buffer_immediately(device(), "AliasTable::table_");
    func_.reset_device_buffer_immediately(device(), "AliasTable::func_");
    table_.upload_immediately();
    func_.upload_immediately();

    table_.register_single();
    func_.register_single();
}

void AliasTable::build(vector<float> weights) noexcept {
    double sum = std::reduce(weights.cbegin(), weights.cend(), 0.0);
    double ratio = sum > 0.0 ? static_cast<double>(weights.size()) / sum : 0.0;
    static thread_local vector<uint> over;
    static thread_local vector<uint> under;
    over.clear();
    under.clear();
    over.reserve(next_pow2(weights.size()));
    under.reserve(next_pow2(weights.size()));

    vector<AliasEntry> table(weights.size());
    for (auto i = 0u; i < weights.size(); i++) {
        auto p = static_cast<float>(weights[i] * ratio);
        table[i] = {p, i};
        (p > 1.0f ? over : under).emplace_back(i);
    }

    while (!over.empty() && !under.empty()) {
        auto o = over.back();
        auto u = under.back();
        over.pop_back();
        under.pop_back();
        table[o].prob -= 1.0f - table[u].prob;
        table[u].alias = o;
        if (table[o].prob > 1.0f) {
            over.push_back(o);
        } else if (table[o].prob < 1.0f) {
            under.push_back(o);
        }
    }
    for (auto i : over) { table[i] = {1.0f, i}; }
    for (auto i : under) { table[i] = {1.0f, i}; }

    integral_ = sum / weights.size();
    func_.set_host(std::move(weights));
    table_.set_host(std::move(table));
}

namespace alias_detail {

[[nodiscard]] Uint offset(const Uint &buffer_offset, Float u, const Pipeline *rp,
                          const Uint &entry_id, const Uint &size, Float *u_remapped) noexcept {
    u = u * cast<float>(size);
    Uint idx = min(cast<uint>(u), size - 1);
    u = min(u - idx, OneMinusEpsilon);
    Var alias_entry = rp->bindless_array().buffer_var<AliasEntry>(entry_id).read(buffer_offset + idx);
    idx = select(u < alias_entry.prob, idx, alias_entry.alias);
    if (u_remapped) {
        *u_remapped = select(u < alias_entry.prob,
                             min(u / alias_entry.prob, OneMinusEpsilon),
                             min((1 - u) / (1 - alias_entry.prob), OneMinusEpsilon));
    }
    return idx;
}

}// namespace alias_detail

Uint AliasTable::size() const noexcept {
    return *func_.length();
}

Float AliasTable::func_at(const Uint &i) const noexcept {
    return func_.read(i);
}

Float AliasTable::PDF(const Uint &i) const noexcept {
    return select(*integral() > 0, func_at(i) / *integral(), 0.f);
}

Float AliasTable::PMF(const Uint &i) const noexcept {
    return select(*integral() > 0, func_at(i) / (*integral() * size()), 0.f);
}

Float AliasTable::combine(const Uint &index, const Float &u) const noexcept {
    Float ret = (index + u) / cast<float>(size());
    return ret;
}

pair<Uint, Float> AliasTable::offset_u_remapped(Float u, const Uint &size) const noexcept {
    u = u * size;
    Uint idx = min(cast<uint>(u), size - 1);
    u = min(u - idx, OneMinusEpsilon);
    Var alias_entry = table_.read(idx);
    idx = select(u < alias_entry.prob, idx, alias_entry.alias);
    Float u_remapped = select(u < alias_entry.prob,
                              min(u / alias_entry.prob, OneMinusEpsilon),
                              min((1 - u) / (1 - alias_entry.prob), OneMinusEpsilon));
    return {idx, u_remapped};
}

Uint AliasTable::sample_discrete(Float u, Float *pmf, Float *u_remapped) const noexcept {
    auto [offset, ur] = offset_u_remapped(u, size());
    if (pmf) {
        *pmf = PMF(offset);
    }
    if (u_remapped) {
        *u_remapped = ur;
    }
    return offset;
}

Float AliasTable::sample_continuous(Float u, Float *pdf, Uint *offset) const noexcept {
    auto [ofs, u_remapped] = offset_u_remapped(u, size());
    Float ret = (ofs + u_remapped) / cast<float>(size());
    if (pdf) {
        *pdf = PDF(ofs);
    }
    if (offset) {
        *offset = ofs;
    }
    return ret;
}

AliasTable2D::AliasTable2D()
    : marginal_(pipeline()->bindless_array()),
      conditional_v_tables_(pipeline()->bindless_array()),
      conditional_v_weights_(pipeline()->bindless_array()) {}

void AliasTable2D::clear() noexcept {
    marginal_.clear();
    conditional_v_tables_.clear();
    conditional_v_weights_.clear();
}

void AliasTable2D::build(vector<float> weights, uint2 res) noexcept {
    clear();
    vector<AliasTable> conditional_v;
    conditional_v.reserve(res.y);
    auto iter = weights.begin();
    for (int v = 0; v < res.y; ++v) {
        vector<float> func_v;
        func_v.insert(func_v.end(), iter, iter + res.x);
        iter += res.x;
        AliasTable alias_table(pipeline()->bindless_array());
        alias_table.build(ocarina::move(func_v));
        conditional_v.push_back(ocarina::move(alias_table));
    }

    vector<float> marginal_func;
    marginal_func.reserve(res.y);
    for (int v = 0; v < res.y; ++v) {
        marginal_func.push_back(conditional_v[v].integral().hv());
    }
    marginal_.build(ocarina::move(marginal_func));

    conditional_v_tables_.reserve(res.x * res.y);
    conditional_v_weights_.reserve(res.x * res.y);

    for (auto &alias_table : conditional_v) {
        conditional_v_tables_.insert(conditional_v_tables_.cend(),
                                     alias_table.table_.begin(),
                                     alias_table.table_.end());
        conditional_v_weights_.insert(conditional_v_weights_.cend(),
                                     alias_table.func_.begin(),
                                     alias_table.func_.end());
    }
    resolution_ = res;
}

void AliasTable2D::upload_immediately() noexcept {
    marginal_.upload_immediately();
    conditional_v_tables_.upload_immediately();
    conditional_v_weights_.upload_immediately();
}

void AliasTable2D::allocate(uint2 res) noexcept {
    uint num = res.x * res.y;
    // A change of radiance at the same grid size only replaces the contents.
    if (conditional_v_weights_.has_registered() && conditional_v_weights_.length().hv() == num &&
        marginal_.func_.length().hv() == res.y) return;
    marginal_.allocate(res.y);
    conditional_v_tables_.device_buffer() = pipeline()->device().create_buffer<AliasEntry>(num, "AliasTable2D::conditional_v_tables_");
    conditional_v_weights_.device_buffer() = pipeline()->device().create_buffer<float>(num, "AliasTable2D::conditional_v_weights_");
    conditional_v_tables_.register_single();
    conditional_v_weights_.register_single();
}

void AliasTable2D::prepare() noexcept {
    marginal_.prepare();
    conditional_v_tables_.reset_device_buffer_immediately(device(),
                                                          "AliasTable2D::conditional_v_tables_");
    conditional_v_weights_.reset_device_buffer_immediately(device(),
                                                           "AliasTable2D::conditional_v_weights_");
    conditional_v_tables_.upload_immediately();
    conditional_v_weights_.upload_immediately();

    conditional_v_weights_.register_single();
    conditional_v_tables_.register_single();
}

Float AliasTable2D::func_at(Uint2 coord) const noexcept {
    Uint idx = coord.y * resolution().x + coord.x;
    return conditional_v_weights_.read(idx);
}

Float AliasTable2D::PDF(Float2 p) const noexcept {
    Uint iu = clamp(cast<uint>(p.x * resolution().x), 0u, resolution().x - 1);
    Uint iv = clamp(cast<uint>(p.y * resolution().y), 0u, resolution().y - 1);
    return select(*integral() > 0, func_at(make_uint2(iu, iv)) / *integral(), 0.f);
}

EncodedData<float> AliasTable2D::integral() const noexcept {
    return marginal_.integral();
}

Float2 AliasTable2D::sample_continuous(Float2 u, Float *pdf, Uint2 *coord) const noexcept {
    // sample v
    Float pdf_v;
    Uint iv;
    Float fv = marginal_.sample_continuous(u.y, std::addressof(pdf_v), std::addressof(iv));

    // sample u
    Uint buffer_offset = resolution().x * iv;
    Float u_remapped;
    Uint iu = alias_detail::offset(buffer_offset, u.x, pipeline(),
                                   conditional_v_tables_.index_var(), resolution().x, &u_remapped);

    Float fu = (iu + u_remapped) / resolution().x;
    Float integral_u = marginal_.func_.read(iv);
    Float func_u = conditional_v_weights_.read(buffer_offset + iu);
    Float pdf_u = select(integral_u > 0, func_u / integral_u, 0.f);
    if (pdf) {
        *pdf = pdf_u * pdf_v;
    }
    if (coord) {
        *coord = make_uint2(iu, iv);
    }
    return make_float2(fu, fv);
}

}// namespace vision
