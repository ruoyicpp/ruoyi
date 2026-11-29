#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace supervisor {

enum class OperationState { Queued, Running, Succeeded, Failed, Unknown };

struct OperationTaskResult {
    bool success = false;
    std::string error;
    std::string result_json;
    // Set when the task cannot determine its outcome (for example, a timeout).
    // Unknown takes precedence over success. The task itself must be bounded.
    bool unknown = false;
};

struct OperationRecord {
    std::string id;
    std::string plugin_id;
    std::string verb;
    std::string actor;
    OperationState state = OperationState::Queued;
    std::string error;
    std::string result_json;
    // Unix epoch milliseconds; zero means the event has not occurred.
    std::int64_t created_at_ms = 0;
    std::int64_t started_at_ms = 0;
    std::int64_t finished_at_ms = 0;
};

struct OperationSubmitResult {
    std::string id; // Nonempty only on acceptance.
    std::string error;
    explicit operator bool() const noexcept { return !id.empty(); }
};

class OperationQueue {
public:
    using Task = std::function<OperationTaskResult(const std::string& id)>;

    // Capacity counts queued tasks, excluding the single running task.
    // History retains at most history_capacity terminal records; live records
    // are never evicted. Zero capacity rejects submissions; zero history is valid.
    explicit OperationQueue(std::size_t capacity = 64,
                            std::size_t history_capacity = 256);
    ~OperationQueue();
    OperationQueue(const OperationQueue&) = delete;
    OperationQueue& operator=(const OperationQueue&) = delete;

    OperationSubmitResult submit(std::string plugin_id, std::string verb,
                                 std::string actor, Task task);
    std::optional<OperationRecord> get(const std::string& id) const;

    // Idempotent, concurrent-safe: stop acceptance, mark waiting tasks failed
    // with error "cancelled", and join the worker. Does not interrupt a running
    // task: callers MUST provide bounded tasks. Calling from the worker requests
    // stop only; a later external shutdown/destructor must join. Never destroy
    // this queue from one of its tasks.
    void shutdown();
    static const char* stateName(OperationState state) noexcept;

private:
    struct Pending {
        std::string id;
        Task task;
    };
    void run();
    void retainTerminalLocked(const std::string& id);
    static std::int64_t nowMs();

    const std::size_t capacity_;
    const std::size_t history_capacity_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    bool stopping_ = false;
    std::deque<Pending> pending_;
    std::unordered_map<std::string, OperationRecord> records_;
    std::unordered_set<std::string> busy_plugins_;
    std::deque<std::string> terminal_ids_;
    // Serializes external joiners without holding the state mutex while joining.
    std::mutex join_mutex_;
    std::thread worker_;
    std::thread::id worker_id_;
};

} // namespace supervisor
