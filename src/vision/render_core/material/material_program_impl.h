#pragma once
#include "principled_profile.h"
#include "base/mgr/alpha_sampler.h"
#include "base/mgr/pipeline.h"
#include "base/scattering/material_program.h"
#include "dsl/api/external.h"
#include OCARINA_SLANG(material_graph.slang)
#include <algorithm>
#include <array>

namespace vision::material_graph {
using namespace ocarina;
using Module = ocarina::shader_library::material_graph_slang;

// The row order also matches the GI receiver. No graph length, sampler index,
// channel choice or instance-specific lobe mask enters the generated code.
struct Record final : Encodable {
    EncodedData<float4> base, spec, sheen, coat, optics, surface;
    EncodedData<uint4> program;
    OC_ENCODABLE_FUNC(Encodable, base, spec, sheen, coat, optics, surface, program)
};

struct Parameters {
    Float4 base, spec, sheen, coat, optics, surface, normal;
};

class Program {
    enum Op : uint { Literal, Texture, Product, Mix, Gamma, Normal, Store };
    static constexpr uint registers = 16;
    vector<float4> words_;
    mutable RegistrableBuffer<float4> code_;
    mutable Record record_;
    mutable GpuBindlessArray *table_{};
    Profile profile_{Profile::Graph};
    bool enabled_{};
    bool normal_{};
    uint alpha_pc_{};

    void emit(Op op, uint dst, uint a = 0, uint b = 0, uint c = 0) {
        words_.push_back(make_float4(float(op), float(dst), float(a), float(b + registers * c)));
    }
    static float4 literal(const ShaderNodeSlot &slot) {
        const auto v = slot.average();
        if (v.empty()) throw std::invalid_argument("Empty material literal");
        return make_float4(v[0], v.size() > 1 ? v[1] : v[0], v.size() > 2 ? v[2] : v[0], 1.f);
    }
    void image(const ShaderNodeSlot &slot, uint reg, Pipeline &pipeline) {
        const auto *source = dynamic_cast<const AlphaImageSource *>(slot.node());
        if (!source) throw std::invalid_argument("Missing image descriptor");
        const auto &desc = source->alpha_descriptor();
        auto &tex = pipeline.image_pool().obtain_texture(desc, pipeline.geometry().bindless_array(), pipeline.device());
        auto uv = desc.parameter_set().contains("uv_transform")
            ? desc["uv_transform"].as_vector<float>() : std::vector<float>{};
        if (uv.size() != 9) uv = {1,0,0,0,1,0,0,0,1};
        const auto wrap = desc["wrap"].as_string("repeat");
        const float mode = wrap == "clamp" ? 1.f : wrap == "mirror" ? 2.f : wrap == "black" ? 3.f : 0.f;
        const auto size = tex.host_tex().resolution();
        emit(Texture, reg, slot.dim() == 1 ? slot.channel_mask() : 4u);
        words_.push_back(make_float4(uv[0], uv[1], uv[2], mode));
        words_.push_back(make_float4(uv[3], uv[4], uv[5], desc["filter"].as_string("bilinear") == "nearest" ? 1.f : 0.f));
        words_.push_back(make_float4(float(size.x), float(size.y), float(tex.index().hv()), desc["scale"].as_float(1.f)));
    }

