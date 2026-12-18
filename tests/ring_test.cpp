// Self-check for SpscRing: order, full/empty, and a two-thread stress run.
#include <cassert>
#include <cstdio>
#include <thread>

#include "spsc_ring.hpp"

int main() {
    SpscRing<int, 4> r;
    assert(!r.pop());
    for (int i = 0; i < 4; ++i) assert(r.push(i));
    assert(!r.push(99));  // full
    for (int i = 0; i < 4; ++i) assert(*r.pop() == i);
    assert(!r.pop());

    // One producer, one consumer: every value arrives once, in order.
    SpscRing<int, 64> s;
    constexpr int kCount = 1'000'000;
    std::thread producer([&] {
        for (int i = 0; i < kCount; ++i)
            while (!s.push(i)) std::this_thread::yield();
    });
    for (int expected = 0; expected < kCount;) {
        if (auto v = s.pop()) {
            assert(*v == expected);
            ++expected;
        }
    }
    producer.join();
    std::puts("ring_test: ok");
}
