// Exercise the real V8 promise bridge without SDL, ImGui, Python or a scene.
#include <concurrency/thread_pool.h>
#include <host/html/html_host.h>
#include <host/html/dynamic_bridge.h>
#include <host/html/html_service.h>
#include <services/reflection/reflection.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <semaphore>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;
using Number = std::int64_t;
std::atomic<int> page{}, checkpoint{};
std::atomic<Number> blocked{};
std::atomic<bool> failed{};
std::counting_semaphore<4> resume{0};
std::vector<Number> calls;  // One FIFO consumer, read after pool shutdown.

Number work(Number id) {
    calls.push_back(id);
    if (id < 0) throw std::runtime_error("native error");
    if (id == 1 || id == 101 || id == 201) {
        blocked = id;
        if (!resume.try_acquire_for(10s)) failed = true;
    }
    return id;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace Corona;
    if (auto rc = Html::initialize_for_process(argc, argv)) return *rc;
    Reflection::Registration batch{Reflection::Access::Api};
    batch.function("work", &work).param("id").meta("js.async", true);
    batch.function("nextPage", +[]() -> Number { return ++page; });
    batch.function("started", +[](Number id) { return blocked == id; }).param("id");
    batch.function("report", +[](Number id) { checkpoint = static_cast<int>(id); }).param("id");
    batch.function("fail", +[](const std::string& error) {
        failed = true;
        std::fprintf(stderr, "JS: %s\n", error.c_str());
    }).param("error");
    auto registration = Reflection::runtime_registry().commit(std::move(batch));
    auto service = Html::create_html_service();
    if (!registration.ok() || !service->start()) return 1;
    // A real local document can reload the same URL with a fresh V8 context.
    Html::configure_page_bridge(ASYNC_SCRIPT_PAGE, {"work", "nextPage", "started", "report", "fail"});
    auto view = service->create_view({.url = ASYNC_SCRIPT_PAGE, .width = 64, .height = 64});
    for (int step = 1; step <= 3 && view && !failed; ++step) {
        const auto deadline = std::chrono::steady_clock::now() + 8s;
        while (checkpoint < step && !failed && std::chrono::steady_clock::now() < deadline) {
            service->pump();
            std::this_thread::sleep_for(1ms);
        }
        if (checkpoint != step) {
            std::fprintf(stderr, "missing checkpoint %d (page %d)\n", step, page.load());
            failed = true;
        }
        if (step < 3) resume.release();
    }
    // The service must stop while native work is still blocked. This models
    // the host order in which UI stops before the systems DAG and task pool.
    service->shutdown();
    resume.release();
    Corona::Concurrency::ThreadPool::instance().stop();
    std::vector<Number> expected;
    for (int i = 1; i <= 64; ++i) expected.push_back(i);
    expected.insert(expected.end(), {-1, 101, 103, 201});
    if (failed || page != 2 || calls != expected) {
        std::fprintf(stderr, "unexpected calls (%zu), pages (%d)\n", calls.size(), page.load());
        return 1;
    }
    return 0;
}
