// Micro-benchmark for the PTY spawn and teardown paths.
//
// Not a CTest target: it prints timings so the previous fork-based spawn and
// the posix_spawn helper can be compared by compiling the same file against
// both source trees.
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "term/Pty.h"

#if __has_include("term/ChildReaper.h")
#include "term/ChildReaper.h"
#define POPTERM_HAS_REAPER 1
#else
#define POPTERM_HAS_REAPER 0
#endif

using namespace pt;

namespace {

double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(
               steady_clock::now().time_since_epoch())
        .count();
}

struct Stats {
    double mean = 0;
    double min = 0;
    double max = 0;
};

Stats stats(const std::vector<double>& values) {
    Stats s;
    if (values.empty()) return s;
    double total = 0;
    s.min = values.front();
    s.max = values.front();
    for (const double v : values) {
        total += v;
        s.min = std::min(s.min, v);
        s.max = std::max(s.max, v);
    }
    s.mean = total / static_cast<double>(values.size());
    return s;
}

PtyOptions command(const char* line) {
    PtyOptions options;
    options.shell = "/bin/sh";
    options.args = {"-c", line};
    options.cols = 80;
    options.rows = 24;
    return options;
}

// Returns milliseconds until the child is no longer waitable, or -1.
double waitGone(int pid, int timeoutMs) {
    const double start = nowMs();
    for (;;) {
        int status = 0;
        const pid_t r = ::waitpid(pid, &status, WNOHANG);
        if (r == pid || (r < 0 && errno == ECHILD)) return nowMs() - start;
        if (nowMs() - start > timeoutMs) return -1;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

struct TermSample {
    double callMs = 0;
    double goneMs = 0;
};

struct SpawnSample {
    double callMs = 0;
    bool ok = true;
};

std::vector<SpawnSample> benchSpawn(int count, bool churn) {
    std::vector<SpawnSample> samples;
    samples.reserve(static_cast<size_t>(count));
    std::atomic<bool> stop{false};
    std::thread worker;
    if (churn) {
        worker = std::thread([&stop] {
            while (!stop.load(std::memory_order_relaxed)) {
                std::string scratch(128 * 1024, 'x');
                scratch[0] = 'y';
            }
        });
    }

    for (int i = 0; i < count; ++i) {
        Pty pty;
        const double start = nowMs();
        auto spawned = pty.spawn(command(":"));
        SpawnSample sample;
        sample.callMs = nowMs() - start;
        sample.ok = spawned.has_value();
        samples.push_back(sample);
        if (spawned) {
            const int pid = pty.pid();
            pty.terminate();
            (void)waitGone(pid, 3000);
        }
    }

    if (churn) {
        stop.store(true, std::memory_order_relaxed);
        worker.join();
    }
    return samples;
}

// Reads the master until `needle` appears (or timeout). Used to make sure the
// child installed its signal handlers before teardown starts.
void readUntil(Pty& pty, const char* needle, int timeoutMs) {
    const int fd = pty.fd();
    if (fd < 0) return;
    std::string out;
    char buffer[512];
    const double start = nowMs();
    while (nowMs() - start < timeoutMs) {
        struct pollfd pfd {fd, POLLIN, 0};
        const int ready = ::poll(&pfd, 1, 20);
        if (ready <= 0) continue;
        const ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n <= 0) continue;
        out.append(buffer, static_cast<size_t>(n));
        if (out.find(needle) != std::string::npos) return;
    }
}

std::vector<TermSample> benchTerminate(int count, const char* line,
                                       bool waitReady) {
    std::vector<TermSample> samples;
    samples.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        Pty pty;
        auto spawned = pty.spawn(command(line));
        if (!spawned) {
            std::fprintf(stderr, "spawn failed: %s\n",
                         spawned.error().message.c_str());
            continue;
        }
        if (waitReady) readUntil(pty, "ready", 2000);
        const int pid = pty.pid();
        const double start = nowMs();
        pty.terminate();
        TermSample sample;
        sample.callMs = nowMs() - start;
        sample.goneMs = waitGone(pid, 3000);
        samples.push_back(sample);
    }
    return samples;
}

void printSpawn(const char* name, const std::vector<SpawnSample>& samples) {
    std::vector<double> values;
    int failures = 0;
    for (const SpawnSample& s : samples) {
        values.push_back(s.callMs);
        if (!s.ok) ++failures;
    }
    const Stats s = stats(values);
    std::printf("%-24s n=%-3zu mean=%7.2f ms  min=%7.2f  max=%7.2f  "
                "failures=%d\n",
                name, values.size(), s.mean, s.min, s.max, failures);
}

void printTerminate(const char* name,
                    const std::vector<TermSample>& samples) {
    std::vector<double> calls;
    std::vector<double> gones;
    for (const TermSample& s : samples) {
        calls.push_back(s.callMs);
        gones.push_back(s.goneMs);
    }
    const Stats c = stats(calls);
    const Stats g = stats(gones);
    std::printf("%-24s n=%-3zu call= mean %7.2f ms max %7.2f   "
                "gone= mean %7.1f ms max %7.1f\n",
                name, calls.size(), c.mean, c.max, g.mean, g.max);
}

}  // namespace

int main(int argc, char** argv) {
#if POPTERM_HAS_REAPER
    // Any binary that links Pty must dispatch the spawn helper: it is this
    // executable re-executed to acquire a controlling terminal.
    if (isPtyHelperInvocation(argc, argv)) return runPtyHelper(argc, argv);
#endif

#if POPTERM_HAS_REAPER
    ChildReaper::instance().start();
#endif

    std::printf("popterm_bench_pty\n");
    // Warm up dyld / page cache so the first measured phase is not penalised.
    (void)benchSpawn(3, false);
    printSpawn("spawn", benchSpawn(20, false));
    printSpawn("spawn_multithreaded", benchSpawn(20, true));
    printTerminate("terminate_running", benchTerminate(10, "sleep 30", false));
    printTerminate("terminate_hup_ignored",
                   benchTerminate(5,
                                  "trap '' HUP; echo ready; exec sleep 30",
                                  true));

#if POPTERM_HAS_REAPER
    std::printf("reaped_total=%llu\n",
                static_cast<unsigned long long>(
                    ChildReaper::instance().reapedCount()));
    ChildReaper::instance().stop();
#endif
    return 0;
}
