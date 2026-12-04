/*
 *  Arstro DSP — D3: Device and DeviceRegistry (REQ-device-1…4, -14).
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

TEST(DeviceRegistry_offers_pulsar_drum_factory_and_true_position)
{
    configure();
    // REQ-device-14: the user's word (2026-12-03) — every other instrument and effect removed, Pulsar's parts kept inside it
    std::vector<std::string> names;
    for (const auto &t : DeviceRegistry::types()) names.push_back(t.name);
    // AMENDED (REQ-trueposition-6, 2026-12-04): and True Position, the one effect
    CHECK((names == std::vector<std::string>{"pulsar", "drumfactory", "trueposition", "prism"}));
    for (const auto &t : DeviceRegistry::types()) CHECK(t.kind == (t.name == "trueposition" || t.name == "prism" ? DeviceKind::Effect : DeviceKind::Instrument));
    for (const char *gone : {"synth", "drums", "piano", "808", "sampler", "analog", "wavetable", "eq", "reverb", "compressor", "limiter", "filter"})
    {
        CHECK(DeviceRegistry::find(gone) == nullptr);
        CHECK(DeviceRegistry::create(gone) == nullptr);
    }
    for (const auto &t : DeviceRegistry::types())
    {
        CHECK(!t.label.empty() && !t.summary.empty() && !t.params.empty());
        std::set<std::string> pn;
        for (const auto &p : t.params)
        {
            pn.insert(p.name);
            CHECK(p.min <= p.def && p.def <= p.max);
            CHECK(!p.label.empty());
            if (p.isChoice()) CHECK(p.max == (double)p.choices.size() - 1);
        }
        CHECK(pn.size() == t.params.size()); // no two parameters share a name
        CHECK(t.paramIndex("no.such") == -1);
        CHECK(t.noteNames.empty() && t.notePrefixes.empty()); // no kit is offered: a key is a pitch
    }
}

TEST(DeviceRegistry_titles_every_instruments_parameter_groups)
{
    // REQ-device-10: a group is the prefix before a parameter's dot ("" for none); every group an instrument
    // has is titled, so a panel can draw it as a section named for a person
    for (const auto &t : DeviceRegistry::types())
    {
        if (t.kind != DeviceKind::Instrument) continue;
        for (const auto &p : t.params)
        {
            const auto dot = p.name.find('.');
            const std::string g = dot == std::string::npos ? std::string() : p.name.substr(0, dot);
            bool titled = false;
            for (const auto &gl : t.groupLabels) titled |= gl.first == g && !gl.second.empty();
            CHECK(titled);
        }
    }
}


TEST(Device_writes_are_clamped_rounded_and_named)
{
    configure();
    auto d = DeviceRegistry::create("pulsar");
    const int cutoff = d->type().paramIndex("filter.cutoff");
    const int wave = d->type().paramIndex("osc1.wave");
    const int oct = d->type().paramIndex("osc1.octave");
    CHECK(cutoff >= 0 && wave >= 0 && oct >= 0);
    const ParamSpec &cs = d->type().params[(size_t)cutoff], &ws = d->type().params[(size_t)wave];
    CHECK(d->param(cutoff) == cs.def);                  // the instrument's own default
    CHECK(d->setParam(cutoff, 1e9));
    CHECK(d->param(cutoff) == cs.max);                  // clamped to the spec
    CHECK(d->setParam("filter.cutoff", std::nan("")));
    CHECK(d->param(cutoff) == cs.def);                  // non-finite → the default
    CHECK(d->setParam(wave, ws.max - 0.4));
    CHECK(d->param(wave) == ws.max);                    // a choice rounds to an index
    CHECK(d->setParam(wave, -4));
    CHECK(d->param(wave) == 0.0);
    CHECK(d->setParam(oct, 1.4));
    CHECK(d->param(oct) == 1.0);                        // an integer rounds
    CHECK(!d->setParam("osc1.wav", 1.0));               // an unknown name changes nothing
    CHECK(!d->setParam(999999, 1.0));
    CHECK(d->param(999999) == 0.0);
    CHECK(d->paramCount() == (int)d->type().params.size());
    CHECK(d->isInstrument());
}

TEST(Device_every_parameter_at_both_ends_renders_finite)
{
    configure();
    for (const auto &t : DeviceRegistry::types())
    {
        for (int i = 0; i < (int)t.params.size(); ++i)
            for (double v : {t.params[i].min, t.params[i].max})
            {
                auto d = DeviceRegistry::create(t.name);
                d->setParam(i, v);
                d->noteOn(36, 127);
                d->noteOn(60, 127);
                const bool ok = renderFinite(*d, 4800);
                if (!ok) printf("    non-finite: %s.%s = %g\n", t.name.c_str(), t.params[i].name.c_str(), v);
                CHECK(ok);
            }
    }
}

TEST(Device_instruments_sound_and_stop)
{
    configure();
    for (const char *name : {"pulsar", "drumfactory"})
    {
        auto d = DeviceRegistry::create(name);
        d->noteOn(36, 120);
        CHECK(d->activeVoices() > 0);
        Stereo s(48000);
        Sample *io[2] = {s.L.data(), s.R.data()};
        d->process(io, 2, 24000);
        double peak = 0;
        for (int i = 0; i < 24000; ++i) peak = std::max(peak, (double)std::fabs(s.L[i]));
        CHECK(peak > 0.05);
        d->noteOff(36);
        d->allNotesOff();
        Sample *rest[2] = {s.L.data() + 24000, s.R.data() + 24000};
        for (int k = 0; k < 40 && d->activeVoices(); ++k) d->process(rest, 2, 24000);
        CHECK(d->activeVoices() == 0);
        d->noteOn(38, 100);
        d->reset();
        CHECK(d->activeVoices() == 0);
    }
}

TEST(Device_process_does_not_allocate_once_warm)
{
    configure();
    // Solaris runs every device on its audio thread, which must not allocate (R-PLAY-2): after one
    // warm block (the engine warms every device at build), process() and notes allocate nothing.
    for (const auto &t : DeviceRegistry::types())
    {
        auto d = DeviceRegistry::create(t.name);
        std::vector<Sample> L(128, 0.0), R(128, 0.0);
        Sample *io[2] = {L.data(), R.data()};
        d->process(io, 2, 128);
        gAllocs = 0;
        gCounting = true;
        d->noteOn(36, 120);
        d->noteOn(60, 100);
        for (int k = 0; k < 8; ++k)
        {
            for (int i = 0; i < 128; ++i) L[i] = R[i] = 0.3 * std::sin(0.05 * (k * 128 + i));
            d->process(io, 2, 128);
        }
        d->noteOff(60);
        gCounting = false;
        if (gAllocs.load() != 0) printf("    %s allocated %ld times on the audio path\n", t.name.c_str(), gAllocs.load());
        CHECK(gAllocs.load() == 0);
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


TEST(Device_reports_its_latency)
{
    configure();
    // REQ-device-8: a device says how many samples its output lags its input — Pulsar its voice's half-band decimator
    // (REQ-analog-1), Drum Factory none — so a host can compensate every other path
    CHECK(DeviceRegistry::create("pulsar")->latency() == AnalogSynth::kLatency);
    CHECK(DeviceRegistry::create("drumfactory")->latency() == 0);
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
