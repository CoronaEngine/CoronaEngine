#include <systems/display/cpu_surface_input.h>


#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {
using namespace Corona;
void check(bool condition, const char* message) {
    if (condition) return;
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
}
}

int main() {
    Systems::Detail::CpuSurfaceInput input;
    CpuFrameMailbox first({1, 1});
    CpuFrameMailbox next({1, 2});
    check(input.bind(first.acquire_reader()), "initial binding failed");
    check(!first.acquire_reader(), "second consumer acquired the binding");
    check(!input.bind({}), "empty reader accepted");
    auto reader = next.acquire_reader();
    auto image = std::make_shared<CpuUiFrame>(CpuUiFrame{{1, 2}, 1, 1, 1, {6, 7, 8, 255}});
    check(next.publish(image), "early frame refused");
    std::thread consumer([&] {
        check(input.bind(std::move(reader)), "replacement failed");
        check(bool(first.acquire_reader()), "replacement kept the first reader alive");
        auto received = input.take_latest();
        check(received == image && received->bgra.data() == image->bgra.data(), "image copied");
        check(!input.take_latest(), "same image consumed twice");
    });
    const auto id = consumer.get_id();
    consumer.join();
    auto stats = input.receipt();
    check(stats.count == 1 && stats.bytes == 4 && stats.consumer == id && stats.last.view == image->view,
          "CPU receipt mismatch");
    check(!next.acquire_reader(), "second consumer acquired the bound view");
    input.retire();
    check(next.acquire_reader() && !input.receipt().count, "retirement left a live binding");
}
