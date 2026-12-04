// TruePosition: a sound placed in a room (REQ-trueposition-1…6) — src/space/README.md ## Math, (T1)–(T10).
#include "MiniTest.h"
#include "../src/synth_dsp.h"
#include "../src/space/TruePosition.h"
#include <atomic>
#include <cstdio>
#include <cmath>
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
    double dist(double ax, double ay, double az, double bx, double by, double bz)
    {
        return std::sqrt((ax - bx) * (ax - bx) + (ay - by) * (ay - by) + (az - bz) * (az - bz));
    }
    /** An impulse through it: `frames` of each ear. */
    void impulse(TruePosition &tp, int frames, std::vector<double> &l, std::vector<double> &r)
    {
        l.assign((size_t)frames, 0.0);
        r.assign((size_t)frames, 0.0);
        for (int i = 0; i < frames; ++i)
        {
            Sample a, b;
            tp.process(i == 0 ? 1.0 : 0.0, a, b);
            l[(size_t)i] = a;
            r[(size_t)i] = b;
        }
    }
    double sum(const std::vector<double> &v, size_t from = 0, size_t to = (size_t)-1)
    {
        double s = 0;
        for (size_t i = from; i < v.size() && i < to; ++i) s += v[i];
        return s;
    }
    size_t firstAbove(const std::vector<double> &v, double t)
    {
        for (size_t i = 0; i < v.size(); ++i)
            if (std::fabs(v[i]) > t) return i;
        return v.size();
    }
}

// (T1)–(T4): the listener at the centre, ears ±10 cm on x, the source at (p + 1)·L/2, six images, each path's length,
// delay and 1/r gain — to the last digit
TEST(TruePosition_geometry_is_the_rooms)
{
    configure48();
    TruePosition tp;
    const double Lx = 6, Ly = 3, Lz = 8;
    tp.setRoomSize(0, Lx);
    tp.setRoomSize(1, Ly);
    tp.setRoomSize(2, Lz);
    tp.setSourcePosition(0, -0.5);
    tp.setSourcePosition(1, 0.2);
    tp.setSourcePosition(2, 0.9);
    const double S[3] = {0.25 * Lx, 0.6 * Ly, 0.95 * Lz};
    const double E[2][3] = {{0.5 * Lx - 0.1, 0.5 * Ly, 0.5 * Lz}, {0.5 * Lx + 0.1, 0.5 * Ly, 0.5 * Lz}};
    const double L[3] = {Lx, Ly, Lz};
    for (int k = 0; k < TruePosition::kTaps; ++k)
    {
        double s[3] = {S[0], S[1], S[2]};
        if (k > 0)
        {
            const int a = (k - 1) / 2;
            s[a] = (k - 1) % 2 == 0 ? -S[a] : 2 * L[a] - S[a];
        }
        for (int e = 0; e < 2; ++e)
        {
            const double d = dist(s[0], s[1], s[2], E[e][0], E[e][1], E[e][2]);
            const auto &p = tp.target(k);
            CHECK(std::fabs(p.distance[e] - d) < 1e-12);
            CHECK(std::fabs(p.delay[e] - d / 343.0 * 48000.0) < 1e-9);
            CHECK(std::fabs(p.gain[e] - 1.0 / d) < 1e-12);
        }
    }
    // the reverb's size (T8): the longest reflection and the spread, in ms, clamped to the reverb's 10 … 300
    double lo = 1e9, hi = 0;
    for (int k = 1; k < TruePosition::kTaps; ++k)
        for (int e = 0; e < 2; ++e) { lo = std::min(lo, tp.target(k).delay[e]); hi = std::max(hi, tp.target(k).delay[e]); }
    CHECK(std::fabs(tp.reverbSizeMs() - std::clamp((2 * hi - lo) / 48.0, 10.0, 300.0)) < 1e-9);
}

