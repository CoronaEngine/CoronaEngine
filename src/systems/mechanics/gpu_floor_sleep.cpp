#include "gpu_floor_sleep.h"
#include "gpu_performance.h"
#include "gpu_compute_pipeline.h"

#include <Horizon.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <exception>
#include <limits>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>

namespace Corona::Systems {
namespace {
using ocarina::BufferVar;
using ocarina::Float;
using ocarina::Uint;
using ocarina::dispatch_id;
using Floats = ocarina::Buffer<float>;
using UInts = ocarina::Buffer<std::uint32_t>;
using Vec = std::array<Float, 3>;
constexpr std::uint32_t threads = 64, floor_words = 20;
static_assert(GpuFloorSleepPipeline::max_bodies <= threads * 65535u);
static_assert(std::uint64_t(GpuFloorSleepPipeline::max_bodies) * floor_words * sizeof(float) <= 128u * 1024u * 1024u);
static_assert(sizeof(GpuFloorSleepPipeline::Velocity) == 6u * sizeof(float));

Vec load3(const BufferVar<float>& buffer, const Uint& base) {
    Vec result;
    for (std::uint32_t a = 0; a < 3; ++a) result[a] = buffer.read(base + a, false);
    return result;
}
Vec cross3(const Vec& a, const Vec& b) {
    Vec result;
    result[0] = a[1] * b[2] - a[2] * b[1];
    result[1] = a[2] * b[0] - a[0] * b[2];
    result[2] = a[0] * b[1] - a[1] * b[0];
    return result;
}
Float dot3(const Vec& a, const Vec& b) {
    Float result;
    result = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    return result;
}
Vec inertia_apply(const BufferVar<float>& input, const Uint& base, const Vec& world) {
    Vec local, result;
    for (std::uint32_t a = 0; a < 3; ++a) {
        local[a] = input.read(base + 9u + 3u * a, false) * world[0] +
                   input.read(base + 10u + 3u * a, false) * world[1] +
                   input.read(base + 11u + 3u * a, false) * world[2];
        local[a] = local[a] * input.read(base + 3u + a, false);
    }
    for (std::uint32_t a = 0; a < 3; ++a)
        result[a] = input.read(base + 9u + a, false) * local[0] +
                    input.read(base + 12u + a, false) * local[1] +
                    input.read(base + 15u + a, false) * local[2];
    return result;
}
void apply_angular(Vec& angular, const Vec& change, const Uint& bits) {
    for (std::uint32_t a = 0; a < 3; ++a) {
        $if((bits & (1u << (5u + a))) == 0u) { angular[a] = angular[a] + change[a]; };
    }
}

struct FloorKernel {
    MechanicsKernel<Floats, UInts, Floats, Floats, Floats, std::uint32_t,
                    float, float, float, float, float, float, float, float, float> pipeline;

