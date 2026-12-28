//
// Alias-table sampling distributions.
//

#pragma once

#include "gpu_runtime/runtime.h"
#include "base/node.h"
#include "base/using.h"

namespace vision {
struct AliasEntry {
    float prob;
    uint alias;
};
}// namespace vision

OC_STRUCT(vision, AliasEntry, prob, alias){};

namespace vision {

class AliasTable2D;

class AliasTable : public Node, public Encodable {
private:
    EncodedData<float> integral_{};
    RegistrableManaged<AliasEntry> table_;
    RegistrableManaged<float> func_;
    friend class AliasTable2D;

public:
    AliasTable();
    explicit AliasTable(GpuBindlessArray &bindless_array);
    [[nodiscard]] string_view impl_type() const noexcept override { return "alias"; }
    [[nodiscard]] string_view category() const noexcept override { return "alias_table"; }
    OC_ENCODABLE_FUNC(Encodable, integral_, table_, func_)
    void prepare() noexcept override;
    void clear() noexcept;
    void upload_immediately() noexcept override;
    void upload(Stream &stream) const noexcept { stream << table_.upload() << func_.upload(); }
    void build(vector<float> weights) noexcept;
    void allocate(uint num) noexcept;
    [[nodiscard]] EncodedData<float> integral() const noexcept { return integral_; }
    [[nodiscard]] const vector<AliasEntry> &host_table() const noexcept { return table_.host_buffer(); }
    [[nodiscard]] Uint size() const noexcept;
    [[nodiscard]] Float func_at(const Uint &i) const noexcept;
    [[nodiscard]] Float PDF(const Uint &i) const noexcept;
    [[nodiscard]] Float PMF(const Uint &i) const noexcept;
    [[nodiscard]] Float combine(const Uint &index, const Float &u) const noexcept;
    [[nodiscard]] pair<Uint, Float> offset_u_remapped(Float u, const Uint &size) const noexcept;
    [[nodiscard]] Uint sample_discrete(Float u, Float *pmf, Float *u_remapped) const noexcept;
    [[nodiscard]] Float sample_continuous(Float u, Float *pdf, Uint *offset) const noexcept;
};

class AliasTable2D : public Node, public Encodable {
private:
    AliasTable marginal_;
    RegistrableManaged<AliasEntry> conditional_v_tables_;
    RegistrableManaged<float> conditional_v_weights_;
    EncodedData<uint2> resolution_;

public:
    AliasTable2D();
    [[nodiscard]] string_view impl_type() const noexcept override { return "alias2d"; }
    [[nodiscard]] string_view category() const noexcept override { return "alias_table"; }
    OC_ENCODABLE_FUNC(Encodable, marginal_, conditional_v_tables_,
                      conditional_v_weights_, resolution_)
    [[nodiscard]] Uint2 resolution() const noexcept { return *resolution_; }
    void clear() noexcept;
    void build(vector<float> weights, uint2 res) noexcept;
    void upload_immediately() noexcept override;
    void allocate(uint2 res) noexcept;
    void prepare() noexcept override;
    [[nodiscard]] Float func_at(Uint2 coord) const noexcept;
    [[nodiscard]] Float PDF(Float2 p) const noexcept;
    [[nodiscard]] EncodedData<float> integral() const noexcept;
    [[nodiscard]] Float2 sample_continuous(Float2 u, Float *pdf, Uint2 *coord) const noexcept;
};

}// namespace vision
