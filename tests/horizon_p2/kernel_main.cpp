#include <exception>
#include <iostream>
#include "../horizon_baseline/timing/flush.h"

void test_kernel_recording();
void test_shader_library();

int main() try {
    test_kernel_recording();
    test_shader_library();
    flush_gpu_timestamps();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
