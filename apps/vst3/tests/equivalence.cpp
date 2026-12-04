/*
 *  vst3_equivalence — the plugin IS the library's device, sample for sample (REQ-vst-5; Solaris R-VST-5).
 *
 *  An offline host (the SDK's hosting classes) loads each built bundle, sets its state as text,
 *  plays notes and a parameter automated mid-block at a block size that is neither 128 nor a power
 *  of two, and keeps the output. The same device from `DeviceRegistry::create`, given the same
 *  values, warmed the same way and split at the same sample offsets, must produce the same floats —
 *  exactly. The state read back must be the registry's text. And the output must not be silence, so
 *  equality cannot be the cheap kind.
 */
#include "base/AudioConfig.h"
#include "device/Device.h"
#include "RegistryPlugin.h"
#include <cmath>
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/processdata.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace arstro;

namespace
{
    constexpr double kRate = 48000.0;
    constexpr int kBlockSize = 100; // not the warm block, not a power of two
    constexpr int kTotal = 48000;
    int failures = 0;

    void check(bool ok, const std::string &what)
    {
        std::printf("%s %s\n", ok ? "[PASS]" : "[FAIL]", what.c_str());
        if (!ok) ++failures;
    }

    struct Note { int at, pitch, vel; bool on; };
    struct Point { int at, index; double norm; };
    struct Scene
    {
        std::string type, bundle;
        std::vector<double> values; // engineering units, every parameter
        std::vector<Note> notes;
        std::vector<Point> points;
        std::string sampleLines; // REQ-vst-11: a drawn sound in the state (`sampleText`), "" = the device's own
        bool effect = false;     // REQ-trueposition-7: it hears `input` on its stereo input bus
    };
    /** What an effect is given: two tones, a different one each side, so the left and right of a plugin are told apart. */
    double input(int ch, int i) { return ch == 0 ? 0.3 * std::sin(2.0 * M_PI * 330.0 * i / kRate) : 0.2 * std::sin(2.0 * M_PI * 550.0 * i / kRate); }

    std::string stateOf(const DeviceType &t, const std::vector<double> &v)
    {
        std::string s = "arstro-device 1\ntype=" + t.name + "\n";
        for (size_t i = 0; i < t.params.size(); ++i) s += t.params[i].name + "=" + paramToText(t.params[i], v[i]) + "\n";
        return s;
    }
    std::string stateOf(const Scene &sc, const DeviceType &t, const std::vector<double> &v) { return stateOf(t, v) + sc.sampleLines; }

    // what the plugin must do, written out with the library alone
    void reference(const Scene &sc, std::vector<float> &L, std::vector<float> &R)
    {
        AudioConfig::instance().setSampleRate(kRate);
        const DeviceType &t = *DeviceRegistry::find(sc.type);
        auto d = DeviceRegistry::create(sc.type);
        for (int i = 0; i < (int)t.params.size(); ++i) d->setParam(i, sc.values[(size_t)i]);
        if (!sc.sampleLines.empty())
        {
            // the sound as the state carries it (16-bit) — what the plugin was given
            std::vector<float> mono;
            double rate = 0.0;
            arstro::vst3::readSample("\n" + sc.sampleLines, mono, rate);
            d->setSample(mono.data(), (long long)mono.size(), 1, rate);
        }
        std::vector<Sample> l(std::max(kBlockSize, 128), 0.0), r(l.size(), 0.0);
        Sample *io[2] = {l.data(), r.data()};
        d->reset();
        d->process(io, 2, 128);
        d->reset();
        for (int pos = 0; pos < kTotal; pos += kBlockSize)
        {
            const int n = std::min(kBlockSize, kTotal - pos);
            struct C { int at, kind, index; double value; };
            std::vector<C> cs; // parameter points first, then notes, then ordered by offset (stable) — as the plugin
            for (const auto &p : sc.points)
                if (p.at >= pos && p.at < pos + n) cs.push_back({p.at - pos, 0, p.index, valueFromNormalized(t.params[(size_t)p.index], p.norm)});
            for (const auto &e : sc.notes)
                if (e.at >= pos && e.at < pos + n) cs.push_back({e.at - pos, e.on ? 1 : 2, e.pitch, (double)e.vel});
            std::stable_sort(cs.begin(), cs.end(), [](const C &a, const C &b) { return a.at < b.at; });
            for (int i = 0; i < n; ++i)
            {
                l[(size_t)i] = sc.effect ? (float)input(0, pos + i) : 0.0; // as a 32-bit host's bus carries it
                r[(size_t)i] = sc.effect ? (float)input(1, pos + i) : 0.0;
            }
            int at = 0;
            auto run = [&](int from, int k) {
                if (k <= 0) return;
                Sample *seg[2] = {l.data() + from, r.data() + from};
                d->process(seg, 2, k);
            };
            for (const auto &c : cs)
            {
                run(at, c.at - at);
                at = std::max(at, c.at);
                if (c.kind == 0) d->setParam(c.index, c.value);
                else if (c.kind == 1) d->noteOn(c.index, (int)c.value);
                else d->noteOff(c.index);
            }
            run(at, n - at);
            for (int i = 0; i < n; ++i) { L.push_back((float)l[(size_t)i]); R.push_back((float)r[(size_t)i]); }
        }
    }

