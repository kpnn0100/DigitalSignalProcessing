// AnalogSynth: a virtual-analog polysynth (REQ-analog-1…5) — src/instrument/README.md ## AnalogSynth (A1)–(A22).
#include "MiniTest.h"
#include "../src/synth_dsp.h"
#include <atomic>
#include <cmath>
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
    /** One oscillator, the filter open, no drift, phases from zero, an organ's envelope: the plainest voice. */
    AnalogSynth::Params plain(AnalogSynth::Wave w)
    {
        AnalogSynth::Params p;
        p.osc1.wave = w;
        p.osc1.level = 1.0;
        p.phase = AnalogSynth::Reset;
        p.drift = 0.0;
        p.velocity = 0.0;
        p.volumeDb = 0.0;
        p.ampEnv = {0.0, 0.0, 1.0, 5.0};
        p.filterMode = AnalogSynth::Off;
        return p;
    }
    struct Stereo { std::vector<Sample> l, r; };
    Stereo render(AnalogSynth &s, int frames, int block = 128)
    {
        Stereo y{std::vector<Sample>((size_t)frames, 0.0), std::vector<Sample>((size_t)frames, 0.0)};
        for (int at = 0; at < frames; at += block)
        {
            const int n = std::min(block, frames - at);
            Sample *o[2] = {y.l.data() + at, y.r.data() + at};
            s.render(o, 2, n);
        }
        return y;
    }
    /** The amplitude of `hz` over [from, from + n), Hann-windowed (leakage 31 dB an octave down the skirts). */
    double amp(const std::vector<Sample> &y, int from, int n, double hz)
    {
        double re = 0, im = 0;
        for (int i = 0; i < n; ++i)
        {
            const double w = 0.5 - 0.5 * std::cos(kTau * i / n), a = kTau * hz * (from + i) / 48000.0;
            re += w * y[(size_t)(from + i)] * std::cos(a);
            im += w * y[(size_t)(from + i)] * std::sin(a);
        }
        return 4.0 * std::hypot(re, im) / n;
    }
    double rms(const std::vector<Sample> &y, int from, int n)
    {
        double e = 0;
        for (int i = 0; i < n; ++i) e += y[(size_t)(from + i)] * y[(size_t)(from + i)];
        return std::sqrt(e / n);
    }
    double db(double x) { return 20.0 * std::log10(std::max(1e-12, x)); }
    double hz(double note) { return 440.0 * std::exp2((note - 69.0) / 12.0); }
}

// REQ-analog-1 (A1)–(A5): a 3 kHz saw's harmonics above half the rate must not come back as tones under 18 kHz.
TEST(Analog_saw_does_not_alias)
{
    configure48();
    for (int w : {AnalogSynth::Saw, AnalogSynth::Pulse, AnalogSynth::Triangle})
    {
        AnalogSynth s;
        s.setParams(plain((AnalogSynth::Wave)w));
        s.noteOn(102, 127); // 2959.96 Hz
        const Stereo y = render(s, 48000);
        const double f0 = hz(102), fund = amp(y.l, 4096, 32768, f0);
        double worst = 0;
        for (int k = 9; k < 60; ++k) // harmonics past 24 kHz: where each would land at 48 kHz and at 96 kHz
        {
            for (double rate : {48000.0, 96000.0})
            {
                double a = std::fmod(k * f0, rate);
                if (a > rate / 2) a = rate - a;
                if (a > 24000) a = 48000 - a;
                bool onHarmonic = false;
                for (int h = 1; h * f0 < 24000; ++h) onHarmonic |= std::abs(a - h * f0) < 40;
                if (a < 60 || a > 18000 || onHarmonic) continue;
                worst = std::max(worst, amp(y.l, 4096, 32768, a));
            }
        }
        std::printf("    wave %d: the strongest alias under 18 kHz is %.1f dB under the fundamental\n", w, db(fund) - db(worst));
        CHECK(db(fund) - db(worst) > 70.0);
        // and the harmonics that belong are there: a saw's fall as 1/k, a square's odd ones, a triangle's as 1/k²
        if (w == AnalogSynth::Saw) CHECK_NEAR(db(amp(y.l, 4096, 32768, 2 * f0)) - db(fund), -6.02, 0.4);
    }
}

