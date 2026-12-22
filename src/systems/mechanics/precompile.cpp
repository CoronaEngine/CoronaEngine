// Build tool. Construct only kernels, never a queue, device or driver pipeline.
#include "gpu_compute_pipeline.h"
#include "dsl/compiler/shader_files.h"

namespace Corona::Systems {
void precompile_skinning();
void precompile_rigid_integration();
void precompile_floor_sleep();
void precompile_broadphase();
void precompile_contact_solver();
void precompile_collision();

ocarina::TargetCapabilities mechanics_compile_target() {
    // Common desktop compute profile. These values are never used for dispatch.
    // Horizon includes float controls, generated source, builtins, and the
    // Slang build in its key. Other profiles compile normally on a miss.
    ocarina::TargetCapabilities caps{};
    caps.maxGroupSize = {1024u, 1024u, 64u};
    caps.maxGroupCount = {65535u, 65535u, 65535u};
    caps.maxGroupInvocations = 1024;
    caps.maxPushBytes = 128;
    caps.maxUniformBytes = 65536;
    caps.subgroupSize = 32;
    caps.subgroupBasic = caps.subgroupBallot = caps.subgroupArithmetic = true;
    caps.bufferDeviceAddress = caps.scalarBlockLayout = caps.shaderInt64 = true;
    // The baseline profile does not expose VK_KHR_shader_fma.
    caps.shaderFmaFloat32 = false;
    caps.signedZeroInfNanPreserveFloat16 = caps.signedZeroInfNanPreserveFloat32 = true;
    caps.roundingModeRTEFloat16 = caps.roundingModeRTEFloat32 = caps.roundingModeRTEFloat64 = true;
    caps.independentFloat32Rounding = true;
    return caps;
}
}  // namespace Corona::Systems

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    if (argc != 2) return 2;
    ocarina::ShaderFiles::instance().set_cache_directory(argv[1]);
    using namespace Corona::Systems;
    precompile_skinning();
    precompile_rigid_integration();
    precompile_floor_sleep();
    precompile_broadphase();
    precompile_contact_solver();
    precompile_collision();
}
