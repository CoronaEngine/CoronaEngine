#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace Corona::Dispatch {

// When admission depends on an in-flight ticket table, both changes must
// commit under the same owner lock. All operations except wake() require
// that lock. Use Queue instead for self-contained bounded commands.
template<class T>
class Inbox {
   public:
    void post(T item, bool urgent = false) {
        if (urgent) items_.push_front(std::move(item));
        else items_.push_back(std::move(item));
        changed_.notify_one();
    }

    template<class Stopped>
    void wait(std::unique_lock<std::mutex>& lock, std::chrono::milliseconds timeout, Stopped stopped) {
        changed_.wait_for(lock, timeout, [&] { return !items_.empty() || stopped(); });
    }

    // The caller may coalesce the tail or check the head against its budget.
    // References cannot outlive the transaction or a mutation of the inbox.
    [[nodiscard]] const T* front() const { return items_.empty() ? nullptr : &items_.front(); }
    [[nodiscard]] T* back() { return items_.empty() ? nullptr : &items_.back(); }

    [[nodiscard]] std::deque<T> take_all() {
        std::deque<T> batch;
        items_.swap(batch);
        return batch;
    }

    [[nodiscard]] std::optional<T> pop() {
        if (items_.empty()) return std::nullopt;
        auto item = std::move(items_.front());
        items_.pop_front();
        return item;
    }

    [[nodiscard]] std::vector<T> drain(std::size_t limit) {
        const auto count = (std::min)(limit, items_.size());
        std::vector<T> batch;
        batch.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            batch.push_back(std::move(items_.front()));
            items_.pop_front();
        }
        return batch;
    }

    template<class Predicate>
    void discard(Predicate matches) { std::erase_if(items_, matches); }

    [[nodiscard]] std::size_t size() const { return items_.size(); }
    void clear() { items_.clear(); }
    void wake() { changed_.notify_all(); }

   private:
    std::deque<T> items_;
    std::condition_variable changed_;
};

}  // namespace Corona::Dispatch
