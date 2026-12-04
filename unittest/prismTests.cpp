// Prism: an equaliser by band, mid or side, IIR or FIR (REQ-prism-1…7) — src/equalizer/README.md ## Math, (P1)–(P12).
#include "MiniTest.h"
#include "../src/synth_dsp.h"
#include "../src/equalizer/Prism.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <vector>

extern std::atomic<long> gAllocs; // the counting allocator in instrumentTests.cpp
extern std::atomic<bool> gCounting;

using namespace arstro;

namespace
{
    void configure48()
    {
        AudioConfig::instance().setSampleRate(48000);
        AudioConfig::instance().setBufferSize(128);
        AudioConfig::instance().setChannelCount(2);
    }
    /** The level in dB of a sine at `hz` through it, measured over whole cycles after it has settled; `side`: fed as
     *  L = −R (all side), else L = R (all mid). */
    double sineDb(Prism &eq, double hz, bool side = false, int settle = 24000, int measure = 9600)
    {
        double in = 0, out = 0;
        for (int i = 0; i < settle + measure; ++i)
        {
            const double x = 0.25 * std::sin(2 * M_PI * hz * i / 48000.0);
            Sample l = x, r = side ? -x : x;
            eq.process(l, r);
            if (i >= settle) { in += x * x; out += l * l; }
        }
        return 10.0 * std::log10(out / in);
    }
    std::vector<double> impulse(Prism &eq, int frames, bool side = false)
    {
        std::vector<double> y((size_t)frames);
        for (int i = 0; i < frames; ++i)
        {
            Sample l = i == 0 ? 1.0 : 0.0, r = side ? -l : l;
            eq.process(l, r);
            y[(size_t)i] = l;
        }
        return y;
    }
    /** |H| in dB of an impulse response at `hz`. */
    double dbAt(const std::vector<double> &h, double hz)
    {
        double re = 0, im = 0;
        for (size_t n = 0; n < h.size(); ++n)
        {
            re += h[n] * std::cos(2 * M_PI * hz * n / 48000.0);
            im -= h[n] * std::sin(2 * M_PI * hz * n / 48000.0);
        }
        return 10.0 * std::log10(re * re + im * im);
    }
}

// REQ-prism-1: no band on — nothing is done to the sound, to the last bit that the matrix (P1) keeps
TEST(Prism_with_no_band_is_transparent)
{
    configure48();
    Prism eq;
    for (int b = 0; b < Prism::kBands; ++b) { eq.setGainDb(b, 12); eq.setFrequency(b, 100.0 * (b + 1)); } // set, but not on
    for (int i = 0; i < 4800; ++i)
    {
        const double a = 0.6 * std::sin(i * 0.031), c = 0.4 * std::sin(i * 0.173 + 1);
        Sample l = a, r = c;
        eq.process(l, r);
        CHECK(std::fabs(l - a) < 1e-15 && std::fabs(r - c) < 1e-15);
    }
    CHECK(eq.latency() == 0);
    CHECK(eq.responseDb(Prism::Mid, 1000) == 0.0 && eq.responseDb(Prism::Side, 1000) == 0.0);
}

