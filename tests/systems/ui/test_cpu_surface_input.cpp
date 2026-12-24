#include <systems/display/cpu_surface_input.h>
#include <systems/display/display_surface_commands.h>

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
    input.register_surface(41);
    check(input.bind(41, first.acquire_reader()), "initial binding failed");
    check(!input.bind(41, next.acquire_reader()), "replaced a live reader");
    check(!input.accepts_registration(42), "replaced a live surface");
    input.retire();
    check(!input.accepts_registration(41) && input.accepts_registration(42), "resurrected retired window");
    input.register_surface(42);
    check(!input.bind(41, first.acquire_reader()), "stale binding after handle reuse");
    check(!input.take_latest(), "received a stale image");

    DisplaySurfaceCommandChannel::Buffer commands(1);
    DisplaySurfaceCommand bind{.kind = DisplaySurfaceCommand::Kind::BindCpuView};
    bind.surface_generation = 42;
    bind.cpu_reader = next.acquire_reader();
    check(commands.push(std::move(bind)), "reader transfer failed");
    DisplaySurfaceCommand rejected{.kind = DisplaySurfaceCommand::Kind::BindCpuView};
    rejected.cpu_reader = first.acquire_reader();
    check(!commands.push(std::move(rejected)) && first.acquire_reader(), "rejected command leaked reader");
    auto image = std::make_shared<CpuUiFrame>(CpuUiFrame{{1, 2}, 1, 1, 1, {6, 7, 8, 255}});
    check(next.publish(image), "early frame refused");
    std::thread consumer([&] {
        auto pending = commands.drain();
        check(pending.size() == 1 && input.bind(pending[0].surface_generation,
              std::move(pending[0].cpu_reader)), "FIFO lost reader");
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