    FloorKernel() {
        pipeline.compile("mechanics-floor-evaluate", [](
            BufferVar<float> inputs, BufferVar<std::uint32_t> info, BufferVar<float> velocities,
            BufferVar<float> candidates, BufferVar<float> metadata, Uint count,
            Float floor_y, Float floor_eps, Float restitution, Float gravity_y, Float dt,
            Float low_velocity, Float zero_velocity, Float friction, Float static_friction) {
            Uint i = dispatch_id();
            $if(i < count) {
                Uint base, body, bits;
                base = i * floor_words;
                body = info.read(i * 2u, false);
                bits = info.read(i * 2u + 1u, false);
                auto v = load3(velocities, body * 6u);
                auto w = load3(velocities, body * 6u + 3u);
                Float contact, delta_y, reset_timer, level;
                contact = 0.0f; delta_y = 0.0f; reset_timer = 0.0f;
                level = floor_y + floor_eps;
                $if(((bits & 1u) != 0u) && (inputs.read(base + 19u, false) < level)) {
                    contact = 1.0f;
                    $if((bits & 8u) == 0u) { delta_y = level - inputs.read(base + 19u, false); };
                    Float mass, inverse_mass;
                    mass = inputs.read(base + 18u, false);
                    inverse_mass = 0.0f;
                    $if(mass > 0.001f) { inverse_mass = 1.0f / mass; };
                    Vec r;
                    r[0] = 0.0f; r[1] = level - inputs.read(base + 1u, false); r[2] = 0.0f;
                    $if((bits & 2u) != 0u) {
                        r[0] = inputs.read(base + 6u, false) - inputs.read(base, false);
                        r[2] = inputs.read(base + 8u, false) - inputs.read(base + 2u, false);
                    };
                    auto rotation_velocity = cross3(w, r);
                    Vec point_velocity;
                    for (std::uint32_t a = 0; a < 3; ++a) point_velocity[a] = v[a] + rotation_velocity[a];
                    Float normal_impulse;
                    normal_impulse = 0.0f;
                    $if((bits & 8u) == 0u) {
                        Vec normal;
                        normal[0] = 0.0f; normal[1] = 1.0f; normal[2] = 0.0f;
                        auto rxn = cross3(r, normal);
                        Float denominator;
                        denominator = inverse_mass + dot3(rxn, inertia_apply(inputs, base, rxn)) + 1e-8f;
                        $if(point_velocity[1] < 0.0f) {
                            Float bounce;
                            bounce = 0.0f;
                            // Resting support cancels this step's gravity. It
                            // is not a new impact that should bounce or reset
                            // the sleep timer on every fixed step.
                            $if(point_velocity[1] < 0.0f -
                                (abs(gravity_y) * dt + max(low_velocity, zero_velocity))) {
                                bounce = restitution;
                                reset_timer = 1.0f;
                            };
                            normal_impulse = (0.0f - (1.0f + bounce)) * point_velocity[1] / denominator;
                            v[1] = v[1] + normal_impulse * inverse_mass;
                            Vec impulse;
                            impulse[0] = 0.0f; impulse[1] = normal_impulse; impulse[2] = 0.0f;
                            apply_angular(w, inertia_apply(inputs, base, cross3(r, impulse)), bits);
                        };
                    };
                    // The original floor response uses the contact velocity
                    // captured BEFORE the normal impulse for tangential friction.
                    Float tangent_length;
                    tangent_length = sqrt(point_velocity[0] * point_velocity[0] + point_velocity[2] * point_velocity[2]);
                    $if(tangent_length > 1e-6f) {
                        Vec tangent;
                        tangent[0] = point_velocity[0] / tangent_length; tangent[1] = 0.0f;
                        tangent[2] = point_velocity[2] / tangent_length;
                        auto rxt = cross3(r, tangent);
                        Float denominator, free_impulse, coefficient, cap, jt;
                        denominator = inverse_mass + dot3(rxt, inertia_apply(inputs, base, rxt)) + 1e-8f;
                        free_impulse = (0.0f - tangent_length) / denominator;
                        coefficient = friction;
                        $if(tangent_length < 0.02f) { coefficient = static_friction; };
                        cap = coefficient * max(normal_impulse, mass * abs(gravity_y) * dt);
                        jt = max(0.0f - cap, min(cap, free_impulse));
                        $if((bits & 4u) == 0u) { v[0] = v[0] + tangent[0] * jt * inverse_mass; };
                        $if((bits & 16u) == 0u) { v[2] = v[2] + tangent[2] * jt * inverse_mass; };
                        Vec impulse;
                        impulse[0] = tangent[0] * jt; impulse[1] = 0.0f; impulse[2] = tangent[2] * jt;
                        apply_angular(w, inertia_apply(inputs, base, cross3(r, impulse)), bits);
                    };
                };
                for (std::uint32_t a = 0; a < 3; ++a) {
                    candidates.write(i * 7u + a, v[a], false);
                    candidates.write(i * 7u + a + 3u, w[a], false);
                }
                candidates.write(i * 7u + 6u, reset_timer, false);
                metadata.write(i * 2u, delta_y, false);
                metadata.write(i * 2u + 1u, contact, false);
            };
        });
    }
};

struct CommitKernel {
    MechanicsKernel<Floats, Floats, Floats, UInts, UInts, UInts, std::uint32_t> pipeline;

    CommitKernel() {
        pipeline.compile("mechanics-floor-commit", [](
            BufferVar<float> velocities, BufferVar<float> candidates, BufferVar<float> metadata,
            BufferVar<std::uint32_t> info, BufferVar<std::uint32_t> accepted, BufferVar<std::uint32_t> resets,
            Uint count) {
            Uint i = dispatch_id();
            $if(i < count) {
                $if((accepted.read(i, false) != 0u) && (metadata.read(i * 2u + 1u, false) != 0.0f)) {
                    Uint body;
                    body = info.read(i * 2u, false);
                    for (std::uint32_t a = 0; a < 6; ++a)
                        velocities.write(body * 6u + a, candidates.read(i * 7u + a, false), false);
                    $if(candidates.read(i * 7u + 6u, false) != 0.0f) { resets.write(body, 1u, false); };
                };
            };
        });
    }
};

template<bool resident>
struct SleepKernel {
    using Result = std::conditional_t<resident, std::uint32_t, float>;
    MechanicsKernel<Floats, UInts, Floats, UInts, ocarina::Buffer<Result>,
                    std::uint32_t, float, float, float, float> pipeline;

