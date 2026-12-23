#include "gpu_rigid_integration.h"
#include "gpu_performance.h"
#include "gpu_compute_pipeline.h"

#include <Horizon.h>

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <optional>
#include <stdexcept>

namespace Corona::Systems {
namespace {
using ocarina::BufferVar;
using ocarina::Float;
using ocarina::Uint;
using ocarina::dispatch_id;
using Floats = ocarina::Buffer<float>;
using UInts = ocarina::Buffer<std::uint32_t>;
constexpr std::uint32_t threads = 64;
constexpr std::uint32_t velocity_words = 7, pose_words = 16, resident_pose_words = 10;
static_assert(GpuRigidIntegrationPipeline::max_bodies <= threads * 65535u);
static_assert(std::uint64_t(GpuRigidIntegrationPipeline::max_bodies) * pose_words * sizeof(float) <= 128u * 1024u * 1024u);
static_assert(std::uint64_t(GpuRigidIntegrationPipeline::max_bodies) * pose_words <= std::numeric_limits<std::uint32_t>::max());
static_assert(sizeof(GpuRigidIntegrationPipeline::VelocityResult) == 6 * sizeof(float));
static_assert(sizeof(GpuRigidIntegrationPipeline::PoseResult) == 7 * sizeof(float));
static_assert(sizeof(GpuRigidIntegrationPipeline::PoseVelocityResult) == 13 * sizeof(float));

void clamp_velocity(std::array<Float, 3>& velocity, const Float& limit) {
    Float squared;
    squared = velocity[0] * velocity[0] + velocity[1] * velocity[1] + velocity[2] * velocity[2];
    $if(squared > limit * limit) {
        Float scale;
        scale = limit / sqrt(squared);
        for (auto& component : velocity) component = component * scale;
    };
}

struct VelocityKernel {
    template<class... Source>
    using Program = MechanicsKernel<Floats, UInts, Floats, std::uint32_t,
                                    float, float, float, float, float, float, float, Source...>;
    Program<> host;
    Program<Floats> resident;

    VelocityKernel() {
        host.compile("mechanics-velocity-host", [](
            BufferVar<float> input, BufferVar<std::uint32_t> flags, BufferVar<float> output,
            Uint count, Float dt, Float gx, Float gy, Float gz, Float rotation, Float linear, Float angular) {
            emit(input, flags, output, count, dt, gx, gy, gz, rotation, linear, angular);
        });
        resident.compile("mechanics-velocity-resident", [](
            BufferVar<float> input, BufferVar<std::uint32_t> flags, BufferVar<float> output,
            Uint count, Float dt, Float gx, Float gy, Float gz, Float rotation, Float linear, Float angular,
            BufferVar<float> velocities) {
            emit(input, flags, output, count, dt, gx, gy, gz, rotation, linear, angular, &velocities);
        });
    }

