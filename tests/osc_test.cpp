// Self-check for the OSC encoder, the UDP sender and --osc parsing.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>

#include <cassert>
#include <cstdio>
#include <vector>

#include "osc.hpp"

using Bytes = std::vector<std::uint8_t>;

static Bytes enc(std::string_view addr, std::vector<OscArg> args) {
    std::uint8_t buf[512];
    const std::size_t n = osc_encode(buf, addr, args);
    return Bytes(buf, buf + n);
}

static Bytes bytes(std::string_view s) { return Bytes(s.begin(), s.end()); }

// A UDP socket bound to 127.0.0.1 on a free port.
static int bind_loopback(int& port) {
    const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(fd >= 0 && bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    socklen_t len = sizeof a;
    getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
    port = ntohs(a.sin_port);
    return fd;
}

static Bytes recv_one(int fd) {
    pollfd p{fd, POLLIN, 0};
    assert(poll(&p, 1, 2000) == 1);
    std::uint8_t buf[1024];
    const ssize_t n = recv(fd, buf, sizeof buf, 0);
    assert(n > 0);
    return Bytes(buf, buf + n);
}

int main() {
    // The OSC 1.0 spec's example: "/oscillator/4/frequency" ,f 440.0
    assert(enc("/oscillator/4/frequency", {440.f}) ==
           bytes(std::string_view("/oscillator/4/frequency\0,f\0\0\x43\xdc\x00\x00", 32)));
    // ...and "/foo" ,iisff 1000 -1 "hello" 1.234 5.678 without the string: ,iff 1000 -1 1.234
    assert(enc("/foo", {std::int32_t{1000}, std::int32_t{-1}, 1.234f}) ==
           bytes(std::string_view("/foo\0\0\0\0,iif\0\0\0\0"
                                  "\x00\x00\x03\xe8\xff\xff\xff\xff\x3f\x9d\xf3\xb6", 28)));

    // Padding: the address and its NUL always end on a 4-byte boundary, with at least one NUL.
    for (const auto& [addr, padded] : {std::pair{"/ab", 4}, {"/abc", 8}, {"/abcd", 8}, {"/abcdef", 8}, {"/abcdefg", 12}}) {
        const Bytes b = enc(addr, {});
        assert(static_cast<int>(b.size()) == padded + 4);  // + ",\0\0\0"
        assert(b[padded - 1] == 0 && b[padded] == ',' && b[padded + 1] == 0);
    }
    // Type tag string padding: ",fff" needs a second word for its NUL.
    assert(enc("/x", {1.f, 2.f, 3.f}).size() == 4 + 8 + 12);
    // Too small a buffer: nothing written.
    std::uint8_t tiny[8];
    const OscArg one[] = {1.f};
    assert(osc_encode(tiny, "/sysonify/cpu", one) == 0);

    // --osc parsing.
    std::string host;
    int port = 0;
    assert(parse_host_port("127.0.0.1:57120", host, port) && host == "127.0.0.1" && port == 57120);
    assert(parse_host_port("synth.local:1", host, port) && host == "synth.local" && port == 1);
    assert(parse_host_port("h:65535", host, port) && port == 65535);
    for (const char* bad : {"", "host", "host:", ":9000", "host:0", "host:65536", "host:99999999999", "host:12a",
                            "host:-1", "host: 80"})
        assert(!parse_host_port(bad, host, port));
    assert(host == "h" && port == 65535);  // failures leave the outputs alone

    // Loopback round trip: every message of one sample arrives intact.
    int rx_port = 0;
    const int rx = bind_loopback(rx_port);
    OscSender tx;
    assert(tx.open("127.0.0.1", rx_port).empty() && tx.is_open());
    Metrics m;
    m.cpu = 0.25f;
    m.sectors = 2048;  // 1024 KB/s
    m.net = 3072;      // 3 KB/s
    m.ncores = 2;
    m.cores[0] = 0.5f;
    m.cores[1] = 1.f;
    OscStats st;
    osc_send_metrics(tx, m, false, st);
    assert(st.sent == 7 && st.errors == 0);
    assert(recv_one(rx) == enc("/sysonify/cpu", {25.f}));
    for (int i = 0; i < 3; ++i) recv_one(rx);  // mem ctxt faults
    assert(recv_one(rx) == enc("/sysonify/disk", {1024.f}));
    assert(recv_one(rx) == enc("/sysonify/net", {3.f}));
    assert(recv_one(rx) == enc("/sysonify/cores", {std::int32_t{2}, 50.f, 100.f}));
    osc_send_metrics(tx, m, true, st);  // following adds tree/cpu and tree/mem
    assert(st.sent == 7 + 9);
    for (unsigned i = 0; i < 9; ++i) recv_one(rx);
    // A temperature sensor adds /sysonify/temp in degrees C, right after net.
    m.temp = 64.5f;
    osc_send_metrics(tx, m, false, st);
    assert(st.sent == 7 + 9 + 8);
    for (int i = 0; i < 6; ++i) recv_one(rx);  // cpu .. net
    assert(recv_one(rx) == enc("/sysonify/temp", {64.5f}));
    recv_one(rx);  // cores
    m.temp = NAN;
    // 64 cores fit the sender's 512-byte buffer (a message that didn't would count as an error).
    std::vector<OscArg> cores(kMaxCores + 1, 1.f);
    cores[0] = std::int32_t{kMaxCores};
    assert(enc("/sysonify/cores", cores).size() == 344);
    m.ncores = kMaxCores;
    osc_send_metrics(tx, m, false, st);
    assert(st.sent == 7 + 9 + 8 + 7 && st.errors == 0);
    close(rx);

    // Nothing listening: errors are counted, never thrown or printed.
    OscSender dead;
    assert(dead.open("127.0.0.1", rx_port).empty());
    OscStats ds;
    for (int i = 0; i < 5; ++i) osc_send_metrics(dead, m, true, ds);
    assert(ds.errors > 0 && !ds.last_error.empty() && ds.sent + ds.errors == 5 * 9);
    std::printf("osc_test: closed port -> %u errors, last: %s\n", ds.errors, ds.last_error.c_str());

    // Unresolvable host and an unsent socket.
    OscSender bad;
    assert(!bad.open("no-such-host.invalid", 9000).empty() && !bad.is_open());
    assert(!bad.send(Bytes{0, 0, 0, 0}).empty());

    std::puts("osc_test: ok");
}