// (T5): the head shadow — 1 where the ear faces (left 150°, right 30°), ρmin behind it, linear between; the right ear's
// is the left's mirrored (the original wrote the right ear's angle over with a constant: fixed, README says)
TEST(TruePosition_head_shadow_faces_each_ear_its_way)
{
    CHECK(std::fabs(TruePosition::shadowRatio(150, 0) - 1.0) < 1e-12);
    CHECK(std::fabs(TruePosition::shadowRatio(330, 0) - 0.5) < 1e-12);
    CHECK(std::fabs(TruePosition::shadowRatio(60, 0) - 0.75) < 1e-12);  // 90° from facing: half way
    CHECK(std::fabs(TruePosition::shadowRatio(30, 1) - 1.0) < 1e-12);
    CHECK(std::fabs(TruePosition::shadowRatio(210, 1) - 0.5) < 1e-12);
    for (double a = 0; a < 360; a += 7.5) CHECK(std::fabs(TruePosition::shadowRatio(a, 1) - TruePosition::shadowRatio(std::fmod(540 - a, 360), 0)) < 1e-12);
}

// (T5)–(T7) and (T9), measured: the direct path alone (wet and reverb off) is an impulse at the path's delay whose sum —
// its DC gain — is ½(ρ + 2(1 − ρ))·g, the shadow's low-pass passing DC whole
TEST(TruePosition_direct_path_arrives_when_and_as_loud_as_the_geometry_says)
{
    configure48();
    TruePosition tp;
    tp.setWet(0);
    tp.setReverb(0);
    tp.setRoomSize(0, 10);
    tp.setRoomSize(1, 10);
    tp.setRoomSize(2, 10);
    tp.setSourcePosition(0, -0.8); // far to the left: the left ear first and louder
    tp.setSourcePosition(1, 0.0);
    tp.setSourcePosition(2, 0.0);
    std::vector<double> l, r;
    impulse(tp, 9600, l, r);
    const auto &p = tp.target(0);
    for (int e = 0; e < 2; ++e)
    {
        const auto &y = e == 0 ? l : r;
        const double want = 0.5 * (p.shadow[e] + 2.0 * (1.0 - p.shadow[e])) * p.gain[e];
        CHECK(std::fabs(sum(y) - want) < 1e-6 * want + 1e-9);
        CHECK(firstAbove(y, 1e-9) == (size_t)std::floor(p.delay[e]));          // (DL2): it starts the sample of ⌊D⌋
    }
    CHECK(p.delay[0] < p.delay[1] && p.gain[0] > p.gain[1]);                  // the near ear: sooner, louder
    CHECK(std::fabs((p.delay[1] - p.delay[0]) - (p.distance[1] - p.distance[0]) / 343.0 * 48000.0) < 1e-9);
    // keep gain (T6): the louder ear's direct path at unity — its DC gain the shadow's ½(2 − ρ) alone
    tp.setKeepGain(true);
    tp.reset();
    impulse(tp, 9600, l, r);
    CHECK(std::fabs(tp.keepGainFactor() - 1.0 / p.gain[0]) < 1e-12);
    CHECK(std::fabs(sum(l) - 0.5 * (2.0 - p.shadow[0])) < 1e-6);
}

// (T3), (T7): the reflections alone come at the images' delays, after the direct path, and none sooner than the nearest
TEST(TruePosition_reflections_come_from_the_walls)
{
    configure48();
    TruePosition tp;
    tp.setDry(0);
    tp.setReverb(0);
    tp.setLowCut(20);
    tp.setHighCut(20000);
    tp.setRoomSize(0, 12);
    tp.setRoomSize(1, 4);
    tp.setRoomSize(2, 9);
    std::vector<double> l, r;
    impulse(tp, 24000, l, r);
    double first = 1e9;
    for (int k = 1; k < TruePosition::kTaps; ++k) first = std::min(first, tp.target(k).delay[0]);
    const size_t at = firstAbove(l, 1e-7);
    CHECK(at + 2 >= (size_t)std::floor(first) && at <= (size_t)std::floor(first) + 1); // the cuts' biquads ring from there
    CHECK(first > tp.target(0).delay[0]);
    double e = 0;
    for (double x : l) e += x * x;
    CHECK(e > 1e-6);
}

