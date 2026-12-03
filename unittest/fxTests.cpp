// N34's effects (Solaris R-FX-6…17) — src/effects/README.md, each its Math section.
#include "MiniTest.h"
#include "../src/synth_dsp.h"
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdio>
#include <vector>

extern std::atomic<long> gAllocs; // the counting allocator in instrumentTests.cpp
extern std::atomic<bool> gCounting;

using namespace arstro;

namespace
{
    constexpr double kTau = 6.283185307179586;
    void configure48()
    {
        AudioConfig::instance().setSampleRate(48000);
        AudioConfig::instance().setBufferSize(128);
        AudioConfig::instance().setChannelCount(2);
    }
    /** A sum of sines (hz, amplitude) on both channels, `frames` long. */
    void tones(std::vector<Sample> &L, std::vector<Sample> &R, int frames, const std::vector<std::pair<double, double>> &t)
    {
        L.assign((size_t)frames, 0.0);
        for (int i = 0; i < frames; ++i)
            for (const auto &x : t) L[(size_t)i] += x.second * std::sin(kTau * x.first * i / 48000.0);
        R = L;
    }
    template <class P> void blocks(P &p, std::vector<Sample> &L, std::vector<Sample> &R, int block = 128)
    {
        for (size_t at = 0; at < L.size(); at += (size_t)block)
        {
            Sample *io[2] = {L.data() + at, R.data() + at};
            p.process(io, 2, (int)std::min((size_t)block, L.size() - at));
        }
    }
    double amp(const std::vector<Sample> &y, int from, int n, double hz)
    {
        double re = 0, im = 0;
        for (int i = 0; i < n; ++i)
        {
            const double a = kTau * hz * (from + i) / 48000.0;
            re += y[(size_t)(from + i)] * std::cos(a);
            im += y[(size_t)(from + i)] * std::sin(a);
        }
        return 2.0 * std::hypot(re, im) / n;
    }
    double db(double x) { return 20.0 * std::log10(std::max(1e-30, x)); }
}

TEST(Multiband_at_ratio_one_is_flat)
{
    // (MB1)–(MB2): nothing compressed — the three bands sum to an all-pass: every frequency at its level, to 0.01 dB
    configure48();
    double worst = 0;
    for (double hz : {40.0, 150.0, 200.0, 600.0, 2500.0, 5000.0, 15000.0})
    {
        MultibandCompressor m;
        for (int k = 0; k < 3; ++k) m.setRatio(k, 1.0);
        std::vector<Sample> L, R;
        tones(L, R, 48000, {{hz, 0.5}});
        blocks(m, L, R);
        worst = std::max(worst, std::fabs(db(amp(L, 24000, 24000, hz) / 0.5)));
    }
    std::printf("    ratio 1 everywhere: within %.4f dB from 40 Hz to 15 kHz\n", worst);
    CHECK(worst < 0.01);
    // (MB4) its output gain: −6 dB
    MultibandCompressor m;
    for (int k = 0; k < 3; ++k) m.setRatio(k, 1.0);
    m.setOutputDb(-6.0);
    std::vector<Sample> L, R;
    tones(L, R, 48000, {{1000.0, 0.5}});
    blocks(m, L, R);
    CHECK(std::fabs(db(amp(L, 24000, 24000, 1000.0) / 0.5) + 6.0) < 0.01);
}

TEST(Multiband_compresses_only_its_band)
{
    // (MB3): the low band at −30 dB, 4:1 — a 60 Hz tone at −6 dBFS cut as the library's own Compressor cuts it alone
    // (its peak follower's, near the curve's 18 dB); a 5 kHz tone at −20 dBFS in the mid band (ratio 1) untouched.
    // (With the split at 200 Hz the mid band's uncompressed leak of 60 Hz — −42 dB — lifts the cut tone 0.5 dB: so a
    // multiband behaves; the test keeps its tone clear of the split to compare the bands' compression alone.)
    configure48();
    MultibandCompressor m;
    m.setSplits(1000.0, 8000.0); // 60 Hz far from the split: the mid band's leak of it (LR4: (60/1000)⁴) is −98 dB
    m.setThresholdDb(0, -30.0);
    m.setRatio(0, 4.0);
    m.setRatio(1, 1.0);
    m.setRatio(2, 1.0);
    std::vector<Sample> L, R;
    tones(L, R, 96000, {{60.0, 0.5}, {5000.0, 0.1}});
    blocks(m, L, R);
    const double cut = db(amp(L, 48000, 48000, 60.0) / 0.5), high = db(amp(L, 48000, 48000, 5000.0) / 0.1);
    Compressor alone; // the same, on the 60 Hz tone alone
    alone.setThresholdDb(-30.0);
    alone.setRatio(4.0);
    alone.setAttackMs(10.0);
    alone.setReleaseMs(150.0);
    std::vector<Sample> A, B;
    tones(A, B, 96000, {{60.0, 0.5}});
    alone.processBlock(A.data(), 96000, 0);
    const double ref = db(amp(A, 48000, 48000, 60.0) / 0.5);
    std::printf("    60 Hz cut by %.2f dB (the Compressor alone: %.2f; the curve 18); 5 kHz %+.3f dB\n", -cut, -ref, high);
    CHECK(std::fabs(cut - ref) < 0.02);
    CHECK(std::fabs(high) < 0.05);
}

TEST(Multiband_does_not_allocate)
{
    configure48();
    MultibandCompressor m;
    std::vector<Sample> L(4096, 0.1), R(4096, 0.1);
    Sample *io[2] = {L.data(), R.data()};
    m.process(io, 2, 128);                               // warm
    gAllocs = 0;
    gCounting = true;
    m.process(io, 2, 4096);
    gCounting = false;
    CHECK(gAllocs.load() == 0);
}