// REQ-analog-2 (A6)–(A8): Szabo's numbers, exactly; the voices where they say; one voice's power however many play.
TEST(Analog_unison_is_the_jp8000s)
{
    configure48();
    const double seven[7] = {-0.11002313, -0.06288439, -0.01952356, 0.0, 0.01991221, 0.06216538, 0.10745242};
    for (int k = 0; k < 7; ++k) CHECK_NEAR(AnalogSynth::unisonOffset(k, 7), seven[k], 1e-12);
    CHECK_NEAR(AnalogSynth::unisonOffset(0, 1), 0.0, 1e-12);
    CHECK_NEAR(AnalogSynth::unisonOffset(1, 3), 0.0, 1e-12);       // an odd count keeps a centre
    CHECK_NEAR(AnalogSynth::unisonOffset(0, 3), -0.11, 1e-9);
    CHECK_NEAR(AnalogSynth::detuneCurve(0.0), 0.0030115596, 1e-9);
    CHECK_NEAR(AnalogSynth::detuneCurve(1.0), 1.0, 0.01);
    for (double x = 0.05; x <= 1.0; x += 0.05) CHECK(AnalogSynth::detuneCurve(x) > AnalogSynth::detuneCurve(x - 0.05));
    CHECK_NEAR(AnalogSynth::centreGain(0.0), 0.99785, 1e-9);
    CHECK_NEAR(AnalogSynth::sideGain(1.0), -0.73764 + 1.2841 + 0.044372, 1e-9);

    AnalogSynth::Params p = plain(AnalogSynth::Saw);
    p.osc1.unison = 7; p.osc1.detune = 0.6; p.osc1.blend = 1.0; p.osc1.spread = 0.0;
    AnalogSynth s;
    s.setParams(p);
    s.noteOn(81, 127); // 880 Hz
    const Stereo y = render(s, 96000);
    const double curve = AnalogSynth::detuneCurve(0.6);
    double least = 1e9;
    for (int k = 0; k < 7; ++k) least = std::min(least, amp(y.l, 8192, 65536, 880.0 * (1.0 + seven[k] * curve)));
    // between two voices there is nothing: the gap between the outer two, far from both
    const double gap = amp(y.l, 8192, 65536, 880.0 * (1.0 + 0.5 * (seven[5] + seven[6]) * curve));
    std::printf("    seven voices: the weakest %.1f dB over the gap between two\n", db(least) - db(gap));
    CHECK(db(least) - db(gap) > 30.0);

    // the level: seven voices as loud as one, within the high-pass's bite on the fundamental
    AnalogSynth one;
    one.setParams(plain(AnalogSynth::Saw));
    one.noteOn(81, 127);
    const double r1 = rms(render(one, 96000).l, 8192, 65536), r7 = rms(y.l, 8192, 65536);
    std::printf("    seven voices against one: %+.2f dB\n", db(r7) - db(r1));
    CHECK_NEAR(db(r7) - db(r1), 0.0, 3.0);

    // spread: the sides go left and right; with none, left is right
    double diff = 0;
    for (size_t i = 0; i < y.l.size(); ++i) diff = std::max(diff, std::abs(y.l[i] - y.r[i]));
    CHECK(diff < 1e-9);
    p.osc1.spread = 1.0;
    AnalogSynth wide;
    wide.setParams(p);
    wide.noteOn(81, 127);
    const Stereo yw = render(wide, 48000);
    double corr = 0, el = 0, er = 0;
    for (size_t i = 8192; i < yw.l.size(); ++i) { corr += yw.l[i] * yw.r[i]; el += yw.l[i] * yw.l[i]; er += yw.r[i] * yw.r[i]; }
    std::printf("    full spread: left and right correlate %.2f\n", corr / std::sqrt(el * er));
    CHECK(corr / std::sqrt(el * er) < 0.6);
}

