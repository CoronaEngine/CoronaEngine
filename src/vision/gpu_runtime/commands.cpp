#include "commands.h"

namespace ocarina {
Stream &Stream::operator<<(CommitStream) {
    CommandBatch batch = std::move(pending_);
    pending_.clear();
    auto stream = queue_.stream();
    std::vector<std::shared_ptr<const void>> keep;
    auto flush = [&] {
        last_ = stream << Corona::Gpu::commit();
        if (last_.data) {
            for (auto &owner : keep) last_.data->retain(std::move(owner));
        }
        keep.clear();
    };
    for (auto &entry : batch.entries_) {
        if (auto *cmd = std::get_if<HardwareExecutor::Command>(&entry)) {
            stream << std::move(*cmd);
        } else if (auto *pass = std::get_if<ProfiledDispatch>(&entry)) {
            stream << std::move(pass->command);
        } else if (auto *resource = std::get_if<Retained>(&entry)) {
            keep.push_back(std::move(resource->owner));
        } else {
            flush();
            Corona::Gpu::Queue::wait_completed(last_);
            if (auto *task = std::get_if<std::function<void()>>(&entry)) (*task)();
        }
    }
    flush();
    return *this;
}
} // namespace ocarina