TEST(Bitcrusher_rounds_to_its_grid)
{
    // (BC1): 4 bits — every sample k/8, within 1/16 of its input; 8 and 12 bits — a sine's noise is its bits':
    // SNR = 6.02·b + 1.76 + 20·log10(a) dB, to 0.5
    configure48();
    Bitcrusher b;
    b.setBits(4);
    std::vector<Sample> L, R;
    tones(L, R, 48000, {{997.0, 0.9}});
    const std::vector<Sample> X = L;
    blocks(b, L, R);
    bool grid = true, near = true;
    for (size_t n = 0; n < L.size(); ++n)
    {
        grid &= L[n] * 8.0 == std::round(L[n] * 8.0);
        near &= std::fabs(L[n] - X[n]) <= 1.0 / 16.0 + 1e-15;
    }
    CHECK(grid && near);
    for (int bits : {8, 12})
    {
        Bitcrusher c;
        c.setBits(bits);
        tones(L, R, 48000, {{997.0, 0.9}});
        blocks(c, L, R);
        double ps = 0, pe = 0;
        for (size_t n = 0; n < L.size(); ++n) { ps += X[n] * X[n]; pe += (L[n] - X[n]) * (L[n] - X[n]); }
        const double snr = 10.0 * std::log10(ps / pe), want = 6.0206 * bits + 1.7609 + 20.0 * std::log10(0.9);
        std::printf("    %d bits: SNR %.2f dB (6.02·b + 1.76 + 20·log10 a: %.2f)\n", bits, snr, want);
        CHECK(std::fabs(snr - want) < 0.5);
    }
}

TEST(Bitcrusher_holds_at_its_rate)
{
    // (BC2): at 12 kHz every value held 4 samples, 12000 taken a second; at 7 kHz held 6 or 7, 7000 taken; at or above
    // the sample rate, every sample its own
    configure48();
    for (double rate : {12000.0, 7000.0, 96000.0})
    {
        Bitcrusher b;
        b.setBits(24);
        b.setRate(rate);
        std::vector<Sample> L, R;
        tones(L, R, 48000, {{311.0, 0.9}});
        blocks(b, L, R);
        int shortest = 1 << 30, longest = 0, run = 1;
        for (size_t n = 1; n < L.size(); ++n)
        {
            if (L[n] == L[n - 1]) { ++run; continue; }
            if (n > (size_t)run) { shortest = std::min(shortest, run); longest = std::max(longest, run); }
            run = 1;
        }
        std::printf("    %.0f Hz: %lld taken, held %d … %d samples\n", rate, b.taken(), shortest, longest);
        const double want = std::min(rate, 48000.0);
        CHECK(std::llabs(b.taken() - (long long)want) <= 1);
        if (rate == 12000.0) CHECK(shortest == 4 && longest == 4);
        if (rate == 7000.0) CHECK(shortest == 6 && longest == 7);
        if (rate == 96000.0) CHECK(longest == 1);
    }
}

TEST(Bitcrusher_dry_is_the_input)
{
    // (BC3): mix 0 — the input, to the bit; the output gain alone, exactly
    configure48();
    Bitcrusher b;
    b.setBits(3);
    b.setRate(1000);
    b.setMix(0.0);
    std::vector<Sample> L, R;
    tones(L, R, 4800, {{1000.0, 0.5}});
    const std::vector<Sample> X = L;
    blocks(b, L, R);
    CHECK(L == X);
    b.setOutputDb(-6.0);
    L = X;
    R = X;
    blocks(b, L, R);
    double off = 0;
    for (size_t n = 0; n < L.size(); ++n) off = std::max(off, std::fabs(L[n] - X[n] * std::pow(10.0, -6.0 / 20.0)));
    CHECK(off < 1e-15);
}

TEST(Bitcrusher_does_not_allocate)
{
    configure48();
    Bitcrusher b;
    b.setRate(5000);
    std::vector<Sample> L, R;
    tones(L, R, 4096, {{220.0, 0.5}});
    Sample *io[2] = {L.data(), R.data()};
    gAllocs = 0;
    gCounting = true;
    b.process(io, 2, 4096);
    gCounting = false;
    CHECK(gAllocs.load() == 0);
}

namespace
{
    /** (PH1)–(PH4) still (depth 0): the phaser's response at `hz` — (1 − m) + m·A^N / (1 − fb·A^N·e^(−jω)). */
    double phaserAt(double fb, double mix, int stages, double center, double hz)
    {
        const double a = Phaser::coefficient(center, 48000.0);
        const std::complex<double> z1 = std::polar(1.0, -kTau * hz / 48000.0);
        const std::complex<double> A = (a + z1) / (1.0 + a * z1), An = std::pow(A, stages);
        return std::abs((1.0 - mix) + mix * An / (1.0 - fb * An * z1));
    }
    Phaser still(int stages, double fb, double mix, double center = 1000.0)
    {
        Phaser p;
        p.setStages(stages);
        p.setFeedback(fb);
        p.setMix(mix);
        p.setCenterHz(center);
        p.setDepthOct(0.0);
        return p;
    }
}

TEST(Phaser_stage_is_an_allpass)
{
    // (PH1): a stage passes every frequency at its level and turns a quarter-turn at its break frequency
    const double a = Phaser::coefficient(1000.0, 48000.0);
    double worst = 0;
    for (double hz : {20.0, 300.0, 1000.0, 5000.0, 20000.0})
    {
        const std::complex<double> z1 = std::polar(1.0, -kTau * hz / 48000.0), A = (a + z1) / (1.0 + a * z1);
        worst = std::max(worst, std::fabs(std::abs(A) - 1.0));
    }
    const std::complex<double> zb = std::polar(1.0, -kTau * 1000.0 / 48000.0), Ab = (a + zb) / (1.0 + a * zb);
    CHECK(worst < 1e-12 && std::fabs(std::arg(Ab) + kTau / 4) < 1e-12);
}

