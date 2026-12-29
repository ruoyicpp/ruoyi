// Test-only variant of the complete hello plugin. Never ship as a production plugin.
#define plugin_stop hello_fixture_original_stop
#include "../plugins/hello/hello.cc"
#undef plugin_stop
#include <time.h>
extern "C" RY_PLUGIN_EXPORT int plugin_stop(int) {
    // Model a third-party stop callback that never cooperates. The host must
    // enforce its process deadline rather than reenter this callback concurrently.
    for (;;) { struct timespec pause = {1, 0}; ::nanosleep(&pause, nullptr); }
}