    // Evaluate the subtree with the largest register demand first. Long
    // multiply chains need two registers regardless of their length.
    struct Tree {
        const ShaderNodeSlot *slot{};
        Op op{};
        uint demand{1};
        std::vector<Tree> args;
        std::array<uint,3> order{0,1,2};
    };
    static Tree parse(const ShaderNodeSlot &slot) {
        Tree tree{&slot};
        const auto type = slot.node()->impl_type();
        if (type == "number" || type == "constant") return tree;
        if (type == "image") { tree.op = Texture; return tree; }
        const auto *inputs = dynamic_cast<const ShaderNodeSlotSet *>(slot.node());
        auto add = [&](const char *key) {
            auto *child = inputs ? inputs->input_slot(key) : nullptr;
            if (!child || !child->valid()) throw std::invalid_argument("Missing graph operand");
            tree.args.push_back(parse(*child));
        };
        if (type == "math") { tree.op = Product; add("lhs"); add("rhs"); }
        else if (type == "mix") { tree.op = Mix; add("A"); add("B"); add("t"); }
        else if (type == "gamma") { tree.op = Gamma; add("color"); add("gamma"); }
        else if (type == "normal_map") { tree.op = Normal; add("color"); add("strength"); }
        else throw std::invalid_argument("Unsupported material graph operation");
        std::stable_sort(tree.order.begin(), tree.order.begin() + tree.args.size(),
            [&](uint a, uint b) { return tree.args[a].demand > tree.args[b].demand; });
        for (uint i = 0; i < tree.args.size(); ++i)
            tree.demand = std::max(tree.demand, i + tree.args[tree.order[i]].demand);
        return tree;
    }
    void compile(const Tree &tree, uint first, Pipeline &pipeline, bool base_color = false) {
        if (tree.op == Literal) {
            emit(Literal, first);
            words_.push_back(literal(*tree.slot));
        } else if (tree.op == Texture) {
            // The descriptor starts immediately after the texture opcode.
            if (base_color) alpha_pc_ = uint(words_.size()) + 1u;
            image(*tree.slot, first, pipeline);
        } else {
            std::array<uint,3> regs{};
            for (uint i = 0; i < tree.args.size(); ++i) {
                const auto k = tree.order[i];
                regs[k] = first + i;
                compile(tree.args[k], first + i, pipeline,
                        base_color && tree.op == Product && k == 0 && tree.args[k].op == Texture);
            }
            emit(tree.op, first, regs[0], regs[1], regs[2]);
        }
    }

public:
    [[nodiscard]] Profile profile() const { return profile_; }
    [[nodiscard]] bool enabled() const { return enabled_; }
    const Record &record() const { return record_; }
    void build(const Material &material, Pipeline &pipeline, bool two_sided) {
        // The Corona adapter emits RGB numbers, multiply, mix, gamma, image
        // (including procedural checkers), and tangent-space normal maps.
        static constexpr const char *outputs[] = {
            "color", "roughness", "spec_tint", "metallic", "sheen_tint", "sheen_weight",
            "coat_tint", "coat_weight", "ior", "anisotropic", "transmission_weight",
            "coat_ior", "sheen_roughness", "coat_roughness", "normal"};
        bool literals_or_base_image = true;
        float4 rows[6]{};
        rows[5].z = two_sided ? 1.f : 0.f;
        for (uint i = 0; i < std::size(outputs); ++i) {
            const auto *slot = material.input_slot(outputs[i]);
            if (!slot || !slot->valid()) {
                if (i == 14) continue;
                throw std::invalid_argument(outputs[i]);
            }
            const Tree tree = parse(*slot);
            if (tree.demand > registers) throw std::invalid_argument("Graph exceeds register capacity");
            if (tree.op == Literal && i != 14) {
                const auto value = literal(*slot);
                if (i < 8 && !(i & 1u)) {
                    auto &row = rows[i / 2];
                    row.x = value.x; row.y = value.y; row.z = value.z;
                } else if (i < 8) rows[i / 2].w = value.x;
                else rows[i / 4 + 2][i % 4] = value.x;
            } else {
                if (i != 0 || tree.op != Texture) literals_or_base_image = false;
                if (i == 14) normal_ = true;
                compile(tree, 0, pipeline, i == 0 && material.parameters().alpha_masked);
                emit(Store, i);
            }
        }
        profile_ = profile_for(literals_or_base_image, two_sided, rows[1].w, rows[4].z, rows[3].w, rows[2].w);
        record_.base = rows[0]; record_.spec = rows[1];
        record_.sheen = rows[2]; record_.coat = rows[3];
        record_.optics = rows[4]; record_.surface = rows[5];
        enabled_ = true;
    }

    void encode(RegistrableManaged<buffer_ty> &data, Device &device) const {
        const bool moved = table_ != data.bindless_array();
        table_ = data.bindless_array();
        uint index = 0;
        if (!words_.empty()) {
            if (moved || !code_.has_registered()) {
                code_.set_bindless_array(*table_);
                code_.super() = device.create_buffer<float4>(words_.size(), "Principled material program");
                code_.upload_immediately(words_.data());
                code_.register_single();
            }
            index = code_.index().hv();
        }
        record_.program.hv() = make_uint4(index, uint(words_.size()), uint(normal_), alpha_pc_);
        record_.encode(data);
    }

