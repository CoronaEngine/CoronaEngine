#include "gpu_contact_solver.h"
#include "gpu_performance.h"
#include "gpu_repeated_kernel.h"

#include <Horizon.h>
#include "dsl/dsl.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace Corona::Systems {
namespace {
using ocarina::Bool;
using ocarina::Float;
using ocarina::Uint;
using ocarina::dispatch_id;
using FloatBuffer = ocarina::Buffer<float>;
using UIntBuffer = ocarina::Buffer<std::uint32_t>;
using Floats = ocarina::BufferVar<float>;
using UInts = ocarina::BufferVar<std::uint32_t>;
using Vec = std::array<Float, 3>;
constexpr std::uint32_t threads = 64, reduction_width = 64;
constexpr std::uint32_t body_words = 17, contact_words = 13, result_words = 6;
static_assert(GpuContactSolverPipeline::max_contacts <= threads * 65535u);
static_assert(std::uint64_t(GpuContactSolverPipeline::max_bodies) * body_words * sizeof(float) <= 128u * 1024u * 1024u);
static_assert(sizeof(GpuContactSolverPipeline::Velocity) == 6 * sizeof(float));
static_assert(sizeof(GpuContactSolverPipeline::ContactResult) == result_words * sizeof(float));

Vec load3(const Floats& buffer, const Uint& base) {
    Vec result;
    for (std::uint32_t a = 0; a < 3; ++a) result[a] = buffer.read(base + a, false);
    return result;
}
Vec add(const Vec& a, const Vec& b) {
    Vec r;
    for (std::uint32_t k = 0; k < 3; ++k) r[k] = a[k] + b[k];
    return r;
}
Vec sub(const Vec& a, const Vec& b) {
    Vec r;
    for (std::uint32_t k = 0; k < 3; ++k) r[k] = a[k] - b[k];
    return r;
}
Vec mul(const Vec& a, const Float& scale) {
    Vec r;
    for (std::uint32_t k = 0; k < 3; ++k) r[k] = a[k] * scale;
    return r;
}
Vec neg(const Vec& a) {
    Vec r;
    for (std::uint32_t k = 0; k < 3; ++k) r[k] = 0.0f - a[k];
    return r;
}
Float dot3(const Vec& a, const Vec& b) {
    Float r;
    r = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    return r;
}
Vec cross3(const Vec& a, const Vec& b) {
    Vec r;
    r[0] = a[1] * b[2] - a[2] * b[1];
    r[1] = a[2] * b[0] - a[0] * b[2];
    r[2] = a[0] * b[1] - a[1] * b[0];
    return r;
}
void add_in_place(Vec& a, const Vec& b) {
    for (std::uint32_t k = 0; k < 3; ++k) a[k] = a[k] + b[k];
}
void clamp_speed(Vec& velocity, const Float& limit) {
    Float squared;
    squared = dot3(velocity, velocity);
    $if(squared > limit * limit) {
        Float scale;
        scale = limit / ocarina::sqrt(squared);
        for (auto& component : velocity) component = component * scale;
    }
}
Vec inertia_apply(const Floats& bodies, const Uint& base, const Vec& world) {
    // R * (diag(I^-1) * (transpose(R) * world)); packed R is column-major.
    Vec local, result;
    for (std::uint32_t a = 0; a < 3; ++a) {
        local[a] = bodies.read(base + 6u + 3u * a, false) * world[0] +
                   bodies.read(base + 7u + 3u * a, false) * world[1] +
                   bodies.read(base + 8u + 3u * a, false) * world[2];
        local[a] = local[a] * bodies.read(base + 3u + a, false);
    }
    for (std::uint32_t a = 0; a < 3; ++a)
        result[a] = bodies.read(base + 6u + a, false) * local[0] +
                    bodies.read(base + 9u + a, false) * local[1] +
                    bodies.read(base + 12u + a, false) * local[2];
    return result;
}

Vec project_axes(const Vec& v, const Uint& bits, unsigned shift) {
    Vec result;
    for (unsigned i = 0; i < 3; ++i) {
        result[i] = v[i];
        $if((bits & (1u << (shift + i))) != 0u) { result[i] = 0.0f; }
    }
    return result;
}

Vec constrained_inertia(const Floats& bodies, const Uint& base, const Vec& v, const Uint& bits) {
    // P I^-1 P is symmetric and respects world-axis angular locks both in the
    // effective mass and in the velocity update.
    return project_axes(inertia_apply(bodies, base, project_axes(v, bits, 5)), bits, 5);
}

// These references live only during the construction of the solve AST.
// The compiled kernel takes fresh buffer descriptors and scalars per iteration.
struct ContactStep {
    const Floats &bodies, &contacts;
    Floats &velocities, &results;
    const UInts &flags, &endpoints;
    const Uint& iteration;
    const Float &max_linear, &max_angular, &max_impulse, &friction, &static_friction,
                &inverse_dt, &restitution_threshold;