// REQ-analog-2 (A9a): free-running phases — the same note twice is not the same wave; reset brings the same render.
TEST(Analog_phases_run_free_and_reset_repeats)
{
    configure48();
    AnalogSynth::Params p = plain(AnalogSynth::Saw);
    p.phase = AnalogSynth::Free;
    p.osc1.unison = 7;
    p.drift = 0.5;
    AnalogSynth s;
    s.setParams(p);
    s.noteOn(60, 100);
    const Stereo a = render(s, 4800);
    s.allNotesOff();
    render(s, 48000);
    s.noteOn(60, 100);
    const Stereo b = render(s, 4800);
    double diff = 0;
    for (size_t i = 0; i < a.l.size(); ++i) diff = std::max(diff, std::abs(a.l[i] - b.l[i]));
    CHECK(diff > 0.05);
    s.reset();
    s.noteOn(60, 100);
    const Stereo c = render(s, 4800);
    for (size_t i = 0; i < a.l.size(); ++i) CHECK(a.l[i] == c.l[i] && a.r[i] == c.r[i]);
}

// REQ-analog-3 (A10)–(A12): four poles — 12 dB down at the cutoff, 24 dB an octave above it; two poles from stage 2.
TEST(Analog_ladder_falls_24_dB_an_octave)
{
    configure48();
    auto through = [](AnalogSynth::FilterMode mode, double cutoff, int note) {
        AnalogSynth::Params p = plain(AnalogSynth::Sine);
        p.osc1.level = 0.1; // far under the tanh
        p.filterMode = mode;
        p.cutoff = cutoff;
        AnalogSynth s;
        s.setParams(p);
        s.noteOn(note, 127);
        const Stereo y = render(s, 24000);
        return amp(y.l, 4096, 16384, hz(note));
    };
    const double open = through(AnalogSynth::LowPass24, 20000, 69);
    const double at = through(AnalogSynth::LowPass24, 440, 69);
    const double two = through(AnalogSynth::LowPass24, 110, 69), three = through(AnalogSynth::LowPass24, 110, 81);
    std::printf("    LP24: %.2f dB at the cutoff; %.2f dB from two octaves above to three\n", db(at) - db(open), db(three) - db(two));
    CHECK_NEAR(db(at) - db(open), -12.04, 0.3);
    CHECK_NEAR(db(three) - db(two), -24.0, 1.0);
    const double l2 = through(AnalogSynth::LowPass12, 110, 69), l3 = through(AnalogSynth::LowPass12, 110, 81);
    CHECK_NEAR(db(l3) - db(l2), -12.0, 0.7);
    const double h1 = through(AnalogSynth::HighPass12, 7040, 69), h2 = through(AnalogSynth::HighPass12, 7040, 81);
    CHECK_NEAR(db(h2) - db(h1), 12.0, 0.7);
    const double b = through(AnalogSynth::BandPass12, 440, 69);
    CHECK(b > through(AnalogSynth::BandPass12, 440, 45) && b > through(AnalogSynth::BandPass12, 440, 93));
}

// REQ-analog-3 (A11): at full resonance the ladder sings at its cutoff, and the tanh keeps it bounded.
TEST(Analog_ladder_sings_at_its_cutoff)
{
    configure48();
    for (double fc : {250.0, 1000.0, 4000.0})
    {
        AnalogSynth::Params p = plain(AnalogSynth::Saw);
        p.osc1.level = 0.0;
        p.noise = 0.001; // a breath to start it
        p.resonance = 1.0;
        p.cutoff = fc;
        p.filterMode = AnalogSynth::LowPass24;
        AnalogSynth s;
        s.setParams(p);
        s.noteOn(60, 127);
        const Stereo y = render(s, 96000);
        int crossings = 0;
        for (size_t i = 48001; i < y.l.size(); ++i) crossings += (y.l[i - 1] < 0) != (y.l[i] < 0);
        const double f = crossings / 2.0;
        double peak = 0;
        for (size_t i = 48000; i < y.l.size(); ++i) peak = std::max(peak, std::abs(y.l[i]));
        std::printf("    cutoff %.0f Hz: it sings at %.1f Hz, peak %.2f\n", fc, f, peak);
        CHECK_NEAR(f, fc, fc * 0.02);
        CHECK(peak > 0.05 && peak < 8.0);
    }
}