TEST(Phaser_notches_where_the_phase_says)
{
    // (PH4)–(PH5) still: N stages, no feedback, mix ½ — a sine at each f_k = (fs/π)·atan(t·tan(π(2k+1)/(2N))) cancels
    // (under −80 dB); at the break frequency the chain has turned whole turns (N = 4: one): 0 dB; with feedback ½ every
    // frequency comes out as the closed form says, to 0.01 dB
    configure48();
    for (int stages : {4, 8})
    {
        const double t = std::tan(kTau / 2 * 1000.0 / 48000.0);
        for (int k = 0; k < stages / 2; ++k)
        {
            const double f = 48000.0 / (kTau / 2) * std::atan(t * std::tan(kTau / 2 * (2 * k + 1) / (2.0 * stages)));
            Phaser p = still(stages, 0.0, 0.5);
            std::vector<Sample> L, R;
            tones(L, R, 48000, {{f, 0.5}});
            blocks(p, L, R);
            const double left = db(amp(L, 24000, 24000, f) / 0.5);
            std::printf("    %d stages, notch %d at %.1f Hz: %.1f dB\n", stages, k, f, left);
            CHECK(left < -80.0);
        }
    }
    Phaser p = still(4, 0.0, 0.5);
    std::vector<Sample> L, R;
    tones(L, R, 48000, {{1000.0, 0.5}});
    blocks(p, L, R);
    CHECK(std::fabs(db(amp(L, 24000, 24000, 1000.0) / 0.5)) < 0.001);
    double worst = 0;
    for (double hz : {150.0, 700.0, 1900.0, 4400.0, 12000.0})
    {
        Phaser q = still(6, 0.5, 0.7);
        tones(L, R, 48000, {{hz, 0.25}});
        blocks(q, L, R);
        worst = std::max(worst, std::fabs(db(amp(L, 24000, 24000, hz) / 0.25) - db(phaserAt(0.5, 0.7, 6, 1000.0, hz))));
    }
    std::printf("    feedback ½, mix 0.7, 6 stages: off the closed form by %.4f dB\n", worst);
    CHECK(worst < 0.01);
}

TEST(Phaser_sweeps_its_break)
{
    // (PH2): the break frequency is f_c·2^(depth·sin(2π(rate·n/fs + offset))) — the right channel `stereo` ahead
    configure48();
    Phaser p;
    p.setCenterHz(700.0);
    p.setDepthOct(1.5);
    p.setRateHz(2.0);
    p.setStereoDeg(90.0);
    std::vector<Sample> L, R;
    tones(L, R, 48000, {{440.0, 0.3}});
    double worst = 0;
    for (size_t at = 0; at < L.size(); at += 1000)
    {
        Sample *io[2] = {L.data() + at, R.data() + at};
        p.process(io, 2, 1000);
        const double n = (double)(at + 999); // the last sample's phase
        for (int c : {0, 1})
        {
            const double want = 700.0 * std::exp2(1.5 * std::sin(kTau * (2.0 * n / 48000.0 + (c ? 0.25 : 0.0))));
            worst = std::max(worst, std::fabs(p.breakHz(c) / want - 1.0));
        }
    }
    CHECK(worst < 1e-9);
}

TEST(Phaser_dry_is_the_input)
{
    // (PH4): mix 0 — the input, to the bit
    configure48();
    Phaser p;
    p.setMix(0.0);
    std::vector<Sample> L, R;
    tones(L, R, 4800, {{440.0, 0.5}, {3000.0, 0.2}});
    const std::vector<Sample> X = L;
    blocks(p, L, R);
    CHECK(L == X);
}

TEST(Phaser_same_in_any_blocks_and_does_not_allocate)
{
    configure48();
    auto run = [](int block) {
        Phaser p;
        p.setRateHz(3.0);
        p.setStages(10);
        std::vector<Sample> L, R;
        tones(L, R, 9600, {{220.0, 0.5}, {2500.0, 0.2}});
        blocks(p, L, R, block);
        return L;
    };
    const auto a = run(1), b = run(128), c = run(777);
    CHECK(a == b && a == c);
    Phaser p;
    std::vector<Sample> L, R;
    tones(L, R, 4096, {{220.0, 0.5}});
    Sample *io[2] = {L.data(), R.data()};
    gAllocs = 0;
    gCounting = true;
    p.process(io, 2, 4096);
    gCounting = false;
    CHECK(gAllocs.load() == 0);
}

// REQ-fx-shaper-1 (SH2): each shape's open amount through its cycle — closed where the beat falls (a saw down open)
TEST(Shaper_shapes_open_and_close_on_the_beat)
{
    using S = Shaper::Shape;
    CHECK(std::fabs(Shaper::shapeAt(S::Sine, 0.0)) < 1e-12 && std::fabs(Shaper::shapeAt(S::Sine, 0.5) - 1.0) < 1e-12 &&
          std::fabs(Shaper::shapeAt(S::Sine, 0.25) - 0.5) < 1e-12);
    CHECK(std::fabs(Shaper::shapeAt(S::Triangle, 0.25) - 0.5) < 1e-12 && std::fabs(Shaper::shapeAt(S::Triangle, 0.5) - 1.0) < 1e-12);
    CHECK(std::fabs(Shaper::shapeAt(S::SawDown, 0.0) - 1.0) < 1e-12 && std::fabs(Shaper::shapeAt(S::SawUp, 0.75) - 0.75) < 1e-12);
    CHECK(Shaper::shapeAt(S::Square, 0.49) == 0.0 && Shaper::shapeAt(S::Square, 0.5) == 1.0);
    // the pump: (1 − e^(−φ/τ)) / (1 − e^(−1/τ)), τ 0.18 — closed on the beat, back to 63 % of open by τ
    const double tau = 0.18, want = (1 - std::exp(-1.0)) / (1 - std::exp(-1.0 / tau));
    CHECK(Shaper::shapeAt(S::Pump, 0.0) == 0.0 && std::fabs(Shaper::shapeAt(S::Pump, tau) - want) < 1e-12 &&
          std::fabs(Shaper::shapeAt(S::Pump, 1.0 - 1e-12) - 1.0) < 1e-9);
}

// (SH1) a note value in beats — straight, triplet, dotted
TEST(Shaper_rates_are_note_values)
{
    const double want[] = {4, 2, 1, 0.5, 0.25, 0.125, 2.0 / 3.0, 1.0 / 3.0, 1.0 / 6.0, 1.5, 0.75};
    for (int r = 0; r < Shaper::kRates; ++r) CHECK(std::fabs(Shaper::beatsOfRate(r) - want[r]) < 1e-15);
}

