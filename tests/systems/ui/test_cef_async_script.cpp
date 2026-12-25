// Exercise the real V8 promise bridge without SDL, Python or a scene.
#include <concurrency/thread_pool.h>
#include <host/html/html_host.h>
#include <host/html/dynamic_bridge.h>
#include <host/html/html_service.h>
#include <host/javascript/reflection_binding.h>
#include <nlohmann/json.hpp>
#include <services/reflection/api.h>
#include <services/reflection/reflection.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;
using Number = std::int64_t;
std::atomic<int> sessions{};
std::atomic<Number> blocked{};
std::atomic<bool> failed{};
std::counting_semaphore<4> resume{0};
std::vector<Number> calls;  // One FIFO consumer, read after pool shutdown.

Number work(Number id) {
    calls.push_back(id);
    if (id < 0) throw std::runtime_error("native error");
    if (id == 1 || id == 101 || id == 201 || id == 301) {
        blocked = id;
        if (!resume.try_acquire_for(id == 301 ? 30s : 10s)) failed = true;
    }
    return id;
}

using namespace Corona::Html;
constexpr unsigned blue = 0x0000ff, yellow = 0xffff00, cyan = 0x00ffff, green = 0x00ff00;

template<class Predicate>
bool wait(HtmlService& service, Predicate ready) {
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (!failed && std::chrono::steady_clock::now() < deadline) {
        service.pump();
        if (ready()) return true;
        std::this_thread::sleep_for(1ms);
    }
    failed = true;
    return false;
}

bool painted(HtmlService& service, ViewId view, unsigned expected) {
    const auto ok = wait(service, [&] {
        auto frame = service.take_latest_frame(view);
        if (!frame || !frame->valid()) return false;
        const auto& p = frame->bgra;
        const unsigned color = p[0] | (p[1] << 8) | (p[2] << 16);
        if (color == 0xff0000) failed = true;
        return color == expected;
    });
    if (!ok) std::fprintf(stderr, "Missing frame %06x (blocked=%lld)\n", expected, (long long)blocked.load());
    return ok;
}

int concurrent_views(HtmlService& service) {
    const auto open = [&](int page) {
        return service.create_view({.url = ASYNC_SCRIPT_PAGE, .route = "/Concurrent" + std::to_string(page),
                                    .width = 64, .height = 64});
    };
    const auto retiring = open(1);
    wait(service, [] { return blocked == 301; });
    const auto surviving = open(2);
    painted(service, surviving, blue);
    service.close_view(retiring);
    wait(service, [&] {
        for (const auto& event : service.drain_events())
            if (event.view == retiring && event.kind == Event::Kind::Closed) return true;
        return false;
    });
    const auto replacement = open(3);
    painted(service, replacement, blue);
    resume.release();
    painted(service, surviving, green);
    painted(service, replacement, green);
    service.shutdown();
    Corona::Concurrency::ThreadPool::instance().stop();
    if (failed || !surviving || !replacement || replacement == retiring || sessions != 3 ||
        calls != std::vector<Number>{301, 302, 303}) {
        std::fprintf(stderr, "unexpected concurrent replies (sessions=%d, calls=%zu)\n", sessions.load(), calls.size());
        return 1;
    }
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    using namespace Corona;
    if (auto rc = Html::initialize_for_process(argc, argv)) return *rc;
    Reflection::Registration batch{Reflection::Access::Api};
    batch.function("test.counter", +[] { return UINT64_MAX; });
    batch.function("work", &work).param("id");
    batch.function("hidden", +[] {});
    auto registration = Reflection::runtime_registry().commit(std::move(batch));
    auto service = Html::create_html_service();
    if (!registration.ok() || !service->start()) return 1;
    // A real local document can reload the same URL with a fresh V8 context.
    Html::configure_page_bridge(ASYNC_SCRIPT_PAGE, nullptr, {.reflection = +[] {
        ++sessions;
        Host::JavaScript::Policy policy;
        policy.globals = {"test.counter", "work"};
        return Host::JavaScript::bind_reflection(*Reflection::api(ABI_VERSION), std::move(policy));
    }});
    if (argc == 2 && std::string_view(argv[1]) == "--concurrent-views") return concurrent_views(*service);
    auto view = service->create_view({.url = ASYNC_SCRIPT_PAGE, .width = 64, .height = 64});
    painted(*service, view, blue);
    resume.release();
    painted(*service, view, yellow);
    wait(*service, [] { return blocked == 101; });
    // Reload the same URL with a task running and a second task still queued.
    if (!service->post_input(view, Html::Focus{true}) ||
        !service->post_input(view, Html::MouseClick{{20, 20, {}}, Html::MouseButton::Left, false, 1}))
        failed = true;
    painted(*service, view, cyan);
    resume.release();
    painted(*service, view, green);
    wait(*service, [] { return blocked == 201; });
    // The service must stop while native work is still blocked. This models
    // the host order in which UI stops before the systems DAG and task pool.
    service->shutdown();
    resume.release();
    Corona::Concurrency::ThreadPool::instance().stop();
    std::vector<Number> expected;
    for (int i = 1; i <= 64; ++i) expected.push_back(i);
    expected.insert(expected.end(), {-1, 101, 103, 201});
    if (failed || sessions != 2 || calls != expected) {
        std::fprintf(stderr, "unexpected calls (%zu), pages (%d)\n", calls.size(), sessions.load());
        return 1;
    }
    return 0;
}