// REQ-analog-4 (A15)–(A17): the named decay is the time to −60 dB; the attack arrives on time; the pitch comes home.
TEST(Analog_envelopes_charge_like_a_capacitor)
{
    configure48();
    AnalogSynth::Params p = plain(AnalogSynth::Sine);
    p.ampEnv = {0.0, 400.0, 0.0, 400.0};
    AnalogSynth s;
    s.setParams(p);
    s.noteOn(81, 127);
    Stereo y = render(s, 24000);
    const double half = rms(y.l, 9600 - 240 + 15, 480); // around 200 ms; a full sine is 0.7071 rms
    std::printf("    a 400 ms decay: %.1f dB at 200 ms\n", db(half) - db(0.7071));
    CHECK_NEAR(db(half) - db(0.7071), -30.0, 1.0);

    p.ampEnv = {100.0, 0.0, 1.0, 100.0};
    s.reset();
    s.setParams(p);
    s.noteOn(81, 127);
    y = render(s, 9600);
    CHECK(rms(y.l, 2400 - 96, 192) < 0.9 * rms(y.l, 6000, 960));  // still rising at 50 ms
    CHECK_NEAR(rms(y.l, 4800 + 100, 480) / rms(y.l, 8000, 960), 1.0, 0.02); // there at 100 ms
    s.noteOff(81);
    y = render(s, 9600);
    CHECK_NEAR(db(rms(y.l, 2400 - 96 + 15, 192)) - db(0.7071), -30.0, 2.5); // the release: −60 dB in 100 ms
    CHECK((s.activeVoices()) == (0));

    p = plain(AnalogSynth::Sine);
    p.pitchEnv = -12.0;
    p.pitchDecay = 100.0;
    s.reset();
    s.setParams(p);
    s.noteOn(69, 127);
    CHECK_NEAR(s.voicePitch(0), 57.0, 1e-9);
    render(s, 2400);
    CHECK_NEAR(s.voicePitch(0), 69.0 - 12.0 * std::pow(10.0, -1.5), 0.15); // half the time: −30 dB of the way left
    render(s, 4800);
    CHECK_NEAR(s.voicePitch(0), 69.0, 0.02);
}