// REQ-device-12, (SH1)/(SH3): the gain at each sample is the shape at the SONG's beat there — told by the transport
TEST(Shaper_follows_the_song_beat)
{
    configure48();
    Shaper sh;
    sh.setRate(3); // an eighth: half a beat
    sh.setShape(0);
    sh.setDepth(0.75);
    sh.setSmoothMs(0);
    const long long at = 1234567;
    const double spb = 22500.0, offset = 3.25; // 128 bpm, a song whose line starts at beat 3.25
    sh.setTransport(at, spb, offset);
    std::vector<Sample> L(4096, 1.0), R(4096, 1.0);
    Sample *io[2] = {L.data(), R.data()};
    sh.process(io, 2, 4096);
    double worst = 0;
    for (int i = 0; i < 4096; ++i)
    {
        double phi = (offset + (double)(at + i) / spb) / 0.5;
        phi -= std::floor(phi);
        const double want = 1.0 - 0.75 * (1.0 - (0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * phi))); // (SH3)
        worst = std::max(worst, std::fabs(L[(size_t)i] - want));
    }
    CHECK(worst < 1e-12);
}

// the odd channels a `stereo` of a cycle ahead
TEST(Shaper_stereo_offsets_the_odd_channels)
{
    configure48();
    Shaper sh;
    sh.setRate(2); // a quarter: one beat
    sh.setShape(1);
    sh.setDepth(1);
    sh.setSmoothMs(0);
    sh.setStereo(0.5);
    sh.setTransport(0, 24000.0, 0.0);
    std::vector<Sample> L(24000, 1.0), R(24000, 1.0);
    Sample *io[2] = {L.data(), R.data()};
    sh.process(io, 2, 24000);
    double worst = 0;
    for (int i = 0; i < 12000; ++i) worst = std::max(worst, std::fabs(R[(size_t)i] - L[(size_t)i + 12000]));
    CHECK(worst < 1e-12 && L[0] < 1e-12 && std::fabs(R[0] - 1.0) < 1e-12);
}

// (SH4) a square's edge glides: 1 − e^(−1) of the way after one time constant
TEST(Shaper_smooths_its_edges)
{
    configure48();
    Shaper sh;
    sh.setRate(2);
    sh.setShape(4);
    sh.setDepth(1);
    sh.setSmoothMs(5);
    sh.setTransport(0, 24000.0, 0.0);
    std::vector<Sample> L(24000, 1.0), R(24000, 1.0);
    Sample *io[2] = {L.data(), R.data()};
    sh.process(io, 2, 24000);
    // the edge at half a beat (12000): 240 samples (5 ms) later the gain has come 63 % of the way
    const double got = L[12000 + 240], want = 1.0 - std::exp(-241.0 / 240.0);
    CHECK(L[11999] < 1e-9 && std::fabs(got - want) < 0.01 && L[12000] < 0.01);
}

// the same however a render is cut, told the transport each block or counting its own; nothing allocated
TEST(Shaper_same_in_any_blocks_and_does_not_allocate)
{
    configure48();
    auto run = [](int block, bool told) {
        Shaper sh;
        sh.setRate(8); // a sixteenth triplet
        sh.setShape(5);
        sh.setStereo(0.25);
        std::vector<Sample> L, R;
        tones(L, R, 9600, {{220.0, 0.5}, {2500.0, 0.2}});
        for (size_t at = 0; at < L.size(); at += (size_t)block)
        {
            if (told) sh.setTransport(777000 + (long long)at, 22500.0, 1.5);
            Sample *io[2] = {L.data() + at, R.data() + at};
            sh.process(io, 2, (int)std::min((size_t)block, L.size() - at));
        }
        return L;
    };
    const auto a = run(1, true), b = run(128, true), c = run(777, true);
    CHECK(a == b && a == c);
    const auto d = run(1, false), e = run(500, false);
    CHECK(d == e);
    Shaper sh;
    std::vector<Sample> L, R;
    tones(L, R, 4096, {{220.0, 0.5}});
    Sample *io[2] = {L.data(), R.data()};
    gAllocs = 0;
    gCounting = true;
    sh.process(io, 2, 4096);
    gCounting = false;
    CHECK(gAllocs.load() == 0);
}

// REQ-device-12: the registry's "shaper" is told where the song is through Device::setTransport
TEST(Shaper_follows_the_transport_it_is_told)
{
    configure48();
    // as Pulsar's Pump hands it the song's position (REQ-device-12)
    Shaper d;
    d.setRate(4); // a sixteenth
    d.setShape(4);
    d.setDepth(1);
    d.setSmoothMs(0);
    d.setTransport(0, 24000.0, 0.125); // half a sixteenth in: the square already open
    std::vector<Sample> L(64, 1.0), R(64, 1.0);
    Sample *io[2] = {L.data(), R.data()};
    d.process(io, 2, 64);
    CHECK(std::fabs(L[0] - 1.0) < 1e-12);
    d.setTransport(0, 24000.0, 0.0); // on the sixteenth: closed
    std::fill(L.begin(), L.end(), 1.0);
    std::fill(R.begin(), R.end(), 1.0);
    d.process(io, 2, 64);
    CHECK(L[0] < 1e-12);
}

// REQ-fx-vowel-1 (VW1)/(VW2): the formants are the table's at each vowel, between two in log frequency, shifted in semitones
TEST(Vowel_formants_are_the_table)
{
    for (int v = 0; v < Vowel::kVowels; ++v)
        for (int k = 0; k < Vowel::kFormants; ++k) CHECK(std::fabs(Vowel::formantHz(v, k, 0) - Vowel::kTable[v][k]) < 1e-9);
    CHECK(std::fabs(Vowel::formantHz(0.5, 0, 0) - std::sqrt(730.0 * 530.0)) < 1e-9);  // A to E, half way: the geometric mean
    CHECK(std::fabs(Vowel::formantHz(2, 1, 12) - 2 * 2290.0) < 1e-9);                // an octave up
}

