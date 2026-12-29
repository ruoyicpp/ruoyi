// POSIX-only, no libpq, database, or network endpoint required.
// Compile this translation unit alone: it includes the production poll helper.
// Intentionally NOT compiled or executed as part of this change.
#define NATIVE_DEADLINE_TEST_ONLY
#include "../database/native_driver.cc"
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <iostream>
#include <cstdlib>

namespace {
void check(bool value, const char* message) {
    if (!value) { std::cerr << message << '\n'; std::exit(1); }
}
volatile sig_atomic_t interrupts = 0;
void interrupted(int) { interrupts = 1; }
struct Pair {
    int fd[2];
    Pair() { check(::socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0, "socketpair"); }
    ~Pair() { for (int f : fd) if (f >= 0) ::close(f); }
};
}
int main() {
    using namespace plugindb::detail;
    using namespace std::chrono;
    Pair sockets;
    check(!waitSocket(-1, POLLIN, Clock::now() + milliseconds(20)), "invalid fd");
    check(!waitSocket(sockets.fd[0], POLLIN, Clock::now()), "expired deadline");
    check(waitSocket(sockets.fd[0], POLLOUT, Clock::now() + seconds(1)), "writable");

    // A permanently silent peer must not block, even when poll is interrupted.
    struct sigaction action{}, previous{};
    action.sa_handler = interrupted;
    ::sigemptyset(&action.sa_mask);
    check(::sigaction(SIGALRM, &action, &previous) == 0, "sigaction");
    itimerval timer{};
    timer.it_value.tv_usec = 1000;
    timer.it_interval.tv_usec = 1000;
    check(::setitimer(ITIMER_REAL, &timer, nullptr) == 0, "setitimer");
    const auto start = Clock::now();
    const auto deadline = start + milliseconds(60);
    const bool ready = waitSocket(sockets.fd[0], POLLIN, deadline);
    const auto elapsed = Clock::now() - start;
    itimerval off{};
    check(::setitimer(ITIMER_REAL, &off, nullptr) == 0, "stop timer");
    check(::sigaction(SIGALRM, &previous, nullptr) == 0, "restore signal");
    check(!ready && interrupts, "silent read / EINTR deadline");
    check(elapsed >= milliseconds(60) && elapsed < seconds(2), "deadline elapsed bound");

    // Readiness must not extend the original deadline on a subsequent wait.
    char byte = 'x', received = 0;
    check(::write(sockets.fd[1], &byte, 1) == 1, "write byte");
    check(waitSocket(sockets.fd[0], POLLIN, Clock::now() + seconds(1)), "readable");
    check(::read(sockets.fd[0], &received, 1) == 1 && received == byte, "read byte");
    check(!waitSocket(sockets.fd[0], POLLIN, deadline), "absolute deadline reused");

    // Backpressure: a full nonblocking send buffer must time out on POLLOUT.
    const int flags = ::fcntl(sockets.fd[0], F_GETFL, 0);
    check(flags >= 0 && ::fcntl(sockets.fd[0], F_SETFL, flags | O_NONBLOCK) == 0, "nonblocking");
    char buffer[4096]{};
    for (;;) {
        const auto n = ::write(sockets.fd[0], buffer, sizeof(buffer));
        if (n > 0) continue;
        if (n < 0 && errno == EINTR) continue;
        check(n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK), "fill send buffer");
        break;
    }
    check(!waitSocket(sockets.fd[0], POLLOUT, Clock::now() + milliseconds(30)), "flush backpressure deadline");
    ::close(sockets.fd[1]); sockets.fd[1] = -1;
    check(waitSocket(sockets.fd[0], POLLIN, Clock::now() + seconds(1)), "peer close readiness");
    std::cout << "native_deadline_test: PASS\n";
}