    void apply_impulse(Vec& va, Vec& vb, Vec& wa, Vec& wb, const Vec& impulse,
                       const Float& inv_a, const Float& inv_b, const Uint& bits_a, const Uint& bits_b,
                       const Uint& ba, const Uint& bb, const Vec& ra, const Vec& rb) {
        for (std::uint32_t axis = 0; axis < 3; ++axis) {
            $if((bits_a & (1u << (axis + 2u))) == 0u) { va[axis] = va[axis] + impulse[axis] * inv_a; }
            $if((bits_b & (1u << (axis + 2u))) == 0u) { vb[axis] = vb[axis] - impulse[axis] * inv_b; }
        }
        $if((bits_a & 3u) == 1u) { add_in_place(wa, constrained_inertia(bodies, ba, cross3(ra, impulse), bits_a)); }
        $if((bits_b & 3u) == 1u) { add_in_place(wb, constrained_inertia(bodies, bb, cross3(rb, neg(impulse)), bits_b)); }
    }
    void clamp_pair(Vec& va, Vec& vb, Vec& wa, Vec& wb, const Uint& bits_a, const Uint& bits_b) {
        $if((bits_a & 3u) == 1u) { clamp_speed(va, max_linear); clamp_speed(wa, max_angular); }
        $if((bits_b & 3u) == 1u) { clamp_speed(vb, max_linear); clamp_speed(wb, max_angular); }
    }
    void solve_contact(const Uint& index, Float& max_delta) {
        Uint a, b, ba, bb, ca, out, bits_a, bits_b;
        a = endpoints.read(index * 2u, false);
        b = endpoints.read(index * 2u + 1u, false);
        ba = a * body_words; bb = b * body_words;
        ca = index * contact_words; out = index * result_words;
        bits_a = flags.read(a, false); bits_b = flags.read(b, false);
        results.write(out + 2u, 0.0f, false);
        $if(((bits_a & 2u) == 0u) || ((bits_b & 2u) == 0u)) {
            Float inv_a, inv_b;
            inv_a = 0.0f; inv_b = 0.0f;
            $if((bits_a & 3u) == 1u) { inv_a = 1.0f / bodies.read(ba + 15u, false); }
            $if((bits_b & 3u) == 1u) { inv_b = 1.0f / bodies.read(bb + 15u, false); }
            results.write(out, inv_a, false);
            results.write(out + 1u, inv_b, false);
            auto n = load3(contacts, ca);
            auto point = load3(contacts, ca + 3u);
            auto ra = sub(point, load3(bodies, ba));
            auto rb = sub(point, load3(bodies, bb));
            auto va = load3(velocities, a * 6u);
            auto wa = load3(velocities, a * 6u + 3u);
            auto vb = load3(velocities, b * 6u);
            auto wb = load3(velocities, b * 6u + 3u);
            va = project_axes(va, bits_a, 2); vb = project_axes(vb, bits_b, 2);
            wa = project_axes(wa, bits_a, 5); wb = project_axes(wb, bits_b, 5);
            Vec before_wa, before_wb;
            for (std::uint32_t axis = 0; axis < 3; ++axis) {
                before_wa[axis] = wa[axis]; before_wb[axis] = wb[axis];
            }
            Float accumulated, accumulated_t, initial;
            accumulated = results.read(out + 3u, false);
            accumulated_t = results.read(out + 4u, false);
            initial = results.read(out + 5u, false);
            auto pa = add(va, cross3(wa, ra));
            auto pb = add(vb, cross3(wb, rb));
            add_in_place(pa, load3(contacts, ca + 6u));
            add_in_place(pb, load3(contacts, ca + 9u));
            $if(iteration == 0u) {
                // Restitution uses the incoming speed, before warm starting.
                initial = dot3(sub(pa, pb), n);
                results.write(out + 5u, initial, false);
                $if(accumulated > 0.0f) {
                    apply_impulse(va, vb, wa, wb, mul(n, 0.0f - accumulated), inv_a, inv_b, bits_a, bits_b, ba, bb, ra, rb);
                }
            }
            pa = add(add(va, cross3(wa, ra)), load3(contacts, ca + 6u));
            pb = add(add(vb, cross3(wb, rb)), load3(contacts, ca + 9u));
            Float vn;
            vn = dot3(sub(pa, pb), n);
            // n points A -> B, so positive vn is approach. A positive normal
            // multiplier pushes A along -n and B along +n. Separating contacts
            // must still solve so an excessive warm start can be removed.
            {
                auto ran = cross3(ra, n);
                auto rbn = cross3(rb, n);
                Float angular_a, angular_b, denominator;
                angular_a = 0.0f; angular_b = 0.0f;
                $if((bits_a & 3u) == 1u) { angular_a = dot3(ran, constrained_inertia(bodies, ba, ran, bits_a)); }
                $if((bits_b & 3u) == 1u) { angular_b = dot3(rbn, constrained_inertia(bodies, bb, rbn, bits_b)); }
                denominator = inv_a * dot3(n, project_axes(n, bits_a, 2)) +
                              inv_b * dot3(n, project_axes(n, bits_b, 2)) + angular_a + angular_b;
                $if(denominator > 1e-12f) {
                    Float target, raw, next, impulse;
                    target = 0.0f;
                    Float restitution;
                    restitution = (bodies.read(ba + 16u, false) + bodies.read(bb + 16u, false)) * 0.5f;
                    $if(initial > restitution_threshold) { target = (0.0f - restitution) * initial; }
                    $if(contacts.read(ca + 12u, false) < 0.0f) {
                        // A contact margin is not overlap: allow approach up to
                        // the actual surface instead of stopping at the margin.
                        target = (0.0f - contacts.read(ca + 12u, false)) * inverse_dt;
                    }
                    raw = (vn - target) / denominator;
                    next = ocarina::max(0.0f, accumulated + raw);
                    impulse = ocarina::max(0.0f - max_impulse, ocarina::min(max_impulse, next - accumulated));
                    accumulated = accumulated + impulse;
                    results.write(out + 2u, impulse, false);
                    apply_impulse(va, vb, wa, wb, mul(n, 0.0f - impulse), inv_a, inv_b, bits_a, bits_b, ba, bb, ra, rb);
                    clamp_pair(va, vb, wa, wb, bits_a, bits_b);
                    Float dv;
                    dv = ocarina::max(ocarina::abs(impulse) * inv_a, ocarina::abs(impulse) * inv_b);
                    max_delta = ocarina::max(max_delta, dv * dv);

                    // Tangential velocity intentionally excludes deformation
                    // surface velocity, matching the original CPU loop.
                    auto rel = sub(add(va, cross3(wa, ra)), add(vb, cross3(wb, rb)));
                    Float normal_speed, tangent_length, jt_abs;
                    normal_speed = dot3(rel, n);
                    auto tangent = sub(rel, mul(n, normal_speed));
                    tangent_length = ocarina::sqrt(dot3(tangent, tangent));
                    jt_abs = 0.0f;
                    $if(tangent_length > 1e-8f) {
                        Vec direction;
                        for (std::uint32_t axis = 0; axis < 3; ++axis) direction[axis] = tangent[axis] / tangent_length;
                        auto rat = cross3(ra, direction);
                        auto rbt = cross3(rb, direction);
                        Float tangent_a, tangent_b, tangent_denominator;
                        tangent_a = 0.0f; tangent_b = 0.0f;
                        $if((bits_a & 3u) == 1u) { tangent_a = dot3(rat, constrained_inertia(bodies, ba, rat, bits_a)); }
                        $if((bits_b & 3u) == 1u) { tangent_b = dot3(rbt, constrained_inertia(bodies, bb, rbt, bits_b)); }
                        tangent_denominator = inv_a * dot3(direction, project_axes(direction, bits_a, 2)) +
                                              inv_b * dot3(direction, project_axes(direction, bits_b, 2)) + tangent_a + tangent_b;
                        $if(tangent_denominator > 1e-12f) {
                            Float slip, free_impulse, coefficient, cap, next_t, impulse_t;
                            slip = dot3(rel, direction);
                            free_impulse = (0.0f - slip) / tangent_denominator;
                            coefficient = friction;
                            $if(tangent_length < 0.02f) { coefficient = static_friction; }
                            cap = coefficient * accumulated;
                            next_t = ocarina::max(0.0f - cap, ocarina::min(cap, accumulated_t + free_impulse));
                            impulse_t = next_t - accumulated_t;
                            accumulated_t = next_t;
                            jt_abs = ocarina::abs(impulse_t);
                            apply_impulse(va, vb, wa, wb, mul(direction, impulse_t), inv_a, inv_b, bits_a, bits_b, ba, bb, ra, rb);
                        }
                    }
                    clamp_pair(va, vb, wa, wb, bits_a, bits_b);
                    $if(jt_abs > 0.0f) {
                        dv = ocarina::max(jt_abs * inv_a, jt_abs * inv_b);
                        max_delta = ocarina::max(max_delta, dv * dv);
                    }
                }
            }
            // Angular impulses can move the contact substantially even when
            // inverse mass is tiny. Use contact-speed units for convergence.
            auto angular_delta_a = cross3(sub(wa, before_wa), ra);
            auto angular_delta_b = cross3(sub(wb, before_wb), rb);
            max_delta = ocarina::max(max_delta, ocarina::max(dot3(angular_delta_a, angular_delta_a), dot3(angular_delta_b, angular_delta_b)));
            // Fixed/kinematic/sleeping endpoints are read-only and may be shared
            // by independent islands. Never race on their velocity records.
            for (std::uint32_t axis = 0; axis < 3; ++axis) {
                $if((bits_a & 3u) == 1u) {
                    velocities.write(a * 6u + axis, va[axis], false);
                    velocities.write(a * 6u + axis + 3u, wa[axis], false);
                }
                $if((bits_b & 3u) == 1u) {
                    velocities.write(b * 6u + axis, vb[axis], false);
                    velocities.write(b * 6u + axis + 3u, wb[axis], false);
                }
            }
            results.write(out + 3u, accumulated, false);
            results.write(out + 4u, accumulated_t, false);
        }
    }
};

struct ContactKernels {
    MechanicsKernel<FloatBuffer, UIntBuffer, FloatBuffer> gather;
    RepeatedMechanicsKernel<FloatBuffer, FloatBuffer, FloatBuffer, FloatBuffer, FloatBuffer,
                    UIntBuffer, UIntBuffer, UIntBuffer, UIntBuffer, UIntBuffer,
                    std::uint32_t, float, float, float, float, float, float, float> solve;
    RepeatedMechanicsKernel<FloatBuffer, FloatBuffer, UIntBuffer, std::uint32_t, std::uint32_t, float> reduce;