// (VW3)/(VW4): a sine at each of A's formants comes through at that band's weight; far from them it is held down
TEST(Vowel_peaks_at_its_formants)
{
    configure48();
    auto through = [](double hz, double vowel) {
        Vowel f;
        f.setVowel(vowel);
        f.setGlideMs(0);
        f.setOutputDb(0);
        std::vector<Sample> L, R;
        tones(L, R, 48000, {{hz, 0.5}});
        blocks(f, L, R);
        return amp(L, 24000, 24000, hz) / 0.5;
    };
    const double a1 = through(730, 0), a2 = through(1090, 0), a3 = through(2440, 0), far = through(6000, 0);
    CHECK(std::fabs(20 * std::log10(a1)) < 1.0);             // F1 about 0 dB
    CHECK(std::fabs(20 * std::log10(a2 / 0.63)) < 1.5);      // F2 its −4 dB
    CHECK(std::fabs(20 * std::log10(a3 / 0.32)) < 1.5);      // F3 its −10 dB
    CHECK(20 * std::log10(far) < -20.0);                     // between and beyond: down
    // (VW3) narrower with resonance: a tenth off F1 falls further at resonance 4 than at 1
    auto off = [](double res) {
        Vowel f;
        f.setVowel(0);
        f.setGlideMs(0);
        f.setOutputDb(0);
        f.setResonance(res);
        std::vector<Sample> L, R;
        tones(L, R, 48000, {{803.0, 0.5}});
        blocks(f, L, R);
        return 20 * std::log10(amp(L, 24000, 24000, 803.0) / 0.5);
    };
    CHECK(off(1.0) - off(4.0) > 6.0);
}

// (VW2): a vowel's own formants pass, another's are held down — A opens 730 Hz, I opens 2290 Hz
TEST(Vowel_morphs_between_vowels)
{
    configure48();
    auto through = [](double hz, double vowel) {
        Vowel f;
        f.setVowel(vowel);
        f.setGlideMs(0);
        std::vector<Sample> L, R;
        tones(L, R, 48000, {{hz, 0.5}});
        blocks(f, L, R);
        return 20 * std::log10(amp(L, 24000, 24000, hz) / 0.5);
    };
    CHECK(through(730, 0) - through(730, 2) > 10.0);   // A's first formant: open at A, shut at I
    CHECK(through(2290, 2) - through(2290, 0) > 10.0); // I's second: open at I, shut at A
}

// the vowel glides to a new setting: 1 − e^(−1) of the way after one time constant
TEST(Vowel_glides_between_vowels)
{
    configure48();
    Vowel f;
    f.setGlideMs(0);
    f.setVowel(0);
    std::vector<Sample> L(64, 0.0), R(64, 0.0);
    Sample *io[2] = {L.data(), R.data()};
    f.process(io, 2, 64);
    f.setGlideMs(10);
    f.setVowel(4);
    std::vector<Sample> L2(480, 0.0), R2(480, 0.0);
    Sample *io2[2] = {L2.data(), R2.data()};
    f.process(io2, 2, 480);
    CHECK(std::fabs(f.vowelNow() - 4.0 * (1 - std::exp(-1.0))) < 0.02);
    // the bands follow the glide: settled at U, U's first formant (300 Hz) passes and A's (730) is held down
    std::vector<Sample> L3, R3;
    tones(L3, R3, 48000, {{300.0, 0.25}, {730.0, 0.25}});
    blocks(f, L3, R3);
    CHECK(amp(L3, 24000, 24000, 300.0) > 4.0 * amp(L3, 24000, 24000, 730.0));
}

// (VW5) dry: the input times the output gain
TEST(Vowel_dry_is_the_input)
{
    configure48();
    Vowel f;
    f.setMix(0);
    f.setOutputDb(0);
    std::vector<Sample> L, R;
    tones(L, R, 4800, {{440.0, 0.5}, {3000.0, 0.2}});
    const auto x = L;
    blocks(f, L, R);
    double worst = 0;
    for (size_t i = 0; i < L.size(); ++i) worst = std::max(worst, std::fabs(L[i] - x[i]));
    CHECK(worst < 1e-12);
}

TEST(Vowel_same_in_any_blocks_and_does_not_allocate)
{
    configure48();
    auto run = [](int block) {
        Vowel f;
        f.setVowel(1.3);
        f.setShift(3);
        std::vector<Sample> L, R;
        tones(L, R, 9600, {{110.0, 0.4}, {880.0, 0.2}, {2500.0, 0.1}});
        blocks(f, L, R, block);
        return L;
    };
    const auto a = run(1), b = run(128), c = run(777);
    CHECK(a == b && a == c);
    Vowel f;
    std::vector<Sample> L, R;
    tones(L, R, 4096, {{220.0, 0.5}});
    Sample *io[2] = {L.data(), R.data()};
    gAllocs = 0;
    gCounting = true;
    f.process(io, 2, 4096);
    gCounting = false;
    CHECK(gAllocs.load() == 0);
}

TEST(Delay_reads_between_samples)
{
    // D-18 (Solaris DEFECTS): read(D + f) before a write lies between the samples D + 1 and D + 2 back —
    // (1 − f)·x[n−1−D] + f·x[n−2−D], interpolated, never past the newer one; at a whole D, x[n−1−D] as always.
    // Its gain at ω is |(1 − f) + f·e^(−jω)| ≤ 1: a 20 kHz sine at f = ½ comes out |cos(ω/2)| of itself
    configure48();
    for (double D : {10.0, 10.25, 10.5, 10.75, 37.9})
    {
        Delay d;
        d.setSmoothEnable(false);
        d.setMaxDelay(256);
        d.prepare();
        std::vector<double> x(2000), y(2000);
        for (int n = 0; n < 2000; ++n) x[(size_t)n] = std::sin(0.37 * n) + 0.5 * std::sin(2.9 * n + 1.0);
        for (int n = 0; n < 2000; ++n)
        {
            y[(size_t)n] = d.read(D);
            d.write(x[(size_t)n]);
        }
        const int i = (int)std::floor(D);
        const double f = D - i;
        double worst = 0;
        for (int n = 300; n < 2000; ++n) worst = std::max(worst, std::fabs(y[(size_t)n] - ((1 - f) * x[(size_t)(n - 1 - i)] + f * x[(size_t)(n - 2 - i)])));
        CHECK(worst < 1e-12);
    }
    Delay d;
    d.setSmoothEnable(false);
    d.setMaxDelay(256);
    d.prepare();
    std::vector<Sample> y(48000);
    for (int n = 0; n < 48000; ++n)
    {
        y[(size_t)n] = d.read(20.5);
        d.write(std::sin(kTau * 20000.0 * n / 48000.0));
    }
    const double g = amp(y, 24000, 24000, 20000.0), want = std::fabs(std::cos(kTau / 2 * 20000.0 / 48000.0));
    std::printf("    a 20 kHz sine through a delay of 20.5 samples: %.2f dB (interpolation's %.2f)\n", db(g), db(want));
    CHECK(std::fabs(db(g) - db(want)) < 0.01);
}