    SleepKernel() {
        pipeline.compile(resident ? "mechanics-sleep-resident" : "mechanics-sleep-host", [](
            BufferVar<float> velocities, BufferVar<std::uint32_t> resets, BufferVar<float> timers,
            BufferVar<std::uint32_t> flags, BufferVar<Result> output, Uint count,
            Float dt, Float velocity_threshold, Float time_threshold, Float timer_limit) {
            Uint i = dispatch_id();
            $if(i < count) {
                auto v = load3(velocities, i * 6u);
                auto w = load3(velocities, i * 6u + 3u);
                Uint bits;
                bits = flags.read(i, false);
                Float timer, sleeping, was_awake;
                timer = timers.read(i, false); sleeping = 1.0f; was_awake = 0.0f;
                $if(resets.read(i, false) != 0u) { timer = 0.0f; };
                if constexpr (resident) {
                    $if((bits & 4u) != 0u) { timer = 0.0f; };
                }
                $if((bits & 1u) == 0u) {
                    sleeping = 0.0f; was_awake = 1.0f;
                    $if((bits & 2u) != 0u) {
                        $if((dot3(v, v) < velocity_threshold * velocity_threshold) &&
                            (dot3(w, w) < velocity_threshold * velocity_threshold)) {
                            timer = timer + dt;
                            if constexpr (resident) { timer = min(timer, timer_limit); }
                            $if(timer >= time_threshold) {
                                sleeping = 1.0f;
                                for (std::uint32_t a = 0; a < 3; ++a) { v[a] = 0.0f; w[a] = 0.0f; }
                            };
                        } $else { timer = 0.0f; };
                    } $else { timer = 0.0f; };
                };
                for (std::uint32_t a = 0; a < 3; ++a) {
                    velocities.write(i * 6u + a, v[a], false);
                    velocities.write(i * 6u + a + 3u, w[a], false);
                    if constexpr (!resident) {
                        output.write(i * 9u + a, v[a], false);
                        output.write(i * 9u + a + 3u, w[a], false);
                    }
                }
                if constexpr (resident) {
                    timers.write(i, timer, false);
                    Uint result;
                    result = 0u;
                    $if(sleeping != 0.0f) { result = result | 1u; };
                    $if(was_awake != 0.0f) { result = result | 2u; };
                    output.write(i, result, false);
                } else {
                    output.write(i * 9u + 6u, timer, false);
                    output.write(i * 9u + 7u, sleeping, false);
                    output.write(i * 9u + 8u, was_awake, false);
                }
            };
        });
    }
};

struct RemapKernel {
    MechanicsKernel<Floats, Floats, UInts, UInts, Floats, Floats, UInts, UInts, std::uint32_t> pipeline;