    ContactKernels() {
        gather.compile("mechanics-contact-gather", [](Floats source, UInts indices, Floats velocities) {
            const Uint body = dispatch_id();
            const Uint input_base = indices.read(body, false) * 6u;
            const Uint output_base = body * 6u;
            for (std::uint32_t axis = 0; axis < 6; ++axis)
                velocities.write(output_base + axis, source.read(input_base + axis, false), false);
        });

        // The CPU order is authoritative within each island. Only independent
        // islands run concurrently, and every iteration observes the same gate.
        solve.compile("mechanics-contact-solve",
                      [](Floats bodies, Floats contacts, Floats velocities, Floats results, Floats maxima,
                         UInts flags, UInts endpoints, UInts order, UInts offsets, UInts control,
                         Uint iteration, Float max_linear, Float max_angular, Float max_impulse,
                         Float friction, Float static_friction, Float inverse_dt, Float restitution_threshold) {
            const Uint island = dispatch_id();
            $if(control.read(0u, false) != 0u) {
                ContactStep step{bodies, contacts, velocities, results, flags, endpoints, iteration,
                                 max_linear, max_angular, max_impulse, friction, static_friction,
                                 inverse_dt, restitution_threshold};
                Uint k = offsets.read(island, false);
                const Uint end = offsets.read(island + 1u, false);
                Float max_delta = 0.f;
                $while(k < end) {
                    const Uint index = order.read(k, false);
                    step.solve_contact(index, max_delta);
                    ++k;
                }
                maxima.write(island, max_delta, false);
            }
        });

        // The dispatch size is the number of chunks, not the input length.
        // Only the last reduction level updates the global continuation state.
        reduce.compile("mechanics-contact-reduce",
                       [](Floats input, Floats output, UInts control, Uint count,
                          Uint final_level, Float threshold_squared) {
            const Uint lane = dispatch_id();
            const Uint begin = lane * reduction_width;
            $if(begin < count && control.read(0u, false) != 0u) {
                Float maximum = 0.f;
                Uint k = begin;
                const Uint end = ocarina::min(begin + reduction_width, count);
                $while(k < end) {
                    maximum = ocarina::max(maximum, input.read(k, false));
                    ++k;
                }
                output.write(lane, maximum, false);
                $if(final_level != 0u) {
                    control.write(1u, control.read(1u, false) + 1u, false);
                    $if(maximum < threshold_squared) { control.write(0u, 0u, false); }
                }
            }
        });
    }
};

struct Workspace {
    std::size_t capacity{};
    HardwareBuffer data;
    void ensure(std::size_t words, bool host_visible = false) {
        words = std::max<std::size_t>(1, words);
        if (capacity >= words && capacity <= std::max<std::size_t>(4096, words * 4)) return;
        if (words > UINT32_MAX) throw std::length_error("GPU word count exceeds Horizon's limit");
        const auto count = static_cast<uint32_t>(words);
        constexpr auto usage = HardwareBuffer::Usage::StorageBuffer;
        data = host_visible ? HardwareBuffer(count, sizeof(float), usage)
                            : HardwareBuffer::deviceLocal(count, sizeof(float), usage);
        capacity = words;
    }
};
template <std::size_t N>
void finite(const std::array<float, N>& values) {
    for (float value : values)
        if (!std::isfinite(value)) throw std::invalid_argument("GPU contact solver requires finite state");
}
void nonnegative(float value) {
    if (!std::isfinite(value) || value < 0.0f) throw std::invalid_argument("Invalid GPU contact solver parameter");
}
template <std::size_t N>
void append(std::vector<float>& target, const std::array<float, N>& value) {
    target.insert(target.end(), value.begin(), value.end());
}
void validate(std::span<const GpuContactSolverPipeline::Body> bodies,
              std::span<const GpuContactSolverPipeline::Contact> contacts, const GpuContactSolverPipeline::Params& p,
              bool resident_velocities) {
    if (bodies.size() > GpuContactSolverPipeline::max_bodies || contacts.size() > GpuContactSolverPipeline::max_contacts)
        throw std::length_error("GPU contact solver batch exceeds storage, dispatch or indexing limit");
    nonnegative(p.max_linear_speed); nonnegative(p.max_angular_speed); nonnegative(p.max_impulse);
    nonnegative(p.friction); nonnegative(p.static_friction); nonnegative(p.early_exit_velocity);
    nonnegative(p.restitution_threshold);
    if (!std::isfinite(p.dt) || p.dt <= 0 || !std::isfinite(1.0f / p.dt))
        throw std::invalid_argument("GPU contact solver requires a positive finite timestep");
    if (p.iterations == 0 || p.iterations > 8) throw std::invalid_argument("GPU contact solver requires 1 to 8 iterations");
    for (const auto& body : bodies) {
        if (!resident_velocities) { finite(body.velocity); finite(body.angular_velocity); }
        finite(body.center); finite(body.inertia_inv); finite(body.rotation);
        if (!std::isfinite(body.mass) || !std::isfinite(body.restitution) ||
            (body.dynamic && !body.sleeping && body.mass <= 0.0f))
            throw std::invalid_argument("Invalid GPU contact solver body mass or restitution");
    }
    for (const auto& contact : contacts) {
        if (contact.a >= bodies.size() || contact.b >= bodies.size() || contact.a == contact.b)
            throw std::invalid_argument("Invalid GPU contact solver endpoints");
        finite(contact.normal); finite(contact.point); finite(contact.surface_a); finite(contact.surface_b);
        if (!std::isfinite(contact.penetration) || !std::isfinite(contact.accumulated_j) || !std::isfinite(contact.accumulated_jt))
            throw std::invalid_argument("Invalid GPU contact solver contact state");
    }
}

struct Islands {
    std::vector<std::uint32_t> order, offsets;
    Islands(std::span<const GpuContactSolverPipeline::Body> bodies, std::span<const GpuContactSolverPipeline::Contact> contacts) {
        const auto body_count = bodies.size();
        const auto writable = [&](std::uint32_t i) { return bodies[i].dynamic && !bodies[i].sleeping; };
        std::vector<std::uint32_t> parent(body_count), sizes(body_count, 1);
        std::iota(parent.begin(), parent.end(), 0u);
        const auto find = [&](std::uint32_t index) {
            while (parent[index] != index) { parent[index] = parent[parent[index]]; index = parent[index]; }
            return index;
        };
        for (const auto& contact : contacts) {
            // Sharing an immutable ground/platform is not a dependency between
            // dynamic bodies. Only writable endpoints join an island.
            if (!writable(contact.a) || !writable(contact.b)) continue;
            auto a = find(contact.a), b = find(contact.b);
            if (a != b) {
                if (sizes[a] < sizes[b]) std::swap(a, b);
                parent[b] = a; sizes[a] += sizes[b];
            }
        }
        constexpr auto missing = std::numeric_limits<std::uint32_t>::max();
        std::vector<std::uint32_t> root_to_island(body_count, missing), contact_islands(contacts.size());
        std::vector<std::uint32_t> counts;
        for (std::size_t i = 0; i < contacts.size(); ++i) {
            const auto& contact = contacts[i];
            if (!writable(contact.a) && !writable(contact.b)) {
                contact_islands[i] = static_cast<std::uint32_t>(counts.size());
                counts.push_back(1);
                continue;
            }
            auto& island = root_to_island[find(writable(contact.a) ? contact.a : contact.b)];
            if (island == missing) { island = static_cast<std::uint32_t>(counts.size()); counts.push_back(0); }
            contact_islands[i] = island; ++counts[island];
        }
        offsets.resize(counts.size() + 1);
        for (std::size_t i = 0; i < counts.size(); ++i) offsets[i + 1] = offsets[i] + counts[i];
        auto cursor = offsets;
        order.resize(contacts.size());
        // Stable insertion preserves original contact ordering within each island.
        for (std::uint32_t i = 0; i < contacts.size(); ++i) order[cursor[contact_islands[i]]++] = i;
    }
};
}  // namespace