    bool hosted(const Scene &sc, std::vector<float> &L, std::vector<float> &R, std::string &stateBack, std::string &why)
    {
        const std::string path = std::string(ARSTRO_VST3_DIR) + "/" + sc.bundle + ".vst3";
        auto module = VST3::Hosting::Module::create(path, why);
        if (!module) return false;
        const auto &factory = module->getFactory();
        VST3::Hosting::ClassInfo info;
        bool found = false;
        for (const auto &ci : factory.classInfos())
            if (ci.category() == kVstAudioEffectClass) { info = ci; found = true; }
        if (!found) { why = "no audio processor class"; return false; }
        IPtr<HostApplication> host = owned(new HostApplication());
        auto comp = factory.createInstance<IComponent>(info.ID());
        if (!comp || comp->initialize(host) != kResultOk) { why = "the component did not initialise"; return false; }
        FUnknownPtr<IAudioProcessor> proc(comp);
        if (!proc) { why = "no IAudioProcessor"; return false; }

        const DeviceType &t = *DeviceRegistry::find(sc.type);
        const std::string state = stateOf(sc, t, sc.values);
        IPtr<MemoryStream> in = owned(new MemoryStream());
        int32 put = 0;
        in->write(const_cast<char *>(state.data()), (int32)state.size(), &put);
        in->seek(0, IBStream::kIBSeekSet, nullptr);
        if (comp->setState(in) != kResultOk) { why = "setState refused its own text"; return false; }

        SpeakerArrangement out = SpeakerArr::kStereo;
        ProcessSetup setup{kOffline, kSample32, kBlockSize, kRate};
        SpeakerArrangement inArr = SpeakerArr::kStereo;
        if (proc->setBusArrangements(sc.effect ? &inArr : nullptr, sc.effect ? 1 : 0, &out, 1) != kResultOk || proc->setupProcessing(setup) != kResultOk)
        { why = "setup refused"; return false; }
        comp->activateBus(kAudio, kOutput, 0, true);
        if (sc.effect) comp->activateBus(kAudio, kInput, 0, true);
        else comp->activateBus(kEvent, kInput, 0, true);
        if (comp->setActive(true) != kResultOk) { why = "setActive refused"; return false; }
        proc->setProcessing(true);

        HostProcessData data;
        data.prepare(*comp, kBlockSize, kSample32);
        EventList events;
        ParameterChanges changes(16);
        for (int pos = 0; pos < kTotal; pos += kBlockSize)
        {
            const int n = std::min(kBlockSize, kTotal - pos);
            events.clear();
            changes.clearQueue();
            for (const auto &p : sc.points)
                if (p.at >= pos && p.at < pos + n)
                {
                    int32 qi = 0, pi = 0;
                    if (IParamValueQueue *q = changes.addParameterData((ParamID)p.index, qi)) q->addPoint(p.at - pos, p.norm, pi);
                }
            for (const auto &e : sc.notes)
                if (e.at >= pos && e.at < pos + n)
                {
                    Event ev{};
                    ev.busIndex = 0;
                    ev.sampleOffset = e.at - pos;
                    ev.type = e.on ? Event::kNoteOnEvent : Event::kNoteOffEvent;
                    if (e.on) { ev.noteOn.pitch = (int16)e.pitch; ev.noteOn.velocity = e.vel / 127.0f; ev.noteOn.noteId = -1; }
                    else { ev.noteOff.pitch = (int16)e.pitch; ev.noteOff.velocity = 0.0f; ev.noteOff.noteId = -1; }
                    events.addEvent(ev);
                }
            data.numSamples = n;
            if (sc.effect && data.numInputs > 0)
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < n; ++i) data.inputs[0].channelBuffers32[c][i] = (float)input(c, pos + i);
            data.inputEvents = &events;
            data.inputParameterChanges = &changes;
            if (proc->process(data) != kResultOk) { why = "process failed"; return false; }
            for (int i = 0; i < n; ++i) { L.push_back(data.outputs[0].channelBuffers32[0][i]); R.push_back(data.outputs[0].channelBuffers32[1][i]); }
        }
        IPtr<MemoryStream> back = owned(new MemoryStream());
        comp->getState(back);
        stateBack.assign(back->getData(), (size_t)back->getSize());
        proc->setProcessing(false);
        comp->setActive(false);
        comp->terminate();
        return true;
    }

    void scene(Scene sc)
    {
        const DeviceType &t = *DeviceRegistry::find(sc.type);
        std::vector<float> hl, hr, rl, rr;
        std::string back, why;
        const bool ok = hosted(sc, hl, hr, back, why);
        check(ok, sc.bundle + " loads, takes its state as text and plays" + (ok ? "" : ": " + why));
        if (!ok) return;
        reference(sc, rl, rr);
        size_t diff = 0;
        double rms = 0;
        for (size_t i = 0; i < hl.size() && i < rl.size(); ++i)
        {
            diff += (hl[i] != rl[i]) + (hr[i] != rr[i]);
            rms += (double)hl[i] * hl[i];
        }
        rms = std::sqrt(rms / std::max<size_t>(1, hl.size()));
        check(hl.size() == rl.size() && diff == 0, sc.bundle + ": the plugin equals the device sample for sample (" + std::to_string(diff) + " differ of " +
                                                       std::to_string(hl.size() * 2) + ")");
        check(rms > 1e-3, sc.bundle + ": and it is not silence (RMS " + std::to_string(rms) + ")");
        // the state it reports: every parameter in the registry's text, the automated one where automation left it
        std::vector<double> after = sc.values;
        for (const auto &p : sc.points) after[(size_t)p.index] = valueFromNormalized(t.params[(size_t)p.index], p.norm);
        check(back == stateOf(sc, t, after), sc.bundle + ": its state reads back as the registry's text" + (sc.sampleLines.empty() ? "" : ", its drawn sound with it"));
    }

    // REQ-vst-7: a note the editor plays reaches the processor as a message and is heard at the next block
    double editorNotePeak(bool send, std::string &why)
    {
        const std::string path = std::string(ARSTRO_VST3_DIR) + "/ArstroPulsar.vst3";
        auto module = VST3::Hosting::Module::create(path, why);
        if (!module) return -1.0;
        const auto &factory = module->getFactory();
        VST3::Hosting::ClassInfo info;
        for (const auto &ci : factory.classInfos())
            if (ci.category() == kVstAudioEffectClass) info = ci;
        IPtr<HostApplication> host = owned(new HostApplication());
        auto comp = factory.createInstance<IComponent>(info.ID());
        if (!comp || comp->initialize(host) != kResultOk) { why = "the component did not initialise"; return -1.0; }
        FUnknownPtr<IAudioProcessor> proc(comp);
        FUnknownPtr<IConnectionPoint> cp(comp);
        if (!proc || !cp) { why = "no processor or connection point"; return -1.0; }
        SpeakerArrangement out = SpeakerArr::kStereo;
        ProcessSetup setup{kRealtime, kSample32, kBlockSize, kRate};
        proc->setBusArrangements(nullptr, 0, &out, 1);
        proc->setupProcessing(setup);
        comp->activateBus(kAudio, kOutput, 0, true);
        comp->activateBus(kEvent, kInput, 0, true);
        comp->setActive(true);
        proc->setProcessing(true);
        if (send)
        {
            IPtr<HostMessage> m = owned(new HostMessage());
            m->setMessageID("arstro.note");
            m->getAttributes()->setInt("pitch", 36);
            m->getAttributes()->setInt("velocity", 120);
            if (cp->notify(m) != kResultOk) { why = "notify refused the note"; return -1.0; }
            IPtr<HostMessage> bad = owned(new HostMessage());
            bad->setMessageID("arstro.note");
            bad->getAttributes()->setInt("pitch", 300);
            bad->getAttributes()->setInt("velocity", 120);
            if (cp->notify(bad) != kInvalidArgument) { why = "a pitch of 300 was accepted"; return -1.0; }
        }
        HostProcessData data;
        data.prepare(*comp, kBlockSize, kSample32);
        double peak = 0.0;
        for (int b = 0; b < 8; ++b)
        {
            data.numSamples = kBlockSize;
            data.inputEvents = nullptr;
            data.inputParameterChanges = nullptr;
            proc->process(data);
            for (int i = 0; i < kBlockSize; ++i) peak = std::max(peak, (double)std::fabs(data.outputs[0].channelBuffers32[0][i]));
        }
        proc->setProcessing(false);
        comp->setActive(false);
        comp->terminate();
        return peak;
    }
}