namespace
{
    /** (FL2)–(FL4) still at a whole D: (1 − m) + m·z^−D / (1 − fb·z^−D). */
    double flangerAt(double fb, double mix, int D, double hz)
    {
        const std::complex<double> zD = std::polar(1.0, -kTau * hz * D / 48000.0);
        return std::abs((1.0 - mix) + mix * zD / (1.0 - fb * zD));
    }
    Flanger stillFlanger(double ms, double fb, double mix)
    {
        Flanger f;
        f.setDelayMs(ms);
        f.setDepthMs(0.0);
        f.setFeedback(fb);
        f.setMix(mix);
        return f;
    }
}

TEST(Flanger_is_a_comb_where_it_stands)
{
    // (FL4) still, 1 ms (48 samples): no feedback, mix ½ — a sine at (2k + 1)·500 Hz cancels, one at 1 kHz passes at
    // 0 dB; feedback 0.7, mix 0.6 — every frequency the closed form's, to 0.01 dB
    configure48();
    for (double hz : {500.0, 1500.0, 2500.0})
    {
        Flanger f = stillFlanger(1.0, 0.0, 0.5);
        std::vector<Sample> L, R;
        tones(L, R, 24000, {{hz, 0.5}});
        blocks(f, L, R);
        const double left = db(amp(L, 4800, 19200, hz) / 0.5);
        std::printf("    1 ms still, %.0f Hz: %.1f dB\n", hz, left);
        CHECK(left < -100.0);
    }
    double worst = 0;
    for (double hz : {130.0, 1000.0, 1234.0, 3700.0, 9000.0})
    {
        Flanger f = stillFlanger(1.0, 0.7, 0.6);
        std::vector<Sample> L, R;
        tones(L, R, 48000, {{hz, 0.25}});
        blocks(f, L, R);
        worst = std::max(worst, std::fabs(db(amp(L, 24000, 24000, hz) / 0.25) - db(flangerAt(0.7, 0.6, 48, hz))));
    }
    std::printf("    feedback 0.7, mix 0.6: off the closed form by %.4f dB\n", worst);
    CHECK(worst < 0.01);
}

TEST(Flanger_sweeps_its_delay)
{
    // (FL1): D = (delay + depth·(1 − cos 2π(rate·n/fs + offset))/2)·fs/1000 — the right channel `stereo` ahead
    configure48();
    Flanger f;
    f.setDelayMs(0.5);
    f.setDepthMs(4.0);
    f.setRateHz(1.5);
    f.setStereoDeg(90.0);
    std::vector<Sample> L, R;
    tones(L, R, 48000, {{440.0, 0.3}});
    double worst = 0, lo = 1e9, hi = 0;
    for (size_t at = 0; at < L.size(); at += 1000)
    {
        Sample *io[2] = {L.data() + at, R.data() + at};
        f.process(io, 2, 1000);
        const double n = (double)(at + 999);
        for (int c : {0, 1})
        {
            const double want = (0.5 + 4.0 * 0.5 * (1.0 - std::cos(kTau * (1.5 * n / 48000.0 + (c ? 0.25 : 0.0))))) * 48.0;
            worst = std::max(worst, std::fabs(f.delaySamples(c) - want));
            lo = std::min(lo, f.delaySamples(c));
            hi = std::max(hi, f.delaySamples(c));
        }
    }
    std::printf("    swept %.1f … %.1f samples; off the formula by %.2g\n", lo, hi, worst);
    CHECK(worst < 1e-9);
}

TEST(Flanger_fed_back_hard_stays_bounded)
{
    // (FL2), REQ-delay-1: feedback ±0.95, swept fast through the shortest delays, a loud broadband input — the loop's
    // gain is under 1 at every frequency (the line never amplifies), so the output stays bounded: under 1/(1 − 0.95)
    // of the input's peak
    configure48();
    for (double fb : {0.95, -0.95})
    {
        Flanger f;
        f.setDelayMs(0.05);
        f.setDepthMs(10.0);
        f.setRateHz(7.0);
        f.setFeedback(fb);
        f.setMix(1.0);
        std::vector<Sample> L(96000), R;
        unsigned s = 12345;
        for (auto &x : L) { s = s * 1103515245u + 12345u; x = 0.5 * ((double)(s >> 8) / 16777216.0 - 0.5); }
        R = L;
        blocks(f, L, R);
        double most = 0;
        bool finite = true;
        for (Sample x : L) { finite = finite && std::isfinite(x); most = std::max(most, (double)std::fabs(x)); }
        std::printf("    feedback %+.2f: the loudest sample %.3f (the input's 0.25)\n", fb, most);
        CHECK(finite && most < 0.25 / (1.0 - 0.95));
    }
}

TEST(Flanger_dry_is_the_input)
{
    // (FL3): mix 0 — the input, to the bit
    configure48();
    Flanger f;
    f.setMix(0.0);
    std::vector<Sample> L, R;
    tones(L, R, 4800, {{440.0, 0.5}, {3000.0, 0.2}});
    const std::vector<Sample> X = L;
    blocks(f, L, R);
    CHECK(L == X);
}

