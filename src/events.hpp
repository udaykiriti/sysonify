#pragma once
// System-wide event rates from counters any user can read: context switches, page faults, disk I/O, network.
// shortcut: these are counts per 100 ms, not individual events; an eBPF backend (needs libbpf,
// bpftool and CAP_BPF) would give per-event timing and per-process attribution.
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// Value of `key` in "key value" lines (/proc/stat "ctxt", /proc/vmstat "pgfault").
inline std::optional<unsigned long long> parse_keyed(const std::string& text, const std::string& key) {
    std::istringstream in(text);
    std::string k;
    unsigned long long v;
    while (in >> k) {
        if (k == key) {
            if (in >> v) return v;
            return std::nullopt;
        }
        in.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
    }
    return std::nullopt;
}

// Sectors read + written, summed over the devices `is_disk` accepts (whole physical disks, so
// partitions are not counted twice). Fields: major minor name reads .. sectors_read(6) .. sectors_written(10).
template <typename IsDisk>
unsigned long long parse_diskstats_sectors(const std::string& text, IsDisk is_disk) {
    std::istringstream in(text);
    std::string line;
    unsigned long long total = 0;
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        std::string major, minor, name;
        unsigned long long f[7] = {};
        if (!(ls >> major >> minor >> name)) continue;
        for (auto& x : f)
            if (!(ls >> x)) break;
        if (is_disk(name)) total += f[2] + f[6];  // sectors read, sectors written
    }
    return total;
}

// A whole physical disk: listed in /sys/block and backed by a device (excludes loop, zram, partitions).
inline bool is_physical_disk(const std::string& name) {
    std::error_code ec;
    return std::filesystem::exists("/sys/block/" + name + "/device", ec);
}

// Per-interface rx + tx bytes from /proc/net/dev, for the interfaces `is_nic` accepts.
// Line format: "  name: rx_bytes rx_packets .. (8 rx fields) tx_bytes ..". Malformed lines are skipped.
using NetCounts = std::vector<std::pair<std::string, unsigned long long>>;
template <typename IsNic>
NetCounts parse_net_dev(const std::string& text, IsNic is_nic) {
    std::istringstream in(text);
    std::string line;
    NetCounts out;
    while (std::getline(in, line)) {
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;  // the two header lines
        std::string name;
        std::istringstream(line.substr(0, colon)) >> name;
        std::istringstream ls(line.substr(colon + 1));
        unsigned long long f[9];
        bool ok = !name.empty();
        for (auto& x : f) ok = ok && static_cast<bool>(ls >> x);
        if (ok && is_nic(name)) out.emplace_back(name, f[0] + f[8]);  // rx bytes, tx bytes
    }
    return out;
}

// Bytes moved between two readings, counted only on interfaces present in both: one that appears
// (counter already large) or disappears adds nothing, and one whose counter went backwards (wrap,
// driver reload) adds 0 for that tick instead of a huge unsigned wrap.
inline unsigned long long net_bytes_delta(const NetCounts& before, const NetCounts& now) {
    unsigned long long total = 0;
    for (const auto& [name, bytes] : now)
        for (const auto& [old_name, old_bytes] : before)
            if (name == old_name) {
                if (bytes >= old_bytes) total += bytes - old_bytes;
                break;
            }
    return total;
}

// A physical NIC (Ethernet, Wi-Fi, USB tethering): backed by a device. Excludes lo and virtual ones
// (docker0, veth*, virbr*, br-*, tun/wg VPNs) whose traffic also crosses a physical NIC, so it isn't
// counted twice.
inline bool is_physical_nic(const std::string& name) {
    if (name.empty() || name == "." || name == ".." || name.find('/') != std::string::npos) return false;
    std::error_code ec;
    return std::filesystem::exists("/sys/class/net/" + name + "/device", ec);
}

struct EventRates {
    double ctxt = 0;     // context switches per second
    double faults = 0;   // page faults per second
    double sectors = 0;  // disk sectors (512 B) per second
    double net = 0;      // network bytes (received + sent) per second
};

class EventSampler {
public:
    EventRates sample() {
        const auto now = std::chrono::steady_clock::now();
        Counts c;
        c.ctxt = parse_keyed(slurp("/proc/stat"), "ctxt").value_or(0);
        c.faults = parse_keyed(slurp("/proc/vmstat"), "pgfault").value_or(0);
        c.sectors = parse_diskstats_sectors(slurp("/proc/diskstats"), is_physical_disk);
        NetCounts net = parse_net_dev(slurp("/proc/net/dev"), is_physical_nic);

        EventRates r;
        const double dt = std::chrono::duration<double>(now - prev_time_).count();
        if (have_prev_ && dt > 0) {
            r.ctxt = rate(c.ctxt, prev_.ctxt, dt);
            r.faults = rate(c.faults, prev_.faults, dt);
            r.sectors = rate(c.sectors, prev_.sectors, dt);
            r.net = static_cast<double>(net_bytes_delta(prev_net_, net)) / dt;
        }
        prev_ = c;
        prev_net_ = std::move(net);
        prev_time_ = now;
        have_prev_ = true;
        return r;
    }

private:
    struct Counts {
        unsigned long long ctxt = 0, faults = 0, sectors = 0;
    };
    static std::string slurp(const char* path) {
        std::ifstream f(path);
        std::stringstream ss;
        ss << f.rdbuf();
        return ss.str();
    }
    // A counter that went backwards (disk removed, counter reset) gives 0, not a huge unsigned wrap.
    static double rate(unsigned long long now, unsigned long long before, double dt) {
        return now >= before ? static_cast<double>(now - before) / dt : 0.0;
    }
    Counts prev_;
    NetCounts prev_net_;
    std::chrono::steady_clock::time_point prev_time_{};
    bool have_prev_ = false;
};