int main()
{
    // True Position (REQ-trueposition-7): an effect — two tones in, the source moved and the room widened off the
    // block's grid; the plugin hears its input bus and gives back what the device does to it
    {
        Scene sc;
        sc.type = "trueposition";
        sc.bundle = "ArstroTruePosition";
        sc.effect = true;
        const DeviceType &t = *DeviceRegistry::find("trueposition");
        for (const auto &p : t.params) sc.values.push_back(p.def);
        sc.values[(size_t)t.paramIndex("room.x")] = 7.0;
        sc.values[(size_t)t.paramIndex("source.x")] = -0.8;
        sc.points = {{5003, t.paramIndex("source.x"), 0.9}, {17777, t.paramIndex("room.z"), 0.3}};
        scene(sc);
    }
    // Pulsar (REQ-pulsar-4): the analog voice with its whole rack switched on — a supersaw chord released into the
    // delay and the reverb, the cutoff and the reverb's mix automated off the block's grid
    {
        Scene sc;
        sc.type = "pulsar";
        sc.bundle = "ArstroPulsar";
        const DeviceType &t = *DeviceRegistry::find("pulsar");
        for (const auto &p : t.params) sc.values.push_back(p.def);
        auto set = [&](const char *name, double v) { sc.values[(size_t)t.paramIndex(name)] = v; };
        for (const char *slot : {"dist", "vowel", "comp", "pump", "chorus", "delay", "reverb", "tone"}) set((std::string(slot) + ".on").c_str(), 1.0);
        set("osc1.unison", 7.0); set("osc2.level", 0.5); set("osc2.unison", 5.0); set("filter.cutoff", 3000.0); set("sub.level", 0.3);
        sc.notes = {{37, 57, 100, true}, {37, 60, 90, true}, {251, 64, 127, true}, {12345, 57, 0, false}, {12345, 60, 0, false},
                    {20011, 64, 0, false}, {30050, 45, 110, true}, {44444, 45, 0, false}};
        sc.points = {{4567, t.paramIndex("filter.cutoff"), 0.8}, {16001, t.paramIndex("reverb.mix"), 0.6}};
        scene(sc);
    }
    // Drum Factory (REQ-drumfactory-5): a sound drawn and carried in the state — a sweep from 220 Hz down to 55 Hz,
    // half a second — tuned to A1, played at A1, at A2 and in a chord off the grid, its fade moved mid-block
    {
        Scene sc;
        sc.type = "drumfactory";
        sc.bundle = "ArstroDrumFactory";
        const DeviceType &t = *DeviceRegistry::find("drumfactory");
        for (const auto &p : t.params) sc.values.push_back(p.def);
        sc.values[(size_t)t.paramIndex("root")] = 33;
        sc.values[(size_t)t.paramIndex("fade.start")] = 200;
        sc.values[(size_t)t.paramIndex("fade.length")] = 250;
        std::vector<float> drawn(24000);
        double ph = 0.0;
        for (size_t i = 0; i < drawn.size(); ++i)
        {
            ph += (55.0 + 165.0 * std::exp(-(double)i / 2400.0)) / 48000.0;
            drawn[i] = (float)(0.8 * std::sin(2.0 * M_PI * ph));
        }
        sc.sampleLines = arstro::vst3::sampleText(drawn, 48000.0);
        sc.notes = {{37, 33, 120, true}, {9001, 45, 100, true}, {20011, 33, 90, true}, {20011, 40, 90, true}, {30050, 38, 127, true}};
        sc.points = {{16001, t.paramIndex("fade.length"), 0.2}};
        scene(sc);
    }
    // the editor's pad: silence without it, the kick with it
    {
        std::string why;
        const double quiet = editorNotePeak(false, why), heard = editorNotePeak(true, why);
        if (!why.empty()) std::printf("    %s\n", why.c_str());
        check(why.empty() && quiet == 0.0 && heard > 0.05, "an editor's note (`arstro.note` by message) is heard: peak " + std::to_string(heard) + " where there was silence");
    }
    std::printf("\n%d failed\n", failures);
    return failures ? 1 : 0;
}
