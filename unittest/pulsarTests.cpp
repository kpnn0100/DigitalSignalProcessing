// Pulsar: the analog synth's voice through its own rack (REQ-pulsar-1…3) — src/instrument/README.md ## Pulsar.
#include "MiniTest.h"
#include "../src/synth_dsp.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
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
    const char *kSlots[] = {"dist", "vowel", "comp", "pump", "chorus", "delay", "reverb", "tone"};

    /** Two notes for a second, released at half a second; `block` 0 = uneven pieces. A transport when `beat`. */
    std::vector<Sample> play(Device &d, int frames = 48000, int block = 128, bool beat = false)
    {
        std::vector<Sample> l((size_t)frames, 0.0), r((size_t)frames, 0.0);
        int at = 0, step = 0;
        while (at < frames)
        {
            if (at == 0) { d.noteOn(45, 110); d.noteOn(57, 100); }
            int n = std::min(block > 0 ? block : 1 + (step * 53) % 301, frames - at);
            if (at < frames / 2 && at + n > frames / 2) n = frames / 2 - at;
            if (beat) d.setTransport({at, 24000.0, 0.0});
            Sample *o[2] = {l.data() + at, r.data() + at};
            d.process(o, 2, n);
            at += n; ++step;
            if (at == frames / 2) { d.noteOff(45); d.noteOff(57); }
        }
        l.insert(l.end(), r.begin(), r.end()); // both channels, one after the other
        return l;
    }
    double rms(const std::vector<Sample> &y, size_t from, size_t n)
    {
        double e = 0;
        for (size_t i = 0; i < n; ++i) e += y[from + i] * y[from + i];
        return std::sqrt(e / (double)n);
    }
    double distance(const std::vector<Sample> &a, const std::vector<Sample> &b)
    {
        double e = 0;
        for (size_t i = 0; i < a.size(); ++i) e += (a[i] - b[i]) * (a[i] - b[i]);
        return std::sqrt(e / (double)a.size());
    }
}

// REQ-pulsar-1: Pulsar's first parameters ARE the analog synth's — name, range, default, order — then a switch and
// controls per slot, every slot off. So a patch written for the analog synth is a Pulsar patch.
TEST(Pulsar_carries_the_analog_synths_parameters_then_its_rack)
{
    configure48();
    const DeviceType *p = DeviceRegistry::find("pulsar"), *a = DeviceRegistry::find("analog");
    CHECK(p && a && p->kind == DeviceKind::Instrument);
    CHECK(p->params.size() > a->params.size());
    for (size_t i = 0; i < a->params.size(); ++i)
    {
        CHECK(p->params[i].name == a->params[i].name);
        CHECK(p->params[i].min == a->params[i].min && p->params[i].max == a->params[i].max && p->params[i].def == a->params[i].def);
        CHECK(p->params[i].choices == a->params[i].choices);
    }
    for (const char *slot : kSlots)
    {
        const int on = p->paramIndex(std::string(slot) + ".on");
        CHECK(on >= (int)a->params.size());
        CHECK(p->params[(size_t)on].isChoice() && p->params[(size_t)on].def == 0.0);
        bool titled = false;
        for (const auto &g : p->groupLabels) titled |= g.first == slot && !g.second.empty();
        CHECK(titled);
    }
    // a rack control is its effect's own parameter: the registry's range, not a second description
    const DeviceType *reverb = DeviceRegistry::find("reverb");
    const ParamSpec &mine = p->params[(size_t)p->paramIndex("reverb.size")], &its = reverb->params[(size_t)reverb->paramIndex("size")];
    CHECK(mine.min == its.min && mine.max == its.max && mine.unit == its.unit);
    // the instruments are listed together: Pulsar next to the synth whose voice it is
    const auto &all = DeviceRegistry::types();
    for (size_t i = 0; i + 1 < all.size(); ++i)
        if (all[i].name == "analog") CHECK(all[i + 1].name == "pulsar");
}

// REQ-pulsar-2: with every slot off Pulsar IS the analog synth, to the bit — with and without a transport.
TEST(Pulsar_with_its_rack_off_is_the_analog_synth_bit_for_bit)
{
    configure48();
    for (int beat = 0; beat < 2; ++beat)
    {
        auto a = DeviceRegistry::create("analog"), p = DeviceRegistry::create("pulsar");
        for (Device *d : {a.get(), p.get()})
        {
            d->setParam("osc1.unison", 7); d->setParam("osc2.level", 0.6); d->setParam("filter.cutoff", 1500);
            d->setParam("filter.env", 3); d->setParam("lfo.cutoff", 1.5); d->setParam("lfo.sync", 6); d->setParam("sub.level", 0.4);
        }
        const auto ya = play(*a, 48000, 128, beat), yp = play(*p, 48000, 128, beat);
        size_t differ = 0;
        for (size_t i = 0; i < ya.size(); ++i) differ += ya[i] != yp[i];
        CHECK(differ == 0);
        CHECK(rms(yp, 4800, 9600) > 0.01);
        CHECK(p->latency() == a->latency());
    }
}