// (T10): a moved source glides — its delay closes on the new one by 1 − e^(−t/τ), τ = 20 ms — so a move bends the pitch,
// never clicks
TEST(TruePosition_a_move_glides)
{
    configure48();
    TruePosition tp;
    tp.setWet(0);
    tp.setReverb(0);
    tp.setRoomSize(0, 20);
    tp.setRoomSize(1, 20);
    tp.setRoomSize(2, 20);
    Sample a0, b0;
    tp.process(0.0, a0, b0);                        // heard once: from here a move glides (before, it is set)
    const double from = tp.current(0).delay[0];
    tp.setSourcePosition(0, -1.0);
    const double to = tp.target(0).delay[0];
    CHECK(std::fabs(to - from) > 100.0);
    double prev = 0, jump = 0;
    for (int i = 0; i < 960; ++i) // 20 ms of a 440 Hz sine
    {
        Sample a, b;
        tp.process(0.3 * std::sin(2 * M_PI * 440.0 * i / 48000.0), a, b);
        if (i > 0) jump = std::max(jump, std::fabs(a - prev));
        prev = a;
    }
    const double left = (tp.current(0).delay[0] - to) / (from - to);
    CHECK(std::fabs(left - std::exp(-1.0)) < 1e-3); // one τ later: e^(−1) of the way still to go
    CHECK(jump < 0.05);                             // no step: a sine's own slope at this level is 0.017
}

// REQ-trueposition-6: the device — its parameters, its channels averaged into the source, the same samples however a
// host cuts time, and nothing allocated once warm
TEST(TruePosition_as_a_device)
{
    configure48();
    const DeviceType *t = DeviceRegistry::find("trueposition");
    CHECK(t != nullptr && t->kind == DeviceKind::Effect && t->params.size() == 13);
    auto run = [&](int block) {
        auto d = DeviceRegistry::create("trueposition");
        d->setParam("source.x", -0.9); // hard left, level with the ears: the direct path alone, so the ears differ by it
        d->setParam("source.z", 0.0);
        d->setParam("source.y", 0.0);
        d->setParam("mix.wet", 0.0);
        d->setParam("reverb.mix", 0.0);
        std::vector<Sample> L(19200), R(19200);
        // 4 kHz: over the head shadow's 500 Hz, where the far ear is the duller and the quieter (T5)
        for (int i = 0; i < 19200; ++i) { L[(size_t)i] = 0.4 * std::sin(2 * M_PI * 4000.0 * i / 48000.0); R[(size_t)i] = L[(size_t)i]; }
        int at = 0, step = 0;
        while (at < 19200)
        {
            const int n = std::min(block > 0 ? block : 1 + (step * 53) % 257, 19200 - at);
            Sample *io[2] = {L.data() + at, R.data() + at};
            if (at >= 9600 && at - n < 9600) d->setParam("source.x", 0.7);
            d->process(io, 2, n);
            at += n;
            ++step;
        }
        return std::make_pair(L, R);
    };
    const auto a = run(128), b = run(0), c = run(1);
    // a move made between blocks lands at a block's edge: compare the first half exactly, and every half's level
    for (size_t i = 0; i < 9600; ++i) CHECK(a.first[i] == b.first[i] && a.first[i] == c.first[i] && a.second[i] == c.second[i]);
    double el = 0, er = 0;
    for (size_t i = 4800; i < 9600; ++i) { el += a.first[i] * a.first[i]; er += a.second[i] * a.second[i]; }
    CHECK(el > 1.5 * er); // the source on the left: the left ear louder
    // nothing allocated while it plays
    auto d = DeviceRegistry::create("trueposition");
    std::vector<Sample> L(128, 0.1), R(128, 0.1);
    Sample *io[2] = {L.data(), R.data()};
    d->process(io, 2, 128);
    gAllocs = 0;
    gCounting = true;
    for (int k = 0; k < 50; ++k) d->process(io, 2, 128);
    d->setParam("source.y", -0.3);
    for (int k = 0; k < 50; ++k) d->process(io, 2, 128);
    gCounting = false;
    CHECK(gAllocs.load() == 0);
}