// REQ-prism-1, (P2)–(P4): a band is the biquad its shape is — measured with a sine, at the band and away from it, each
// of the six shapes; the curve (P3) is the sum of the bands that are on
TEST(Prism_a_band_is_its_biquad)
{
    configure48();
    struct Case { Prism::Shape shape; double hz, gain, q, probe; };
    const Case cases[] = {{Prism::Bell, 1000, 6, 1.0, 1000},     {Prism::Bell, 1000, 6, 1.0, 2500},  {Prism::LowShelf, 200, -9, 0.7071, 60},
                          {Prism::HighShelf, 6000, 8, 0.7071, 12000}, {Prism::LowCut, 300, 0, 0.7071, 150}, {Prism::HighCut, 4000, 0, 0.7071, 8000},
                          {Prism::Notch, 1000, 0, 2.0, 1300}};
    for (const Case &c : cases)
    {
        Prism eq;
        eq.setShape(3, c.shape);
        eq.setFrequency(3, c.hz);
        eq.setGainDb(3, c.gain);
        eq.setQ(3, c.q);
        eq.setOn(3, true);
        const double want = Biquad::magnitudeDb(Biquad::design(Prism::typeOf(c.shape), c.hz, c.q, c.gain, 48000), c.probe, 48000);
        CHECK(std::fabs(eq.responseDb(Prism::Mid, c.probe) - want) < 1e-12);
        CHECK(std::fabs(sineDb(eq, c.probe) - want) < 0.01);
    }
    Prism eq; // two bands on, a third set but off: the curve is the two
    eq.setFrequency(0, 500); eq.setGainDb(0, 4); eq.setOn(0, true);
    eq.setFrequency(1, 700); eq.setGainDb(1, -7); eq.setQ(1, 2); eq.setOn(1, true);
    eq.setFrequency(2, 600); eq.setGainDb(2, 12);
    const double want = Prism::bandDb(eq.band(0), 600, 48000) + Prism::bandDb(eq.band(1), 600, 48000);
    CHECK(std::fabs(eq.responseDb(Prism::Mid, 600) - want) < 1e-12);
    CHECK(std::fabs(sineDb(eq, 600) - want) < 0.01);
}

// REQ-prism-1: a setting made before anything is heard is where the first sample starts — no glide, no fade
TEST(Prism_a_render_starts_where_it_is_set)
{
    configure48();
    Prism eq;
    eq.setShape(0, Prism::LowCut);
    eq.setFrequency(0, 2000);
    eq.setOn(0, true);
    Biquad ref(Biquad::HighPass, 2000, 0.7071);
    for (int i = 0; i < 64; ++i)
    {
        const double x = i == 0 ? 1.0 : 0.0;
        Sample l = x, r = x;
        eq.process(l, r);
        CHECK(std::fabs(l - ref.out(x, 0)) < 1e-12);
    }
}

// REQ-prism-2, (P1): a band that hears the mid leaves the side alone, and the other way round; a stereo band is on both
TEST(Prism_a_band_hears_the_mid_or_the_side)
{
    configure48();
    for (int h = 0; h < 3; ++h)
    {
        Prism eq;
        eq.setFrequency(5, 1000);
        eq.setGainDb(5, 9);
        eq.setQ(5, 1);
        eq.setHears(5, (Prism::Hears)h);
        eq.setOn(5, true);
        const double mid = sineDb(eq, 1000, false), side = sineDb(eq, 1000, true);
        CHECK(std::fabs(mid - (h == Prism::Side ? 0.0 : 9.0)) < 0.01);
        CHECK(std::fabs(side - (h == Prism::Mid ? 0.0 : 9.0)) < 0.01);
        CHECK(std::fabs(eq.responseDb(Prism::Mid, 1000) - (h == Prism::Side ? 0.0 : 9.0)) < 1e-9);
        CHECK(std::fabs(eq.responseDb(Prism::Side, 1000) - (h == Prism::Mid ? 0.0 : 9.0)) < 1e-9);
    }
    // a left-only sound through a side-only low cut: its side is cut, its mid kept — the right channel is no longer silent
    Prism eq;
    eq.setShape(0, Prism::LowCut);
    eq.setFrequency(0, 4000);
    eq.setHears(0, Prism::Side);
    eq.setOn(0, true);
    double el = 0, er = 0;
    for (int i = 0; i < 24000; ++i)
    {
        Sample l = 0.5 * std::sin(2 * M_PI * 100.0 * i / 48000.0), r = 0.0;
        eq.process(l, r);
        if (i > 12000) { el += l * l; er += r * r; }
    }
    CHECK(std::fabs(10 * std::log10(el / er)) < 0.1); // 100 Hz, its side gone: all mid — the same in both
}

