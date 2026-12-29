#pragma once
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace plugindb {
// FIFO applies to admission, not completion. No worker threads or detached work.
class FairGate {
public:
    struct Stats { size_t active, waiting; };
    class Permit {
    public:
        Permit() = default;
        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;
        Permit(Permit&& other) noexcept : gate_(other.gate_) { other.gate_ = nullptr; }
        Permit& operator=(Permit&& other) noexcept {
            if (this != &other) { reset(); gate_ = other.gate_; other.gate_ = nullptr; }
            return *this;
        }
        ~Permit() { reset(); }
        explicit operator bool() const { return gate_ != nullptr; }
        void reset() { if (gate_) { auto* gate = gate_; gate_ = nullptr; gate->release(); } }
    private:
        friend class FairGate;
        explicit Permit(FairGate* gate) : gate_(gate) {}
        FairGate* gate_ = nullptr;
    };
    explicit FairGate(size_t capacity = 4, size_t max_waiting = 64,
                      std::chrono::milliseconds timeout = std::chrono::seconds(3))
        : capacity_(capacity), max_waiting_(max_waiting), timeout_(timeout) {
        if (!capacity || timeout.count() < 0) throw std::invalid_argument("invalid fair gate limits");
    }
    Permit acquire() { return acquireFor(timeout_); }
    Permit acquireFor(std::chrono::milliseconds timeout) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        std::unique_lock<std::mutex> lock(mutex_);
        if (queue_.empty() && active_ < capacity_) { ++active_; return Permit(this); }
        if (queue_.size() >= max_waiting_) return Permit();
        // Addresses are unique while queued, avoiding ticket wraparound.
        char waiter;
        queue_.push_back(&waiter);
        const auto ready = [&] { return queue_.front() == &waiter && active_ < capacity_; };
        if (!cv_.wait_until(lock, deadline, ready)) {
            queue_.erase(std::find(queue_.begin(), queue_.end(), &waiter));
            cv_.notify_all(); return Permit();
        }
        queue_.pop_front(); ++active_; cv_.notify_all(); return Permit(this);
    }
    Stats stats() const {
        std::lock_guard<std::mutex> lock(mutex_); return {active_, queue_.size()};
    }
private:
    void release() {
        std::lock_guard<std::mutex> lock(mutex_); --active_; cv_.notify_all();
    }
    const size_t capacity_, max_waiting_;
    const std::chrono::milliseconds timeout_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<const void*> queue_;
    size_t active_ = 0;
};
} // namespace plugindb
