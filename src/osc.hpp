#pragma once
// OSC 1.0 output: a dependency-free message encoder and a non-blocking UDP sender, so SuperCollider,
// Pure Data, Max or TouchOSC can play sysonify's metrics. Used from the sampler thread only.
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include "mapping.hpp"

using OscArg = std::variant<std::int32_t, float>;  // OSC type tags 'i' and 'f'

// Encode one OSC message into `out`. Returns its size in bytes (a multiple of 4), or 0 if it doesn't fit.
// Strings are NUL-terminated and padded to 4 bytes; numbers are 32-bit big-endian.
inline std::size_t osc_encode(std::span<std::uint8_t> out, std::string_view address, std::span<const OscArg> args) {
    const auto padded = [](std::size_t n) { return (n + 4) & ~std::size_t{3}; };  // n chars + NUL, rounded up
    const std::size_t need = padded(address.size()) + padded(1 + args.size()) + 4 * args.size();
    if (need > out.size()) return 0;
    std::memset(out.data(), 0, need);
    std::size_t n = 0;
    std::memcpy(out.data(), address.data(), address.size());
    n += padded(address.size());
    out[n] = ',';
    for (std::size_t i = 0; i < args.size(); ++i) out[n + 1 + i] = std::holds_alternative<float>(args[i]) ? 'f' : 'i';
    n += padded(1 + args.size());
    for (const auto& a : args) {
        std::uint32_t u;
        if (const float* f = std::get_if<float>(&a)) std::memcpy(&u, f, 4);
        else u = static_cast<std::uint32_t>(std::get<std::int32_t>(a));
        for (int b = 0; b < 4; ++b) out[n++] = static_cast<std::uint8_t>(u >> (24 - 8 * b));
    }
    return n;
}

// "HOST:PORT" from the command line; the port must be 1..65535. IPv4 hosts and names only.
inline bool parse_host_port(std::string_view s, std::string& host, int& port) {
    const auto colon = s.rfind(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 == s.size() || s.size() - colon > 6) return false;
    int p = 0;
    for (const char c : s.substr(colon + 1)) {
        if (c < '0' || c > '9') return false;
        p = p * 10 + (c - '0');
    }
    if (p < 1 || p > 65535) return false;
    host = s.substr(0, colon);
    port = p;
    return true;
}

// A connected, non-blocking UDP socket. Connecting lets the kernel report ECONNREFUSED (nothing listening)
// on a later send instead of dropping it silently. Failures are returned as text, never printed or thrown.
class OscSender {
public:
    OscSender() = default;
    OscSender(const OscSender&) = delete;
    OscSender& operator=(const OscSender&) = delete;
    ~OscSender() { close(); }

    // Resolve and connect; may block on DNS, so call it only when the target changes. Empty = ok.
    std::string open(const std::string& host, int port) {
        close();
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo* res = nullptr;
        if (const int e = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res); e != 0)
            return host + ": " + gai_strerror(e);
        fd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        std::string err;
        if (fd_ < 0 || ::connect(fd_, res->ai_addr, res->ai_addrlen) != 0) {
            err = std::strerror(errno);
            close();
        }
        freeaddrinfo(res);
        return err;
    }
    bool is_open() const { return fd_ >= 0; }
    void close() {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }
    // Send one datagram. Empty = sent; otherwise why not (e.g. "Connection refused").
    std::string send(std::span<const std::uint8_t> msg) {
        if (fd_ < 0) return "not connected";
        if (::send(fd_, msg.data(), msg.size(), MSG_DONTWAIT | MSG_NOSIGNAL) == static_cast<ssize_t>(msg.size()))
            return {};
        return std::strerror(errno);
    }

private:
    int fd_ = -1;
};

struct OscStats {
    unsigned sent = 0, errors = 0;
    std::string last_error;
};

// One sample as OSC messages, in the units the GUI shows: cpu, mem, tree/cpu, tree/mem and each core in
// percent (0..100); ctxt and faults per second; disk and net in KB/s; temp in degrees C, only when there is a
// sensor. The tree is sent only while following.
inline void osc_send_metrics(OscSender& out, const Metrics& m, bool following, OscStats& st) {
    std::uint8_t buf[512];  // per message; /sysonify/cores with 64 cores is the largest (344 bytes)
    const auto send = [&](std::string_view addr, std::span<const OscArg> args) {
        const std::size_t n = osc_encode(buf, addr, args);
        if (auto e = n ? out.send({buf, n}) : "message too long"; e.empty()) {
            ++st.sent;
        } else {
            ++st.errors;
            st.last_error = std::move(e);
        }
    };
    const auto send1 = [&](std::string_view addr, float v) {
        const OscArg a[] = {v};
        send(addr, a);
    };
    send1("/sysonify/cpu", m.cpu * 100.f);
    send1("/sysonify/mem", m.mem * 100.f);
    send1("/sysonify/ctxt", m.ctxt);
    send1("/sysonify/faults", m.faults);
    send1("/sysonify/disk", m.sectors / 2.f);
    send1("/sysonify/net", m.net / 1024.f);  // recordings store net too, so it is sent during replay
    if (!std::isnan(m.temp)) send1("/sysonify/temp", m.temp);
    if (following) {
        send1("/sysonify/tree/cpu", m.tree_cpu * 100.f);
        send1("/sysonify/tree/mem", m.tree_mem * 100.f);
    }
    if (const int n = std::clamp(m.ncores, 0, kMaxCores); n > 0) {  // replayed recordings carry no cores
        OscArg a[kMaxCores + 1] = {std::int32_t{n}};
        for (int i = 0; i < n; ++i) a[i + 1] = m.cores[i] * 100.f;
        send("/sysonify/cores", {a, static_cast<std::size_t>(n) + 1});
    }
}
