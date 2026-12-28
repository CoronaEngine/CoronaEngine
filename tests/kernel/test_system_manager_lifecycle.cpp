#include "kernel/system/i_system_manager.h"
#include "kernel/system/i_system_context.h"
#include "kernel/system/frame_parallel.h"
#include "kernel/system/system_base.h"

#include <kernel/system/dag_tail.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <numeric>
#include <thread>
#include <vector>

namespace {

class PassiveSystem : public Corona::Kernel::SystemBase {
public:
    explicit PassiveSystem(std::string_view name) : name_(name) {}

    std::string_view get_name() const override { return name_; }
    int get_priority() const override { return 0; }
    bool initialize(Corona::Kernel::ISystemContext*) override { return true; }
    void update() override {}
    void shutdown() override {}

private:
    std::string_view name_;
};

class ReentrantStopSystem final : public Corona::Kernel::SystemBase {
public:
    explicit ReentrantStopSystem(Corona::Kernel::ISystemManager* manager)
        : manager_(manager) {}

    std::string_view get_name() const override { return "Reentrant"; }
    int get_priority() const override { return 1; }
    bool initialize(Corona::Kernel::ISystemContext*) override { return true; }
    void update() override {}
    void shutdown() override {}
    void stop() override {
        found_peer_.store(manager_->get_system("Peer") != nullptr,
                          std::memory_order_release);
    }

    std::atomic<bool> found_peer_{false};

private:
    Corona::Kernel::ISystemManager* manager_;
};

bool reject_failed_tail() {
    using namespace Corona::Kernel;
    struct FailedTail final : PassiveSystem, IDagTail {
        FailedTail() : PassiveSystem("Tail") {}
        std::string_view get_name() const override { return "Tail"; }
        bool dag_enter() override {
            owner = std::this_thread::get_id();
            throw std::runtime_error("injected partial startup failure");
        }
        void dag_step(DagSceneState) override { ++updates; }
        void dag_leave() override { cleanup = std::this_thread::get_id(); ++cleanups; }
        std::thread::id owner, cleanup;
        unsigned updates{}, cleanups{};
    };
    struct Provider final : PassiveSystem {
        Provider() : PassiveSystem("Host") {}
        void start() override { started = true; }
        bool started = false;
    };
    auto manager = create_system_manager();
    auto tail = std::make_shared<FailedTail>();
    auto provider = std::make_shared<Provider>();
    manager->register_system(tail);
    manager->register_system(provider);
    if (!manager->initialize_all()) return false;
    if (manager->start_all()) return false;  // Cannot fall back to a separate system thread.
    if (manager->configure_dag({.nodes = {{"Tail"}}})) return false;
    if (manager->configure_dag({.nodes = {{"Tail"}}, .tail = "Tail"})) return false;
    if (!manager->configure_dag({.tail = "Tail"}) || manager->start_all()) return false;
    manager->stop_all();
    manager->stop_all();
    manager->shutdown_all();
    return tail->updates == 0 && tail->cleanups == 1 && tail->owner == tail->cleanup &&
           tail->owner != std::this_thread::get_id() && !provider->started;
}

bool context_exposes_frame_parallel() {
    using namespace Corona::Kernel;
    struct ProbeSystem final : PassiveSystem {
        ProbeSystem() : PassiveSystem("Probe") {}
        bool initialize(ISystemContext* ctx) override {
            context = ctx;
            return true;
        }
        void update() override {
            updates.fetch_add(1, std::memory_order_release);
            auto* parallel = context != nullptr ? context->frame_parallel() : nullptr;
            if (parallel == nullptr || !parallel->enabled() || parallel->worker_count() != 2) return;
            std::vector<int> values(64, 0);
            parallel->parallel_for(values.size(), [&](std::size_t begin, std::size_t end) {
                for (std::size_t i = begin; i < end; ++i) values[i] = static_cast<int>(i + 1);
            });
            if (std::accumulate(values.begin(), values.end(), 0) == 64 * 65 / 2) {
                observed.store(true, std::memory_order_release);
            }
        }
        ISystemContext* context{};
        std::atomic<int> updates{0};
        std::atomic<bool> observed{false};
    };

    auto manager = create_system_manager();
    auto probe = std::make_shared<ProbeSystem>();
    manager->register_system(probe);
    if (!manager->initialize_all()) return false;
    if (!manager->configure_dag({.nodes = {{"Probe"}}, .tick_rate = 200, .worker_threads = 2})) {
        return false;
    }
    if (!manager->start_all()) return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (probe->updates.load(std::memory_order_acquire) == 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    manager->stop_all();
    manager->shutdown_all();
    return probe->updates.load(std::memory_order_acquire) > 0 &&
           probe->observed.load(std::memory_order_acquire);
}
}  // namespace

int main() {
    if (!reject_failed_tail()) {
        std::cerr << "tail startup did not roll back on the scheduler thread\n";
        return 1;
    }
    if (!context_exposes_frame_parallel()) {
        std::cerr << "system context did not expose the configured frame-parallel executor\n";
        return 1;
    }
    auto manager = Corona::Kernel::create_system_manager();
    auto peer = std::make_shared<PassiveSystem>("Peer");
    auto reentrant = std::make_shared<ReentrantStopSystem>(manager.get());
    manager->register_system(peer);
    manager->register_system(reentrant);

    std::atomic<bool> completed{false};
    std::thread watchdog([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (!completed.load(std::memory_order_acquire)) {
            std::cerr << "stop_all held the manager lock while invoking a system callback\n";
            std::_Exit(2);
        }
    });

    manager->stop_all();
    completed.store(true, std::memory_order_release);
    watchdog.join();

    if (!reentrant->found_peer_.load(std::memory_order_acquire)) {
        std::cerr << "reentrant system lookup did not find the registered peer\n";
        return 1;
    }
    return 0;
}