#ifdef CORONA_MECHANICS_EMBED_SPIRV
void precompile_contact_solver() {
    ContactKernels{};
}
#endif

struct GpuContactSolverPipeline::Impl {
    HardwareExecutor executor;
    ContactKernels kernels;
    Workspace bodies, contacts, velocities, results, flags, endpoints, order, offsets, control, maxima, source_indices;
    std::array<Workspace, 2> reductions;
    Workspace upload_floats, upload_uints, readback, velocity_readback;
    bool poisoned{};
    std::uint32_t valid_velocity_count{};
    std::uint64_t submissions{};
    struct Recording {
        Impl& owner;
        int exceptions{std::uncaught_exceptions()};
        ~Recording() { if (std::uncaught_exceptions() > exceptions) owner.poisoned = true; }
    };
    void usable() const {
        if (poisoned) throw std::runtime_error("GPU contact solver submission is unconfirmed");
    }
    void finish(HardwareExecutor& stream) {
        poisoned = true;
        {
            GpuPerformance::OperationScope timing{GpuPerformance::Operation::Commit};
            stream.commit();
        }
        ++submissions;
        {
            GpuPerformance::OperationScope timing{GpuPerformance::Operation::Wait};
            stream.wait();
        }
        poisoned = false;
    }
    Result run(std::span<const Body> input_bodies, std::span<const Contact> input_contacts, const Params& p, bool device_only,
               const GpuRigidVelocityView* source = nullptr, std::span<const std::uint32_t> indices = {}) {
        GpuPerformance::Scope performance{"solver"};
        GpuPerformance::record_work_items(input_contacts.size());
        valid_velocity_count = 0;
        usable();
        validate(input_bodies, input_contacts, p, source != nullptr);
        if (source) {
            if (source->readiness) source->readiness->check();
            if (indices.size() != input_bodies.size())
                throw std::invalid_argument("GPU contact solver requires one source index per body");
            if (source->count > max_bodies)
                throw std::length_error("GPU contact solver source exceeds storage or indexing limit");
            if ((!input_bodies.empty() || source->count != 0u) &&
                (!source->buffer || source->buffer.getElementCount() * source->buffer.getElementSize() < std::uint64_t(source->count) * 6u * sizeof(float)))
                throw std::invalid_argument("GPU contact solver requires a valid velocity source");
            // Check before ensure: resizing our workspace must not make a
            // retained view of its old storage appear to be an independent source.
            if (source->buffer && source->buffer == velocities.data)
                throw std::invalid_argument("GPU contact solver source must not alias its velocity buffer");
            for (const auto index : indices)
                if (index >= source->count)
                    throw std::out_of_range("GPU contact solver source index is out of range");
        }
        Result result;
        if (input_contacts.empty() && !device_only) {
            result.bodies.reserve(input_bodies.size());
            for (const auto& body : input_bodies) result.bodies.push_back({body.velocity, body.angular_velocity});
            return result;
        }
        if (input_bodies.empty()) return result;

        std::vector<float> float_upload;
        float_upload.reserve(input_bodies.size() * (body_words + (source ? 0u : 6u)) + input_contacts.size() * (contact_words + result_words));
        if (!source)
            for (const auto& body : input_bodies) { append(float_upload, body.velocity); append(float_upload, body.angular_velocity); }
        const auto body_offset = float_upload.size();
        for (const auto& body : input_bodies) {
            append(float_upload, body.center); append(float_upload, body.inertia_inv); append(float_upload, body.rotation);
            float_upload.push_back(body.mass); float_upload.push_back(body.restitution);
        }
        const auto contact_offset = float_upload.size();
        for (const auto& contact : input_contacts) {
            append(float_upload, contact.normal); append(float_upload, contact.point);
            append(float_upload, contact.surface_a); append(float_upload, contact.surface_b);
            float_upload.push_back(contact.penetration);
        }
        const auto result_offset = float_upload.size();
        for (const auto& contact : input_contacts) {
            float_upload.insert(float_upload.end(), {0, 0, 0, contact.accumulated_j, contact.accumulated_jt, 0});
        }
        Islands islands(input_bodies, input_contacts);
        const auto island_count = static_cast<std::uint32_t>(islands.offsets.size() - 1u);
        std::vector<std::uint32_t> uint_upload;
        uint_upload.reserve(input_bodies.size() + input_contacts.size() * 3u + islands.offsets.size() + 2u + indices.size());
        for (const auto& body : input_bodies) uint_upload.push_back(std::uint32_t(body.dynamic) | (std::uint32_t(body.sleeping) << 1u) |
            (std::uint32_t(body.linear_lock & 7u) << 2u) | (std::uint32_t(body.angular_lock & 7u) << 5u));
        const auto endpoints_offset = uint_upload.size();
        for (const auto& contact : input_contacts) { uint_upload.push_back(contact.a); uint_upload.push_back(contact.b); }
        const auto order_offset = uint_upload.size();
        uint_upload.insert(uint_upload.end(), islands.order.begin(), islands.order.end());
        const auto offsets_offset = uint_upload.size();
        uint_upload.insert(uint_upload.end(), islands.offsets.begin(), islands.offsets.end());
        const auto control_offset = uint_upload.size();
        uint_upload.insert(uint_upload.end(), {1u, 0u});
        const auto source_indices_offset = uint_upload.size();
        uint_upload.insert(uint_upload.end(), indices.begin(), indices.end());

        velocities.ensure(input_bodies.size() * 6u);
        if (source) source_indices.ensure(indices.size());
        bodies.ensure(input_bodies.size() * body_words);
        contacts.ensure(input_contacts.size() * contact_words);
        results.ensure(input_contacts.size() * result_words);
        flags.ensure(input_bodies.size());
        endpoints.ensure(input_contacts.size() * 2u);
        order.ensure(input_contacts.size()); offsets.ensure(islands.offsets.size());
        control.ensure(2); maxima.ensure(island_count);
        for (auto& workspace : reductions) workspace.ensure((island_count + reduction_width - 1u) / reduction_width);
        upload_floats.ensure(float_upload.size(), /*host_visible=*/true);
        upload_uints.ensure(uint_upload.size(), /*host_visible=*/true);
        const auto contact_result_words = input_contacts.size() * result_words;
        const auto velocity_result_words = device_only ? 0u : input_bodies.size() * 6u;
        readback.ensure(contact_result_words + velocity_result_words + 1u, /*host_visible=*/true);
        if (!upload_floats.data.copyFromData(float_upload.data(), std::span(float_upload).size_bytes()) ||
            !upload_uints.data.copyFromData(uint_upload.data(), std::span(uint_upload).size_bytes()))
            throw std::runtime_error("GPU contact solver upload failed");
        {
            Recording recording{*this};
            auto& stream = executor;
            const auto copy = [&](const Workspace& from, const Workspace& to, std::size_t begin, std::size_t count) {
                if (count) {
                    GpuPerformance::record_upload(count * sizeof(float));
                    stream << from.data.copyTo(to.data, begin * sizeof(float), 0, count * sizeof(float));
                }
            };
            if (source) {
                copy(upload_uints, source_indices, source_indices_offset, indices.size());
                kernels.gather.record(stream, static_cast<std::uint32_t>(input_bodies.size()),
                                      source->buffer, source_indices.data, velocities.data);
            } else {
                copy(upload_floats, velocities, 0, input_bodies.size() * 6u);
            }
            if (!input_contacts.empty()) {
                copy(upload_floats, bodies, body_offset, input_bodies.size() * body_words);
                copy(upload_floats, contacts, contact_offset, input_contacts.size() * contact_words);
                copy(upload_floats, results, result_offset, contact_result_words);
                copy(upload_uints, flags, 0, input_bodies.size());
                copy(upload_uints, endpoints, endpoints_offset, input_contacts.size() * 2u);
                copy(upload_uints, order, order_offset, input_contacts.size());
                copy(upload_uints, offsets, offsets_offset, islands.offsets.size());
                copy(upload_uints, control, control_offset, 2u);
                const float threshold_squared = p.early_exit_velocity * p.early_exit_velocity;
                for (std::uint32_t iteration = 0; iteration < p.iterations; ++iteration) {
                    kernels.solve.record(stream, iteration, island_count, bodies.data, contacts.data, velocities.data,
                                         results.data, maxima.data, flags.data, endpoints.data, order.data,
                                         offsets.data, control.data, iteration, p.max_linear_speed,
                                         p.max_angular_speed, p.max_impulse, p.friction, p.static_friction,
                                         1.0f / p.dt, p.restitution_threshold);
                    std::uint32_t reduction_count = island_count, destination = 0;
                    HardwareBuffer reduction_input = maxima.data;
                    std::size_t reduction_pass = 0;
                    do {
                        const auto groups = (reduction_count + reduction_width - 1u) / reduction_width;
                        kernels.reduce.record(stream, reduction_pass++, groups, reduction_input, reductions[destination].data,
                                              control.data, reduction_count, groups == 1 ? 1u : 0u,
                                              threshold_squared);
                        reduction_input = reductions[destination].data;
                        destination ^= 1u;
                        reduction_count = groups;
                    } while (reduction_count > 1u);
                }
                GpuPerformance::record_readback((contact_result_words + velocity_result_words) * sizeof(float) + sizeof(std::uint32_t));
                stream << results.data.copyTo(readback.data, 0, 0, contact_result_words * sizeof(float));
                if (!device_only)
                    stream << velocities.data.copyTo(readback.data, 0, contact_result_words * sizeof(float), velocity_result_words * sizeof(float));
                stream << control.data.copyTo(readback.data, sizeof(std::uint32_t),
                                              (contact_result_words + velocity_result_words) * sizeof(float), sizeof(std::uint32_t));
            }
            finish(stream);
        }
        if (!input_contacts.empty()) {
            std::vector<std::byte> bytes((contact_result_words + velocity_result_words + 1u) * sizeof(float));
            if (!readback.data.copyToData(bytes)) throw std::runtime_error("GPU contact solver readback failed");
            result.contacts.resize(input_contacts.size());
            std::memcpy(result.contacts.data(), bytes.data(), contact_result_words * sizeof(float));
            if (!device_only) {
                result.bodies.resize(input_bodies.size());
                std::memcpy(result.bodies.data(), bytes.data() + contact_result_words * sizeof(float), velocity_result_words * sizeof(float));
            }
            std::memcpy(&result.iterations, bytes.data() + (contact_result_words + velocity_result_words) * sizeof(float), sizeof(std::uint32_t));
        }
        valid_velocity_count = static_cast<std::uint32_t>(input_bodies.size());
        return result;
    }
};

