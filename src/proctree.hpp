#pragma once
// Per-process-tree metrics: follow every process whose name (or PID) matches, plus all descendants.
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct ProcStat {
    int pid = 0;
    std::string comm;
    int ppid = 0;
    unsigned long long ticks = 0;   // utime + stime, in clock ticks: this process's own CPU
    unsigned long long cticks = 0;  // cutime + cstime: CPU of its children that exited and were reaped
    long rss_pages = 0;

    unsigned long long total() const { return ticks + cticks; }
};

// Parse one /proc/<pid>/stat line. comm may itself contain spaces and ')', so split on the LAST ')'.
inline std::optional<ProcStat> parse_proc_stat(const std::string& line) {
    const auto open = line.find('(');
    const auto close = line.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close < open) return std::nullopt;

    ProcStat s;
    if (std::from_chars(line.data(), line.data() + open, s.pid).ec != std::errc{}) return std::nullopt;
    s.comm = line.substr(open + 1, close - open - 1);

    // Fields after ')' start at field 3 (state). We need 4 ppid, 14 utime, 15 stime, 16 cutime,
    // 17 cstime, 24 rss.
    const char* p = line.data() + close + 1;
    const char* const endp = line.data() + line.size();
    unsigned long long utime = 0, stime = 0;
    long long cutime = 0, cstime = 0;  // signed in the kernel's format; never negative in practice
    for (int field = 3; field <= 24; ++field) {
        while (p < endp && *p == ' ') ++p;
        if (p >= endp) return std::nullopt;  // truncated line
        const char* tok_end = p;
        while (tok_end < endp && *tok_end != ' ' && *tok_end != '\n') ++tok_end;
        auto num = [&](auto& out) { return std::from_chars(p, tok_end, out).ptr == tok_end; };
        bool ok = true;
        if (field == 4) ok = num(s.ppid);
        else if (field == 14) ok = num(utime);
        else if (field == 15) ok = num(stime);
        else if (field == 16) ok = num(cutime);
        else if (field == 17) ok = num(cstime);
        else if (field == 24) ok = num(s.rss_pages);
        if (!ok) return std::nullopt;
        p = tok_end;
    }
    s.ticks = utime + stime;
    // Widen before adding: two huge signed fields would overflow (UB) in long long.
    s.cticks = static_cast<unsigned long long>(std::max(0LL, cutime)) + static_cast<unsigned long long>(std::max(0LL, cstime));
    return s;
}

// PIDs that match `filter` (an exact process name, or a numeric PID) and all their descendants.
inline std::unordered_set<int> select_tree(const std::vector<ProcStat>& procs, const std::string& filter) {
    std::unordered_set<int> out;
    if (filter.empty()) return out;

    int want_pid = 0;
    const bool by_pid = std::from_chars(filter.data(), filter.data() + filter.size(), want_pid).ptr ==
                        filter.data() + filter.size();
    std::unordered_map<int, const ProcStat*> by;
    for (const auto& p : procs) by[p.pid] = &p;

    // Walk each process up its ancestors; memoize so the whole scan stays linear.
    std::unordered_map<int, bool> in_tree;
    for (const auto& p : procs) {
        std::vector<int> chain;
        bool hit = false;
        for (int cur = p.pid; cur > 0;) {
            if (auto it = in_tree.find(cur); it != in_tree.end()) {
                hit = it->second;
                break;
            }
            chain.push_back(cur);
            const auto it = by.find(cur);
            if (it == by.end()) break;
            if (by_pid ? cur == want_pid : it->second->comm == filter) {
                hit = true;
                break;
            }
            if (chain.size() > procs.size()) break;  // defensive: never loop on a corrupt parent chain
            cur = it->second->ppid;
        }
        for (int c : chain) in_tree[c] = hit;
    }
    for (const auto& [pid, hit] : in_tree)
        if (hit) out.insert(pid);
    return out;
}

