#include "probe.h"
#include "dsl/dsl.h"
#include "gpu_runtime/runtime.h"
#include OCARINA_SLANG(probe.slang)

float shader_fixture::Probe::evaluate(float input) const {
    using namespace ocarina;
    Env::set_valid_check(false);
    Device device;
    auto stream = device.create_stream();
    auto result = device.create_buffer<float>(1u);
    Kernel probe = [](Float value, BufferVar<float> output) {
        output.write(0u, shader_library::corona_hotfix_probe::applyOffset(value));
    };
    auto shader = device.compile(probe, "hotfix-nested-ir");
    float value = 0.f;
    stream << shader(input, result).dispatch(1u) << result.download(&value) << synchronize() << commit();
    return value;
}

VS_REGISTER_HOTFIX(shader_fixture, Probe)