// REQ-pulsar-2: each slot, switched on alone, changes the sound; off again (its tail forgotten) the voice is back.
TEST(Pulsar_each_slot_changes_the_sound_and_off_is_clean)
{
    configure48();
    auto base = DeviceRegistry::create("pulsar");
    const auto dry = play(*base);
    for (const char *slot : kSlots)
    {
        auto d = DeviceRegistry::create("pulsar");
        const std::string s = slot;
        CHECK(d->setParam(s + ".on", 1));
        if (s == "tone") { d->setParam("tone.low", 9); d->setParam("tone.high", -9); }
        const auto wet = play(*d, 48000, 128, true);
        bool finite = true;
        for (Sample x : wet) finite &= std::isfinite(x);
        CHECK(finite);
        const double moved = distance(wet, dry) / rms(dry, 0, dry.size());
        std::printf("    %-6s on: the sound moves by %.3f of its level\n", slot, moved);
        CHECK(moved > 0.02);
        // switched off, and after a reset: the dry voice again, exactly
        d->setParam(s + ".on", 0);
        d->reset();
        const auto again = play(*d, 48000, 128, true);
        auto ref = DeviceRegistry::create("pulsar");
        const auto dryBeat = play(*ref, 48000, 128, true);
        size_t differ = 0;
        for (size_t i = 0; i < again.size(); ++i) differ += again[i] != dryBeat[i];
        CHECK(differ == 0);
    }
    // the space rings after the keys are up: the reverb's tail is there where the dry voice has died
    auto wet = DeviceRegistry::create("pulsar");
    for (Device *d : {base.get(), wet.get()}) { d->reset(); d->setParam("amp.release", 20); }
    wet->setParam("reverb.on", 1); wet->setParam("reverb.mix", 0.5);
    const auto a = play(*base, 96000), b = play(*wet, 96000);
    std::printf("    a second after the release: dry %.6f rms, with the reverb %.6f\n", rms(a, 86000, 9000), rms(b, 86000, 9000));
    CHECK(rms(a, 86000, 9000) < 1e-5);
    CHECK(rms(b, 86000, 9000) > 1e-4);
    // the pump follows the song: at a quarter note, depth 1, the level just after a beat is far under the level before it
    auto pump = DeviceRegistry::create("pulsar");
    pump->setParam("pump.on", 1); pump->setParam("pump.depth", 1); pump->setParam("amp.sustain", 1); pump->setParam("voice.drift", 0);
    std::vector<Sample> l(48000, 0.0), r(48000, 0.0);
    pump->noteOn(57, 120);
    for (int at = 0; at < 48000; at += 128)
    {
        pump->setTransport({at, 24000.0, 0.0});
        Sample *o[2] = {l.data() + at, r.data() + at};
        pump->process(o, 2, std::min(128, 48000 - at));
    }
    const double ducked = rms(l, 24100, 900), open = rms(l, 22500, 900);
    std::printf("    the pump: %.4f rms just after the beat, %.4f before it\n", ducked, open);
    CHECK(ducked < 0.5 * open);
}

// REQ-pulsar-3: the same notes give the same samples however a host cuts time — the whole rack on.
TEST(Pulsar_renders_the_same_however_chopped_and_does_not_allocate)
{
    configure48();
    auto make = [] {
        auto d = DeviceRegistry::create("pulsar");
        for (const char *slot : kSlots) d->setParam(std::string(slot) + ".on", 1);
        d->setParam("osc1.unison", 7); d->setParam("filter.cutoff", 2400); d->setParam("lfo.sync", 6); d->setParam("lfo.cutoff", 1);
        return d;
    };
    auto d1 = make(), d2 = make(), d3 = make();
    const auto a = play(*d1, 36000, 128, true), b = play(*d2, 36000, 0, true), c = play(*d3, 36000, 1000, true);
    size_t differ = 0;
    for (size_t i = 0; i < a.size(); ++i) differ += a[i] != b[i] || a[i] != c[i];
    CHECK(differ == 0);
    CHECK(rms(a, 4800, 9600) > 0.005);

    auto d = make();
    std::vector<Sample> l(4096, 0.0), r(4096, 0.0);
    Sample *o[2] = {l.data(), r.data()};
    d->noteOn(48, 100);
    d->process(o, 2, 4096); // warm
    gAllocs = 0; gCounting = true;
    for (int k = 0; k < 20; ++k)
    {
        if (k == 5) d->noteOn(60, 90);
        if (k == 9) d->noteOff(48);
        d->setTransport({4096LL * (k + 1), 24000.0, 0.0});
        d->process(o, 2, k % 2 ? 4096 : 777);
    }
    gCounting = false;
    CHECK(gAllocs == 0);
}