    RemapKernel() {
        pipeline.compile("mechanics-sleep-remap", [](
            BufferVar<float> previous, BufferVar<float> previous_timers, BufferVar<std::uint32_t> previous_status,
            BufferVar<std::uint32_t> indices, BufferVar<float> initial, BufferVar<float> next_timers,
            BufferVar<std::uint32_t> next_status, BufferVar<std::uint32_t> resets, Uint count) {
            Uint i = dispatch_id();
            $if(i < count) {
                Uint old, state;
                Float timer;
                old = indices.read(i, false); state = 0u; timer = 0.0f;
                Vec v, w;
                for (std::uint32_t a = 0; a < 3; ++a) { v[a] = 0.0f; w[a] = 0.0f; }
                $if(old != 0xffffffffu) {
                    for (std::uint32_t a = 0; a < 3; ++a) {
                        v[a] = previous.read(old * 6u + a, false);
                        w[a] = previous.read(old * 6u + a + 3u, false);
                    }
                    timer = previous_timers.read(old, false); state = previous_status.read(old, false);
                };
                for (std::uint32_t a = 0; a < 3; ++a) {
                    initial.write(i * 6u + a, v[a], false);
                    initial.write(i * 6u + a + 3u, w[a], false);
                }
                next_timers.write(i, timer, false); next_status.write(i, state, false); resets.write(i, 0u, false);
            };
        });
    }
};

struct Workspace {
    std::size_t capacity{};
    HardwareBuffer data;
    void ensure(std::size_t words, bool host_visible = false) {
        if (capacity >= words && capacity <= std::max<std::size_t>(4096, words * 4)) return;
        if (!words) {
            data = {};
            capacity = 0;
            return;
        }
        if (words > UINT32_MAX) throw std::length_error("GPU word count exceeds Horizon's limit");
        const auto count = static_cast<uint32_t>(words);
        constexpr auto usage = HardwareBuffer::Usage::StorageBuffer;
        data = host_visible ? HardwareBuffer(count, sizeof(float), usage)
                            : HardwareBuffer::deviceLocal(count, sizeof(float), usage);
        capacity = words;
    }
};
void finite(float value) {
    if (!std::isfinite(value)) throw std::invalid_argument("GPU floor/sleep requires finite input");
}
template <std::size_t N>
void finite(const std::array<float, N>& values) { for (const auto value : values) finite(value); }
void nonnegative(float value) {
    finite(value);
    if (value < 0.0f) throw std::invalid_argument("GPU floor/sleep requires nonnegative parameters");
}
void validate_count(std::size_t count) {
    if (count > GpuFloorSleepPipeline::max_bodies)
        throw std::length_error("GPU floor/sleep batch exceeds storage, dispatch or indexing limit");
}
template <std::size_t N>
void append(std::vector<float>& packed, const std::array<float, N>& values) {
    packed.insert(packed.end(), values.begin(), values.end());
}
}  // namespace

#ifdef CORONA_MECHANICS_EMBED_SPIRV
void precompile_floor_sleep() {
    FloorKernel{}; CommitKernel{}; SleepKernel<false>{}; SleepKernel<true>{}; RemapKernel{};
}
#endif

struct GpuFloorSleepPipeline::Impl {
    HardwareExecutor executor;
    FloorKernel floor;
    CommitKernel commit;
    SleepKernel<false> sleep;
    SleepKernel<true> resident_sleep;
    RemapKernel remap;
    Workspace initial, working, resets, input, info, candidates, metadata, accepted, output;
    Workspace upload, info_upload, resets_upload, readback, resets_readback;
    Workspace resident_timers, next_timers, resident_status, next_status, remap_indices;
    std::vector<std::uint64_t> identities;
    bool resident_mode{};
    std::uint32_t count{}, pending_count{};
    bool pending{};
    std::shared_ptr<GpuSubmissionState> submission_state = std::make_shared<GpuSubmissionState>();
    std::uint64_t submissions{};
    struct Recording {
        Impl& owner;
        int exceptions{std::uncaught_exceptions()};
        ~Recording() { if (std::uncaught_exceptions() > exceptions) owner.submission_state->poisoned = true; }
    };
    ~Impl() {
        if (submission_state->owner) submission_state->poisoned = true;
    }
    void usable(GpuSubmissionBatch* batch = nullptr) const { submission_state->check(batch); }
    void finish(HardwareExecutor& stream, GpuSubmissionBatch* batch = nullptr, bool readback = true) {
        if (batch) {
            if (readback) (void)batch->flush();
            return;
        }
        submission_state->poisoned = true;
        {
            GpuPerformance::OperationScope timing{GpuPerformance::Operation::Commit};
            stream.commit();
        }
        ++submissions;
        {
            GpuPerformance::OperationScope timing{GpuPerformance::Operation::Wait};
            stream.wait();
        }
        submission_state->poisoned = false;
    }
    template <class T>
    HardwareBuffer stage(Workspace& staging, std::span<const T> values, GpuSubmissionBatch* batch = nullptr) {
        if (batch) return batch->upload(std::as_bytes(values));
        staging.ensure(values.size_bytes() / sizeof(float), /*host_visible=*/true);
        if (!staging.data.copyFromData(values.data(), values.size_bytes())) throw std::runtime_error("GPU floor/sleep upload failed");
        return staging.data;
    }
    template <class T>
    void read(Workspace& staging, std::span<T> values) {
        if (!staging.data.copyToData(values)) throw std::runtime_error("GPU floor/sleep readback failed");
    }
};

GpuFloorSleepPipeline::GpuFloorSleepPipeline() : impl_(std::make_unique<Impl>()) {}
GpuFloorSleepPipeline::~GpuFloorSleepPipeline() = default;
std::uint64_t GpuFloorSleepPipeline::submission_count() const noexcept { return impl_->submissions; }
GpuRigidVelocityView GpuFloorSleepPipeline::initial_velocities() const noexcept {
    return impl_->count && !impl_->submission_state->poisoned
        ? GpuRigidVelocityView{impl_->initial.data, impl_->count, impl_->submission_state} : GpuRigidVelocityView{};
}
GpuRigidVelocityTarget GpuFloorSleepPipeline::velocity_target() const noexcept {
    return impl_->count && !impl_->submission_state->poisoned
        ? GpuRigidVelocityTarget{impl_->working.data, impl_->count, impl_->submission_state} : GpuRigidVelocityTarget{};
}

void GpuFloorSleepPipeline::begin(std::span<const Velocity> velocities) {
    GpuPerformance::Scope performance{"floor.begin"};
    GpuPerformance::record_work_items(velocities.size());
    auto& p = *impl_;
    p.usable(); validate_count(velocities.size());
    for (const auto& value : velocities) { finite(value.velocity); finite(value.angular_velocity); }
    p.count = 0; p.pending = false; p.pending_count = 0;
    p.identities.clear(); p.resident_mode = false;
    if (velocities.empty()) return;
    const auto count = velocities.size();
    p.initial.ensure(count * 6); p.working.ensure(count * 6);
    p.resets.ensure(count);
    p.stage(p.upload, velocities);
    std::vector<std::uint32_t> zeroes(count, 0);
    p.stage(p.resets_upload, std::span<const std::uint32_t>(zeroes));
    {
        Impl::Recording recording{p};
        auto& stream = p.executor;
        GpuPerformance::record_upload(velocities.size_bytes());
        stream << p.upload.data.copyTo(p.initial.data, 0, 0, velocities.size_bytes());
        GpuPerformance::record_upload(velocities.size_bytes());
        stream << p.upload.data.copyTo(p.working.data, 0, 0, velocities.size_bytes());
        GpuPerformance::record_upload(count * sizeof(std::uint32_t));
        stream << p.resets_upload.data.copyTo(p.resets.data, 0, 0, count * sizeof(std::uint32_t));
        p.finish(stream);
    }
    p.count = static_cast<std::uint32_t>(count);
}

void GpuFloorSleepPipeline::begin_resident(std::span<const std::uint64_t> identities, GpuSubmissionBatch* batch) {
    GpuPerformance::Scope performance{"floor.begin_resident"};
    GpuPerformance::record_work_items(identities.size());
    auto& p = *impl_;
    p.usable(batch); validate_count(identities.size());
    std::unordered_map<std::uint64_t, std::uint32_t> old_indices, unique;
    for (std::size_t i = 0; i < p.identities.size(); ++i)
        old_indices.emplace(p.identities[i], static_cast<std::uint32_t>(i));
    std::vector<std::uint32_t> indices;
    indices.reserve(identities.size());
    for (const auto key : identities) {
        if (!key || !unique.emplace(key, static_cast<std::uint32_t>(unique.size())).second)
            throw std::invalid_argument("GPU resident body identities must be nonzero and unique");
        const auto old = old_indices.find(key);
        indices.push_back(old == old_indices.end() ? 0xffffffffu : old->second);
    }
    std::vector<std::uint64_t> next_identities(identities.begin(), identities.end());
    if (identities.empty()) {
        p.identities.clear(); p.count = 0; p.pending = false; p.pending_count = 0; p.resident_mode = true;
        return;
    }
    Impl::Recording mutation{p};
    if (batch) (void)batch->record(p.submission_state);
    // Retain old storage before resizing. Reading and writing are disjoint even
    // when identities reorder or the pool grows/shrinks across allocation sizes.
    auto previous = p.working.data;
    auto previous_timers = p.resident_timers.data;
    auto previous_status = p.resident_status.data;
    const auto count = identities.size();
    p.initial.ensure(count * 6); p.working.ensure(count * 6);
    p.next_timers.ensure(count); p.next_status.ensure(count);
    p.resets.ensure(count); p.remap_indices.ensure(count);
    if (!previous) previous = p.working.data;
    // First-use sentinel rows never read these bindings, but descriptors still
    // require storage distinct from this dispatch's writable destinations.
    if (!previous_timers) {
        p.resident_timers.ensure(1); previous_timers = p.resident_timers.data;
    }
    if (!previous_status) {
        p.resident_status.ensure(1); previous_status = p.resident_status.data;
    }
    const auto staged_indices = p.stage(p.info_upload, std::span<const std::uint32_t>(indices), batch);
    {
        Impl::Recording recording{p};
        auto& stream = batch ? batch->record(p.submission_state) : p.executor;
        GpuPerformance::record_upload(count * sizeof(std::uint32_t));
        stream << staged_indices.copyTo(p.remap_indices.data, 0, 0, count * sizeof(std::uint32_t));
        const auto n = static_cast<std::uint32_t>(count);
        p.remap.pipeline.record(stream, n, previous, previous_timers, previous_status, p.remap_indices.data,
                                p.initial.data, p.next_timers.data, p.next_status.data, p.resets.data, n);
        GpuPerformance::record_device_copy(count * 6 * sizeof(float));
        stream << p.initial.data.copyTo(p.working.data, 0, 0, count * 6 * sizeof(float));
        p.finish(stream, batch, false);
    }
    std::swap(p.resident_timers, p.next_timers); std::swap(p.resident_status, p.next_status);
    p.identities = std::move(next_identities); p.count = static_cast<std::uint32_t>(count);
    p.pending = false; p.pending_count = 0; p.resident_mode = true;
}

void GpuFloorSleepPipeline::set_velocities(const GpuRigidVelocityView& source, GpuSubmissionBatch* batch) {
    GpuPerformance::Scope performance{"floor.set_velocities"};
    GpuPerformance::record_work_items(source.count);
    auto& p = *impl_;
    p.usable(batch);
    if (source.readiness) source.readiness->check(batch);
    if (p.pending) throw std::logic_error("GPU floor candidates must be committed before replacing velocities");
    if (source.count != p.count) throw std::invalid_argument("GPU resident velocity count mismatch");
    if (!p.count) return;
    const auto bytes = std::size_t(p.count) * 6 * sizeof(float);
    if (!source.buffer || source.buffer.getElementCount() * source.buffer.getElementSize() < bytes)
        throw std::invalid_argument("GPU resident velocities require a valid buffer");
    if (source.buffer == p.working.data) return;
    Impl::Recording recording{p};
    if (batch && source.readiness) (void)batch->record(source.readiness);
    auto& stream = batch ? batch->record(p.submission_state) : p.executor;
    GpuPerformance::record_device_copy(bytes);
    stream << source.buffer.copyTo(p.working.data, 0, 0, bytes);
    p.finish(stream, batch, false);
}

std::vector<GpuFloorSleepPipeline::FloorContact> GpuFloorSleepPipeline::evaluate_floor(
    std::span<const FloorInput> inputs, const FloorParams& params) {
    GpuPerformance::Scope performance{"floor.evaluate"};
    GpuPerformance::record_work_items(inputs.size());
    auto& p = *impl_;
    p.usable();
    if (p.pending) throw std::logic_error("GPU floor/sleep evaluation must be committed first");
    validate_count(inputs.size());
    finite(params.floor_y); finite(params.gravity_y); nonnegative(params.floor_eps);
    finite(params.restitution); nonnegative(params.dt); nonnegative(params.low_velocity);
    nonnegative(params.zero_velocity); nonnegative(params.friction); nonnegative(params.static_friction);
    finite(params.floor_y + params.floor_eps);
    std::vector<std::uint8_t> seen(p.count, 0);
    for (const auto& value : inputs) {
        if (value.body >= p.count) throw std::out_of_range("GPU floor/sleep body index is out of range");
        if (seen[value.body]++) throw std::invalid_argument("GPU floor/sleep duplicate body index");
        finite(value.center); finite(value.inertia_inv); finite(value.lowest); finite(value.rotation);
        finite(value.mass); finite(value.bottom);
    }
    if (inputs.empty()) { p.pending = true; p.pending_count = 0; return {}; }
    std::vector<float> packed;
    std::vector<std::uint32_t> info;
    packed.reserve(inputs.size() * floor_words); info.reserve(inputs.size() * 2);
    for (const auto& value : inputs) {
        append(packed, value.center); append(packed, value.inertia_inv); append(packed, value.lowest);
        append(packed, value.rotation); packed.push_back(value.mass); packed.push_back(value.bottom);
        info.push_back(value.body);
        info.push_back(std::uint32_t(value.enabled) | (std::uint32_t(value.skinned) << 1u) |
                       (std::uint32_t(value.linear_lock & 7u) << 2u) | (std::uint32_t(value.angular_lock & 7u) << 5u));
    }
    p.input.ensure(packed.size()); p.info.ensure(info.size());
    p.candidates.ensure(inputs.size() * 7); p.metadata.ensure(inputs.size() * 2);
    p.readback.ensure(inputs.size() * 2, /*host_visible=*/true);
    p.stage(p.upload, std::span<const float>(packed)); p.stage(p.info_upload, std::span<const std::uint32_t>(info));
    {
        Impl::Recording recording{p};
        auto& stream = p.executor;
        GpuPerformance::record_upload(packed.size() * sizeof(float));
        stream << p.upload.data.copyTo(p.input.data, 0, 0, packed.size() * sizeof(float));
        GpuPerformance::record_upload(info.size() * sizeof(std::uint32_t));
        stream << p.info_upload.data.copyTo(p.info.data, 0, 0, info.size() * sizeof(std::uint32_t));
        const auto n = static_cast<std::uint32_t>(inputs.size());
        p.floor.pipeline.record(stream, n, p.input.data, p.info.data, p.working.data, p.candidates.data,
                                p.metadata.data, n, params.floor_y, params.floor_eps, params.restitution,
                                params.gravity_y, params.dt, params.low_velocity, params.zero_velocity,
                                params.friction, params.static_friction);
        GpuPerformance::record_readback(inputs.size() * 2 * sizeof(float));
        stream << p.metadata.data.copyTo(p.readback.data, 0, 0, inputs.size() * 2 * sizeof(float));
        p.finish(stream);
    }
    std::vector<std::array<float, 2>> raw(inputs.size());
    p.read(p.readback, std::span(raw));
    std::vector<FloorContact> result(inputs.size());
    for (std::size_t i = 0; i < result.size(); ++i) result[i] = {raw[i][0], raw[i][1] != 0.0f};
    p.pending = true; p.pending_count = static_cast<std::uint32_t>(inputs.size());
    return result;
}

void GpuFloorSleepPipeline::commit_floor(std::span<const std::uint8_t> accepted, GpuSubmissionBatch* batch) {
    GpuPerformance::Scope performance{"floor.commit"};
    GpuPerformance::record_work_items(accepted.size());
    auto& p = *impl_;
    p.usable(batch);
    if (!p.pending) throw std::logic_error("GPU floor/sleep has no pending evaluation");
    if (accepted.size() != p.pending_count) throw std::invalid_argument("GPU floor/sleep acceptance count mismatch");
    for (const auto value : accepted)
        if (value > 1) throw std::invalid_argument("GPU floor/sleep acceptance must be zero or one");
    if (accepted.empty()) { p.pending = false; return; }
    Impl::Recording mutation{p};
    if (batch) (void)batch->record(p.submission_state);
    std::vector<std::uint32_t> values(accepted.begin(), accepted.end());
    p.accepted.ensure(values.size());
    const auto staged_accepted = p.stage(p.upload, std::span<const std::uint32_t>(values), batch);
    {
        Impl::Recording recording{p};
        auto& stream = batch ? batch->record(p.submission_state) : p.executor;
        GpuPerformance::record_upload(values.size() * sizeof(std::uint32_t));
        stream << staged_accepted.copyTo(p.accepted.data, 0, 0, values.size() * sizeof(std::uint32_t));
        p.commit.pipeline.record(stream, p.pending_count, p.working.data, p.candidates.data, p.metadata.data,
                                 p.info.data, p.accepted.data, p.resets.data, p.pending_count);
        p.finish(stream, batch, false);
    }
    p.pending = false; p.pending_count = 0;
}

std::vector<GpuFloorSleepPipeline::FloorVelocity> GpuFloorSleepPipeline::readback_velocities() {
    GpuPerformance::Scope performance{"floor.velocities_readback"};
    GpuPerformance::record_work_items(impl_->count);
    auto& p = *impl_;
    p.usable();
    if (!p.count) return {};
    p.readback.ensure(p.count * 6, /*host_visible=*/true);
    p.resets_readback.ensure(p.count, /*host_visible=*/true);
    {
        Impl::Recording recording{p};
        auto& stream = p.executor;
        GpuPerformance::record_readback(std::size_t(p.count) * 6 * sizeof(float));
        stream << p.working.data.copyTo(p.readback.data, 0, 0, std::size_t(p.count) * 6 * sizeof(float));
        GpuPerformance::record_readback(std::size_t(p.count) * sizeof(std::uint32_t));
        stream << p.resets.data.copyTo(p.resets_readback.data, 0, 0, std::size_t(p.count) * sizeof(std::uint32_t));
        p.finish(stream);
    }
    std::vector<Velocity> velocities(p.count);
    std::vector<std::uint32_t> resets(p.count);
    p.read(p.readback, std::span(velocities)); p.read(p.resets_readback, std::span(resets));
    std::vector<FloorVelocity> result(p.count);
    for (std::size_t i = 0; i < result.size(); ++i)
        result[i] = {velocities[i].velocity, velocities[i].angular_velocity, resets[i] != 0};
    return result;
}

std::vector<GpuFloorSleepPipeline::SleepResult> GpuFloorSleepPipeline::finish_sleep(
    std::span<const SleepInput> inputs, const SleepParams& params) {
    GpuPerformance::Scope performance{"floor.sleep_host"};
    GpuPerformance::record_work_items(inputs.size());
    auto& p = *impl_;
    p.usable();
    if (p.resident_mode) throw std::logic_error("GPU resident steps require finish_sleep_resident");
    if (p.pending) throw std::logic_error("GPU floor/sleep evaluation must be committed before sleep");
    if (inputs.size() != p.count) throw std::invalid_argument("GPU floor/sleep sleep input count mismatch");
    nonnegative(params.dt); nonnegative(params.velocity_threshold); nonnegative(params.time_threshold);
    finite(params.velocity_threshold * params.velocity_threshold);
    for (const auto& input : inputs) { nonnegative(input.sleep_timer); finite(input.sleep_timer + params.dt); }
    if (inputs.empty()) return {};
    std::vector<float> timers;
    std::vector<std::uint32_t> flags;
    timers.reserve(inputs.size()); flags.reserve(inputs.size());
    for (const auto& input : inputs) {
        timers.push_back(input.sleep_timer);
        flags.push_back(std::uint32_t(input.sleeping) | (std::uint32_t(input.dynamic) << 1u));
    }
    p.input.ensure(inputs.size()); p.info.ensure(inputs.size());
    p.output.ensure(inputs.size() * 9);
    p.readback.ensure(inputs.size() * 9, /*host_visible=*/true);
    p.stage(p.upload, std::span<const float>(timers)); p.stage(p.info_upload, std::span<const std::uint32_t>(flags));
    {
        Impl::Recording recording{p};
        auto& stream = p.executor;
        GpuPerformance::record_upload(timers.size() * sizeof(float));
        stream << p.upload.data.copyTo(p.input.data, 0, 0, timers.size() * sizeof(float));
        GpuPerformance::record_upload(flags.size() * sizeof(std::uint32_t));
        stream << p.info_upload.data.copyTo(p.info.data, 0, 0, flags.size() * sizeof(std::uint32_t));
        p.sleep.pipeline.record(stream, p.count, p.working.data, p.resets.data, p.input.data, p.info.data,
                                p.output.data, p.count, params.dt, params.velocity_threshold,
                                params.time_threshold, std::numeric_limits<float>::max());
        GpuPerformance::record_readback(inputs.size() * 9 * sizeof(float));
        stream << p.output.data.copyTo(p.readback.data, 0, 0, inputs.size() * 9 * sizeof(float));
        p.finish(stream);
    }
    std::vector<std::array<float, 9>> raw(inputs.size());
    p.read(p.readback, std::span(raw));
    std::vector<SleepResult> result(inputs.size());
    for (std::size_t i = 0; i < result.size(); ++i) {
        std::copy_n(raw[i].begin(), 3, result[i].velocity.begin());
        std::copy_n(raw[i].begin() + 3, 3, result[i].angular_velocity.begin());
        result[i].sleep_timer = raw[i][6]; result[i].sleeping = raw[i][7] != 0.0f; result[i].was_awake = raw[i][8] != 0.0f;
    }
    return result;
}
std::vector<GpuFloorSleepPipeline::SleepFlags> GpuFloorSleepPipeline::finish_sleep_resident(
    std::span<const ResidentSleepInput> inputs, const SleepParams& params, GpuSubmissionBatch* batch) {
    GpuPerformance::Scope performance{"floor.sleep_resident"};
    GpuPerformance::record_work_items(inputs.size());
    auto& p = *impl_;
    p.usable(batch);
    if (!p.resident_mode || p.pending)
        throw std::logic_error("GPU resident sleep requires a resident step with no pending floor evaluation");
    if (inputs.size() != p.count) throw std::invalid_argument("GPU resident sleep input count mismatch");
    nonnegative(params.dt); nonnegative(params.velocity_threshold); nonnegative(params.time_threshold);
    finite(params.velocity_threshold * params.velocity_threshold);
    if (inputs.empty()) return {};
    // The GPU becomes authoritative before flags reach the CPU. Any exception
    // through publication makes this state unusable rather than allowing replay
    // with stale CPU sleeping flags.
    Impl::Recording mutation{p};
    if (batch) (void)batch->record(p.submission_state);
    std::vector<std::uint32_t> flags;
    flags.reserve(inputs.size());
    for (const auto& input : inputs)
        flags.push_back(std::uint32_t(input.sleeping) | (std::uint32_t(input.dynamic) << 1u) |
                        (std::uint32_t(input.reset_timer) << 2u));
    p.info.ensure(inputs.size());
    p.readback.ensure(inputs.size(), /*host_visible=*/true);
    const auto staged_flags = p.stage(p.info_upload, std::span<const std::uint32_t>(flags), batch);
    {
        Impl::Recording recording{p};
        auto& stream = batch ? batch->record(p.submission_state) : p.executor;
        GpuPerformance::record_upload(flags.size() * sizeof(std::uint32_t));
        stream << staged_flags.copyTo(p.info.data, 0, 0, flags.size() * sizeof(std::uint32_t));
        // Preserve the exact FLT_MAX bits for the resident timer saturation.
        p.resident_sleep.pipeline.record(stream, p.count, p.working.data, p.resets.data, p.resident_timers.data,
                                         p.info.data, p.resident_status.data, p.count, params.dt,
                                         params.velocity_threshold, params.time_threshold,
                                         std::numeric_limits<float>::max());
        GpuPerformance::record_readback(flags.size() * sizeof(std::uint32_t));
        stream << p.resident_status.data.copyTo(p.readback.data, 0, 0, flags.size() * sizeof(std::uint32_t));
        p.finish(stream, batch);
    }
    p.read(p.readback, std::span(flags));
    std::vector<SleepFlags> result(inputs.size());
    for (std::size_t i = 0; i < result.size(); ++i)
        result[i] = {(flags[i] & 1u) != 0, (flags[i] & 2u) != 0};
    return result;
}

std::vector<GpuFloorSleepPipeline::SleepResult> GpuFloorSleepPipeline::readback_resident_state() {
    GpuPerformance::Scope performance{"floor.state_readback"};
    GpuPerformance::record_work_items(impl_->count);
    auto& p = *impl_;
    p.usable();
    if (!p.resident_mode) throw std::logic_error("GPU resident snapshot requires a resident step");
    if (!p.count) return {};
    const auto velocity_bytes = std::size_t(p.count) * 6 * sizeof(float);
    const auto scalar_bytes = std::size_t(p.count) * sizeof(float);
    p.readback.ensure(p.count * 8, /*host_visible=*/true);
    {
        Impl::Recording recording{p};
        auto& stream = p.executor;
        GpuPerformance::record_readback(velocity_bytes);
        stream << p.working.data.copyTo(p.readback.data, 0, 0, velocity_bytes);
        GpuPerformance::record_readback(scalar_bytes);
        stream << p.resident_timers.data.copyTo(p.readback.data, 0, velocity_bytes, scalar_bytes);
        GpuPerformance::record_readback(scalar_bytes);
        stream << p.resident_status.data.copyTo(p.readback.data, 0, velocity_bytes + scalar_bytes, scalar_bytes);
        p.finish(stream);
    }
    std::vector<float> raw(std::size_t(p.count) * 8);
    p.read(p.readback, std::span(raw));
    std::vector<SleepResult> result(p.count);
    for (std::size_t i = 0; i < result.size(); ++i) {
        std::copy_n(raw.begin() + i * 6, 3, result[i].velocity.begin());
        std::copy_n(raw.begin() + i * 6 + 3, 3, result[i].angular_velocity.begin());
        result[i].sleep_timer = raw[p.count * 6 + i];
        const auto flags = std::bit_cast<std::uint32_t>(raw[p.count * 7 + i]);
        result[i].sleeping = (flags & 1u) != 0; result[i].was_awake = (flags & 2u) != 0;
    }
    return result;
}
}  // namespace Corona::Systems