// Read one /proc/<pid>/stat; nullopt if the process has exited.
inline std::optional<ProcStat> read_proc_stat(int pid) {
    char path[32];
    char buf[1024];  // a stat line is ~300 bytes; comm is at most 64
    std::snprintf(path, sizeof path, "/proc/%d/stat", pid);
    // Raw open/read: an ifstream per process was most of the scan's cost.
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    const ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return std::nullopt;
    return parse_proc_stat(std::string(buf, static_cast<std::size_t>(n)));
}

inline std::vector<int> list_pids() {
    std::vector<int> out;
    DIR* d = opendir("/proc");
    if (!d) return out;
    while (dirent* e = readdir(d)) {
        int pid = 0;
        const char* end = e->d_name + std::strlen(e->d_name);
        if (std::from_chars(e->d_name, end, pid).ptr == end && pid > 0) out.push_back(pid);
    }
    closedir(d);
    return out;
}

inline std::vector<ProcStat> read_all_procs() {
    std::vector<ProcStat> out;
    for (int pid : list_pids())
        if (auto s = read_proc_stat(pid)) out.push_back(std::move(*s));  // skip ones that exited meanwhile
    return out;
}

struct TopProc {
    int pid = 0;
    std::string comm;
    double cpu = 0;  // cores in use, like top's %CPU / 100 (2.0 = two full cores)
    double rss_mb = 0;
};

struct TreeSample {
    double cpu = 0;  // share of the whole machine's CPU, 0..1
    double mem = 0;  // resident memory as a share of physical RAM, 0..1
    int procs = 0;
    std::vector<TopProc> top;  // busiest processes in the tree over the last ~1 s, busiest first
};

// The `limit` busiest processes: by CPU, then by memory so idle trees still list something useful.
inline std::vector<TopProc> top_procs(std::vector<TopProc> v, std::size_t limit) {
    std::sort(v.begin(), v.end(), [](const TopProc& a, const TopProc& b) {
        return a.cpu != b.cpu ? a.cpu > b.cpu : a.rss_mb > b.rss_mb;
    });
    if (v.size() > limit) v.resize(limit);
    return v;
}

class TreeSampler {
public:
    int full_scans() const { return full_scans_; }  // for tests

