#include "vision_queue_interop.h"

int main() {
    try {
        ocarina::Env::set_valid_check(false);
        ocarina::Device device;
        binding_test::check_shared_submission(device);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
