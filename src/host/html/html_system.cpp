#include "html_system.h"

#include <core/engine_extensions.h>
#include <host/html/html_service.h>

#include <utility>

namespace Corona::Html {

using Kernel::SystemState;

HtmlSystem::HtmlSystem(std::shared_ptr<HtmlService> service) : service_(std::move(service)) {}

HtmlSystem::~HtmlSystem() {
    stop();
}

bool HtmlSystem::initialize(Kernel::ISystemContext*) {
    if (get_state() != SystemState::idle || !service_ || !service_->prepare()) return false;
    state_ = SystemState::running;
    return true;
}

void HtmlSystem::start() {
    // UI can reserve views during initialize(), but page JS can only run
    // after every provider initialized successfully and the DAG is ready.
    if (get_state() == SystemState::running) service_->activate();
}

void HtmlSystem::update() {
#if !defined(_WIN32)
    // Headless hosts on platforms using a main-thread external CEF pump.
    // When native UI is present the host pumps while routing its event batch.
    if (get_state() == SystemState::running) service_->pump();
#endif
}

void HtmlSystem::stop() {
    // The host drains producers before the DAG stops. SystemManager may then
    // call stop() and shutdown() again. A failed start must never shut CEF down.
    if (get_state() != SystemState::running) return;
    state_ = SystemState::stopping;
    service_->shutdown();
    state_ = SystemState::stopped;
}

bool register_engine_module(std::shared_ptr<HtmlService> service) {
    if (!service) return false;
    return register_engine_system_provider({
        .bit = kEngineSystemHtml,
        .name = "HTML",
        .create = [service = std::move(service)] { return std::make_shared<HtmlSystem>(service); },
    });
}

}  // namespace Corona::Html
