// DrumFactory: a drum drawn by hand, played in tune (REQ-drumfactory-1…4) — src/instrument/README.md ## DrumFactory.
#include "MiniTest.h"
#include <map>
#include <set>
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
    void configure48()
    {
        AudioConfig::instance().setSampleRate(48000);
        AudioConfig::instance().setBufferSize(128);
        AudioConfig::instance().setChannelCount(2);
    }
    std::vector<Sample> play(Device &d, int note, int frames, int block = 128)
    {
        std::vector<Sample> l((size_t)frames, 0.0), r((size_t)frames, 0.0);
        d.noteOn(note, 127);
        for (int at = 0; at < frames; at += block)
        {
            Sample *o[2] = {l.data() + at, r.data() + at};
            d.process(o, 2, std::min(block, frames - at));
        }
        return l;
    }
    /** The mean frequency over [from, to): rising zero crossings, interpolated. */
    double pitchOf(const std::vector<Sample> &y, int from, int to)
    {
        double first = -1, last = -1;
        int count = 0;
        for (int i = from + 1; i < to; ++i)
            if (y[(size_t)i - 1] < 0 && y[(size_t)i] >= 0)
            {
                const double t = (i - 1) + y[(size_t)i - 1] / (y[(size_t)i - 1] - y[(size_t)i]);
                if (first < 0) first = t;
                last = t;
                ++count;
            }
        return count > 1 ? 48000.0 * (count - 1) / (last - first) : 0.0;
    }
    double hz(double note) { return 440.0 * std::pow(2.0, (note - 69.0) / 12.0); }
    double rms(const std::vector<Sample> &y, int from, int n)
    {
        double e = 0;
        for (int i = from; i < from + n; ++i) e += y[(size_t)i] * y[(size_t)i];
        return std::sqrt(e / n);
    }
}

// REQ-drumfactory-3, -7: every recipe renders, stays under full scale and is loud enough; a tuned one's body ends on the
// note its recipe says; there are over a hundred, in nine categories; a hat is bright, a kick is low, a snare is both.
TEST(DrumFactory_every_recipe_renders_and_the_tuned_end_on_their_root)
{
    configure48();
    const auto &all = DrumFactory::kicks();
    CHECK(all.size() >= 100);
    std::map<std::string, int> kinds;
    std::set<std::string> names;
    auto crossings = [](const std::vector<float> &y, size_t from, size_t to) { // per second
        int n = 0;
        for (size_t i = from + 1; i < to && i < y.size(); ++i) n += (y[i - 1] < 0) != (y[i] < 0);
        return n * 48000.0 / (double)std::max<size_t>(1, to - from);
    };
    double hatZc = 0, kickZc = 0, snareZc = 0;
    for (const auto &k : all)
    {
        ++kinds[k.kind];
        CHECK(names.insert(k.name).second); // no two share a name
        const auto y = DrumFactory::renderKick(k, 48000.0);
        double peak = 0;
        bool finite = true;
        for (float x : y) { peak = std::max(peak, (double)std::fabs(x)); finite &= std::isfinite(x); }
        if (!(finite && peak <= 0.9 + 1e-6 && peak > 0.3)) std::printf("    %s: peak %.3f\n", k.name.c_str(), peak);
        CHECK(finite && peak <= 0.9 + 1e-6 && peak > 0.3);
        if (k.name == "Closed Hat") hatZc = crossings(y, 0, y.size());
        if (k.name == "Punchy Tight") kickZc = crossings(y, 2400, y.size());
        if (k.name == "Snare Tight") snareZc = crossings(y, 0, y.size());
        if (!k.tuned()) continue;
        std::vector<Sample> s(y.begin(), y.end());
        // where its pitch has settled (the last two points one note) to 95 % of its length: on its root
        const auto &pt = k.pitch;
        CHECK(pt[pt.size() - 2].second == pt.back().second); // a body HOLDS its root (REQ-drumfactory-3)
        const int a = (int)(48.0 * pt[pt.size() - 2].first) + 480, b = (int)(48.0 * k.lengthMs * 0.95);
        const double f = pitchOf(s, a, b), cents = 1200.0 * std::log2(std::max(1e-9, f) / hz(pt.back().second));
        if (std::fabs(cents) >= 2.0) std::printf("    %-16s %4d ms, its body %.3f Hz (%+.2f ct from note %d)\n", k.name.c_str(), (int)y.size() / 48, f, cents, k.root());
        CHECK(std::fabs(cents) < 2.0);
    }
    std::printf("    %zu recipes:", all.size());
    for (const auto &kd : DrumFactory::kinds()) std::printf(" %s %d", kd.c_str(), kinds[kd]);
    std::printf("\n    zero crossings a second: a kick %.0f, a snare %.0f, a hat %.0f\n", kickZc, snareZc, hatZc);
    CHECK(kinds.size() == DrumFactory::kinds().size());           // every recipe's kind is one a list shows
    CHECK(kinds["Kick"] >= 40 && kinds["Snare"] >= 20 && kinds["Hat"] >= 20 && kinds["808"] >= 10 && kinds["Clap"] >= 8);
    CHECK(kickZc < 400 && hatZc > 10000 && snareZc > 1500 && snareZc < hatZc);
    // the first twelve are the first kicks, where they were (a place is a recipe: an editor's list, a test's click)
    CHECK(all[0].name == "808 Long" && all[1].name == "Punchy House" && all[11].name == "Lo-fi Soft" && all[1].root() == 36);
}