// REQ-prism-1, (P5): a band switched while it plays fades — one τ on, 1 − e⁻¹ of the way in — and never steps
TEST(Prism_a_band_fades_in_and_out)
{
    configure48();
    Prism eq;
    eq.setShape(2, Prism::HighCut);
    eq.setFrequency(2, 200);
    double prev = 0, jump = 0;
    auto run = [&](int frames, int from) {
        for (int i = 0; i < frames; ++i)
        {
            Sample l = 0.5 * std::sin(2 * M_PI * 3000.0 * (from + i) / 48000.0), r = l;
            eq.process(l, r);
            if (from + i > 0) jump = std::max(jump, std::fabs(l - prev));
            prev = l;
        }
    };
    run(480, 0);
    eq.setOn(2, true);
    run(480, 480); // 10 ms: one τ
    CHECK(std::fabs(eq.amount(2, Prism::Mid) - (1.0 - std::exp(-1.0))) < 1e-3);
    run(4800, 960);
    CHECK(eq.amount(2, Prism::Mid) > 0.9999);
    eq.setOn(2, false);
    run(9600, 5760);
    CHECK(eq.amount(2, Prism::Mid) == 0.0);
    CHECK(jump < 0.21); // a 3 kHz sine at 0.5 steps 0.196 a sample by itself
}

// REQ-prism-4, (P6)–(P10): FIR — the same curve with a linear phase: the impulse response is symmetric about the
// latency; with no band on it is that delay and nothing else; the curve is the IIR's within what the window allows
TEST(Prism_fir_is_the_curve_with_a_linear_phase)
{
    configure48();
    {
        Prism eq;
        eq.setMode(Prism::Fir);
        CHECK(eq.kernelSize() == 4096 && eq.blockSize() == 512 && eq.latency() == 2048 + 512);
        const auto h = impulse(eq, 6000);
        for (int i = 0; i < 6000; ++i) CHECK(std::fabs(h[(size_t)i] - (i == eq.latency() ? 1.0 : 0.0)) < 1e-12);
    }
    Prism eq;
    eq.setMode(Prism::Fir);
    eq.setFrequency(0, 1000); eq.setGainDb(0, 6); eq.setQ(0, 1); eq.setOn(0, true);
    eq.setShape(1, Prism::HighShelf); eq.setFrequency(1, 6000); eq.setGainDb(1, -8); eq.setOn(1, true);
    eq.setShape(2, Prism::LowCut); eq.setFrequency(2, 120); eq.setOn(2, true);
    const int L = eq.latency();
    const auto h = impulse(eq, 2 * L + 1024);
    double asym = 0;
    for (int k = 1; k < 2048; ++k) asym = std::max(asym, std::fabs(h[(size_t)(L + k)] - h[(size_t)(L - k)]));
    CHECK(asym < 1e-12); // linear phase: symmetric about its centre
    double worst = 0, worstLow = 0;
    for (double f : {200.0, 400.0, 700.0, 1000.0, 1500.0, 3000.0, 6000.0, 10000.0, 16000.0})
        worst = std::max(worst, std::fabs(dbAt(h, f) - eq.responseDb(Prism::Mid, f)));
    for (double f : {60.0, 90.0, 120.0}) worstLow = std::max(worstLow, std::fabs(dbAt(h, f) - eq.responseDb(Prism::Mid, f)));
    std::printf("    [prism] FIR against the curve: worst %.3f dB at 200 Hz and over, %.2f dB around the 120 Hz cut\n", worst, worstLow);
    CHECK(worst < 0.05);
    CHECK(worstLow < 0.5);
    // the same through a sine, at the bell
    CHECK(std::fabs(sineDb(eq, 1000) - eq.responseDb(Prism::Mid, 1000)) < 0.05);
}