// REQ-analog-5 (A18)–(A20): the LFO on the song's beat; the wheels; legato and its glide.
TEST(Analog_lfo_wheels_and_glide)
{
    configure48();
    AnalogSynth::Params p = plain(AnalogSynth::Sine);
    p.lfoShape = AnalogSynth::LfoSquare;
    p.lfoSync = 5; // a beat
    p.lfoAmp = 1.0;
    AnalogSynth s;
    s.setParams(p);
    s.setTransport(0, 24000.0, 0.0); // 120 bpm
    s.noteOn(81, 127);
    Stereo y = render(s, 48000);
    CHECK(rms(y.l, 1000, 10000) > 0.6);            // the beat's first half: full
    CHECK(rms(y.l, 13000, 10000) < 0.01);          // its second: silent
    CHECK(rms(y.l, 25000, 10000) > 0.6);
    // a song that starts half a beat in: the halves change places
    s.reset();
    s.setTransport(12000, 24000.0, 0.0);
    s.noteOn(81, 127);
    y = render(s, 24000);
    CHECK(rms(y.l, 1000, 10000) < 0.01 && rms(y.l, 13000, 10000) > 0.6);

    p = plain(AnalogSynth::Sine);
    p.lfoPitch = 1.0; p.lfoRate = 2.0; p.lfoShape = AnalogSynth::LfoSquare; p.lfoFade = 0.0;
    s.reset(); s.setParams(p);
    s.noteOn(60, 100);
    render(s, 1600);
    CHECK_NEAR(s.voicePitch(0), 61.0, 1e-9);
    render(s, 12000);
    CHECK_NEAR(s.voicePitch(0), 59.0, 1e-9);

    p = plain(AnalogSynth::Sine);
    p.bendRange = 12.0; p.vibrato = 1.0; p.vibratoRate = 5.0;
    s.reset(); s.setParams(p);
    s.noteOn(60, 100);
    s.pitchBend(0.5);
    render(s, 160);
    CHECK_NEAR(s.voicePitch(0), 66.0, 1e-9);
    s.pitchBend(0.0);
    s.modWheel(1.0);
    double lo = 1e9, hi = -1e9;
    for (int i = 0; i < 600; ++i) { render(s, 16); lo = std::min(lo, (double)s.voicePitch(0)); hi = std::max(hi, (double)s.voicePitch(0)); }
    CHECK_NEAR(lo, 59.0, 0.01);
    CHECK_NEAR(hi, 61.0, 0.01);

    p = plain(AnalogSynth::Sine);
    p.mode = AnalogSynth::Legato; p.glide = 100.0;
    s.reset(); s.modWheel(0.0); s.setParams(p);
    s.noteOn(60, 100);
    render(s, 4800);
    s.noteOn(72, 100);
    CHECK((s.activeVoices()) == (1));
    render(s, 2400);
    CHECK_NEAR(s.voicePitch(0), 66.0, 0.5);
    render(s, 4800);
    CHECK_NEAR(s.voicePitch(0), 72.0, 1e-9);
    s.noteOff(72);                       // back to the key still held, sliding
    render(s, 9600);
    CHECK_NEAR(s.voicePitch(0), 60.0, 1e-9);
    s.noteOff(60);
    render(s, 48000);
    CHECK((s.activeVoices()) == (0));
}

// REQ-analog-5 (A22): the same notes at the same samples, whatever the blocks; seventeen notes on sixteen voices.
TEST(Analog_renders_the_same_however_chopped)
{
    configure48();
    AnalogSynth::Params p;
    p.osc1.unison = 7; p.osc2.level = 0.6; p.osc2.wave = AnalogSynth::Pulse; p.osc2.unison = 3; p.subLevel = 0.3;
    p.noise = 0.05; p.cutoff = 1800; p.resonance = 0.5; p.envAmount = 3; p.drive = 6; p.lfoCutoff = 1; p.lfoRate = 3;
    p.pitchEnv = 2; p.drift = 1;
    auto run = [&](int block) {
        AnalogSynth s;
        s.setParams(p);
        std::vector<Sample> l(24000, 0.0), r(24000, 0.0);
        int at = 0, step = 0;
        while (at < 24000)
        {
            if (at == 0) { s.noteOn(48, 100); s.noteOn(55, 90); }
            int n = std::min(block > 0 ? block : 1 + (step * 37) % 211, 24000 - at);
            if (at < 6000 && at + n > 6000) n = 6000 - at;
            if (at < 12000 && at + n > 12000) n = 12000 - at;
            Sample *o[2] = {l.data() + at, r.data() + at};
            s.render(o, 2, n);
            at += n; ++step;
            if (at == 6000) { s.noteOn(64, 127); s.modWheel(0.5); }
            if (at == 12000) { s.noteOff(48); s.pitchBend(0.3); }
        }
        return l;
    };
    const auto a = run(128), b = run(0), c = run(1);
    for (size_t i = 0; i < a.size(); ++i) CHECK(a[i] == b[i] && a[i] == c[i]);
    double e = 0;
    for (Sample x : a) e += x * x;
    CHECK(e > 1.0);

    AnalogSynth s;
    s.setParams(plain(AnalogSynth::Saw));
    for (int n = 40; n < 57; ++n) s.noteOn(n, 100);
    CHECK((s.activeVoices()) == (AnalogSynth::kVoices));
}