    TreeSample sample(const std::string& filter) {
        const auto now = std::chrono::steady_clock::now();

        // Re-read only what can matter: tree members (fresh CPU/RAM, reparenting) and PIDs we have
        // never seen. Others can't become descendants, since reparenting only moves processes up.
        // shortcut: a process that later exec()s into the followed name is found on the next full
        // scan, at most ~1 s late; watch exec events with eBPF if that latency matters.
        const bool full = !have_prev_ || filter != last_filter_ || now - last_full_ >= std::chrono::seconds(1);
        if (full) last_full_ = now;
        last_filter_ = filter;
        std::vector<ProcStat> procs;
        const auto pids = list_pids();
        procs.reserve(pids.size());
        for (int pid : pids) {
            const auto it = cache_.find(pid);
            if (full || it == cache_.end() || last_tree_.count(pid)) {
                if (auto st = read_proc_stat(pid)) procs.push_back(std::move(*st));
            } else {
                procs.push_back(it->second);
            }
        }
        cache_.clear();
        for (const auto& p : procs) cache_.emplace(p.pid, p);
        if (full) ++full_scans_;

        const auto tree = select_tree(procs, filter);

        TreeSample out;
        out.procs = static_cast<int>(tree.size());
        // CPU is counted on each process's total = own + reaped children. A child that starts and
        // exits between two samples is never seen itself, but its CPU lands in its parent's cutime
        // and cstime when the parent reaps it, so it is still counted.
        long long d_ticks = 0;
        long rss = 0;
        std::unordered_map<int, unsigned long long> ticks, totals;
        std::unordered_map<int, Member> members;
        ticks.reserve(procs.size());
        totals.reserve(procs.size());
        for (const auto& p : procs) {
            ticks[p.pid] = p.ticks;
            totals[p.pid] = p.total();
            if (!tree.count(p.pid)) continue;
            members[p.pid] = {p.total(), p.ppid};
            rss += p.rss_pages;
            // A PID missing from the last scan started since then, so all its time is new. One that
            // just joined the tree (exec, filter change) has a stale cached baseline: count it next tick.
            if (!have_prev_) continue;
            const auto it = prev_.find(p.pid);
            if (it == prev_.end()) d_ticks += static_cast<long long>(p.total());
            else if (last_tree_.count(p.pid) && p.total() >= it->second)
                d_ticks += static_cast<long long>(p.total() - it->second);
        }
        // A member that vanished was (or will be) reaped by its parent, whose cutime then jumps by
        // the child's *whole* total, part of which we already counted while the child was alive.
        // Take that part back out, but only when the reaper is a surviving member we counted by delta.
        // shortcut: if the reaper hasn't reaped yet (zombie gone, parent mid-wait) the subtraction
        // can land a tick early; the clamp below keeps one sample from going negative.
        for (const auto& [pid, m] : last_members_) {
            if (members.count(pid)) continue;
            int anc = m.ppid;
            for (int hops = 0; hops < 64 && anc > 0 && !members.count(anc); ++hops) {
                const auto up = last_members_.find(anc);  // ancestor vanished too: keep climbing
                if (up == last_members_.end()) {
                    anc = 0;
                    break;
                }
                anc = up->second.ppid;
            }
            if (anc > 0 && members.count(anc) && last_tree_.count(anc)) d_ticks -= static_cast<long long>(m.total);
        }
        d_ticks = std::max(0LL, d_ticks);

        const double dt = std::chrono::duration<double>(now - prev_time_).count();
        if (have_prev_ && dt > 0) out.cpu = std::min(1.0, d_ticks / (dt * hz_ * ncpu_));
        out.mem = std::min(1.0, static_cast<double>(rss) / phys_pages_);

        // Per-process CPU at 100 ms is too coarse (one clock tick = 10% of a core), so the table
        // is computed over ~1 s windows instead.
        const double top_dt = std::chrono::duration<double>(now - top_time_).count();
        if (!have_prev_ || top_dt >= 1.0) {
            std::vector<TopProc> all;
            for (const auto& p : procs) {
                if (!tree.count(p.pid)) continue;
                const auto it = top_prev_.find(p.pid);
                unsigned long long d = 0;
                if (it == top_prev_.end()) d = p.ticks;  // started during the window
                else if (top_tree_.count(p.pid) && p.ticks >= it->second) d = p.ticks - it->second;
                const double cores = have_prev_ ? d / (top_dt * hz_) : 0.0;
                all.push_back({p.pid, p.comm, cores, p.rss_pages * page_mb_});
            }
            top_ = top_procs(std::move(all), 8);
            top_prev_ = ticks;
            top_tree_ = tree;
            top_time_ = now;
        }
        out.top = top_;

        prev_ = std::move(totals);  // all PIDs, so changing the filter never counts old CPU time as new
        last_tree_ = tree;
        last_members_ = std::move(members);
        prev_time_ = now;
        have_prev_ = true;
        return out;
    }

private:
    struct Member {
        unsigned long long total = 0;
        int ppid = 0;
    };
    std::unordered_map<int, unsigned long long> prev_;  // total() of every PID at the last sample
    std::unordered_map<int, Member> last_members_;     // tree members at the last sample
    std::chrono::steady_clock::time_point prev_time_{};
    bool have_prev_ = false;
    int full_scans_ = 0;
    std::unordered_map<int, ProcStat> cache_;  // last read of every PID
    std::unordered_set<int> last_tree_, top_tree_;
    std::string last_filter_;
    std::chrono::steady_clock::time_point last_full_{};
    std::unordered_map<int, unsigned long long> top_prev_;
    std::chrono::steady_clock::time_point top_time_{};
    std::vector<TopProc> top_;
    const double page_mb_ = static_cast<double>(sysconf(_SC_PAGESIZE)) / (1024.0 * 1024.0);
    const double hz_ = static_cast<double>(sysconf(_SC_CLK_TCK));
    const double ncpu_ = static_cast<double>(sysconf(_SC_NPROCESSORS_ONLN));
    const double phys_pages_ = static_cast<double>(sysconf(_SC_PHYS_PAGES));
};