// REQ-prism-2 and -4: FIR, mid and side — each path its own kernel when a band parts them
TEST(Prism_fir_hears_the_mid_or_the_side)
{
    configure48();
    Prism eq;
    eq.setMode(Prism::Fir);
    eq.setFrequency(0, 2000); eq.setGainDb(0, -12); eq.setQ(0, 1); eq.setHears(0, Prism::Side); eq.setOn(0, true);
    eq.setFrequency(1, 2000); eq.setGainDb(1, 5); eq.setQ(1, 1); eq.setHears(1, Prism::Mid); eq.setOn(1, true);
    CHECK(std::fabs(sineDb(eq, 2000, false) - 5.0) < 0.05);
    CHECK(std::fabs(sineDb(eq, 2000, true) + 12.0) < 0.05);
}

// REQ-prism-4, (P9): FIR — a band moved while it plays cross-fades over one block: no step, and two blocks later the
// new curve
TEST(Prism_fir_a_change_cross_fades)
{
    configure48();
    Prism eq;
    eq.setMode(Prism::Fir);
    eq.setFrequency(0, 1000); eq.setQ(0, 1); eq.setOn(0, true);
    double prev = 0, jump = 0;
    int n = 0;
    auto run = [&](int frames) {
        double e = 0;
        for (int i = 0; i < frames; ++i, ++n)
        {
            Sample l = 0.25 * std::sin(2 * M_PI * 1000.0 * n / 48000.0), r = l;
            eq.process(l, r);
            if (n > eq.latency() + 600) jump = std::max(jump, std::fabs(l - prev));
            prev = l;
            e += l * l;
        }
        return 10 * std::log10(e / frames / (0.25 * 0.25 / 2));
    };
    run(9600);
    eq.setGainDb(0, 12);
    run(eq.blockSize() * 2 + eq.kernelSize());
    CHECK(std::fabs(run(4800) - 12.0) < 0.05);
    CHECK(jump < 4.0 * 0.25 * 2 * M_PI * 1000.0 / 48000.0 * 1.05); // never more than the +12 dB sine's own slope
}

// REQ-prism-6, (P12): the analyser — a sine reads its level at its frequency, and little elsewhere
TEST(Prism_spectrum_reads_what_comes_out)
{
    configure48();
    Prism eq;
    eq.setFrequency(0, 1000); eq.setGainDb(0, 6); eq.setQ(0, 1); eq.setOn(0, true);
    for (int i = 0; i < 48000; ++i)
    {
        Sample l = 0.25 * std::sin(2 * M_PI * 1000.0 * i / 48000.0), r = l; // −12 dB, lifted 6 by the band
        eq.process(l, r);
    }
    const int points = 128;
    std::vector<float> db((size_t)points);
    eq.spectrum(db.data(), points);
    int peak = 0;
    for (int i = 0; i < points; ++i)
        if (db[(size_t)i] > db[(size_t)peak]) peak = i;
    CHECK(std::fabs(std::log2(Prism::spectrumHz(peak, points) / 1000.0)) < 0.06);
    CHECK(std::fabs(db[(size_t)peak] + 6.0) < 1.0);
    for (int i = 0; i < points; ++i)
        if (std::fabs(std::log2(Prism::spectrumHz(i, points) / 1000.0)) > 1.0) CHECK(db[(size_t)i] < -60.0);
    CHECK(std::fabs(Prism::spectrumHz(0, points) - 20.0) < 1e-9 && std::fabs(Prism::spectrumHz(points - 1, points) - 20000.0) < 1e-6);
}