    // Alpha rays fetch only the original RGBA sample. This path also runs in
    // visibility kernels which otherwise never need a BSDF or graph stack.
    [[nodiscard]] Float opacity(const Float2 &uv) const {
        Uint4 meta = *record_.program;
        Float result = 1.f;
        $if(meta.w != 0u) {
            auto buffer = table_->buffer_var<float4>(meta.x);
            Float4 u = buffer.read(meta.w), v = buffer.read(meta.w + 1u);
            Float4 sampler = buffer.read(meta.w + 2u);
            Float4 coords = Module::graph_sample_uv(uv, u, v, sampler.xy());
            Float4 rgba = table_->tex3d_var(cast<uint>(sampler.z)).sample(4u, coords.xy()).as_vec4();
            result = rgba.w * coords.z * sampler.w;
        };
        return result;
    }

    [[nodiscard]] Parameters evaluate(const Float2 &uv) const {
        Parameters p{*record_.base, *record_.spec, *record_.sheen, *record_.coat,
                     *record_.optics, *record_.surface, make_float4(0.f, 0.f, 1.f, 0.f)};
        auto sample_image = [&](const Float4 &u, const Float4 &v, const Float4 &sampler, const Uint &channel) {
            Float4 coords = Module::graph_sample_uv(uv, u, v, sampler.xy());
            Float4 rgba = table_->tex3d_var(cast<uint>(sampler.z)).sample(4u, coords.xy()).as_vec4();
            return Module::graph_sample_value(rgba, coords.z * sampler.w, channel);
        };
        Uint4 meta = *record_.program;
        if (profile_ != Profile::Graph) {
            // The only possible instruction sequence here is Texture + Store(color).
            // Keep the image optional at runtime so constants and images share a case.
            $if(meta.y > 0u) {
                auto buffer = table_->buffer_var<float4>(meta.x);
                Uint4 inst = cast<uint4>(buffer.read(0u));
                Float4 result = sample_image(buffer.read(1u), buffer.read(2u), buffer.read(3u), inst.z);
                p.base = make_float4(result.xyz(), p.base.w);
            };
            return p;
        }
        $if(meta.y > 0u) {
            auto buffer = table_->buffer_var<float4>(meta.x);
            Var<array<float4, registers>> regs;
            Uint pc = 0u;
            $while(pc < meta.y) {
                Uint4 inst = cast<uint4>(buffer.read(pc));
                pc += 1u;
                $if(inst.x == uint(Store)) {
                    Float4 result = regs[0u];
                    $switch(inst.y) {
                        $case(0u) { p.base = make_float4(result.xyz(), p.base.w); $break; };
                        $case(1u) { p.base.w = result.x; $break; };
                        $case(2u) { p.spec = make_float4(result.xyz(), p.spec.w); $break; };
                        $case(3u) { p.spec.w = result.x; $break; };
                        $case(4u) { p.sheen = make_float4(result.xyz(), p.sheen.w); $break; };
                        $case(5u) { p.sheen.w = result.x; $break; };
                        $case(6u) { p.coat = make_float4(result.xyz(), p.coat.w); $break; };
                        $case(7u) { p.coat.w = result.x; $break; };
                        $case(8u) { p.optics.x = result.x; $break; };
                        $case(9u) { p.optics.y = result.x; $break; };
                        $case(10u) { p.optics.z = result.x; $break; };
                        $case(11u) { p.optics.w = result.x; $break; };
                        $case(12u) { p.surface.x = result.x; $break; };
                        $case(13u) { p.surface.y = result.x; $break; };
                        $case(14u) { p.normal = result; $break; };
                    };
                };
                $if(inst.x == uint(Literal)) {
                    regs[inst.y] = buffer.read(pc);
                    pc += 1u;
                };
                $if(inst.x == uint(Texture)) {
                    Float4 u = buffer.read(pc), v = buffer.read(pc + 1u), sampler = buffer.read(pc + 2u);
                    pc += 3u;
                    regs[inst.y] = sample_image(u, v, sampler, inst.z);
                };
                $if(inst.x >= uint(Product) && inst.x <= uint(Normal)) {
                    Float4 a = regs[inst.z], b = regs[inst.w % registers], t = regs[inst.w / registers];
                    regs[inst.y] = Module::graph_arithmetic(inst.x, a, b, t);
                };
            };
        };
        return p;
    }
};
} // namespace vision::material_graph