// REQ-drumfactory-1, -2: a sample plays at its root as it was drawn, an octave up at twice the frequency, and in tune
// at any key — and a fresh device already holds the first kick, tuned to it.
TEST(DrumFactory_plays_its_sample_in_tune_from_its_root)
{
    configure48();
    auto d = DeviceRegistry::create("drumfactory");
    CHECK(d && d->isInstrument() && d->type().takesSample);
    std::vector<float> mono;
    double rate = 0;
    CHECK(d->sampleData(mono, rate) && rate == 48000.0 && mono.size() == (size_t)(48 * 900));
    CHECK(d->param(d->type().paramIndex("root")) == 33.0);
    // a drawn sine at 110 Hz (A2), one second, its root A2
    std::vector<float> sine(48000);
    for (size_t i = 0; i < sine.size(); ++i) sine[i] = (float)(0.8 * std::sin(2 * M_PI * 110.0 * i / 48000.0));
    d->setSample(sine.data(), (long long)sine.size(), 1, 48000.0);
    d->setParam("root", 45);
    d->setParam("velocity", 0);
    for (int key : {45, 57, 52, 40})
    {
        d->reset();
        const auto y = play(*d, key, 24000);
        const double f = pitchOf(y, 2000, 20000);
        std::printf("    key %d: %.3f Hz (want %.3f)\n", key, f, hz(key));
        CHECK(std::fabs(1200.0 * std::log2(f / hz(key))) < 1.0);
    }
    // a sample recorded at another rate plays at its own pitch (44.1 kHz in, 48 kHz out)
    std::vector<float> s441(44100);
    for (size_t i = 0; i < s441.size(); ++i) s441[i] = (float)(0.8 * std::sin(2 * M_PI * 110.0 * i / 44100.0));
    d->setSample(s441.data(), (long long)s441.size(), 1, 44100.0);
    d->reset();
    CHECK(std::fabs(pitchOf(play(*d, 45, 24000), 2000, 20000) - 110.0) < 0.1);
    // the tune: −50 cents is a quarter-tone flatter
    d->setParam("tune", -50);
    d->reset();
    CHECK(std::fabs(1200.0 * std::log2(pitchOf(play(*d, 45, 24000), 2000, 20000) / 110.0) + 50.0) < 1.0);
}

