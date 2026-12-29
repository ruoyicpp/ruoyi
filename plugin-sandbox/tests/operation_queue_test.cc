#include "../supervisor/operation_queue.h"

#include <iostream>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
void require(bool condition, const char* expression, int line) {
    if (!condition) throw std::runtime_error(std::string("line ") +
        std::to_string(line) + ": " + expression);
}
#define CHECK(expression) require(static_cast<bool>(expression), #expression, __LINE__)
#define REQUIRE(expression) CHECK(expression)
#define CHECK_FALSE(expression) CHECK(!(expression))

using supervisor::OperationQueue;
using supervisor::OperationState;
using supervisor::OperationTaskResult;
using namespace std::chrono_literals;

// Tasks remain bounded even when an assertion aborts a test. No sleeps are used
// to guess whether the worker has begun; a promise explicitly marks that point.
class BlockingTask {
    struct State {
        std::promise<void> started;
        std::promise<void> release;
        std::shared_future<void> released = release.get_future().share();
    };
    std::shared_ptr<State> state_ = std::make_shared<State>();
    std::future<void> started_ = state_->started.get_future();
    bool released_ = false;
public:
    ~BlockingTask() { release(); }
    OperationQueue::Task task() const {
        auto state = state_;
        return [state](const std::string&) {
            state->started.set_value();
            if (state->released.wait_for(3s) != std::future_status::ready)
                return OperationTaskResult{false, "test_gate_timeout", {}, true};
            return OperationTaskResult{true, {}, "{}"};
        };
    }
    bool started() { return started_.wait_for(2s) == std::future_status::ready; }
    void release() {
        if (!released_) {
            released_ = true;
            state_->release.set_value();
        }
    }
};

std::optional<supervisor::OperationRecord> terminal(OperationQueue& queue,
                                                  const std::string& id) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline) {
        auto record = queue.get(id);
        if (record && record->state != OperationState::Queued &&
                      record->state != OperationState::Running) return record;
        std::this_thread::yield();
    }
    return std::nullopt;
}

OperationTaskResult success(const std::string&) { return {true, {}, "{}"}; }
}

static void test_completion() {
    OperationQueue queue;
    auto submitted = queue.submit("plugin", "start", "alice",
        [](const std::string& id) {
            return OperationTaskResult{!id.empty(), {}, "{\"ok\":true}"};
        });
    REQUIRE(static_cast<bool>(submitted));
    CHECK(submitted.error.empty());
    CHECK(submitted.id.size() == 64);
    CHECK(submitted.id.find_first_not_of("0123456789abcdef") == std::string::npos);
    auto record = terminal(queue, submitted.id);
    REQUIRE(record.has_value());
    CHECK(record->state == OperationState::Succeeded);
    CHECK(record->id == submitted.id);
    CHECK(record->plugin_id == "plugin");
    CHECK(record->verb == "start");
    CHECK(record->actor == "alice");
    CHECK(record->result_json == "{\"ok\":true}");
    CHECK(record->created_at_ms > 0);
    CHECK(record->started_at_ms > 0);
    CHECK(record->finished_at_ms > 0);
    record->actor = "modified copy";
    CHECK(queue.get(submitted.id)->actor == "alice");
    CHECK_FALSE(queue.get("absent").has_value());
    CHECK(std::string(OperationQueue::stateName(record->state)) == "succeeded");
    auto again = queue.submit("plugin", "stop", "alice", success);
    REQUIRE(static_cast<bool>(again));
    CHECK(again.id != submitted.id);
}

static void test_exceptions() {
    OperationQueue queue;
    auto first = queue.submit("one", "start", "actor", [](const std::string&)
                             -> OperationTaskResult { throw std::runtime_error("boom"); });
    REQUIRE(static_cast<bool>(first));
    auto failed = terminal(queue, first.id);
    REQUIRE(failed.has_value());
    CHECK(failed->state == OperationState::Failed);
    CHECK(failed->error == "boom");
    auto second = queue.submit("two", "start", "actor", [](const std::string&)
                              -> OperationTaskResult { throw 42; });
    REQUIRE(static_cast<bool>(second));
    failed = terminal(queue, second.id);
    REQUIRE(failed.has_value());
    CHECK(failed->state == OperationState::Failed);
    CHECK(failed->error == "task_exception");
    auto third = queue.submit("three", "start", "actor", success);
    REQUIRE(static_cast<bool>(third));
    REQUIRE(terminal(queue, third.id).has_value());
    CHECK(queue.get(third.id)->state == OperationState::Succeeded);
}

static void test_outcomes() {
    OperationQueue queue;
    auto failure = queue.submit("failure", "stop", "actor", [](const std::string&) {
        return OperationTaskResult{false, "denied", "{}"};
    });
    REQUIRE(static_cast<bool>(failure));
    auto record = terminal(queue, failure.id);
    REQUIRE(record.has_value());
    CHECK(record->state == OperationState::Failed);
    CHECK(record->error == "denied");
    auto timeout = queue.submit("timeout", "start", "actor", [](const std::string&) {
        return OperationTaskResult{true, "execution_timeout", "{}", true};
    });
    REQUIRE(static_cast<bool>(timeout));
    record = terminal(queue, timeout.id);
    REQUIRE(record.has_value());
    CHECK(record->state == OperationState::Unknown);
    CHECK(record->error == "execution_timeout");
    CHECK(std::string(OperationQueue::stateName(record->state)) == "unknown");
}

