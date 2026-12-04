/*
 *  Arstro DSP — D3: Device and DeviceRegistry (REQ-device-1…4, -14). The checks over every OFFERED device moved
 *  2026-12-04 with the instruments: the arstro umbrella's apps/solaris/instrument/tests/catalogTests.cpp.
 *
 *  Two kinds of test. The registry's own invariants (names unique, defaults in range, every
 *  write clamped) and a ROBUSTNESS SWEEP: every parameter of every device driven to its minimum
 *  and its maximum while it renders, asserting every sample stays finite — the test that catches
 *  the corner of a range nobody listened to. Then the adapters, each judged on rendered audio: a
 *  parameter written by NAME must do what the module's own setter does.
 *  The registry offers Pulsar and Drum Factory only (REQ-device-14, 2026-12-03); the effects are Pulsar's parts,
 *  tested through it (pulsarTests.cpp) and as modules (fxTests.cpp). */
#include "MiniTest.h"
#include "../src/synth_dsp.h"
#include <atomic>
#include <cmath>
#include <set>
#include <vector>

using namespace arstro;

extern std::atomic<long> gAllocs;     // the counting allocator in instrumentTests.cpp
extern std::atomic<bool> gCounting;

namespace
{
    void configure()
    {
        AudioConfig::instance().setSampleRate(48000);
        AudioConfig::instance().setBufferSize(128);
        AudioConfig::instance().setChannelCount(2);
    }

    struct Stereo
    {
        std::vector<Sample> L, R;
        Stereo(int n) : L(n, 0.0), R(n, 0.0) {}
    };

    // Render `frames` through a device: an instrument from silence (a note held), an effect over
    // a 220 Hz sine at amplitude `amp`. Returns whether every sample was finite.
    bool renderFinite(Device &d, int frames, double amp = 0.5)
    {
        Stereo s(128);
        bool finite = true;
        for (int pos = 0; pos < frames; pos += 128)
        {
            for (int i = 0; i < 128; ++i)
            {
                const double x = d.isInstrument() ? 0.0 : amp * std::sin(2 * M_PI * 220.0 * (pos + i) / 48000.0);
                s.L[i] = s.R[i] = x;
            }
            Sample *io[2] = {s.L.data(), s.R.data()};
            d.process(io, 2, 128);
            for (int i = 0; i < 128; ++i) finite = finite && std::isfinite(s.L[i]) && std::isfinite(s.R[i]);
        }
        return finite;
    }

}