GpuContactSolverPipeline::GpuContactSolverPipeline() : impl_(std::make_unique<Impl>()) {}
GpuContactSolverPipeline::~GpuContactSolverPipeline() = default;
GpuContactSolverPipeline::Result GpuContactSolverPipeline::solve(std::span<const Body> bodies, std::span<const Contact> contacts, const Params& p) {
    return impl_->run(bodies, contacts, p, false);
}
GpuContactSolverPipeline::Result GpuContactSolverPipeline::solve_device(std::span<const Body> bodies, std::span<const Contact> contacts, const Params& p) {
    return impl_->run(bodies, contacts, p, true);
}
GpuContactSolverPipeline::Result GpuContactSolverPipeline::solve_from_velocities(
    std::span<const Body> metadata, std::span<const Contact> contacts, const Params& p,
    const GpuRigidVelocityView& source, std::span<const std::uint32_t> source_indices) {
    return impl_->run(metadata, contacts, p, true, &source, source_indices);
}
GpuRigidVelocityView GpuContactSolverPipeline::velocity_view() const noexcept {
    return impl_->valid_velocity_count ? GpuRigidVelocityView{impl_->velocities.data, impl_->valid_velocity_count} : GpuRigidVelocityView{};
}
std::vector<GpuContactSolverPipeline::Velocity> GpuContactSolverPipeline::readback_velocities() {
    GpuPerformance::Scope performance{"solver.velocities_readback"};
    impl_->usable();
    std::vector<Velocity> result(impl_->valid_velocity_count);
    if (result.empty()) return result;
    impl_->velocity_readback.ensure(result.size() * 6u, /*host_visible=*/true);
    {
        Impl::Recording recording{*impl_};
        auto& stream = impl_->executor;
        GpuPerformance::record_readback(result.size() * sizeof(Velocity));
        stream << impl_->velocities.data.copyTo(impl_->velocity_readback.data, 0, 0, result.size() * sizeof(Velocity));
        impl_->finish(stream);
    }
    if (!impl_->velocity_readback.data.copyToData(std::span(result)))
        throw std::runtime_error("GPU contact solver velocity readback failed");
    return result;
}
std::uint64_t GpuContactSolverPipeline::submission_count() const noexcept { return impl_->submissions; }
}  // namespace Corona::Systems
