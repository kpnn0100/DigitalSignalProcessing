#include "Device.h"
#include "DeviceKit.h"
#include "../base/AudioConfig.h"
#include "../effects/Chorus.h"
#include "../effects/Compressor.h"
#include "../effects/MultibandCompressor.h"
#include "../effects/Bitcrusher.h"
#include "../effects/Phaser.h"
#include "../effects/Shaper.h"
#include "../effects/Vowel.h"
#include "../effects/Flanger.h"
#include "../effects/Imager.h"
#include "../effects/Overdrive.h"
#include "../effects/Repeater.h"
#include "../equalizer/ParametricEQ.h"
#include "../equalizer/StateVariableFilter.h"
#include "../instrument/BasicSynth.h"
#include "../reverb/Reverb.h"
#include "../functional/MonotoneCurve.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace arstro
{
    // ── ParamSpec / DeviceType / Device ─────────────────────────────────────────────────────

    double ParamSpec::clamp(double v) const
    {
        if (!std::isfinite(v)) return def;
        const double lo = isChoice() ? 0.0 : min;
        const double hi = isChoice() ? (double)choices.size() - 1.0 : max;
        v = std::clamp(v, lo, hi);
        return (integer || isChoice()) ? std::round(v) : v;
    }

    int DeviceType::paramIndex(const std::string &n) const
    {
        for (size_t i = 0; i < params.size(); ++i)
            if (params[i].name == n) return (int)i;
        return -1;
    }

    int DeviceType::readingIndex(const std::string &n) const
    {
        for (size_t i = 0; i < readings.size(); ++i)
            if (readings[i].name == n) return (int)i;
        return -1;
    }

    Device::Device(const DeviceType &type) : mType(&type)
    {
        for (const auto &p : type.params) mValues.push_back(p.clamp(p.def));
    }

    double Device::param(int index) const
    {
        return (index >= 0 && index < (int)mValues.size()) ? mValues[index] : 0.0;
    }

    bool Device::setParam(int index, double value)
    {
        if (index < 0 || index >= (int)mValues.size()) return false;
        mValues[index] = mType->params[index].clamp(value);
        apply(index, mValues[index]);
        return true;
    }

    bool Device::setParam(const std::string &name, double value) { return setParam(mType->paramIndex(name), value); }

    void Device::applyAll()
    {
        for (int i = 0; i < (int)mValues.size(); ++i) apply(i, mValues[i]);
    }

    namespace
    {
        using namespace devicekit;

        // ── instruments ─────────────────────────────────────────────────────────────────────

        const std::vector<std::string> kWaves = {"sine", "saw", "square", "triangle"};
        const std::vector<std::string> kModes = {"lowpass", "bandpass", "highpass", "notch"};

        void oscBindings(std::vector<Binding<BasicSynth::Params>> &b, const std::string &k,
                         BasicSynth::Osc BasicSynth::Params::*o, const BasicSynth::Osc &d)
        {
            using P = BasicSynth::Params;
            b.push_back({choice(k + ".wave", "Wave", kWaves, (int)d.wave), [o](P &p, double v) { (p.*o).wave = (BasicSynth::Wave)(int)v; }});
            b.push_back({num(k + ".octave", "Octave", "oct", -3, 3, d.octave, false, true), [o](P &p, double v) { (p.*o).octave = (int)v; }});
            b.push_back({num(k + ".semi", "Semi", "st", -12, 12, d.semi, false, true), [o](P &p, double v) { (p.*o).semi = v; }});
            b.push_back({num(k + ".fine", "Fine", "ct", -100, 100, d.fine), [o](P &p, double v) { (p.*o).fine = v; }});
            b.push_back({num(k + ".level", "Level", "", 0, 1, d.level), [o](P &p, double v) { (p.*o).level = v; }});
            b.push_back({num(k + ".voices", "Unison", "", 1, 5, d.voices, false, true), [o](P &p, double v) { (p.*o).voices = (int)v; }});
            b.push_back({num(k + ".detune", "Detune", "ct", 0, 100, d.detune), [o](P &p, double v) { (p.*o).detune = v; }});
            b.push_back({num(k + ".width", "Width", "ct", 0, 50, d.width), [o](P &p, double v) { (p.*o).width = v; }}); // REQ-synth2-6
        }
        void envBindings(std::vector<Binding<BasicSynth::Params>> &b, const std::string &k,
                         BasicSynth::Env BasicSynth::Params::*e, const BasicSynth::Env &d)
        {
            using P = BasicSynth::Params;
            b.push_back({num(k + ".attack", "Attack", "ms", 0, 10000, d.attack, true), [e](P &p, double v) { (p.*e).attack = v; }});
            b.push_back({num(k + ".decay", "Decay", "ms", 0, 10000, d.decay, true), [e](P &p, double v) { (p.*e).decay = v; }});
            b.push_back({num(k + ".sustain", "Sustain", "", 0, 1, d.sustain), [e](P &p, double v) { (p.*e).sustain = v; }});
            b.push_back({num(k + ".release", "Release", "ms", 0, 10000, d.release, true), [e](P &p, double v) { (p.*e).release = v; }});
        }

        // ── the wavetable synth (REQ-wavetable-3): BasicSynth with a table in each oscillator's place ──

        const std::vector<std::string> kTables = {"basic", "pulse", "harmonics", "formant", "sync", "fold", "sample"};

        BasicSynth::Params wavetableDefaults()
        {
            BasicSynth::Params p;
            p.osc1.table = 0;          // Basic, toward the saw
            p.osc1.position = 0.66;
            p.osc1.posEnv = 0.0;
            p.osc1.voices = 3;
            p.osc1.detune = 12.0;
            p.osc1.width = 10.0;
            p.osc2.table = 2;          // Harmonics, silent until raised
            p.osc2.position = 0.3;
            p.osc2.level = 0.0;
            p.osc2.octave = -1;
            p.osc2.fine = 0.0;
            p.cutoff = 6000.0;
            p.envAmount = 1.0;
            return p;
        }

        void tableOscBindings(std::vector<Binding<BasicSynth::Params>> &b, const std::string &k,
                              BasicSynth::Osc BasicSynth::Params::*o, const BasicSynth::Osc &d)
        {
            using P = BasicSynth::Params;
            b.push_back({choice(k + ".table", "Table", kTables, d.table), [o](P &p, double v) { (p.*o).table = (int)v; }});
            b.push_back({num(k + ".position", "Position", "", 0, 1, d.position), [o](P &p, double v) { (p.*o).position = v; }});
            b.push_back({num(k + ".posenv", "Env > Position", "", -1, 1, d.posEnv), [o](P &p, double v) { (p.*o).posEnv = v; }});
            b.push_back({num(k + ".octave", "Octave", "oct", -3, 3, d.octave, false, true), [o](P &p, double v) { (p.*o).octave = (int)v; }});
            b.push_back({num(k + ".semi", "Semi", "st", -12, 12, d.semi, false, true), [o](P &p, double v) { (p.*o).semi = v; }});
            b.push_back({num(k + ".fine", "Fine", "ct", -100, 100, d.fine), [o](P &p, double v) { (p.*o).fine = v; }});
            b.push_back({num(k + ".level", "Level", "", 0, 1, d.level), [o](P &p, double v) { (p.*o).level = v; }});
            b.push_back({num(k + ".voices", "Unison", "", 1, 5, d.voices, false, true), [o](P &p, double v) { (p.*o).voices = (int)v; }});
            b.push_back({num(k + ".detune", "Detune", "ct", 0, 100, d.detune), [o](P &p, double v) { (p.*o).detune = v; }});
            b.push_back({num(k + ".width", "Width", "ct", 0, 50, d.width), [o](P &p, double v) { (p.*o).width = v; }});
        }

        const std::vector<Binding<BasicSynth::Params>> &wavetableBindings()
        {
            using P = BasicSynth::Params;
            static const std::vector<Binding<P>> b = [] {
                const P d = wavetableDefaults();
                std::vector<Binding<P>> v;
                tableOscBindings(v, "osc1", &P::osc1, d.osc1);
                tableOscBindings(v, "osc2", &P::osc2, d.osc2);
                v.push_back({num("noise", "Noise", "", 0, 1, d.noise), [](P &p, double x) { p.noise = x; }});
                v.push_back({choice("filter.mode", "Mode", kModes, (int)d.filterMode), [](P &p, double x) { p.filterMode = (StateVariableFilter::Mode)(int)x; }});
                v.push_back({num("filter.cutoff", "Cutoff", "Hz", 20, 20000, d.cutoff, true), [](P &p, double x) { p.cutoff = x; }});
                v.push_back({num("filter.res", "Resonance", "", 0, 1, d.resonance), [](P &p, double x) { p.resonance = x; }});
                v.push_back({num("filter.env", "Env Amount", "oct", -8, 8, d.envAmount), [](P &p, double x) { p.envAmount = x; }});
                v.push_back({num("filter.keytrack", "Key Track", "", 0, 1, d.keytrack), [](P &p, double x) { p.keytrack = x; }});
                envBindings(v, "fenv", &P::filterEnv, d.filterEnv);
                envBindings(v, "amp", &P::ampEnv, d.ampEnv);
                v.push_back({num("volume", "Volume", "dB", -60, 6, d.volumeDb), [](P &p, double x) { p.volumeDb = x; }});
                v.push_back({num("velocity", "Velocity", "", 0, 1, d.velocity), [](P &p, double x) { p.velocity = x; }});
                v.push_back({choice("voice.mode", "Voice Mode", {"poly", "mono", "legato"}, (int)d.mode), [](P &p, double x) { p.mode = (BasicSynth::Mode)(int)x; }});
                v.push_back({num("voice.glide", "Glide", "ms", 0, 2000, d.glide), [](P &p, double x) { p.glide = x; }});
                v.push_back({num("voice.bend", "Bend Range", "st", 0, 24, d.bendRange, false, true), [](P &p, double x) { p.bendRange = x; }});
                v.push_back({num("vibrato.depth", "Vibrato", "st", 0, 2, d.vibrato), [](P &p, double x) { p.vibrato = x; }});
                v.push_back({num("vibrato.rate", "Vibrato Rate", "Hz", 0.1, 20, d.vibratoRate, true), [](P &p, double x) { p.vibratoRate = x; }});
                return v;
            }();
            return b;
        }

        class WavetableDevice : public Device
        {
        public:
            explicit WavetableDevice(const DeviceType &t) : Device(t), mP(wavetableDefaults()) { mSynth.setParams(mP); applyAll(); }
            void process(Sample *const *io, int channels, int frames) override { mSynth.render(io, channels, frames); }
            void noteOn(int n, int v) override { mSynth.noteOn(n, v); }
            void noteOff(int n) override { mSynth.noteOff(n); }
            void allNotesOff() override { mSynth.allNotesOff(); }
            void pitchBend(double a) override { mSynth.pitchBend(a); }
            void modWheel(double a) override { mSynth.modWheel(a); }
            void reset() override { mSynth.reset(); }
            int activeVoices() const override { return mSynth.activeVoices(); }
            // REQ-wavetable-3: a sound given is cut into cycles — the "sample" table
            void setSample(const float *x, long long frames, int channels, double) override
            {
                std::vector<float> mono((size_t)std::max(0LL, frames));
                const int c = std::max(1, channels);
                for (long long i = 0; i < frames; ++i)
                {
                    double sum = 0;
                    for (int k = 0; k < c; ++k) sum += x[(size_t)(i * c + k)];
                    mono[(size_t)i] = (float)(sum / c);
                }
                mSynth.setWavetable(mono.data(), frames);
            }

        protected:
            void apply(int i, double v) override
            {
                wavetableBindings()[i].set(mP, v);
                mSynth.setParams(mP);
            }

        private:
            BasicSynth mSynth;
            BasicSynth::Params mP;
        };

        // ── effects: a SignalProcessor and its bindings ─────────────────────────────────────

        template <class Proc> class EffectDevice : public Device
        {
        public:
            EffectDevice(const DeviceType &t, const std::vector<Binding<Proc>> &b) : Device(t), mB(b) { applyAll(); }
            void process(Sample *const *io, int channels, int frames) override { runOf(mProc, io, channels, frames, 0); }
            void reset() override { resetOf(mProc, 0); }
            void setKey(const Sample *const *key, int channels) override { keyOf(mProc, key, channels, 0); }
            int latency() const override { return latencyOf(mProc, 0); }
            void setSample(const float *x, long long frames, int channels, double rate) override { sampleOf(mProc, x, frames, channels, rate, 0); }
            double reading(int i) const override { return readingOf(mProc, i, 0); }
            void setTransport(const Transport &t) override { transportOf(mProc, t, 0); }

        protected:
            void apply(int i, double v) override { mB[i].set(mProc, v); }

        private:
            // What a processor has, it is used for — found by its members, not listed by type (N34: an effect that
            // links its channels takes the whole frame; one that clears its memory resets; one with a delay says it)
            template <class Q> static auto resetOf(Q &p, int) -> decltype(p.reset(), void()) { p.reset(); }
            template <class Q> static void resetOf(Q &, long) {}
            template <class Q> static auto runOf(Q &p, Sample *const *io, int channels, int frames, int) -> decltype(p.process(io, channels, frames), void())
            {
                p.process(io, channels, frames);
            }
            template <class Q> static void runOf(Q &p, Sample *const *io, int channels, int frames, long) { runChannels(p, io, channels, frames); }
            template <class Q> static auto keyOf(Q &p, const Sample *const *key, int channels, int) -> decltype(p.setKey(key, channels), void()) { p.setKey(key, channels); }
            template <class Q> static void keyOf(Q &, const Sample *const *, int, long) {}
            // REQ-device-8: an effect with a lookahead says how far its output lags; the rest are latency-free
            template <class Q> static auto latencyOf(const Q &p, int) -> decltype(p.latency(), 0) { return p.latency(); }
            template <class Q> static int latencyOf(const Q &, long) { return 0; }
            // REQ-fx-convolution-1: an effect that plays a recording (an impulse response) is handed it as a sample
            template <class Q> static auto sampleOf(Q &p, const float *x, long long f, int c, double r, int) -> decltype(p.setSample(x, f, c, r), void()) { p.setSample(x, f, c, r); }
            template <class Q> static void sampleOf(Q &, const float *, long long, int, double, long) {}
            // REQ-device-11: an effect that measures says what it measured
            template <class Q> static auto readingOf(const Q &p, int i, int) -> decltype(p.reading(i), 0.0) { return p.reading(i); }
            template <class Q> static double readingOf(const Q &, int, long) { return 0.0; }
            // REQ-device-12: an effect that follows the song's beat is told where the song is
            template <class Q> static auto transportOf(Q &p, const Transport &t, int) -> decltype(p.setTransport(t.sample, t.samplesPerBeat, t.beatOffset), void())
            {
                p.setTransport(t.sample, t.samplesPerBeat, t.beatOffset);
            }
            template <class Q> static void transportOf(Q &, const Transport &, long) {}
            Proc mProc;
            const std::vector<Binding<Proc>> &mB;
        };

        // REQ-fx-multiband-1: three bands, each its own compressor
        const std::vector<Binding<MultibandCompressor>> &multibandBindings()
        {
            using M = MultibandCompressor;
            static const std::vector<Binding<M>> b = [] {
                std::vector<Binding<M>> v;
                v.push_back({num("low.split", "Low Split", "Hz", 20, 1000, 200, true), [](M &m, double x) { m.setSplits(x, m.highSplit()); }});
                v.push_back({num("high.split", "High Split", "Hz", 500, 12000, 2500, true), [](M &m, double x) { m.setSplits(m.lowSplit(), x); }});
                const char *names[3] = {"low", "mid", "high"}, *labels[3] = {"Low", "Mid", "High"};
                for (int k = 0; k < 3; ++k)
                {
                    const std::string n = names[k];
                    v.push_back({num(n + ".threshold", std::string(labels[k]) + " Threshold", "dB", -60, 0, -20), [k](M &m, double x) { m.setThresholdDb(k, x); }});
                    v.push_back({num(n + ".ratio", std::string(labels[k]) + " Ratio", ":1", 1, 20, 3, true), [k](M &m, double x) { m.setRatio(k, x); }});
                    v.push_back({num(n + ".gain", std::string(labels[k]) + " Gain", "dB", -24, 24, 0), [k](M &m, double x) { m.setGainDb(k, x); }});
                }
                v.push_back({num("attack", "Attack", "ms", 0.1, 200, 10, true), [](M &m, double x) { m.setAttackMs(x); }});
                v.push_back({num("release", "Release", "ms", 5, 2000, 150, true), [](M &m, double x) { m.setReleaseMs(x); }});
                v.push_back({num("output", "Output", "dB", -24, 24, 0), [](M &m, double x) { m.setOutputDb(x); }});
                return v;
            }();
            return b;
        }

        // REQ-fx-bitcrusher-1: fewer bits, a lower rate
        const std::vector<Binding<Bitcrusher>> &bitcrusherBindings()
        {
            static const std::vector<Binding<Bitcrusher>> b = {
                {num("bits", "Bits", "", 1, 24, 8, false, true), [](Bitcrusher &c, double x) { c.setBits(x); }},
                {num("rate", "Rate", "Hz", 100, 96000, 96000, true), [](Bitcrusher &c, double x) { c.setRate(x); }},
                {num("mix", "Mix", "", 0, 1, 1), [](Bitcrusher &c, double x) { c.setMix(x); }},
                {num("output", "Output", "dB", -24, 12, 0), [](Bitcrusher &c, double x) { c.setOutputDb(x); }},
            };
            return b;
        }

        // REQ-fx-shaper-1: a volume shaped by the song's beat
        const std::vector<Binding<Shaper>> &shaperBindings()
        {
            static const std::vector<Binding<Shaper>> b = {
                {choice("rate", "Rate", {"1/1", "1/2", "1/4", "1/8", "1/16", "1/32", "1/4T", "1/8T", "1/16T", "1/4D", "1/8D"}, 3),
                 [](Shaper &p, double x) { p.setRate((int)x); }},
                {choice("shape", "Shape", {"sine", "triangle", "saw down", "saw up", "square", "pump"}, 5), [](Shaper &p, double x) { p.setShape((int)x); }},
                {num("depth", "Depth", "", 0, 1, 0.8), [](Shaper &p, double x) { p.setDepth(x); }},
                {num("phase", "Phase", "", 0, 1, 0), [](Shaper &p, double x) { p.setPhase(x); }},
                {num("stereo", "Stereo", "", 0, 0.5, 0), [](Shaper &p, double x) { p.setStereo(x); }},
                {num("smooth", "Smooth", "ms", 0, 20, 2), [](Shaper &p, double x) { p.setSmoothMs(x); }},
            };
            return b;
        }

        // REQ-fx-vowel-1: a sound shaped like a voice saying a vowel
        const std::vector<Binding<Vowel>> &vowelBindings()
        {
            static const std::vector<Binding<Vowel>> b = {
                {num("vowel", "Vowel", "", 0, 4, 0), [](Vowel &p, double x) { p.setVowel(x); }},
                {num("shift", "Shift", "st", -12, 12, 0), [](Vowel &p, double x) { p.setShift(x); }},
                {num("resonance", "Resonance", "", 0.5, 4, 1), [](Vowel &p, double x) { p.setResonance(x); }},
                {num("glide", "Glide", "ms", 0, 200, 20), [](Vowel &p, double x) { p.setGlideMs(x); }},
                {num("mix", "Mix", "", 0, 1, 1), [](Vowel &p, double x) { p.setMix(x); }},
                {num("output", "Output", "dB", -24, 24, 6), [](Vowel &p, double x) { p.setOutputDb(x); }},
            };
            return b;
        }

        // REQ-fx-phaser-1: notches swept by an LFO
        const std::vector<Binding<Phaser>> &phaserBindings()
        {
            static const std::vector<Binding<Phaser>> b = {
                {num("rate", "Rate", "Hz", 0.01, 10, 0.5, true), [](Phaser &p, double x) { p.setRateHz(x); }},
                {num("center", "Center", "Hz", 100, 8000, 800, true), [](Phaser &p, double x) { p.setCenterHz(x); }},
                {num("depth", "Depth", "oct", 0, 4, 2), [](Phaser &p, double x) { p.setDepthOct(x); }},
                {num("stages", "Stages", "", 2, 12, 4, false, true), [](Phaser &p, double x) { p.setStages((int)x); }},
                {num("feedback", "Feedback", "", -0.9, 0.9, 0.3), [](Phaser &p, double x) { p.setFeedback(x); }},
                {num("stereo", "Stereo", "deg", 0, 180, 90), [](Phaser &p, double x) { p.setStereoDeg(x); }},
                {num("mix", "Mix", "", 0, 1, 0.5), [](Phaser &p, double x) { p.setMix(x); }},
            };
            return b;
        }

        // REQ-fx-flanger-1: a short delay swept and fed back
        const std::vector<Binding<Flanger>> &flangerBindings()
        {
            static const std::vector<Binding<Flanger>> b = {
                {num("delay", "Delay", "ms", 0.05, 10, 1, true), [](Flanger &f, double x) { f.setDelayMs(x); }},
                {num("depth", "Depth", "ms", 0, 10, 3), [](Flanger &f, double x) { f.setDepthMs(x); }},
                {num("rate", "Rate", "Hz", 0.01, 10, 0.25, true), [](Flanger &f, double x) { f.setRateHz(x); }},
                {num("feedback", "Feedback", "", -0.95, 0.95, 0.5), [](Flanger &f, double x) { f.setFeedback(x); }},
                {num("stereo", "Stereo", "deg", 0, 180, 90), [](Flanger &f, double x) { f.setStereoDeg(x); }},
                {num("mix", "Mix", "", 0, 1, 0.5), [](Flanger &f, double x) { f.setMix(x); }},
            };
            return b;
        }

        // REQ-fx-imager-1: wider or narrower, mono below a frequency
        const std::vector<Binding<Imager>> &imagerBindings()
        {
            static const std::vector<Binding<Imager>> b = {
                {num("width", "Width", "%", 0, 200, 100), [](Imager &m, double x) { m.setWidth(x); }},
                {choice("mono", "Mono Bass", {"off", "on"}, 0), [](Imager &m, double x) { m.setMono(x > 0.5); }},
                {num("frequency", "Mono Below", "Hz", 40, 500, 120, true), [](Imager &m, double x) { m.setMonoHz(x); }},
            };
            return b;
        }

        const std::vector<Binding<ParametricEQ>> &eqBindings()
        {
            using E = ParametricEQ;
            static const std::vector<Binding<E>> b = [] {
                std::vector<Binding<E>> v;
                const std::vector<std::string> onOff = {"off", "on"};
                auto freq = [](int band) { return [band](E &e, double x) { e.band(band).setFrequency(x); }; };
                auto gain = [](int band) { return [band](E &e, double x) { e.band(band).setGainDb(x); }; };
                auto q = [](int band) { return [band](E &e, double x) { e.band(band).setQ(x); }; };
                v.push_back({choice("lowcut.on", "Low Cut", onOff, 0), [](E &e, double x) { e.setBandEnabled(E::LowCut, x > 0.5); }});
                v.push_back({num("lowcut.freq", "Low Cut", "Hz", 20, 1000, 30, true), freq(E::LowCut)});
                v.push_back({num("lowshelf.freq", "Low Shelf", "Hz", 20, 1000, 100, true), freq(E::LowShelf)});
                v.push_back({num("lowshelf.gain", "Low Shelf", "dB", -18, 18, 0), gain(E::LowShelf)});
                const int peaks[3] = {E::Peak1, E::Peak2, E::Peak3};
                const double hz[3] = {250, 1000, 4000};
                for (int k = 0; k < 3; ++k)
                {
                    const std::string n = "peak" + std::to_string(k + 1);
                    v.push_back({num(n + ".freq", "Peak " + std::to_string(k + 1), "Hz", 20, 20000, hz[k], true), freq(peaks[k])});
                    v.push_back({num(n + ".gain", "Gain", "dB", -18, 18, 0), gain(peaks[k])});
                    v.push_back({num(n + ".q", "Q", "", 0.1, 10, 1, true), q(peaks[k])});
                }
                v.push_back({num("highshelf.freq", "High Shelf", "Hz", 1000, 20000, 8000, true), freq(E::HighShelf)});
                v.push_back({num("highshelf.gain", "High Shelf", "dB", -18, 18, 0), gain(E::HighShelf)});
                v.push_back({choice("highcut.on", "High Cut", onOff, 0), [](E &e, double x) { e.setBandEnabled(E::HighCut, x > 0.5); }});
                v.push_back({num("highcut.freq", "High Cut", "Hz", 1000, 20000, 18000, true), freq(E::HighCut)});
                return v;
            }();
            return b;
        }

        const std::vector<Binding<Reverb>> &reverbBindings()
        {
            static const std::vector<Binding<Reverb>> b = {
                {num("size", "Size", "ms", 10, 300, 100, true), [](Reverb &r, double x) { r.setDelayInMs(x); }},
                {num("decay", "Decay", "ms", 100, 10000, 1500, true), [](Reverb &r, double x) { r.setDecayInMs(x); }},
                {num("lowcut", "Low Cut", "Hz", 20, 2000, 100, true), [](Reverb &r, double x) { r.setLowCutFrequency(x); }},
                {num("highcut", "High Cut", "Hz", 1000, 20000, 8000, true), [](Reverb &r, double x) { r.setHighCutFrequency(x); }},
                {num("width", "Width", "", 0, 1, 0.6), [](Reverb &r, double x) { r.setWidth(x); }},
                {num("mix", "Mix", "", 0, 1, 0.25), [](Reverb &r, double x) { r.setMix(x); }},
            };
            return b;
        }

        const std::vector<Binding<Repeater>> &delayBindings()
        {
            static const std::vector<Binding<Repeater>> b = {
                {num("time", "Time", "ms", 1, 2000, 375, true), [](Repeater &r, double x) { r.setDelayMs(x); }},
                {num("feedback", "Feedback", "", 0, 0.95, 0.4), [](Repeater &r, double x) { r.setFeedback(x); }},
                {num("tone", "Tone", "Hz", 200, 20000, 4000, true), [](Repeater &r, double x) { r.setToneCutoffHz(x); }},
                {num("mix", "Mix", "", 0, 1, 0.3), [](Repeater &r, double x) { r.setMix(x); }},
            };
            return b;
        }

        const std::vector<Binding<Chorus>> &chorusBindings()
        {
            static const std::vector<Binding<Chorus>> b = {
                {num("rate", "Rate", "Hz", 0.05, 10, 1.5, true), [](Chorus &c, double x) { c.setRateHz(x); }},
                {num("depth", "Depth", "ms", 0, 10, 3), [](Chorus &c, double x) { c.setDepthMs(x); }},
                {num("delay", "Delay", "ms", 1, 40, 12), [](Chorus &c, double x) { c.setBaseDelayMs(x); }},
                {num("mix", "Mix", "", 0, 1, 0.5), [](Chorus &c, double x) { c.setMix(x); }},
            };
            return b;
        }

        const std::vector<Binding<Overdrive>> &driveBindings()
        {
            static const std::vector<Binding<Overdrive>> b = {
                {num("drive", "Drive", "x", 1, 50, 2, true), [](Overdrive &o, double x) { o.setDrive(x); }},
                {num("tone", "Tone", "Hz", 500, 20000, 5000, true), [](Overdrive &o, double x) { o.setToneHz(x); }},
                {num("level", "Level", "dB", -24, 12, 0), [](Overdrive &o, double x) { o.setLevel(lin(x)); }},
            };
            return b;
        }

        /** The Filter effect: the synth's SVF on a strip, with a dry/wet mix. */
        class FilterDevice : public Device
        {
        public:
            explicit FilterDevice(const DeviceType &t) : Device(t) { applyAll(); }
            void process(Sample *const *io, int channels, int frames) override
            {
                const int n = std::min(channels, AudioConfig::instance().channelCount());
                // frame by frame, every channel of a frame together: the filter's parameter ramp is ONE clock, and run
                // a channel at a time it reached a different point of that ramp in each channel by the block's length —
                // so a render changed with how a host cut time whenever the cutoff was moving (found by Pulsar's
                // chopping test, REQ-pulsar-3: 1086 samples differed)
                for (int i = 0; i < frames; ++i)
                    for (int c = 0; c < n; ++c)
                    {
                        const Sample x = io[c][i];
                        io[c][i] = mMix * mSvf.out(x, c) + (1.0 - mMix) * x; // (R2) dry/wet
                    }
            }
            void reset() override { mSvf.reset(); }

        protected:
            void apply(int i, double v) override
            {
                switch (i)
                {
                case 0: mSvf.setMode((StateVariableFilter::Mode)(int)v); break;
                case 1: mSvf.setCutoff(v); break;
                case 2: mSvf.setResonance(v); break;
                default: mMix = v; break;
                }
            }

        private:
            StateVariableFilter mSvf;
            Sample mMix = 1.0;
        };

        template <class Proc>
        DeviceType effectType(const std::string &name, const std::string &label, const std::string &summary,
                              const std::vector<Binding<Proc>> &(*bindings)())
        {
            DeviceType t;
            t.name = name; t.label = label; t.summary = summary;
            t.kind = DeviceKind::Effect;
            t.params = specsOf(bindings());
            t.create = [bindings](const DeviceType &self) -> std::unique_ptr<Device> {
                return std::make_unique<EffectDevice<Proc>>(self, bindings());
            };
            return t;
        }

    }

    namespace
    {
        // Pulsar's PARTS (REQ-device-14, 2026-12-03): the analog voice, the wavetable layer and the thirteen effects of its
        // rack — whole devices inside Pulsar, never devices of their own (the user: "remove all other plugin beside
        // pulsar"). Listed here so Pulsar is built from them as it always was; `DeviceRegistry` does not offer them.
        const std::vector<DeviceType> &partTypes()
        {
            static const std::vector<DeviceType> all = [] {
                std::vector<DeviceType> v;

                DeviceType wavetable; // REQ-wavetable-3
                wavetable.name = "wavetable"; wavetable.label = "Wavetable"; wavetable.kind = DeviceKind::Instrument;
                wavetable.summary = "Two wavetable oscillators — six built-in tables, or a sound of 2048-point cycles — moved through by a position "
                                    "and the filter envelope; band-limited at every pitch; a resonant filter, two envelopes; 16 voices.";
                wavetable.params = specsOf(wavetableBindings());
                wavetable.takesSample = true;
                wavetable.groupLabels = {{"osc1", "Oscillator 1"}, {"osc2", "Oscillator 2"}, {"filter", "Filter"},
                                         {"fenv", "Filter Envelope"}, {"amp", "Amplifier"}, {"", "Mix & Output"},
                                         {"voice", "Voice"}, {"vibrato", "Vibrato"}};
                wavetable.create = [](const DeviceType &self) -> std::unique_ptr<Device> { return std::make_unique<WavetableDevice>(self); };
                v.push_back(wavetable);

                v.push_back(effectType<ParametricEQ>("eq", "EQ", "Low cut, low shelf, three peaks, high shelf, high cut.", &eqBindings));
                v.push_back(effectType<Imager>("imager", "Imager", "Wider or narrower, and mono below a frequency: mid and side, the side scaled, its lows taken away.", &imagerBindings)); // REQ-fx-imager-1
                v.push_back(effectType<Flanger>("flanger", "Flanger", "A short delay swept by an LFO and fed back: a comb whose teeth sweep.", &flangerBindings)); // REQ-fx-flanger-1
                v.push_back(effectType<Vowel>("vowel", "Vowel", "A sound shaped like a voice saying a vowel: three formant band-passes morphing through A, E, I, O, U — a bright synth through it reads as a vocal chop.", &vowelBindings)); // REQ-fx-vowel-1
                v.push_back(effectType<Shaper>("shaper", "Shaper", "A volume shaped by the song's beat: a tempo-synced LFO — a sine, triangle, saw, square or pump, a note value long — turning the sound down and up.", &shaperBindings)); // REQ-fx-shaper-1
                v.push_back(effectType<Phaser>("phaser", "Phaser", "Notches swept by an LFO: first-order all-passes fed back, mixed with the dry sound.", &phaserBindings)); // REQ-fx-phaser-1
                v.push_back(effectType<Bitcrusher>("bitcrusher", "Bitcrusher", "Fewer bits and a lower rate: each sample rounded to a coarser grid, held for longer.", &bitcrusherBindings)); // REQ-fx-bitcrusher-1
                v.push_back(effectType<MultibandCompressor>("multiband", "Multiband", "Three bands split by Linkwitz-Riley crossovers, each compressed alone; flat when nothing is.", &multibandBindings)); // REQ-fx-multiband-1
                v.push_back(effectType<Reverb>("reverb", "Reverb", "Feedback-delay-network reverb, decorrelated stereo.", &reverbBindings));
                v.push_back(effectType<Repeater>("delay", "Delay", "Feedback echo, each repeat darker.", &delayBindings));
                v.push_back(effectType<Chorus>("chorus", "Chorus", "LFO-modulated short delay.", &chorusBindings));
                v.push_back(effectType<Overdrive>("drive", "Drive", "tanh waveshaper with a tone low-pass.", &driveBindings));

                DeviceType filter;
                filter.name = "filter"; filter.label = "Filter"; filter.kind = DeviceKind::Effect;
                filter.summary = "The synth's resonant state-variable filter, with a dry/wet mix.";
                filter.params = {choice("mode", "Mode", kModes, 0), num("cutoff", "Cutoff", "Hz", 20, 20000, 1000, true),
                                 num("res", "Resonance", "", 0, 1, 0.3), num("mix", "Mix", "", 0, 1, 1)};
                filter.create = [](const DeviceType &self) -> std::unique_ptr<Device> { return std::make_unique<FilterDevice>(self); };
                v.push_back(filter);
                return v;
            }();
            return all;
        }

        std::unique_ptr<Device> createPart(const std::string &name)
        {
            for (const auto &t : partTypes())
                if (t.name == name) return t.create(t);
            return nullptr;
        }
    }


    // DeviceRegistry::types(), find() and create() — the instruments and effects OFFERED — are not this library's: a host
    // defines them, its CATALOG (the arstro umbrella generates one from its list of instruments; this repo's tests use
    // unittest/TestCatalog.cpp, which offers nothing). REQ-device-14 amended (2026-12-04).


    const DeviceType *DeviceRegistry::part(const std::string &name)
    {
        for (const auto &t : partTypes())
            if (t.name == name) return &t;
        return nullptr;
    }

}