TEST(ParamSpec_normalised_and_text_faces_round_trip)
{
    // REQ-device-7: one mapping, so a VST3 plugin, a host and a panel agree to the last digit
    for (const auto &t : DeviceRegistry::types())
        for (const auto &p : t.params)
        {
            const int steps = paramSteps(p);
            if (p.isChoice() || p.integer)
            {
                // discrete: every step exact both ways, each owning an equal slice of 0…1
                CHECK(steps == (p.isChoice() ? (int)p.choices.size() - 1 : (int)std::lround(p.max - p.min)));
                for (int k = 0; k <= steps; ++k)
                {
                    const double v = (p.isChoice() ? 0.0 : p.min) + k;
                    const double n = normalizedFromValue(p, v);
                    CHECK(steps == 0 || n == (double)k / steps);
                    CHECK(valueFromNormalized(p, n) == v);
                    if (steps > 0) CHECK(valueFromNormalized(p, (k + 0.999) / (steps + 1)) == v); // its whole slice
                }
            }
            else
            {
                CHECK(steps == 0);
                CHECK(normalizedFromValue(p, p.min) == 0.0 && normalizedFromValue(p, p.max) == 1.0);
                CHECK(valueFromNormalized(p, 0.0) == p.min && std::fabs(valueFromNormalized(p, 1.0) - p.max) <= 1e-12 * std::fabs(p.max));
                for (double n : {0.1, 0.25, 0.5, 0.77, 0.9})
                {
                    const double v = valueFromNormalized(p, n);
                    CHECK(std::fabs(normalizedFromValue(p, v) - n) < 1e-12);
                }
                if (p.logScale && p.min > 0.0)
                {
                    // equal ratios, equal travel: the geometric mean sits at the middle
                    CHECK(std::fabs(valueFromNormalized(p, 0.5) - std::sqrt(p.min * p.max)) < 1e-9 * p.max);
                }
            }
            // the default round-trips through both faces exactly
            double back = -1.0;
            CHECK(paramFromText(p, paramToText(p, p.def), back) && back == p.def);
            // out of range and nonsense: clamped, or refused with nothing written
            CHECK(normalizedFromValue(p, 1e300) == 1.0 && normalizedFromValue(p, -1e300) == 0.0);
            double untouched = 42.0;
            CHECK(!paramFromText(p, "loud", untouched) && untouched == 42.0);
        }
    // the text is the suite's canonical number (Solaris's .slp): at least one decimal, shortest
    ParamSpec cut;
    cut.min = 20.0;
    cut.max = 20000.0;
    cut.def = 900.0;
    CHECK(paramToText(cut, 900.0) == "900.0" && paramToText(cut, 1234.5678) == "1234.5678");
    const double third = 20000.0 / 3.0;                     // no short text: the shortest that reads back
    double t3 = 0.0;
    CHECK(paramFromText(cut, paramToText(cut, third), t3) && t3 == third && paramToText(cut, third) == "6666.666666666667");
    ParamSpec wave;
    wave.choices = {"sine", "saw", "square"};
    double w = -1.0;
    CHECK(paramToText(wave, 1.0) == "saw" && paramFromText(wave, "square", w) && w == 2.0 && paramFromText(wave, "1", w) && w == 1.0);
}


TEST(Compressor_sidechain_ducks_on_the_key_not_the_input)
{
    configure();
    // REQ-fx-sidechain-1: keyed, the detector follows the key; the gain is (C3) of the KEY's level
    auto run = [](bool sidechain, bool withKey) {
        Compressor c;
        c.setThresholdDb(-30.0);
        c.setRatio(4.0);
        c.setAttackMs(1.0);
        c.setReleaseMs(50.0);
        c.setSidechain(sidechain);
        std::vector<Sample> L(9600), R(9600), kL(9600, 1.0), kR(9600, 1.0); // a 0 dBFS key, steady
        for (size_t n = 0; n < L.size(); ++n) L[n] = R[n] = 0.01 * std::sin(2 * M_PI * 55 * n / 48000.0); // −40 dBFS: below threshold
        const Sample *key[2] = {kL.data(), kR.data()};
        for (size_t pos = 0; pos < L.size(); pos += 128)
        {
            const Sample *k[2] = {key[0] + pos, key[1] + pos};
            c.setKey(withKey ? k : nullptr, 2);
            c.processBlock(L.data() + pos, 128, 0);
            c.processBlock(R.data() + pos, 128, 1);
        }
        // the gain at the end: output / input on the last cycle's peak region
        double out = 0, in = 0;
        for (size_t n = 8640; n < 9600; ++n) { out += L[n] * L[n]; const double x = 0.01 * std::sin(2 * M_PI * 55 * n / 48000.0); in += x * x; }
        return 20.0 * std::log10(std::sqrt(out / in));
    };
    // keyed by a 0 dBFS key: (0 − (−30)) · (1 − 1/4) = 22.5 dB of reduction, though the input is quiet
    CHECK(std::fabs(run(true, true) - (-22.5)) < 0.05);
    // keyed with no key: a silent key, no reduction
    CHECK(std::fabs(run(true, false)) < 1e-9);
    // not keyed: the quiet input is under threshold — untouched, whatever key is handed in
    CHECK(std::fabs(run(false, true)) < 1e-9);
}