    // Only the resident specialization takes a separate velocity buffer.
    static void emit(const BufferVar<float>& input, const BufferVar<std::uint32_t>& flags,
                     BufferVar<float>& output, const Uint& count, const Float& dt,
                     const Float& gravity_x, const Float& gravity_y, const Float& gravity_z,
                     const Float& rot_factor, const Float& max_linear, const Float& max_angular,
                     const BufferVar<float>* resident_velocities = nullptr) {
        const bool resident = resident_velocities != nullptr;
        Uint i = dispatch_id();
        $if(i < count) {
            Uint base, bits;
            base = i * (resident ? 1u : velocity_words);
            bits = flags.read(i, false);
            std::array<Float, 3> v, w;
            for (std::uint32_t a = 0; a < 3; ++a) {
                if (resident) {
                    v[a] = resident_velocities->read(i * 6u + a, false);
                    w[a] = resident_velocities->read(i * 6u + a + 3u, false);
                } else {
                    v[a] = input.read(base + a, false);
                    w[a] = input.read(base + a + 3u, false);
                }
            }
            $if((bits & 256u) != 0u) {
                for (std::uint32_t a = 0; a < 3; ++a) { v[a] = 0.0f; w[a] = 0.0f; }
            };
            $if((bits & 2u) == 0u) {
                $if((bits & 1u) != 0u) {
                    Float exponent, damping, linear_scale, angular_base, angular_scale;
                    exponent = dt * 60.0f;
                    damping = input.read(base + (resident ? 0u : 6u), false);
                    linear_scale = 1.0f;
                    angular_scale = 1.0f;
                    // Vulkan pow(0,0) is undefined. CPU std::pow returns 1;
                    // retain that behavior explicitly for a zero timestep.
                    $if(dt > 0.0f) {
                        linear_scale = 0.0f;
                        $if(damping > 0.0f) { linear_scale = pow(damping, exponent); };
                        angular_base = max(damping * rot_factor, 0.9f);
                        angular_scale = pow(angular_base, exponent);
                    };
                    for (auto& component : v) component = component * linear_scale;
                    v[0] = v[0] + gravity_x * dt;
                    v[1] = v[1] + gravity_y * dt;
                    v[2] = v[2] + gravity_z * dt;
                    for (auto& component : w) component = component * angular_scale;
                    // Axis locks follow the original speed clamp, so a
                    // locked component still contributes to its magnitude.
                    clamp_velocity(v, max_linear);
                    clamp_velocity(w, max_angular);
                };
                for (std::uint32_t a = 0; a < 3; ++a) {
                    $if((bits & (1u << (a + 2u))) != 0u) { v[a] = 0.0f; };
                    $if((bits & (1u << (a + 5u))) != 0u) { w[a] = 0.0f; };
                }
            };
            for (std::uint32_t a = 0; a < 3; ++a) {
                output.write(i * 6u + a, v[a], false);
                output.write(i * 6u + a + 3u, w[a], false);
            }
        };
    }
};

struct PoseKernel {
    template<class... Extra>
    using Program = MechanicsKernel<Floats, UInts, Floats, std::uint32_t, float, Extra...>;
    Program<> host;
    Program<Floats, UInts> resident, prediction;
    Program<Floats, UInts, Floats, UInts> scatter;

    PoseKernel() {
        host.compile("mechanics-pose-host", [](BufferVar<float> input, BufferVar<std::uint32_t> flags,
                                                BufferVar<float> output, Uint count, Float dt) {
            emit(input, flags, output, count, dt, true);
        });
        auto compile_resident = [](auto& program, const char* name, bool pose_only) {
            program.compile(name, [pose_only](
                BufferVar<float> input, BufferVar<std::uint32_t> flags, BufferVar<float> output,
                Uint count, Float dt, BufferVar<float> velocities, BufferVar<std::uint32_t> indices) {
                emit(input, flags, output, count, dt, pose_only, &velocities, &indices);
            });
        };
        compile_resident(resident, "mechanics-pose-resident", false);
        compile_resident(prediction, "mechanics-pose-predict", true);
        scatter.compile("mechanics-pose-scatter", [](
            BufferVar<float> input, BufferVar<std::uint32_t> flags, BufferVar<float> output,
            Uint count, Float dt, BufferVar<float> velocities, BufferVar<std::uint32_t> indices,
            BufferVar<float> projected, BufferVar<std::uint32_t> destinations) {
            emit(input, flags, output, count, dt, true, &velocities, &indices, &projected, &destinations);
        });
    }