TEST(Flanger_same_in_any_blocks_and_does_not_allocate)
{
    configure48();
    auto run = [](int block) {
        Flanger f;
        f.setRateHz(2.0);
        std::vector<Sample> L, R;
        tones(L, R, 9600, {{220.0, 0.5}, {2500.0, 0.2}});
        blocks(f, L, R, block);
        return L;
    };
    const auto a = run(1), b = run(128), c = run(777);
    CHECK(a == b && a == c);
    Flanger f;
    std::vector<Sample> L, R;
    tones(L, R, 4096, {{220.0, 0.5}});
    Sample *io[2] = {L.data(), R.data()};
    gAllocs = 0;
    gCounting = true;
    f.process(io, 2, 4096);
    gCounting = false;
    CHECK(gAllocs.load() == 0);
}

namespace
{
    /** A Butterworth section's response at `hz` (Biquad::design at 48 kHz). */
    std::complex<double> sectionAt(Biquad::Type t, double f, double hz)
    {
        const auto c = Biquad::design(t, f, 0.70710678118654752, 0.0, 48000.0);
        const std::complex<double> z1 = std::polar(1.0, -kTau * hz / 48000.0), z2 = z1 * z1;
        return ((double)c.b0 + (double)c.b1 * z1 + (double)c.b2 * z2) / (1.0 + (double)c.a1 * z1 + (double)c.a2 * z2);
    }
    /** Mid and side amplitudes of a stereo pair at `hz`. */
    std::pair<double, double> midSide(const std::vector<Sample> &L, const std::vector<Sample> &R, int from, int n, double hz)
    {
        std::vector<Sample> M(L.size()), S(L.size());
        for (size_t i = 0; i < L.size(); ++i) { M[i] = 0.5 * (L[i] + R[i]); S[i] = 0.5 * (L[i] - R[i]); }
        return {amp(M, from, n, hz), amp(S, from, n, hz)};
    }
}

TEST(Imager_at_its_defaults_is_the_input)
{
    // (IM4): width 100 %, mono off — the input, to the bit
    configure48();
    Imager m;
    std::vector<Sample> L, R, unused;
    tones(L, unused, 4800, {{300.0, 0.5}});
    tones(R, unused, 4800, {{700.0, 0.4}});
    const std::vector<Sample> L0 = L, R0 = R;
    blocks(m, L, R);
    CHECK(L == L0 && R == R0);
}

TEST(Imager_width_scales_the_side)
{
    // (IM1), (IM3)–(IM4): width 0 — both sides (L + R)/2 exactly; 200 % — the side doubled, the mid kept (to 1e−15)
    configure48();
    std::vector<Sample> L, R, unused;
    tones(L, unused, 4800, {{300.0, 0.5}});
    tones(R, unused, 4800, {{700.0, 0.4}});
    const std::vector<Sample> L0 = L, R0 = R;
    Imager narrow;
    narrow.setWidth(0.0);
    blocks(narrow, L, R);
    bool mono = true;
    for (size_t i = 0; i < L.size(); ++i) mono &= L[i] == R[i] && L[i] == (Sample)(0.5 * ((double)L0[i] + (double)R0[i]));
    CHECK(mono);
    L = L0;
    R = R0;
    Imager wide;
    wide.setWidth(200.0);
    blocks(wide, L, R);
    double off = 0;
    for (size_t i = 0; i < L.size(); ++i)
    {
        off = std::max(off, std::fabs((L[i] - R[i]) - 2.0 * (L0[i] - R0[i])));
        off = std::max(off, std::fabs((L[i] + R[i]) - (L0[i] + R0[i])));
    }
    CHECK(off < 1e-15);
}

TEST(Imager_mono_below_its_frequency)
{
    // (IM2): mono below 120 Hz — a 50 Hz tone in the left only: its side comes out |HP(50)|² of itself (two Butterworth
    // high-passes: −30 dB), its mid whole (the all-pass); a 3 kHz one keeps its side (|HP(3 k)|² ≈ 1); both to 0.01 dB
    configure48();
    for (double hz : {50.0, 3000.0})
    {
        Imager m;
        m.setMono(true);
        m.setMonoHz(120.0);
        std::vector<Sample> L, R, unused;
        tones(L, unused, 48000, {{hz, 0.5}});
        R.assign(L.size(), 0.0);
        blocks(m, L, R);
        const auto ms = midSide(L, R, 24000, 24000, hz);
        const double hp = std::norm(sectionAt(Biquad::HighPass, 120.0, hz)); // |H|² — two sections
        const double sideDb = db(ms.second / 0.25), wantSide = db(hp), midDb = db(ms.first / 0.25);
        std::printf("    %.0f Hz in the left: side %.2f dB (want %.2f), mid %.3f dB\n", hz, sideDb, wantSide, midDb);
        CHECK(std::fabs(sideDb - wantSide) < 0.01 && std::fabs(midDb) < 0.01);
    }
    // the mid's all-pass and the side's high-pass agree in phase above the frequency: a 3 kHz tone hard left stays left
    Imager m;
    m.setMono(true);
    std::vector<Sample> L, R, unused;
    tones(L, unused, 48000, {{3000.0, 0.5}});
    R.assign(L.size(), 0.0);
    blocks(m, L, R);
    const double leak = db(amp(R, 24000, 24000, 3000.0) / 0.5);
    std::printf("    3 kHz hard left, mono below 120 Hz: the right at %.1f dB\n", leak);
    CHECK(leak < -60.0);
}

TEST(Imager_same_in_any_blocks_and_does_not_allocate)
{
    configure48();
    auto run = [](int block) {
        Imager m;
        m.setMono(true);
        m.setWidth(150.0);
        std::vector<Sample> L, R, unused;
        tones(L, unused, 9600, {{60.0, 0.5}, {2500.0, 0.2}});
        tones(R, unused, 9600, {{90.0, 0.3}});
        blocks(m, L, R, block);
        return L;
    };
    const auto a = run(1), b = run(128), c = run(777);
    CHECK(a == b && a == c);
    Imager m;
    m.setMono(true);
    std::vector<Sample> L, R;
    tones(L, R, 4096, {{220.0, 0.5}});
    Sample *io[2] = {L.data(), R.data()};
    gAllocs = 0;
    gCounting = true;
    m.process(io, 2, 4096);
    gCounting = false;
    CHECK(gAllocs.load() == 0);
}

