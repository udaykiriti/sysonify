// Cross-thread stress for the structures the app shares between threads, laid out as main.cpp uses them:
// sampler thread -> SpscRing<Metrics, 64> -> audio thread -> ScopeTap / HitCounters -> GUI thread.
// Meant to run under TSan (-DSYSONIFY_SANITIZE=thread); the asserts also check the values arrive intact.
#include <cassert>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

#include "scope.hpp"
#include "spsc_ring.hpp"
#include "synth.hpp"

// Every field carries the same sequence number, so a torn copy shows up as mismatched fields.
static Metrics tagged(int i) {
    const auto f = static_cast<float>(i);
    return {f, f, f, f, f, f, f};
}

static void ring_metrics() {
    SpscRing<Metrics, 64> ring;
    constexpr int kCount = 200'000;
    std::thread producer([&] {
        for (int i = 0; i < kCount; ++i)
            while (!ring.push(tagged(i))) std::this_thread::yield();
    });
    for (int expected = 0; expected < kCount;) {
        const auto m = ring.pop();
        if (!m) continue;
        const auto f = static_cast<float>(expected);
        assert(m->cpu == f && m->mem == f && m->tree_cpu == f && m->tree_mem == f);
        assert(m->ctxt == f && m->faults == f && m->sectors == f);
        ++expected;
    }
    producer.join();
    assert(!ring.pop());
}

// The writer stores sample k as the float k. A slot read for index j may hold j or a newer lap of it
// (the writer overtook the copy), but never an older sample and never one not yet written.
static void scope_tap() {
    auto tap = std::make_unique<ScopeTap>();
    constexpr std::uint32_t kWrites = 2'000'000;  // < 2^24: every index is exact as a float
    std::atomic<bool> done{false};
    std::thread audio([&] {
        for (std::uint32_t k = 0; k < kWrites; ++k) tap->write(static_cast<float>(k));
        done.store(true, std::memory_order_release);
    });
    std::vector<float> out(ScopeTap::kSize);
    int reads = 0;
    while (!done.load(std::memory_order_acquire) || reads == 0) {
        const auto end = tap->pos.load(std::memory_order_acquire);
        const std::uint32_t n = std::min<std::uint32_t>(end, 2048);
        tap->latest(out.data(), n);
        for (std::uint32_t i = 0; i < n; ++i) {
            // latest() loads pos itself, possibly later than `end`: its window starts at or after ours.
            const auto v = static_cast<std::uint32_t>(out[i]);
            assert(static_cast<float>(v) == out[i] && v < kWrites);
            assert(v >= end - n + i);
            assert(v < tap->pos.load(std::memory_order_acquire));  // never a sample not yet written
        }
        ++reads;
    }
    audio.join();
    tap->latest(out.data(), 4);
    assert(out[3] == kWrites - 1 && out[0] == kWrites - 4);
}

static void hit_counters() {
    HitCounters hits;
    constexpr std::uint32_t kHits = 500'000;
    std::thread audio([&] {
        for (std::uint32_t i = 0; i < kHits; ++i) {
            hits.hat.fetch_add(1, std::memory_order_relaxed);
            if (i % 2) hits.tick.fetch_add(1, std::memory_order_relaxed);
            if (i % 4 == 0) hits.kick.fetch_add(1, std::memory_order_relaxed);
        }
    });
    std::uint32_t seen = 0;
    while (seen < kHits) {  // what the GUI does: poll and compare against the last count it saw
        const auto h = hits.hat.load();
        assert(h >= seen);  // a single counter never goes backwards
        seen = h;
    }
    audio.join();
    assert(hits.tick.load() == kHits / 2 && hits.kick.load() == kHits / 4);
}

// The whole pipeline at once, the way main.cpp wires it, including GUI writes to Params mid-render.
static void pipeline() {
    Params params;
    Synth synth(params);
    auto tap = std::make_unique<ScopeTap>();
    synth.tap = tap.get();
    std::atomic<bool> stop{false};

    std::thread sampler([&] {
        for (int i = 0; !stop.load(); ++i) {
            Metrics m{(i % 100) / 100.f, 0.1f, 0.2f, 0.3f, 1e6f, 1e6f, 1e6f};
            m.ncores = 1 + i % kMaxCores;  // core count changes every sample, so the chord grows and shrinks
            for (int k = 0; k < m.ncores; ++k) m.cores[k] = static_cast<float>((i + k) % 11) / 10.f;
            synth.in.push(m);
            std::this_thread::yield();
        }
    });
    std::thread audio([&] {
        std::vector<float> buf(256 * 2);
        for (int block = 0; block < 400; ++block) {
            while (auto m = synth.in.pop()) synth.last = *m;
            render(synth, buf.data(), 256, 2);
            for (float x : buf) assert(x >= -1.f && x <= 1.f);
        }
        stop.store(true);
    });
    std::vector<float> scope(1024);
    while (!stop.load()) {  // GUI thread
        tap->latest(scope.data(), 1024);
        (void)synth.hits.hat.load();
        params.tone_vol.store(params.tone_vol.load() > 0.2f ? 0.1f : 0.3f);
        params.tone_src.store((params.tone_src.load() + 1) % kSrcCount);
        params.drum_width.store(params.drum_width.load() > 0.5f ? 0.f : 1.f);
        params.chord_vol.store(params.chord_vol.load() > 0.1f ? 0.05f : 0.2f);
    }
    sampler.join();
    audio.join();
    assert(synth.hits.hat.load() > 0 && tap->pos.load() == 400u * 256);
    assert(synth.chord_n > 1);  // the chord voice really ran with several cores
}

int main() {
    ring_metrics();
    scope_tap();
    hit_counters();
    pipeline();
    std::puts("concurrency_test: ok");
}
