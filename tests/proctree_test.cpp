// Self-check for /proc/<pid>/stat parsing and process-tree selection.
#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>

#include "proctree.hpp"

static std::string stat_line(int pid, const char* comm, int ppid, int utime, int stime, int rss) {
    char buf[512];
    std::snprintf(buf, sizeof buf,
                  "%d (%s) S %d 1 1 0 -1 4194560 100 0 0 0 %d %d 0 0 20 0 1 0 1000 1000000 %d 18446744073709551615",
                  pid, comm, ppid, utime, stime, rss);
    return buf;
}

int main() {
    // Plain line.
    auto s = parse_proc_stat(stat_line(42, "ninja", 7, 30, 12, 500));
    assert(s && s->pid == 42 && s->comm == "ninja" && s->ppid == 7 && s->ticks == 42 && s->rss_pages == 500);

    // comm with spaces and a ')' inside must not shift the fields.
    s = parse_proc_stat(stat_line(9, "evil ) name", 3, 1, 2, 7));
    assert(s && s->comm == "evil ) name" && s->ppid == 3 && s->ticks == 3 && s->rss_pages == 7);

    // Fields 16/17 (cutime, cstime: reaped children) are read separately from the process's own time.
    s = parse_proc_stat("7 (make) S 1 7 7 0 -1 0 0 0 0 0 10 4 50 6 20 0 1 0 100 1000 9 1");
    assert(s && s->ticks == 14 && s->cticks == 56 && s->total() == 70 && s->rss_pages == 9);
    s = parse_proc_stat("7 (make) S 1 7 7 0 -1 0 0 0 0 0 10 4 -3 6 20 0 1 0 100 1000 9 1");
    assert(s && s->cticks == 6);  // a negative field never wraps into a huge unsigned count

    assert(!parse_proc_stat(""));
    assert(!parse_proc_stat("12 (x) S 1 2 3"));  // truncated
    assert(!parse_proc_stat("abc (x) S 1"));     // bad pid

    // Tree: 1 init -> 10 bash -> 20 ninja -> {30 cc1plus -> 31 as, 32 ld}; 40 firefox elsewhere.
    std::vector<ProcStat> procs = {
        {1, "systemd", 0, 0, 0},   {10, "bash", 1, 0, 0}, {20, "ninja", 10, 0, 0}, {30, "cc1plus", 20, 0, 0},
        {31, "as", 30, 0, 0},      {32, "ld", 20, 0, 0},  {40, "firefox", 1, 0, 0},
    };
    const std::unordered_set<int> build = {20, 30, 31, 32};
    assert(select_tree(procs, "ninja") == build);
    assert(select_tree(procs, "20") == build);                                // by PID
    assert((select_tree(procs, "30") == std::unordered_set<int>{30, 31}));    // a subtree
    assert(select_tree(procs, "nope").empty());
    assert(select_tree(procs, "").empty());

    // A parent cycle (corrupt input) must terminate.
    std::vector<ProcStat> cyc = {{5, "a", 6, 0, 0}, {6, "b", 5, 0, 0}};
    assert(select_tree(cyc, "zzz").empty());

    // Live: this test process is found by PID, and the sampler returns sane values.
    const auto self = select_tree(read_all_procs(), std::to_string(getpid()));
    assert(self.count(getpid()));
    TreeSampler ts;
    ts.sample(std::to_string(getpid()));
    const auto t = ts.sample(std::to_string(getpid()));
    assert(t.procs >= 1 && t.cpu >= 0 && t.cpu <= 1 && t.mem > 0 && t.mem <= 1);

    // Top list: busiest first, ties broken by memory, cut to the limit.
    auto top = top_procs({{1, "a", 0.1, 5}, {2, "b", 2.0, 1}, {3, "c", 0.1, 50}, {4, "d", 0, 0}}, 3);
    assert(top.size() == 3 && top[0].pid == 2 && top[1].pid == 3 && top[2].pid == 1);
    assert(top_procs({}, 3).empty());

    // Live: a busy child shows up in the top list with about one core after the ~1 s window.
    const pid_t child = fork();
    if (child == 0) {
        volatile unsigned long spin = 0;  // burn CPU; volatile keeps the loop from being optimized out
        for (;;) spin = spin + 1;
    }
    TreeSampler busy;
    busy.sample(std::to_string(child));
    usleep(1'100'000);
    const auto bt = busy.sample(std::to_string(child));
    kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
    assert(!bt.top.empty() && bt.top[0].pid == child);
    assert(bt.top[0].cpu > 0.7 && bt.top[0].cpu < 1.3);

    // A process that starts as something else and later exec()s into the followed name is found
    // by the periodic full scan within ~1 s, and only ~1 full scan per second happens.
    {
        const auto dir = std::filesystem::temp_directory_path() / ("sysonify_exec_" + std::to_string(getpid()));
        std::filesystem::create_directories(dir);
        const auto probe = dir / "sysoniprobe";  // comm is at most 15 chars
        std::filesystem::create_symlink("/bin/sleep", probe);

        TreeSampler ts2;
        ts2.sample("sysoniprobe");  // baseline before the child exists
        const pid_t kid = fork();
        if (kid == 0) {
            usleep(300'000);  // be seen first under the test's own name
            execl(probe.c_str(), "sysoniprobe", "5", static_cast<char*>(nullptr));
            _exit(127);
        }
        const auto t0 = std::chrono::steady_clock::now();
        double found_after = -1;
        for (int i = 0; i < 30 && found_after < 0; ++i) {
            if (ts2.sample("sysoniprobe").procs >= 1)
                found_after = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            usleep(100'000);
        }
        const int scans = ts2.full_scans();
        kill(kid, SIGKILL);
        waitpid(kid, nullptr, 0);
        std::filesystem::remove_all(dir);
        std::printf("exec'd process found after %.2f s, %d full scans\n", found_after, scans);
        assert(found_after > 0 && found_after < 1.6);  // 0.3 s before exec + at most ~1.1 s
        assert(scans <= 4);                            // not every tick
    }

    // Children run one after another, each busy for child_ms, while the parent waits for each one.
    //  25 ms: most start and exit between two 100 ms samples, so only the parent's cutime/cstime sees them.
    // 350 ms: each child is seen alive and counted, then its whole lifetime lands in the parent's cutime
    //         when it is reaped; that must not be counted twice.
    // Either way the followed tree uses about one core.
    for (const int child_ms : {25, 350}) {
        const pid_t parent = fork();
        if (parent == 0) {
            const auto stop = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
            while (std::chrono::steady_clock::now() < stop) {
                const pid_t c = fork();
                if (c == 0) {
                    const auto t = std::chrono::steady_clock::now() + std::chrono::milliseconds(child_ms);
                    volatile unsigned long spin = 0;
                    while (std::chrono::steady_clock::now() < t) spin = spin + 1;
                    _exit(0);
                }
                waitpid(c, nullptr, 0);
            }
            _exit(0);
        }
        TreeSampler ts3;
        const std::string f = std::to_string(parent);
        ts3.sample(f);
        usleep(200'000);
        ts3.sample(f);  // baseline after the first children
        double cores = 0;
        int n = 0;
        const double ncpu = static_cast<double>(sysconf(_SC_NPROCESSORS_ONLN));
        for (int i = 0; i < 15; ++i) {  // 1.5 s of 100 ms samples
            usleep(100'000);
            cores += ts3.sample(f).cpu * ncpu;
            ++n;
        }
        waitpid(parent, nullptr, 0);
        std::fprintf(stderr, "%d ms children: measured %.2f cores (expect ~1)\n", child_ms, cores / n);
        assert(cores / n > 0.7 && cores / n < 1.3);
    }

    std::puts("proctree_test: ok");
}