namespace
{
    std::vector<Sample> sines(int frames, const std::vector<std::pair<double, double>> &t)
    {
        std::vector<Sample> L, R;
        tones(L, R, frames, t);
        return L;
    }
    Tuner &listen(Tuner &t, std::vector<Sample> L)
    {
        std::vector<Sample> R = L;
        blocks(t, L, R);
        return t;
    }
    double centsOff(double got, double want) { return 1200.0 * std::log2(got / want); }
}

TEST(Tuner_reads_a_sine_to_a_cent)
{
    // (Y1)–(Y6): a sine from 55 Hz to 1760 Hz read to ±0.2 cent (the parabola on d itself: 0.06 at 1760 Hz); its note
    // the nearest and its cents what is left
    configure48();
    double worst = 0;
    for (double hz : {55.0, 82.41, 110.0, 220.0, 440.0, 445.0, 880.0, 1318.5, 1760.0})
    {
        Tuner t;
        listen(t, sines(24000, {{hz, 0.5}}));
        const double got = t.reading(Tuner::Frequency), semis = 12.0 * std::log2(hz / 440.0);
        worst = std::max(worst, std::fabs(centsOff(got, hz)));
        CHECK(t.reading(Tuner::Note) == 69.0 + std::round(semis));
        CHECK(std::fabs(t.reading(Tuner::Cents) - 100.0 * (semis - std::round(semis))) < 1.0);
    }
    std::printf("    55 … 1760 Hz: the worst %.3f cents\n", worst);
    CHECK(worst < 0.2);
}

TEST(Tuner_hears_the_fundamental)
{
    // (Y3): a 110 Hz sawtooth (30 harmonics at 1/h) and a tone whose fundamental is weak (0.05, its 2nd … 6th at 0.3) —
    // both read 110 Hz to a cent, not an octave or a fifth off
    configure48();
    std::vector<std::pair<double, double>> saw, weak{{110.0, 0.05}};
    for (int h = 1; h <= 30; ++h) saw.push_back({110.0 * h, 0.4 / h});
    for (int h = 2; h <= 6; ++h) weak.push_back({110.0 * h, 0.3});
    Tuner a, b;
    listen(a, sines(24000, saw));
    listen(b, sines(24000, weak));
    std::printf("    saw %.3f Hz, weak fundamental %.3f Hz\n", a.reading(Tuner::Frequency), b.reading(Tuner::Frequency));
    CHECK(std::fabs(centsOff(a.reading(Tuner::Frequency), 110.0)) < 1.0 && std::fabs(centsOff(b.reading(Tuner::Frequency), 110.0)) < 1.0);
}

TEST(Tuner_says_no_pitch_and_its_level)
{
    // (Y3), (Y5): silence and noise — no pitch (0); a sine at 0.5 — its level 20·log10(0.5/√2) = −9.03 dBFS (0.05)
    // (its window's: 2048 samples are not whole cycles of 440 Hz — 0.04 dB of that)
    configure48();
    Tuner q, n, s;
    listen(q, std::vector<Sample>(24000, 0.0));
    std::vector<Sample> hiss(24000);
    unsigned seed = 99;
    for (auto &x : hiss) { seed = seed * 1103515245u + 12345u; x = 0.5 * ((double)(seed >> 8) / 16777216.0 - 0.5); }
    listen(n, hiss);
    listen(s, sines(24000, {{440.0, 0.5}}));
    std::printf("    silence %.1f Hz, noise %.1f Hz; a 0.5 sine at %.3f dB\n", q.reading(Tuner::Frequency), n.reading(Tuner::Frequency), s.reading(Tuner::Level));
    CHECK(q.reading(Tuner::Frequency) == 0.0 && n.reading(Tuner::Frequency) == 0.0);
    // under −60 dBFS (a whisper): no pitch, though it is one; a tone in the right channel alone is heard (the mean)
    Tuner w, r;
    listen(w, sines(24000, {{440.0, 0.0003}}));
    std::vector<Sample> Lq(24000, 0.0), Rq = sines(24000, {{440.0, 0.5}});
    blocks(r, Lq, Rq);
    CHECK(w.reading(Tuner::Frequency) == 0.0 && std::fabs(centsOff(r.reading(Tuner::Frequency), 440.0)) < 0.2);
    CHECK(std::fabs(s.reading(Tuner::Level) - 20.0 * std::log10(0.5 / std::sqrt(2.0))) < 0.05);
}

TEST(Tuner_against_its_reference)
{
    // (Y6): A4 = 432 Hz — a 432 Hz sine is note 69, 0 cents; a 440 Hz one note 69, +31.8 cents (1200·log2(440/432))
    configure48();
    Tuner a, b;
    a.setReferenceHz(432.0);
    b.setReferenceHz(432.0);
    listen(a, sines(24000, {{432.0, 0.5}}));
    listen(b, sines(24000, {{440.0, 0.5}}));
    CHECK(a.reading(Tuner::Note) == 69.0 && std::fabs(a.reading(Tuner::Cents)) < 1.0);
    CHECK(b.reading(Tuner::Note) == 69.0 && std::fabs(b.reading(Tuner::Cents) - 1200.0 * std::log2(440.0 / 432.0)) < 1.0);
}

TEST(Tuner_passes_the_sound_untouched)
{
    // a meter: the audio out is the audio in, to the bit; the same readings in any blocks
    configure48();
    std::vector<Sample> L, R;
    tones(L, R, 9600, {{330.0, 0.5}, {990.0, 0.1}});
    const std::vector<Sample> X = L;
    double got[3];
    int k = 0;
    for (int block : {1, 128, 777})
    {
        Tuner t;
        std::vector<Sample> A = X, B = X;
        blocks(t, A, B, block);
        CHECK(A == X);
        got[k++] = t.reading(Tuner::Frequency);
    }
    CHECK(got[0] == got[1] && got[0] == got[2] && got[0] > 0.0);
}
