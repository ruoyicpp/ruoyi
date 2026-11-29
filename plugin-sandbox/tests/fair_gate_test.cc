// Standalone, DB-free test. Assertions remain enabled even with -DNDEBUG.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include "../database/fair_gate.h"
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
namespace {
void waitForWaiting(plugindb::FairGate& gate, size_t count) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (gate.stats().waiting != count && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    assert(gate.stats().waiting == count);
}
void fifo() {
    plugindb::FairGate gate(1, 8, 5s);
    auto held = gate.acquire(); assert(held);
    std::vector<int> order;
    std::mutex mutex;
    std::vector<std::thread> threads;
    for (int i = 0; i < 6; ++i) {
        threads.emplace_back([&, i] {
            auto permit = gate.acquire(); assert(permit);
            std::lock_guard<std::mutex> lock(mutex); order.push_back(i);
        });
        waitForWaiting(gate, static_cast<size_t>(i + 1));
    }
    held.reset();
    for (auto& thread : threads) thread.join();
    assert((order == std::vector<int>{0, 1, 2, 3, 4, 5}));
    assert(gate.stats().active == 0 && gate.stats().waiting == 0);
}
void timeoutAndCapacity() {
    plugindb::FairGate gate(1, 2, 5s);
    auto held = gate.acquire(); assert(held);
    std::atomic<bool> timed_out{false};
    std::atomic<bool> successor{false};
    std::thread first([&] {
        const auto start = std::chrono::steady_clock::now();
        auto permit = gate.acquireFor(200ms);
        assert(!permit);
        assert(std::chrono::steady_clock::now() - start >= 200ms);
        timed_out = true;
    });
    waitForWaiting(gate, 1);
    std::thread second([&] { auto permit = gate.acquire(); assert(permit); successor = true; });
    waitForWaiting(gate, 2);
    // Full queue rejects immediately rather than waiting for the requested timeout.
    const auto start = std::chrono::steady_clock::now();
    auto rejected = gate.acquireFor(5s); assert(!rejected);
    assert(std::chrono::steady_clock::now() - start < 1s);
    first.join(); assert(timed_out);
    waitForWaiting(gate, 1);
    held.reset(); second.join(); assert(successor);
    assert(gate.stats().waiting == 0 && gate.stats().active == 0);
}
void defaultConcurrencyAndMove() {
    plugindb::FairGate gate;
    auto a = gate.acquire(); auto b = gate.acquire();
    auto c = gate.acquire(); auto d = gate.acquire();
    assert(a && b && c && d && gate.stats().active == 4);
    auto blocked = gate.acquireFor(20ms); assert(!blocked);
    assert(gate.stats().waiting == 0);
    auto moved = std::move(a); assert(moved && !a);
    b = std::move(moved); assert(b && !moved);
    assert(gate.stats().active == 3);
    b.reset(); c.reset(); d.reset();
    assert(gate.stats().active == 0);
    plugindb::FairGate no_wait(1, 0);
    auto only = no_wait.acquire(); assert(only);
    auto full = no_wait.acquire(); assert(!full);
}
} // namespace
int main() {
    fifo(); timeoutAndCapacity(); defaultConcurrencyAndMove();
    return 0;
}