// (A23): silence costs nothing — and changes nothing. A note, its release, a long silence, the volume changed in the
// silence, a second note: the same samples however the render is chopped, exactly zero while nothing sounds and the
// history is empty, and the note after the silence the same as a note struck on a fresh synth at that volume.
TEST(Analog_silence_is_skipped_and_changes_nothing)
{
    configure48();
    AnalogSynth::Params p = plain(AnalogSynth::Saw);
    p.ampEnv.release = 20;
    const int total = 48000, second = 30000;
    auto run = [&](int block, double startDb = 0.0) {
        AnalogSynth s;
        AnalogSynth::Params p0 = p;
        p0.volumeDb = p.volumeDb + startDb;
        s.setParams(p0);
        std::vector<Sample> l(total, 0.0), r(total, 0.0);
        int at = 0, step = 0;
        s.noteOn(57, 100);
        while (at < total)
        {
            int n = std::min(block > 0 ? block : 1 + (step * 37) % 211, total - at);
            for (int mark : {4000, 4100, second})
                if (at < mark && at + n > mark) n = mark - at;
            Sample *o[2] = {l.data() + at, r.data() + at};
            s.render(o, 2, n);
            at += n; ++step;
            if (at == 4000) s.noteOff(57);
            if (at == 4100) { AnalogSynth::Params q = p; q.volumeDb = p.volumeDb - 6.0; s.setParams(q); } // changed in the release: it eases on into the silence
            if (at == second) s.noteOn(60, 100);
        }
        return l;
    };
    const auto a = run(128), b = run(0), c = run(1);
    for (size_t i = 0; i < a.size(); ++i) CHECK(a[i] == b[i] && a[i] == c[i]);
    double tail = 0, after = 0;
    for (int i = 4000; i < 8000; ++i) tail = std::max(tail, (double)std::fabs(a[(size_t)i]));
    for (int i = 12000; i < second; ++i) CHECK(a[(size_t)i] == 0.0);             // the release over, the history emptied
    for (int i = second; i < total; ++i) after = std::max(after, (double)std::fabs(a[(size_t)i]));
    CHECK(tail > 0.01 && after > 0.05);
    // the volume eased through the silence as if it had been rendered: the second note is the one a synth whose volume
    // was that low all along plays
    const auto low = run(128, -6.0);
    double most = 0;
    for (int i = second; i < total; ++i) most = std::max(most, (double)std::fabs(a[(size_t)i] - low[(size_t)i]));
    CHECK(most < 1e-6);
}

// REQ-analog-1 (A5): the half-band's delay is the latency it reports. REQ-analog-5: nothing allocated while playing.
TEST(Analog_reports_its_delay_and_does_not_allocate)
{
    configure48();
    AnalogSynth s;
    s.setParams(plain(AnalogSynth::Sine));
    s.noteOn(81, 127); // 880 Hz from phase 0
    Stereo y = render(s, 4800);
    double best = 1e18;
    int bestLag = -1;
    for (int lag = 8; lag < 24; ++lag)
    {
        double e = 0;
        for (int i = 400; i < 4000; ++i)
        {
            const double d = y.l[(size_t)i] - std::sin(kTau * 880.0 * (i - lag) / 48000.0);
            e += d * d;
        }
        if (e < best) { best = e; bestLag = lag; }
    }
    std::printf("    the output is the oscillator %d samples late (residual %.4f rms)\n", bestLag, std::sqrt(best / 3600));
    CHECK((bestLag) == (AnalogSynth::kLatency));
    CHECK(std::sqrt(best / 3600) < 0.02);

    AnalogSynth::Params p;
    p.osc1.unison = 7; p.osc2.level = 0.5; p.osc2.unison = 7; p.subLevel = 0.2; p.noise = 0.1; p.resonance = 0.4; p.drift = 1;
    std::vector<Sample> l(512, 0.0), r(512, 0.0);
    Sample *o[2] = {l.data(), r.data()};
    gAllocs = 0;
    gCounting = true;
    s.setParams(p);
    for (int n = 36; n < 60; ++n) { s.noteOn(n, 100); s.render(o, 2, 512); }
    s.allNotesOff();
    s.render(o, 2, 512);
    s.reset();
    gCounting = false;
    CHECK(((long)gAllocs) == (0L));
}