// REQ-drumfactory-2: the fade-out — after its start the level falls along its shape, and at its end the voice is silent.
TEST(DrumFactory_fades_out_where_it_is_told_in_the_samples_time)
{
    configure48();
    auto d = DeviceRegistry::create("drumfactory");
    std::vector<float> dc(48000, 0.5f);
    d->setSample(dc.data(), (long long)dc.size(), 1, 48000.0);
    d->setParam("root", 45); d->setParam("velocity", 0); d->setParam("volume", 0);
    d->setParam("fade.start", 100); d->setParam("fade.length", 200); d->setParam("fade.shape", 1); // linear
    auto y = play(*d, 45, 24000);
    std::printf("    before the fade %.3f · half way %.3f · after %.5f\n", y[2400], y[9600], y[16000]);
    CHECK(std::fabs(y[2400] - 0.5) < 1e-6 && std::fabs(y[9600] - 0.25) < 0.01 && y[16000] == 0.0 && d->activeVoices() == 0);
    // an octave up the sample passes twice as fast: the fade is at the same place IN THE SAMPLE — half the time
    d->reset();
    y = play(*d, 57, 24000);
    CHECK(std::fabs(y[1200] - 0.5) < 1e-6 && std::fabs(y[4800] - 0.25) < 0.01 && y[8000] == 0.0);
    // the shapes: 1 at the start, 0 at the end, the smooth one half way at the half
    for (int s = 0; s < 4; ++s) CHECK(DrumFactory::fadeGain((DrumFactory::FadeShape)s, 0) == 1.0 && DrumFactory::fadeGain((DrumFactory::FadeShape)s, 1) == 0.0);
    CHECK(std::fabs(DrumFactory::fadeGain(DrumFactory::Smooth, 0.5) - 0.5) < 1e-12);
    CHECK(DrumFactory::fadeGain(DrumFactory::Fast, 0.5) < 0.2 && DrumFactory::fadeGain(DrumFactory::Slow, 0.5) > 0.8);
}

// REQ-drumfactory-1: eight voices, a key struck again restarts its voice; the same notes give the same samples however
// time is cut; nothing is allocated while playing.
TEST(DrumFactory_voices_chopping_and_no_allocation)
{
    configure48();
    auto make = [] { auto d = DeviceRegistry::create("drumfactory"); d->setParam("fade.length", 300); return d; };
    auto run = [&](int block) {
        auto d = make();
        std::vector<Sample> l(36000, 0.0), r(36000, 0.0);
        int at = 0, step = 0;
        while (at < 36000)
        {
            if (at == 0) { d->noteOn(33, 120); d->noteOn(40, 90); }
            int n = std::min(block > 0 ? block : 1 + (step * 37) % 211, 36000 - at);
            if (at < 12000 && at + n > 12000) n = 12000 - at;
            Sample *o[2] = {l.data() + at, r.data() + at};
            d->process(o, 2, n);
            at += n; ++step;
            if (at == 12000) d->noteOn(33, 64); // the same key again: its voice restarts
        }
        return l;
    };
    const auto a = run(128), b = run(0), c = run(1);
    size_t differ = 0;
    for (size_t i = 0; i < a.size(); ++i) differ += a[i] != b[i] || a[i] != c[i];
    CHECK(differ == 0 && rms(a, 0, 4800) > 0.05);
    auto d = make();
    for (int k = 0; k < 12; ++k) d->noteOn(30 + k, 100);
    CHECK(d->activeVoices() == DrumFactory::kVoices);
    std::vector<Sample> l(4096, 0.0), r(4096, 0.0);
    Sample *o[2] = {l.data(), r.data()};
    d->process(o, 2, 512);
    gAllocs = 0; gCounting = true;
    for (int k = 0; k < 20; ++k) { if (k % 5 == 0) d->noteOn(36 + k, 100); d->process(o, 2, k % 2 ? 4096 : 333); }
    gCounting = false;
    CHECK(gAllocs == 0);
}
