// Self-check for recording round-trip, rejection of bad files, the synth, and WAV export.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <unistd.h>

#include "recording.hpp"

int main() {
    // Round-trip.
    std::stringstream csv;
    csv << kCsvHeader << '\n';
    const Metrics a{0.5f, 0.1f, 0.2f, 0.05f, 4000, 3000, 250, 123456, 72.5f};
    write_row(csv, 0.0, a);
    write_row(csv, 0.1, {});  // no temperature sensor: empty last cell
    std::string err;
    auto rec = parse_recording(csv, err);
    assert(rec && rec->size() == 2);
    assert((*rec)[0].cpu == 0.5f && (*rec)[0].ctxt == 4000 && (*rec)[0].sectors == 250 && (*rec)[0].net == 123456 &&
           (*rec)[1].cpu == 0);
    assert((*rec)[0].temp == 72.5f && std::isnan((*rec)[1].temp));
    assert(csv.str().find("123456,72.5\n") != std::string::npos && csv.str().find(",0,\n") != std::string::npos);

    // 9-column recordings (no temp column) load with no temperature.
    std::stringstream nine("t,cpu,mem,tree_cpu,tree_mem,ctxt,faults,sectors,net\n0,0.5,0.1,0,0,4000,3000,250,99\n");
    rec = parse_recording(nine, err);
    assert(rec && rec->size() == 1 && (*rec)[0].net == 99 && std::isnan((*rec)[0].temp));
    std::stringstream cold("0,0,0,0,0,0,0,0,0,-12.5\n");  // below freezing is a real reading
    rec = parse_recording(cold, err);
    assert(rec && (*rec)[0].temp == -12.5f);

    // Old 8-column recordings (no net column) still load, with net = 0.
    std::stringstream old("t,cpu,mem,tree_cpu,tree_mem,ctxt,faults,sectors\n0,0.5,0.1,0,0,4000,3000,250\n");
    rec = parse_recording(old, err);
    assert(rec && rec->size() == 1 && (*rec)[0].sectors == 250 && (*rec)[0].net == 0 && std::isnan((*rec)[0].temp));

    // Bad input is rejected with a line number, never half-loaded.
    auto bad = [&](const char* text) {
        std::stringstream s(text);
        err.clear();
        const bool rejected = !parse_recording(s, err);
        return rejected && !err.empty();
    };
    assert(bad(""));
    assert(bad("t,cpu\n0,0.5\n"));                       // too few columns
    assert(bad("0,1,1,1,1,1,1,1,1,1,1\n"));              // too many
    assert(bad("0,0,0,0,0,0,0,0,0,inf\n"));              // non-finite temp
    assert(bad("0,0,0,0,0,0,0,0,0,2000\n"));             // temp out of range
    assert(bad("0,0,0,0,0,0,0,0,0,-300\n"));             // below absolute zero
    assert(bad("0,0,0,0,0,0,0,0,0,hot\n"));              // not a number
    assert(bad("0,0,0,0,0,0,0,0,-5\n"));                 // negative net
    assert(bad("0,0,0,0,0,0,0,0,1e39\n"));               // net doesn't fit a float
    assert(bad("0,0,0,0,0,0,0,0,inf\n"));                // non-finite net
    assert(bad("0,abc,0,0,0,0,0,0\n"));                  // not a number
    assert(bad("0,0.5x,0,0,0,0,0,0\n"));                 // trailing junk
    assert(bad("0,nan,0,0,0,0,0,0\n"));                  // NaN
    assert(bad("0,-1,0,0,0,0,0,0\n"));                   // negative
    assert(err.find("line 1") != std::string::npos);

    // Ratios above 1 are clamped, CRLF line endings accepted.
    std::stringstream big("0,7,0,0,0,0,0,0\r\n");
    rec = parse_recording(big, err);
    assert(rec && (*rec)[0].cpu == 1.0f);

    // Synth: busy metrics produce sound, bounded by the soft clip, never NaN.
    Params p;
    Synth s(p);
    s.last = {1, 1, 1, 1, 1e7f, 1e7f, 1e7f, 1e9f};  // everything maxed: all voices fire
    std::vector<float> buf(48000 * 2);
    render(s, buf.data(), 48000, 2);
    double peak = 0;
    for (float x : buf) {
        assert(std::isfinite(x) && std::fabs(x) <= 1.0f);
        peak = std::max(peak, static_cast<double>(std::fabs(x)));
    }
    assert(peak > 0.1);
    bool differs = false;  // the panned hi-hat and tick make left and right differ
    for (std::size_t i = 0; i < buf.size(); i += 2) differs |= buf[i] != buf[i + 1];
    assert(differs);

    // Core chord: only the chord playing. Idle cores are silent; busy ones add energy, bounded and finite.
    auto chord_energy = [&](float load, int ncores, double& el, double& er) {
        Params q;
        q.tone_vol = q.drone_vol = q.hat_vol = q.tick_vol = q.kick_vol = 0.f;
        q.chord_vol = 0.5f;  // loudest setting
        Synth sq(q);
        sq.last.ncores = ncores;
        for (int i = 0; i < ncores; ++i) sq.last.cores[i] = load;
        std::vector<float> o(48000 * 2);
        render(sq, o.data(), 48000, 2);  // 1 s: the 0.4 s swell has settled
        el = er = 0;
        for (std::size_t i = 0; i < o.size(); i += 2) {
            assert(std::isfinite(o[i]) && std::fabs(o[i]) <= 1.f && std::isfinite(o[i + 1]) && std::fabs(o[i + 1]) <= 1.f);
            el += o[i] * o[i];
            er += o[i + 1] * o[i + 1];
        }
    };
    double l0, r0, l1, r1, l2, r2;
    chord_energy(0.f, 12, l0, r0);
    assert(l0 == 0 && r0 == 0);  // idle machine: silence
    chord_energy(0.5f, 12, l1, r1);
    chord_energy(1.f, 64, l2, r2);
    assert(l1 > 1 && r1 > 1 && l2 > l1 && r2 > r1);  // busier = louder
    {
        Params q;
        q.tone_vol = q.drone_vol = 0.f;
        Synth sq(q);
        sq.last.ncores = 2;
        sq.last.cores[0] = 1.f;  // only core 0 busy: its note sits left
        render(sq, buf.data(), 48000, 2);
        double el = 0, er = 0;
        for (std::size_t i = 0; i < buf.size(); i += 2) el += buf[i] * buf[i], er += buf[i + 1] * buf[i + 1];
        assert(el > 2 * er);
    }

    // Rain (network) alone: silent at or below the threshold; above it, denser and louder as throughput
    // grows, bounded and finite, spread across both sides.
    auto rain = [&](float net, double& el, double& er) {
        Params q;
        q.tone_vol = q.drone_vol = q.hat_vol = q.tick_vol = q.kick_vol = q.chord_vol = 0.f;
        q.drum_width = 1.f;
        Synth sx(q);
        sx.last.net = net;
        std::vector<float> o(48000 * 4 * 2);  // 4 s: enough drops for a stable average
        render(sx, o.data(), 48000 * 4, 2);
        el = er = 0;
        for (std::size_t i = 0; i < o.size(); i += 2) {
            assert(std::isfinite(o[i]) && std::fabs(o[i]) <= 1.f && std::isfinite(o[i + 1]) && std::fabs(o[i + 1]) <= 1.f);
            el += o[i] * o[i];
            er += o[i + 1] * o[i + 1];
        }
    };
    {
        const float th = Params{}.net_thresh;
        double ql, qr, ml, mr, hl, hr;
        rain(th, ql, qr);
        assert(ql == 0 && qr == 0);  // at the threshold: silence
        rain(th * 4, ml, mr);        // 8 drops/s
        rain(1e9f, hl, hr);          // capped 25 drops/s
        assert(ml > 0.1 && mr > 0.1 && hl + hr > 2 * (ml + mr));
        Params q;
        q.net_vol = 0.f;
        Synth sx(q);
        sx.last.net = 1e9f;
        q.tone_vol = q.drone_vol = q.chord_vol = 0.f;
        render(sx, buf.data(), 48000, 2);
        for (float x : buf) assert(x == 0.f);  // volume 0 mutes it
    }

    // Width 0: every voice centred, so both channels are identical.
    Params centred;
    centred.drum_width = 0.f;
    Synth sc(centred);
    sc.last = s.last;
    render(sc, buf.data(), 48000, 2);
    for (std::size_t i = 0; i < buf.size(); i += 2) assert(buf[i] == buf[i + 1]);

    // Direction: hi-hat alone is louder on the right, tick alone louder on the left.
    auto energy = [&](Metrics m, double& el, double& er) {
        Params q;
        q.tone_vol = 0.f;
        Synth sx(q);
        sx.last = m;
        render(sx, buf.data(), 48000, 2);
        el = er = 0;
        for (std::size_t i = 0; i < buf.size(); i += 2) el += buf[i] * buf[i], er += buf[i + 1] * buf[i + 1];
    };
    double el, er;
    energy({0, 0, 0, 0, 1e7f, 0, 0}, el, er);  // hat only
    assert(er > 2 * el);
    energy({0, 0, 0, 0, 0, 1e7f, 0}, el, er);  // tick only
    assert(el > 2 * er);

    // Mono and 4-channel devices: mono gets the mix; extra channels get the mix too.
    std::vector<float> mono(100), quad(400);
    Synth sm(centred), sq(centred);
    sm.last = sq.last = s.last;
    render(sm, mono.data(), 100, 1);
    render(sq, quad.data(), 100, 4);
    for (int i = 0; i < 100; ++i) assert(std::isfinite(mono[i]) && quad[4 * i + 2] == quad[4 * i + 3]);

    // WAV export: 3 samples -> 0.3 s; file size = 44+ header bytes + 14400 frames * 2 ch * 4 B.
    std::string tmpl = (std::filesystem::temp_directory_path() / "sysonify_test_XXXXXX.wav").string();
    char* path = tmpl.data();
    const int fd = mkstemps(path, 4);
    assert(fd >= 0);
    close(fd);
    std::vector<Metrics> three(3, a);
    std::atomic<float> progress{0};
    assert(export_wav(three, p, path, &progress).empty());
    assert(progress == 1.0f);
    const auto size = std::filesystem::file_size(path);
    assert(size >= 14400u * 2 * 4 && size < 14400u * 2 * 4 + 200);
    std::remove(path);

    assert(!export_wav(three, p, "/nonexistent-dir/x.wav").empty());

    // unique_path never hands out a name that is already taken.
    const auto stem = (std::filesystem::temp_directory_path() / ("sysonify_uniq_" + std::to_string(getpid()))).string();
    assert(unique_path(stem, ".csv") == stem + ".csv");
    std::ofstream(stem + ".csv") << "x";
    assert(unique_path(stem, ".csv") == stem + "-1.csv");
    std::ofstream(stem + "-1.csv") << "x";
    assert(unique_path(stem, ".csv") == stem + "-2.csv");
    assert(wav_path_for(stem + ".csv") == stem + ".wav");
    std::ofstream(stem + ".wav") << "x";
    assert(wav_path_for(stem + ".csv") == stem + "-1.wav");
    for (const char* e : {".csv", "-1.csv", ".wav"}) std::remove((stem + e).c_str());

    std::puts("recording_test: ok");
}
