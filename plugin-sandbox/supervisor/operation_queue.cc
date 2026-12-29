#include "operation_queue.h"
#include "../common/hmac.h"

#include <atomic>
#include <chrono>
#include <exception>
#include <utility>

namespace supervisor {
namespace {
std::atomic<std::uint64_t> next_sequence{0};
}

OperationQueue::OperationQueue(std::size_t capacity, std::size_t history_capacity)
    : capacity_(capacity), history_capacity_(history_capacity),
      worker_(&OperationQueue::run, this), worker_id_(worker_.get_id()) {}

OperationQueue::~OperationQueue() { shutdown(); }

std::int64_t OperationQueue::nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

OperationSubmitResult OperationQueue::submit(std::string plugin_id,
                                            std::string verb,
                                            std::string actor, Task task) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) return {{}, "stopped"};
    if (plugin_id.empty() || verb.empty() || !task)
        return {{}, "invalid_operation"};
    if (busy_plugins_.count(plugin_id)) return {{}, "plugin_busy"};
    if (pending_.size() >= capacity_) return {{}, "queue_full"};

    // Randomness provides uniqueness across processes/restarts; a fixed-width
    // process-wide hex sequence also distinguishes queue instances. Keep IDs
    // pure lowercase hex and at most 64 characters for HTTP/reload consumers.
    // Fail closed on RNG failure rather than using a predictable ID alone.
    std::string id = rycrypto::randomHex(24);
    if (id.empty()) return {{}, "random_failed"};
    auto sequence = next_sequence.fetch_add(1);
    static constexpr char hex[] = "0123456789abcdef";
    char suffix[16];
    for (int i = 15; i >= 0; --i) {
        suffix[i] = hex[sequence & 0xf];
        sequence >>= 4;
    }
    id.append(suffix, sizeof(suffix));
    OperationRecord record;
    record.id = id;
    record.plugin_id = std::move(plugin_id);
    record.verb = std::move(verb);
    record.actor = std::move(actor);
    record.created_at_ms = nowMs();
    // Roll back any partially allocated bookkeeping if submission throws.
    const auto inserted = records_.emplace(id, std::move(record));
    try {
        busy_plugins_.insert(inserted.first->second.plugin_id);
        pending_.push_back({id, std::move(task)});
    } catch (...) {
        busy_plugins_.erase(inserted.first->second.plugin_id);
        records_.erase(inserted.first);
        throw;
    }
    ready_.notify_one();
    return {id, {}};
}

std::optional<OperationRecord> OperationQueue::get(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = records_.find(id);
    if (it == records_.end()) return std::nullopt;
    return it->second;
}

void OperationQueue::retainTerminalLocked(const std::string& id) {
    terminal_ids_.push_back(id);
    while (terminal_ids_.size() > history_capacity_) {
        records_.erase(terminal_ids_.front());
        terminal_ids_.pop_front();
    }
}

void OperationQueue::shutdown() {
    // Destroy cancelled callbacks outside the queue lock: captured resources may
    // have destructors which call back into get()/submit().
    std::deque<Pending> cancelled;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        cancelled.swap(pending_);
        for (const auto& item : cancelled) {
            auto& record = records_.at(item.id);
            record.state = OperationState::Failed;
            record.error = "cancelled";
            record.finished_at_ms = nowMs();
            busy_plugins_.erase(record.plugin_id);
            retainTerminalLocked(item.id);
        }
    }
    ready_.notify_all();
    if (std::this_thread::get_id() == worker_id_) return;
    std::lock_guard<std::mutex> join_lock(join_mutex_);
    if (worker_.joinable()) worker_.join();
}

void OperationQueue::run() {
    for (;;) {
        Pending item;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            ready_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
            if (stopping_) return;
            item = std::move(pending_.front());
            pending_.pop_front();
            auto& record = records_.at(item.id);
            record.state = OperationState::Running;
            record.started_at_ms = nowMs();
        }
        OperationTaskResult result;
        try {
            result = item.task(item.id);
        } catch (const std::exception& ex) {
            result = {false, ex.what(), {}, false};
        } catch (...) {
            result = {false, "task_exception", {}, false};
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto& record = records_.at(item.id);
            record.state = result.unknown ? OperationState::Unknown :
                           result.success ? OperationState::Succeeded :
                                            OperationState::Failed;
            record.error = std::move(result.error);
            record.result_json = std::move(result.result_json);
            record.finished_at_ms = nowMs();
            busy_plugins_.erase(record.plugin_id);
            retainTerminalLocked(item.id);
        }
    }
}

const char* OperationQueue::stateName(OperationState state) noexcept {
    switch (state) {
    case OperationState::Queued: return "queued";
    case OperationState::Running: return "running";
    case OperationState::Succeeded: return "succeeded";
    case OperationState::Failed: return "failed";
    case OperationState::Unknown: return "unknown";
    }
    return "unknown";
}

} // namespace supervisor