// REQ-prism-7: the device — 2 + 24 × 6 parameters, the latency its mode's, the same samples however a host cuts time (in
// both modes), one channel all mid, and nothing allocated once it plays
TEST(Prism_as_a_device)
{
    configure48();
    const DeviceType *t = DeviceRegistry::find("prism");
    CHECK(t != nullptr && t->kind == DeviceKind::Effect && (int)t->params.size() == 2 + Prism::kBands * 6);
    CHECK(t->paramIndex("band7.gain") == 2 + 6 * 6 + 3 && t->paramIndex("band24.hears") == (int)t->params.size() - 1);
    for (int mode = 0; mode < 2; ++mode)
    {
        auto run = [&](int block) {
            auto d = DeviceRegistry::create("prism");
            d->setParam("mode", mode);
            d->setParam("band1.on", 1); d->setParam("band1.freq", 300); d->setParam("band1.gain", 8); d->setParam("band1.hears", 1);
            d->setParam("band2.on", 1); d->setParam("band2.shape", 3); d->setParam("band2.freq", 500); d->setParam("band2.hears", 2);
            std::vector<Sample> L(19200), R(19200);
            for (int i = 0; i < 19200; ++i) { L[(size_t)i] = 0.4 * std::sin(i * 0.05); R[(size_t)i] = 0.3 * std::sin(i * 0.013 + 2); }
            int at = 0, step = 0;
            while (at < 19200)
            {
                const int n = std::min(block > 0 ? block : 1 + (step * 53) % 257, 19200 - at);
                Sample *io[2] = {L.data() + at, R.data() + at};
                d->process(io, 2, n);
                at += n;
                ++step;
            }
            CHECK(d->latency() == (mode == 1 ? 2560 : 0));
            return std::make_pair(L, R);
        };
        const auto a = run(128), b = run(0), c = run(1);
        for (size_t i = 0; i < 19200; ++i) CHECK(a.first[i] == b.first[i] && a.first[i] == c.first[i] && a.second[i] == c.second[i]);
    }
    // one channel: all mid — a mid band works on it, a side band does nothing
    auto d = DeviceRegistry::create("prism");
    d->setParam("band1.on", 1); d->setParam("band1.gain", 6); d->setParam("band1.q", 1); d->setParam("band1.hears", 1);
    d->setParam("band2.on", 1); d->setParam("band2.gain", -20); d->setParam("band2.q", 1); d->setParam("band2.hears", 2);
    std::vector<Sample> M(48000);
    for (int i = 0; i < 48000; ++i) M[(size_t)i] = 0.25 * std::sin(2 * M_PI * 1000.0 * i / 48000.0);
    Sample *one[1] = {M.data()};
    d->process(one, 1, 48000);
    double e = 0;
    for (int i = 24000; i < 48000; ++i) e += M[(size_t)i] * M[(size_t)i];
    CHECK(std::fabs(10 * std::log10(e / 24000 / (0.25 * 0.25 / 2)) - 6.0) < 0.01);
    // its tap outlives it: a host that still holds it reads the last sound, not freed memory
    std::shared_ptr<const SpectrumTap> tap = d->spectrumTap();
    CHECK(tap != nullptr && DeviceRegistry::create("pulsar")->spectrumTap() == nullptr);
    d.reset();
    std::vector<float> db(64);
    tap->read(db.data(), 64);
    int peak = 0;
    for (int i = 0; i < 64; ++i)
        if (db[(size_t)i] > db[(size_t)peak]) peak = i;
    CHECK(std::fabs(std::log2(SpectrumTap::hz(peak, 64) / 1000.0)) < 0.12 && std::fabs(db[(size_t)peak] + 6.0) < 1.0);
    // nothing allocated while it plays, in either mode, a band moving all the while
    for (int mode = 0; mode < 2; ++mode)
    {
        auto p = DeviceRegistry::create("prism");
        p->setParam("mode", mode);
        p->setParam("band3.on", 1);
        std::vector<Sample> L(128, 0.1), R(128, -0.05);
        Sample *io[2] = {L.data(), R.data()};
        p->process(io, 2, 128);
        gAllocs = 0;
        gCounting = true;
        for (int k = 0; k < 100; ++k)
        {
            p->setParam("band3.gain", -12.0 + 0.2 * k);
            p->setParam("band4.on", k % 2);
            p->process(io, 2, 128);
        }
        gCounting = false;
        CHECK(gAllocs.load() == 0);
    }
}