    // Optional pointers exist only while building the AST. Each kernel exposes
    // exactly the buffers it consumes and never binds a placeholder descriptor.
    static void emit(const BufferVar<float>& input, const BufferVar<std::uint32_t>& flags,
                     BufferVar<float>& output, const Uint& count, const Float& dt, bool pose_only,
                     const BufferVar<float>* resident_velocities = nullptr,
                     const BufferVar<std::uint32_t>* velocity_indices = nullptr,
                     BufferVar<float>* projected_velocities = nullptr,
                     const BufferVar<std::uint32_t>* destination_indices = nullptr) {
        const bool resident = resident_velocities != nullptr;
        const bool scatter = projected_velocities != nullptr;
        Uint i = dispatch_id();
        $if(i < count) {
            Uint base, bits;
            base = i * (resident ? resident_pose_words : pose_words);
            bits = flags.read(i, false);
            std::array<Float, 3> position;
            std::array<Float, 4> q;
            for (std::uint32_t a = 0; a < 3; ++a) position[a] = input.read(base + a, false);
            for (std::uint32_t a = 0; a < 4; ++a) q[a] = input.read(base + a + 3u, false);
            std::array<Float, 3> linear, angular;
            if (resident) {
                Uint velocity_base;
                velocity_base = velocity_indices->read(i, false) * 6u;
                for (std::uint32_t a = 0; a < 3; ++a) {
                    linear[a] = resident_velocities->read(velocity_base + a, false);
                    angular[a] = resident_velocities->read(velocity_base + a + 3u, false);
                    $if((bits & 128u) != 0u) {
                        $if((bits & (1u << (a + 1u))) != 0u) { linear[a] = 0.0f; };
                        $if((bits & (1u << (a + 4u))) != 0u) { angular[a] = 0.0f; };
                    };
                }
            } else {
                for (std::uint32_t a = 0; a < 3; ++a) {
                    linear[a] = input.read(base + a + 7u, false);
                    angular[a] = input.read(base + a + 10u, false);
                }
            }
            $if((bits & 1u) != 0u) {
                std::array<Float, 3> omega;
                for (std::uint32_t a = 0; a < 3; ++a) {
                    Float velocity, correction;
                    velocity = linear[a];
                    omega[a] = angular[a];
                    correction = input.read(base + a + (resident ? 7u : 13u), false);
                    $if((bits & (1u << (a + 1u))) != 0u) {
                        velocity = 0.0f;
                        correction = 0.0f;
                    };
                    $if((bits & (1u << (a + 4u))) != 0u) { omega[a] = 0.0f; };
                    position[a] = position[a] + velocity * dt;
                    position[a] = position[a] + correction;
                }
                // KTM quat_mul: (0,omega_world) * q in xyzw storage order.
                // Compute every derivative before changing any component.
                std::array<Float, 4> dq;
                dq[0] = q[3] * omega[0] + omega[1] * q[2] - omega[2] * q[1];
                dq[1] = q[3] * omega[1] + omega[2] * q[0] - omega[0] * q[2];
                dq[2] = q[3] * omega[2] + omega[0] * q[1] - omega[1] * q[0];
                dq[3] = 0.0f - omega[0] * q[0] - omega[1] * q[1] - omega[2] * q[2];
                for (std::uint32_t a = 0; a < 4; ++a) q[a] = q[a] + 0.5f * dt * dq[a];
                Float inverse;
                inverse = 1.0f / sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
                for (auto& component : q) component = component * inverse;
            };
            const std::uint32_t output_words = resident && !scatter && !pose_only ? 13u : 7u;
            for (std::uint32_t a = 0; a < 3; ++a) output.write(i * output_words + a, position[a], false);
            for (std::uint32_t a = 0; a < 4; ++a) output.write(i * output_words + a + 3u, q[a], false);
            if (scatter) {
                Uint destination;
                destination = destination_indices->read(i, false) * 6u;
                for (std::uint32_t a = 0; a < 3; ++a) {
                    projected_velocities->write(destination + a, linear[a], false);
                    projected_velocities->write(destination + a + 3u, angular[a], false);
                }
            } else if (resident && !pose_only) {
                for (std::uint32_t a = 0; a < 3; ++a) {
                    output.write(i * output_words + a + 7u, linear[a], false);
                    output.write(i * output_words + a + 10u, angular[a], false);
                }
            }
        };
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

void nonnegative(float value, const char* error) {
    if (!std::isfinite(value) || value < 0.0f) throw std::invalid_argument(error);
}
template <std::size_t N>
void finite(const std::array<float, N>& values) {
    for (const auto value : values)
        if (!std::isfinite(value)) throw std::invalid_argument("GPU rigid integration requires finite state");
}
void validate_count(std::size_t count) {
    if (count > GpuRigidIntegrationPipeline::max_bodies)
        throw std::length_error("GPU rigid integration batch exceeds storage, dispatch or indexing limit");
}
template <std::size_t N>
void append(std::vector<float>& packed, const std::array<float, N>& values) {
    packed.insert(packed.end(), values.begin(), values.end());
}
void validate_velocity_params(const GpuRigidIntegrationPipeline::VelocityParams& params) {
    nonnegative(params.dt, "Invalid GPU rigid integration timestep");
    nonnegative(params.rot_damping_factor, "Invalid GPU rigid integration rotational damping");
    nonnegative(params.max_linear_speed, "Invalid GPU rigid integration linear speed limit");
    nonnegative(params.max_angular_speed, "Invalid GPU rigid integration angular speed limit");
    finite(params.gravity);
    if (!std::isfinite(params.dt * 60.0f)) throw std::invalid_argument("GPU rigid integration timestep is too large");
}
void validate_velocity_metadata(const GpuRigidIntegrationPipeline::VelocityInput& value,
                                const GpuRigidIntegrationPipeline::VelocityParams& params) {
    if (!std::isfinite(value.damping)) throw std::invalid_argument("Invalid GPU rigid integration damping");
    if (value.dynamic && !value.sleeping) {
        nonnegative(value.damping, "Invalid GPU rigid integration damping");
        if (!std::isfinite(value.damping * params.rot_damping_factor))
            throw std::invalid_argument("GPU rigid integration damping product is too large");
    }
}
std::uint32_t velocity_flags(const GpuRigidIntegrationPipeline::VelocityInput& value) {
    return std::uint32_t(value.dynamic) | (std::uint32_t(value.sleeping) << 1u) |
           (std::uint32_t(value.linear_lock & 7u) << 2u) | (std::uint32_t(value.angular_lock & 7u) << 5u) |
           (std::uint32_t(value.reset_velocity) << 8u);
}
}  // namespace

#ifdef CORONA_MECHANICS_EMBED_SPIRV
void precompile_rigid_integration() {
    VelocityKernel{}; PoseKernel{};
}
#endif

struct GpuRigidIntegrationPipeline::Impl {
    HardwareExecutor executor;
    VelocityKernel velocity;
    PoseKernel pose;
    Workspace input, flags, output, input_upload, flags_upload, readback;
    Workspace indices, indices_upload;
    Workspace destinations, destinations_upload;
    // Never share velocity output with the generic pose/readback workspace.
    // Two buffers also permit a previous result to become the next input.
    std::array<Workspace, 2> resident_velocity_outputs;
    std::shared_ptr<GpuSubmissionState> submission_state = std::make_shared<GpuSubmissionState>();
    std::uint64_t submissions{};

