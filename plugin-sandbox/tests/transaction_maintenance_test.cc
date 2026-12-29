#include "../database/database_service.h"
#include <atomic>
#include <condition_variable>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace plugindb {
struct TransactionMaintenanceTest {
    using Clock = std::chrono::steady_clock;
    using Session = DatabaseService::Session;
    struct Counts { std::atomic<int> calls{0}, closed{0}; std::atomic<bool> unlocked{false}; };
    static void check(bool value) { if (!value) throw std::runtime_error("transaction maintenance assertion failed"); }
    struct FakeConnection final : NativeConnection {
        DatabaseService& service;
        Counts& counts;
        FakeConnection(DatabaseService& s, Counts& c) : service(s), counts(c) {}
        Result execute(const Request&) override { ++counts.calls; Result r; r.ok = true; r.code = 0; return r; }
        ~FakeConnection() override {
            // Check from another thread: try_lock on an already-owned mutex on
            // the same thread is not a portable lock-ownership test.
            std::thread probe([&] {
                std::unique_lock<std::mutex> pool(service.pool_mutex_, std::try_to_lock);
                std::unique_lock<std::mutex> state(service.mutex_, std::try_to_lock);
                counts.unlocked = pool.owns_lock() && state.owns_lock();
            });
            probe.join();
            ++counts.closed;
        }
    };
    static void configure(DatabaseService& s) {
        s.config_.enabled = true; s.state_dir_validated_ = true;
        s.config_.sources["fake"].endpoint.backend = PostgreSQL;
        DatabaseService::Package package;
        package.binding.source = "fake";
        package.binding.operations = {"query", "begin", "commit", "rollback"};
        package.status.state = "initialized";
        s.packages_["hello"] = std::move(package);
    }
    static std::shared_ptr<Session> add(DatabaseService& s, Counts& c, Clock::time_point started) {
        auto session = std::make_shared<Session>();
        session->connection = std::make_unique<FakeConnection>(s, c);
        session->in_tx = true; session->tx_started = started;
        std::lock_guard<std::mutex> pool(s.pool_mutex_);
        s.connections_["hello"] = session; ++s.used_; return session;
    }
    static void run() {
        const auto now = Clock::now();
        {
            Counts counts; DatabaseService s; configure(s);
            auto session = add(s, counts, now);
            check(!DatabaseService::transactionDue(*session, now + std::chrono::seconds(10) - std::chrono::nanoseconds(1)));
            check(DatabaseService::transactionDue(*session, now + std::chrono::seconds(10)));
            s.maintainTransactions(now + std::chrono::seconds(9));
            check(counts.closed == 0 && s.used_ == 1);
            // A lock held by an actual caller is skipped without blocking.
            std::mutex mutex; std::condition_variable cv; bool locked = false, release = false;
            std::thread caller([&] {
                std::lock_guard<std::timed_mutex> exclusive(session->mutex);
                std::unique_lock<std::mutex> lock(mutex); locked = true; cv.notify_all();
                cv.wait(lock, [&] { return release; });
            });
            { std::unique_lock<std::mutex> lock(mutex); cv.wait(lock, [&] { return locked; }); }
            s.maintainTransactions(now + std::chrono::seconds(11));
            const bool skipped = counts.closed == 0;
            { std::lock_guard<std::mutex> lock(mutex); release = true; }
            cv.notify_all(); caller.join(); check(skipped);
            // Administrative exclusion skips maintenance, rather than waiting.
            { DatabaseService::AdminLease admin(s); s.maintainTransactions(now + std::chrono::seconds(11)); }
            check(counts.closed == 0);
            s.maintainTransactions(now + std::chrono::seconds(11));
            check(counts.closed == 1 && counts.calls == 0 && counts.unlocked);
            check(!session->in_tx && session->tx_expired && !session->connection && s.used_ == 0);
            s.maintainTransactions(now + std::chrono::seconds(12));
            check(counts.closed == 1 && s.used_ == 0);
            std::string error; check(s.start(error));
            Request request; request.op = "commit";
            auto result = s.execute("hello", request, false);
            check(!result.ok && result.code == 5201 && result.error.find("expired") != std::string::npos);
            request.op = "query"; request.statement = "SELECT 1";
            result = s.execute("hello", request, false);
            check(!result.ok && result.code == 5201 && result.error.find("expired") != std::string::npos);
            check(!session->connection && s.used_ == 0); // No credential lookup/reconnect.
            // Explicit begin is the only recovery. Inject a fresh fake, not a DB.
            session->connection = std::make_unique<FakeConnection>(s, counts); ++s.used_;
            request.op = "begin"; check(s.execute("hello", request, false).ok);
            check(!session->tx_expired && session->in_tx && counts.calls == 1);
            s.stop(); check(counts.closed == 1); // Local shared_ptr still owns Session.
            session.reset(); check(counts.closed == 2 && counts.unlocked);
        }
        {
            // Foreground expiration uses the same close-only path even if no
            // maintenance tick has occurred between begin and commit.
            Counts counts; DatabaseService s; configure(s); std::string error;
            auto session = add(s, counts, Clock::now() - std::chrono::seconds(11));
            check(s.start(error)); Request request; request.op = "commit";
            check(s.execute("hello", request, false).code == 5201);
            check(counts.closed == 1 && counts.calls == 0 && counts.unlocked);
            s.stop();
        }
        {
            // Real background tick, no DB and no ten-second test sleep.
            Counts counts; DatabaseService s; configure(s); std::string error;
            auto session = add(s, counts, Clock::now() - std::chrono::seconds(11));
            check(s.start(error)); const auto worker = s.maintenance_thread_.get_id();
            check(s.start(error) && worker == s.maintenance_thread_.get_id());
            const auto deadline = Clock::now() + std::chrono::seconds(3);
            while (!counts.closed && Clock::now() < deadline) std::this_thread::yield();
            const bool cleaned = counts.closed == 1;
            s.stop(); check(cleaned && !s.maintenance_thread_.joinable());
            check(counts.calls == 0 && counts.unlocked && session->tx_expired);
            s.stop(); check(s.start(error)); s.clear();
            check(!s.maintenance_thread_.joinable() && !s.enabled());
        }
    }
};
}
int main() {
    try { plugindb::TransactionMaintenanceTest::run(); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    std::cout << "transaction_maintenance_test: PASS\n";
}
