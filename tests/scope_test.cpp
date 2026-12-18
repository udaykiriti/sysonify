// Self-check for the FFT/spectrum and the audio tap.
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>

#include "scope.hpp"
#include "synth.hpp"

int main() {
    constexpr std::size_t n = 1024;
    constexpr float sr = 48000;

    // A full-scale sine exactly on bin 64 peaks there at ~0 dB; far bins are tiny.
    std::vector<float> x(n);
    for (std::size_t i = 0; i < n; ++i) x[i] = std::sin(2 * std::numbers::pi_v<float> * 64 * i / n);
    auto db = spectrum_db(x.data(), n);
    assert(db.size() == n / 2);
    const auto peak = std::max_element(db.begin(), db.end()) - db.begin();
    assert(peak == 64);
    assert(std::fabs(db[64]) < 0.5f);
    assert(db[300] < -60.f);

    // Silence is a finite floor, not -inf/NaN.
    std::fill(x.begin(), x.end(), 0.f);
    for (float v : spectrum_db(x.data(), n)) assert(std::isfinite(v) && v < -150.f);

    // Tap: returns the latest samples, oldest first, across the wrap point.
    auto tap = std::make_unique<ScopeTap>();
    for (int i = 0; i < 10000; ++i) tap->write(static_cast<float>(i));
    float last[4];
    tap->latest(last, 4);
    assert(last[0] == 9996 && last[3] == 9999);

    // Synth feeds the tap (one value per frame) and counts drum hits.
    Params p;
    Synth s(p);
    s.tap = tap.get();
    s.last = {0.5f, 0, 0, 0, 1e7f, 1e7f, 1e7f};  // all drums busy
    std::vector<float> out(4800 * 2);
    const auto before = tap->pos.load();
    render(s, out.data(), 4800, 2);
    assert(tap->pos.load() - before == 4800);
    float t;
    tap->latest(&t, 1);
    assert(t == 0.5f * (out[out.size() - 2] + out[out.size() - 1]));  // the tap gets the L/R mix
    assert(s.hits.hat > 0 && s.hits.tick > 0 && s.hits.kick > 0);

    // The tone at 0.5 CPU sits at 110 * 2^1.5 = 311 Hz: the spectrum of the output shows it.
    s.last = {0.5f, 0, 0, 0, 0, 0, 0};
    s.hat.env = s.tick.env = s.kick.env = 0;
    std::vector<float> mono(8192 * 2);
    render(s, mono.data(), 8192, 2);  // let the glide settle
    render(s, mono.data(), 8192, 2);
    std::vector<float> ch(8192);
    for (int i = 0; i < 8192; ++i) ch[i] = mono[2 * i];
    db = spectrum_db(ch.data(), 8192);
    const auto pk = std::max_element(db.begin() + 1, db.end()) - db.begin();
    assert(std::fabs(pk * sr / 8192 - 311.f) < 2 * sr / 8192);

    assert(std::fabs(log_freq(0, 20, 20000) - 20) < 1e-3 && std::fabs(log_freq(1, 20, 20000) - 20000) < 1);

    // Bands: a 1 kHz peak lands in the band covering 1 kHz, and nowhere far from it.
    {
        const std::size_t nn = 4096;
        std::vector<float> fake(nn / 2, -120.f);
        fake[static_cast<std::size_t>(1000.f / (sr / nn))] = 0.f;
        const auto bands = band_levels(fake, sr, nn, 64, 30.f, 12000.f);
        assert(bands.size() == 64);
        const auto loud = std::max_element(bands.begin(), bands.end()) - bands.begin();
        const float f0 = log_freq(loud / 64.f, 30, 12000), f1 = log_freq((loud + 1) / 64.f, 30, 12000);
        assert(f0 <= 1000.f + sr / nn && f1 >= 1000.f - sr / nn);
        assert(bands[0] == -120.f && bands[63] == -120.f);
        assert(band_levels({}, sr, nn, 8, 30, 12000).size() == 8);  // empty input: floor, no crash
    }

    std::puts("scope_test: ok");
}