    struct Recording {
        Impl& owner;
        int exceptions{std::uncaught_exceptions()};
        ~Recording() {
            if (std::uncaught_exceptions() > exceptions) owner.submission_state->poisoned = true;
        }
    };
    ~Impl() {
        if (submission_state->owner) submission_state->poisoned = true;
    }
    void usable(GpuSubmissionBatch* batch = nullptr) const {
        submission_state->check(batch);
    }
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
    HardwareBuffer stage(Workspace& staging, std::span<const T> values, GpuSubmissionBatch* batch) {
        if (batch) return batch->upload(std::as_bytes(values));
        staging.ensure(values.size_bytes() / sizeof(float), /*host_visible=*/true);
        if (!staging.data.copyFromData(values.data(), values.size_bytes()))
            throw std::runtime_error("GPU rigid integration upload failed");
        return staging.data;
    }
    template<class Result, class Record>
    std::vector<Result> run(const std::vector<float>& packed, const std::vector<std::uint32_t>& bits, Record&& record,
                            std::span<const std::uint32_t> source_indices = {},
                            std::span<const std::uint32_t> destination_indices = {}, GpuSubmissionBatch* batch = nullptr) {
        Recording mutation{*this};
        if (batch) (void)batch->record(submission_state);
        std::vector<Result> result(bits.size());
        const auto result_bytes = result.size() * sizeof(Result);
        input.ensure(packed.size());
        flags.ensure(bits.size());
        output.ensure(result_bytes / sizeof(float));
        // The batch owns distinct upload slots until completion. Its pool is
        // reused on later flushes without overwriting pending velocity inputs.
        const auto staged_input = stage(input_upload, std::span(packed), batch);
        const auto staged_flags = stage(flags_upload, std::span(bits), batch);
        HardwareBuffer staged_indices, staged_destinations;
        readback.ensure(result_bytes / sizeof(float), /*host_visible=*/true);
        if (!source_indices.empty()) {
            indices.ensure(source_indices.size());
            staged_indices = stage(indices_upload, source_indices, batch);
        }
        if (!destination_indices.empty()) {
            destinations.ensure(destination_indices.size());
            staged_destinations = stage(destinations_upload, destination_indices, batch);
        }
        {
            Recording recording{*this};
            auto& stream = batch ? batch->record(submission_state) : executor;
            GpuPerformance::record_upload(packed.size() * sizeof(float));
            stream << staged_input.copyTo(input.data, 0, 0, packed.size() * sizeof(float));
            GpuPerformance::record_upload(bits.size() * sizeof(std::uint32_t));
            stream << staged_flags.copyTo(flags.data, 0, 0, bits.size() * sizeof(std::uint32_t));
            if (!source_indices.empty()) {
                GpuPerformance::record_upload(source_indices.size_bytes());
                stream << staged_indices.copyTo(indices.data, 0, 0, source_indices.size_bytes());
            }
            if (!destination_indices.empty()) {
                GpuPerformance::record_upload(destination_indices.size_bytes());
                stream << staged_destinations.copyTo(destinations.data, 0, 0, destination_indices.size_bytes());
            }
            record(stream, static_cast<std::uint32_t>(bits.size()));
            GpuPerformance::record_readback(result_bytes);
            stream << output.data.copyTo(readback.data, 0, 0, result_bytes);
            finish(stream, batch);
        }
        if (!readback.data.copyToData(std::span(result)))
            throw std::runtime_error("GPU rigid integration readback failed");
        return result;
    }
    GpuRigidVelocityView run_resident_velocity(const std::vector<float>& damping,
                                              const std::vector<std::uint32_t>& bits,
                                              const GpuRigidVelocityView& source, const VelocityParams& params,
                                              GpuSubmissionBatch* batch) {
        Recording mutation{*this};
        if (batch) (void)batch->record(submission_state);
        if (batch && source.readiness) (void)batch->record(source.readiness);
        auto& target = resident_velocity_outputs[source.buffer == resident_velocity_outputs[0].data ? 1 : 0];
        input.ensure(damping.size());
        flags.ensure(bits.size());
        target.ensure(bits.size() * 6u);
        const auto staged_input = stage(input_upload, std::span(damping), batch);
        const auto staged_flags = stage(flags_upload, std::span(bits), batch);
        {
            Recording recording{*this};
            auto& stream = batch ? batch->record(submission_state) : executor;
            GpuPerformance::record_upload(damping.size() * sizeof(float));
            stream << staged_input.copyTo(input.data, 0, 0, damping.size() * sizeof(float));
            GpuPerformance::record_upload(bits.size() * sizeof(std::uint32_t));
            stream << staged_flags.copyTo(flags.data, 0, 0, bits.size() * sizeof(std::uint32_t));
            const auto n = static_cast<std::uint32_t>(bits.size());
            velocity.resident.record(stream, n, input.data, flags.data, target.data, n, params.dt,
                                     params.gravity[0], params.gravity[1], params.gravity[2], params.rot_damping_factor,
                                     params.max_linear_speed, params.max_angular_speed, source.buffer);
            finish(stream, batch, false);
        }
        return {target.data, static_cast<std::uint32_t>(bits.size()), submission_state};
    }
};

GpuRigidIntegrationPipeline::GpuRigidIntegrationPipeline() : impl_(std::make_unique<Impl>()) {}
GpuRigidIntegrationPipeline::~GpuRigidIntegrationPipeline() = default;
std::uint64_t GpuRigidIntegrationPipeline::submission_count() const noexcept { return impl_->submissions; }

std::vector<GpuRigidIntegrationPipeline::VelocityResult> GpuRigidIntegrationPipeline::update_velocities(
    std::span<const VelocityInput> inputs, const VelocityParams& params) {
    GpuPerformance::Scope performance{"integration.velocity_host"};
    GpuPerformance::record_work_items(inputs.size());
    impl_->usable();
    validate_count(inputs.size());
    validate_velocity_params(params);
    for (const auto& value : inputs) {
        finite(value.velocity);
        finite(value.angular_velocity);
        validate_velocity_metadata(value, params);
    }
    if (inputs.empty()) return {};
    std::vector<float> packed;
    std::vector<std::uint32_t> bits;
    packed.reserve(inputs.size() * velocity_words);
    bits.reserve(inputs.size());
    for (const auto& value : inputs) {
        append(packed, value.velocity);
        append(packed, value.angular_velocity);
        packed.push_back(value.damping);
        bits.push_back(velocity_flags(value));
    }
    auto& p = *impl_;
    return p.run<VelocityResult>(packed, bits, [&](HardwareExecutor& stream, std::uint32_t n) {
        p.velocity.host.record(stream, n, p.input.data, p.flags.data, p.output.data, n, params.dt,
                               params.gravity[0], params.gravity[1], params.gravity[2], params.rot_damping_factor,
                               params.max_linear_speed, params.max_angular_speed);
    });
}

GpuRigidVelocityView GpuRigidIntegrationPipeline::update_velocities_device(
    std::span<const VelocityInput> metadata, const GpuRigidVelocityView& source, const VelocityParams& params,
    GpuSubmissionBatch* batch) {
    GpuPerformance::Scope performance{"integration.velocity_device"};
    GpuPerformance::record_work_items(metadata.size());
    impl_->usable(batch);
    if (source.readiness) source.readiness->check(batch);
    validate_count(metadata.size());
    validate_count(source.count);
    validate_velocity_params(params);
    if (metadata.size() != source.count)
        throw std::invalid_argument("GPU rigid integration requires one metadata record per resident velocity");
    for (const auto& value : metadata) validate_velocity_metadata(value, params);
    if (metadata.empty()) return {};
    if (!source.buffer || source.buffer.getElementCount() * source.buffer.getElementSize() < std::uint64_t(source.count) * 6u * sizeof(float))
        throw std::invalid_argument("GPU rigid integration requires a valid velocity buffer");
    std::vector<float> damping;
    std::vector<std::uint32_t> bits;
    damping.reserve(metadata.size());
    bits.reserve(metadata.size());
    for (const auto& value : metadata) {
        damping.push_back(value.damping);
        bits.push_back(velocity_flags(value));
    }
    return impl_->run_resident_velocity(damping, bits, source, params, batch);
}

std::vector<GpuRigidIntegrationPipeline::PoseResult> GpuRigidIntegrationPipeline::integrate_poses(
    std::span<const PoseInput> inputs, float dt) {
    GpuPerformance::Scope performance{"integration.pose_host"};
    GpuPerformance::record_work_items(inputs.size());
    impl_->usable();
    validate_count(inputs.size());
    nonnegative(dt, "Invalid GPU rigid integration timestep");
    for (const auto& value : inputs) {
        finite(value.position);
        finite(value.orientation);
        finite(value.velocity);
        finite(value.angular_velocity);
        finite(value.correction);
        if (value.advance) {
            float norm_squared = 0.0f;
            for (const auto component : value.orientation) norm_squared += component * component;
            if (!std::isfinite(norm_squared) || norm_squared <= 0.0f)
                throw std::invalid_argument("GPU rigid integration requires a nondegenerate orientation");
        }
    }
    if (inputs.empty()) return {};
    std::vector<float> packed;
    std::vector<std::uint32_t> bits;
    packed.reserve(inputs.size() * pose_words);
    bits.reserve(inputs.size());
    for (const auto& value : inputs) {
        append(packed, value.position);
        append(packed, value.orientation);
        append(packed, value.velocity);
        append(packed, value.angular_velocity);
        append(packed, value.correction);
        bits.push_back(std::uint32_t(value.advance) | (std::uint32_t(value.linear_lock & 7u) << 1u) |
                       (std::uint32_t(value.angular_lock & 7u) << 4u));
    }
    auto& p = *impl_;
    return p.run<PoseResult>(packed, bits, [&](HardwareExecutor& stream, std::uint32_t n) {
        p.pose.host.record(stream, n, p.input.data, p.flags.data, p.output.data, n, dt);
    });
}

namespace {
struct PackedResidentPoses {
    std::vector<float> packed;
    std::vector<std::uint32_t> bits, indices;
};
PackedResidentPoses pack_resident_poses(std::span<const GpuRigidIntegrationPipeline::ResidentPoseInput> inputs,
                                       const GpuRigidVelocityView& velocities, float dt, GpuSubmissionBatch* batch = nullptr) {
    if (velocities.readiness) velocities.readiness->check(batch);
    validate_count(inputs.size());
    nonnegative(dt, "Invalid GPU rigid integration timestep");
    if (inputs.empty()) return {};
    validate_count(velocities.count);
    if (!velocities.buffer || velocities.buffer.getElementCount() * velocities.buffer.getElementSize() < std::uint64_t(velocities.count) * 6u * sizeof(float))
        throw std::invalid_argument("GPU rigid integration requires a valid velocity buffer");
    for (const auto& input : inputs) {
        if (input.velocity_index >= velocities.count)
            throw std::out_of_range("GPU rigid integration velocity index is out of range");
        finite(input.pose.position);
        finite(input.pose.orientation);
        finite(input.pose.correction);
        if (input.pose.advance) {
            float norm_squared = 0.0f;
            for (const auto component : input.pose.orientation) norm_squared += component * component;
            if (!std::isfinite(norm_squared) || norm_squared <= 0.0f)
                throw std::invalid_argument("GPU rigid integration requires a nondegenerate orientation");
        }
    }
    PackedResidentPoses result;
    auto& packed = result.packed;
    auto& bits = result.bits;
    auto& source_indices = result.indices;
    packed.reserve(inputs.size() * resident_pose_words);
    bits.reserve(inputs.size());
    source_indices.reserve(inputs.size());
    for (const auto& input : inputs) {
        const auto& value = input.pose;
        append(packed, value.position);
        append(packed, value.orientation);
        // Upload only pose/correction: solver velocity is consumed on device.
        append(packed, value.correction);
        bits.push_back(std::uint32_t(value.advance) | (std::uint32_t(value.linear_lock & 7u) << 1u) |
                       (std::uint32_t(value.angular_lock & 7u) << 4u) |
                       (std::uint32_t(input.apply_velocity_locks) << 7u));
        source_indices.push_back(input.velocity_index);
    }
    return result;
}
}  // namespace

std::vector<GpuRigidIntegrationPipeline::PoseVelocityResult> GpuRigidIntegrationPipeline::integrate_poses_from_velocities(
    std::span<const ResidentPoseInput> inputs, const GpuRigidVelocityView& velocities, float dt) {
    GpuPerformance::Scope performance{"integration.pose_velocity_readback"};
    GpuPerformance::record_work_items(inputs.size());
    impl_->usable();
    const auto data = pack_resident_poses(inputs, velocities, dt);
    if (inputs.empty()) return {};
    auto& p = *impl_;
    return p.run<PoseVelocityResult>(data.packed, data.bits, [&](HardwareExecutor& stream, std::uint32_t n) {
        p.pose.resident.record(stream, n, p.input.data, p.flags.data, p.output.data, n, dt,
                               velocities.buffer, p.indices.data);
    }, data.indices);
}

std::vector<GpuRigidIntegrationPipeline::PoseResult> GpuRigidIntegrationPipeline::predict_poses_from_velocities(
    std::span<const ResidentPoseInput> inputs, const GpuRigidVelocityView& velocities, float dt, GpuSubmissionBatch* batch) {
    GpuPerformance::Scope performance{"integration.predict"};
    GpuPerformance::record_work_items(inputs.size());
    impl_->usable(batch);
    const auto data = pack_resident_poses(inputs, velocities, dt, batch);
    if (inputs.empty()) return {};
    auto& p = *impl_;
    if (batch && velocities.readiness) (void)batch->record(velocities.readiness);
    return p.run<PoseResult>(data.packed, data.bits, [&](HardwareExecutor& stream, std::uint32_t n) {
        p.pose.prediction.record(stream, n, p.input.data, p.flags.data, p.output.data, n, dt,
                                 velocities.buffer, p.indices.data);
    }, data.indices, {}, batch);
}

std::vector<GpuRigidIntegrationPipeline::PoseResult> GpuRigidIntegrationPipeline::integrate_poses_to_velocities(
    std::span<const ResidentPoseInput> inputs, const GpuRigidVelocityView& source,
    const GpuRigidVelocityTarget& destination, std::span<const std::uint32_t> destination_indices, float dt,
    GpuSubmissionBatch* batch) {
    GpuPerformance::Scope performance{"integration.pose_scatter"};
    GpuPerformance::record_work_items(inputs.size());
    impl_->usable(batch);
    if (destination.readiness) destination.readiness->check(batch);
    const auto data = pack_resident_poses(inputs, source, dt, batch);
    if (destination_indices.size() != inputs.size())
        throw std::invalid_argument("GPU rigid integration requires one destination index per pose");
    if (inputs.empty()) return {};
    validate_count(destination.count);
    if (!destination.buffer || destination.buffer.getElementCount() * destination.buffer.getElementSize() < std::uint64_t(destination.count) * 6u * sizeof(float))
        throw std::invalid_argument("GPU rigid integration requires a valid velocity destination");
    if (destination.buffer == source.buffer)
        throw std::invalid_argument("GPU rigid integration source and destination must not alias");
    std::vector<std::uint32_t> sorted(destination_indices.begin(), destination_indices.end());
    std::sort(sorted.begin(), sorted.end());
    if (sorted.back() >= destination.count)
        throw std::out_of_range("GPU rigid integration destination index is out of range");
    if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end())
        throw std::invalid_argument("GPU rigid integration destination indices must be unique");
    // A failed scatter can modify the destination even if its producer did not
    // record any work in this batch (e.g. a second shared-transform pose batch).
    struct DestinationMutation {
        std::shared_ptr<GpuSubmissionState> state;
        int exceptions{std::uncaught_exceptions()};
        ~DestinationMutation() {
            if (state && std::uncaught_exceptions() > exceptions) state->poisoned = true;
        }
    } mutation{destination.readiness};
    if (batch && source.readiness) (void)batch->record(source.readiness);
    if (batch && destination.readiness) (void)batch->record(destination.readiness);
    auto& p = *impl_;
    return p.run<PoseResult>(data.packed, data.bits, [&](HardwareExecutor& stream, std::uint32_t n) {
        p.pose.scatter.record(stream, n, p.input.data, p.flags.data, p.output.data, n, dt,
                              source.buffer, p.indices.data, destination.buffer, p.destinations.data);
    }, data.indices, destination_indices, batch);
}
}  // namespace Corona::Systems