static void test_duplicates_and_capacity() {
    OperationQueue queue(1);
    BlockingTask gate;
    auto running = queue.submit("running", "start", "actor", gate.task());
    REQUIRE(static_cast<bool>(running));
    REQUIRE(gate.started());
    CHECK(queue.get(running.id)->state == OperationState::Running);
    CHECK(queue.submit("running", "stop", "actor", success).error == "plugin_busy");
    auto queued = queue.submit("queued", "start", "actor", success);
    REQUIRE(static_cast<bool>(queued));
    CHECK(queue.get(queued.id)->state == OperationState::Queued);
    CHECK(queue.submit("queued", "stop", "actor", success).error == "plugin_busy");
    auto overflow = queue.submit("overflow", "start", "actor", success);
    CHECK_FALSE(static_cast<bool>(overflow));
    CHECK(overflow.id.empty());
    CHECK(overflow.error == "queue_full");
    gate.release();
    REQUIRE(terminal(queue, queued.id).has_value());
    CHECK(queue.get(queued.id)->state == OperationState::Succeeded);
}

static void test_shutdown_cancellation() {
    OperationQueue queue;
    BlockingTask gate;
    std::atomic<bool> cancelled_ran{false};
    auto running = queue.submit("running", "start", "actor", gate.task());
    REQUIRE(static_cast<bool>(running));
    REQUIRE(gate.started());
    auto waiting = queue.submit("waiting", "start", "actor", [&](const std::string&) {
        cancelled_ran = true;
        return OperationTaskResult{true, {}, "{}"};
    });
    REQUIRE(static_cast<bool>(waiting));
    auto shutdown = std::async(std::launch::async, [&] { queue.shutdown(); });
    // This is observable before releasing the running task: shutdown has closed
    // acceptance and cancelled the pending item, but cannot finish its join yet.
    auto cancelled = terminal(queue, waiting.id);
    CHECK(cancelled.has_value());
    if (cancelled) {
        CHECK(cancelled->state == OperationState::Failed);
        CHECK(cancelled->error == "cancelled");
        CHECK(cancelled->started_at_ms == 0);
        CHECK(cancelled->finished_at_ms > 0);
    }
    CHECK(queue.submit("new", "start", "actor", success).error == "stopped");
    CHECK(shutdown.wait_for(0ms) == std::future_status::timeout);
    gate.release();
    shutdown.get();
    CHECK_FALSE(cancelled_ran.load());
    CHECK(queue.get(running.id)->state == OperationState::Succeeded);
    queue.shutdown(); // Idempotent.
}

static void test_bounded_history() {
    OperationQueue queue(4, 1);
    auto first = queue.submit("first", "start", "actor", success);
    REQUIRE(static_cast<bool>(first));
    REQUIRE(terminal(queue, first.id).has_value());
    BlockingTask gate;
    auto live = queue.submit("live", "start", "actor", gate.task());
    REQUIRE(static_cast<bool>(live));
    REQUIRE(gate.started());
    auto waiting = queue.submit("waiting", "start", "actor", success);
    REQUIRE(static_cast<bool>(waiting));
    CHECK(queue.get(first.id).has_value());
    CHECK(queue.get(live.id)->state == OperationState::Running);
    CHECK(queue.get(waiting.id)->state == OperationState::Queued);
    gate.release();
    REQUIRE(terminal(queue, waiting.id).has_value());
    CHECK_FALSE(queue.get(first.id).has_value());
    CHECK_FALSE(queue.get(live.id).has_value());
    CHECK(queue.get(waiting.id).has_value());
}

static void test_zero_and_invalid() {
    OperationQueue disabled(0);
    CHECK(disabled.submit("p", "start", "actor", success).error == "queue_full");
    OperationQueue queue(1, 0);
    CHECK(queue.submit("", "start", "actor", success).error == "invalid_operation");
    CHECK(queue.submit("p", "", "actor", success).error == "invalid_operation");
    CHECK(queue.submit("p", "start", "actor", {}).error == "invalid_operation");
    auto submitted = queue.submit("p", "start", "actor", success);
    REQUIRE(static_cast<bool>(submitted));
    queue.shutdown(); // May cancel or complete, either terminal is not retained.
    CHECK_FALSE(queue.get(submitted.id).has_value());
}

int main() {
    try {
        test_completion();
        test_exceptions();
        test_outcomes();
        test_duplicates_and_capacity();
        test_shutdown_cancellation();
        test_bounded_history();
        test_zero_and_invalid();
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << std::endl;
        return 1;
    }
    return 0;
}
