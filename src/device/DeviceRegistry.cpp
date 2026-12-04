#include "Device.h"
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
#include "../instrument/AnalogSynth.h"
#include "../instrument/DrumFactory.h"
#include "../reverb/Reverb.h"
#include "../space/TruePosition.h"
#include "../equalizer/Prism.h"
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
        // (R1) dB → linear amplitude
        double lin(double db) { return std::pow(10.0, db / 20.0); }

        ParamSpec num(const std::string &name, const std::string &label, const std::string &unit, double lo,
                      double hi, double def, bool logScale = false, bool integer = false)
        {
            ParamSpec p;
            p.name = name; p.label = label; p.unit = unit;
            p.min = lo; p.max = hi; p.def = def;
            p.logScale = logScale; p.integer = integer;
            return p;
        }
        ParamSpec choice(const std::string &name, const std::string &label, std::vector<std::string> values, int def)
        {
            ParamSpec p;
            p.name = name; p.label = label;
            p.choices = std::move(values);
            p.min = 0; p.max = (double)p.choices.size() - 1; p.def = def;
            return p;
        }

        /** One parameter and how it reaches its DSP object. */
        template <class T> struct Binding
        {
            ParamSpec spec;
            std::function<void(T &, double)> set;
        };
        template <class T> std::vector<ParamSpec> specsOf(const std::vector<Binding<T>> &b)
        {
            std::vector<ParamSpec> out;
            for (const auto &x : b) out.push_back(x.spec);
            return out;
        }

        /** Run every channel the library is configured for through a per-sample processor. Channel by
         *  channel, as the library's own block path does (reverb/README.md "why decorrelation"). */
        void runChannels(SignalProcessor &p, Sample *const *io, int channels, int frames)
        {
            const int n = std::min(channels, AudioConfig::instance().channelCount());
            for (int c = 0; c < n; ++c) p.processBlock(io[c], frames, c);
        }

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

        // ── the analog synth (REQ-analog-6) ──

        const std::vector<Binding<AnalogSynth::Params>> &analogBindings()
        {
            using P = AnalogSynth::Params;
            static const std::vector<Binding<P>> b = [] {
                const P d;
                std::vector<Binding<P>> v;
                for (int k = 0; k < 2; ++k)
                {
                    const std::string o = k == 0 ? "osc1" : "osc2";
                    const AnalogSynth::Osc &od = k == 0 ? d.osc1 : d.osc2;
                    auto osc = [k](P &p) -> AnalogSynth::Osc & { return k == 0 ? p.osc1 : p.osc2; };
                    v.push_back({choice(o + ".wave", "Wave", {"saw", "pulse", "triangle", "sine"}, od.wave), [osc](P &p, double x) { osc(p).wave = (AnalogSynth::Wave)(int)x; }});
                    v.push_back({num(o + ".octave", "Octave", "oct", -3, 3, od.octave, false, true), [osc](P &p, double x) { osc(p).octave = (int)x; }});
                    v.push_back({num(o + ".semi", "Semitone", "st", -12, 12, od.semi, false, true), [osc](P &p, double x) { osc(p).semi = x; }});
                    v.push_back({num(o + ".fine", "Fine", "ct", -100, 100, od.fine), [osc](P &p, double x) { osc(p).fine = x; }});
                    v.push_back({num(o + ".level", "Level", "", 0, 1, od.level), [osc](P &p, double x) { osc(p).level = x; }});
                    v.push_back({num(o + ".width", "Pulse Width", "", 0.05, 0.95, od.width), [osc](P &p, double x) { osc(p).width = x; }});
                    v.push_back({num(o + ".unison", "Unison", "", 1, AnalogSynth::kUnison, od.unison, false, true), [osc](P &p, double x) { osc(p).unison = (int)x; }});
                    v.push_back({num(o + ".detune", "Detune", "", 0, 1, od.detune), [osc](P &p, double x) { osc(p).detune = x; }});
                    v.push_back({num(o + ".blend", "Blend", "", 0, 1, od.blend), [osc](P &p, double x) { osc(p).blend = x; }});
                    v.push_back({num(o + ".spread", "Spread", "", 0, 1, od.spread), [osc](P &p, double x) { osc(p).spread = x; }});
                }
                v.push_back({num("sub.level", "Sub", "", 0, 1, d.subLevel), [](P &p, double x) { p.subLevel = x; }});
                v.push_back({choice("sub.octave", "Sub Octave", {"-1", "-2"}, -d.subOctave - 1), [](P &p, double x) { p.subOctave = -(int)x - 1; }});
                v.push_back({choice("sub.wave", "Sub Wave", {"sine", "square"}, d.subWave == AnalogSynth::Sine ? 0 : 1), [](P &p, double x) { p.subWave = x < 0.5 ? AnalogSynth::Sine : AnalogSynth::Pulse; }});
                v.push_back({num("sub.noise", "Noise", "", 0, 1, d.noise), [](P &p, double x) { p.noise = x; }});
                v.push_back({choice("filter.mode", "Mode", {"lowpass 24", "lowpass 12", "bandpass 12", "highpass 12", "off"}, d.filterMode), [](P &p, double x) { p.filterMode = (AnalogSynth::FilterMode)(int)x; }});
                v.push_back({num("filter.cutoff", "Cutoff", "Hz", 20, 20000, d.cutoff, true), [](P &p, double x) { p.cutoff = x; }});
                v.push_back({num("filter.res", "Resonance", "", 0, 1, d.resonance), [](P &p, double x) { p.resonance = x; }});
                v.push_back({num("filter.drive", "Drive", "dB", 0, 24, d.drive), [](P &p, double x) { p.drive = x; }});
                v.push_back({num("filter.env", "Envelope", "oct", -8, 8, d.envAmount), [](P &p, double x) { p.envAmount = x; }});
                v.push_back({num("filter.keytrack", "Key Track", "", 0, 1, d.keytrack), [](P &p, double x) { p.keytrack = x; }});
                v.push_back({num("filter.velocity", "Velocity", "oct", 0, 4, d.velCutoff), [](P &p, double x) { p.velCutoff = x; }});
                v.push_back({num("fenv.attack", "Attack", "ms", 0, 10000, d.filterEnv.attack, true), [](P &p, double x) { p.filterEnv.attack = x; }});
                v.push_back({num("fenv.decay", "Decay", "ms", 0, 10000, d.filterEnv.decay, true), [](P &p, double x) { p.filterEnv.decay = x; }});
                v.push_back({num("fenv.sustain", "Sustain", "", 0, 1, d.filterEnv.sustain), [](P &p, double x) { p.filterEnv.sustain = x; }});
                v.push_back({num("fenv.release", "Release", "ms", 0, 10000, d.filterEnv.release, true), [](P &p, double x) { p.filterEnv.release = x; }});
                v.push_back({num("amp.attack", "Attack", "ms", 0, 10000, d.ampEnv.attack, true), [](P &p, double x) { p.ampEnv.attack = x; }});
                v.push_back({num("amp.decay", "Decay", "ms", 0, 10000, d.ampEnv.decay, true), [](P &p, double x) { p.ampEnv.decay = x; }});
                v.push_back({num("amp.sustain", "Sustain", "", 0, 1, d.ampEnv.sustain), [](P &p, double x) { p.ampEnv.sustain = x; }});
                v.push_back({num("amp.release", "Release", "ms", 0, 10000, d.ampEnv.release, true), [](P &p, double x) { p.ampEnv.release = x; }});
                v.push_back({num("penv.amount", "Amount", "st", -24, 24, d.pitchEnv), [](P &p, double x) { p.pitchEnv = x; }});
                v.push_back({num("penv.decay", "Decay", "ms", 1, 5000, d.pitchDecay, true), [](P &p, double x) { p.pitchDecay = x; }});
                v.push_back({choice("lfo.shape", "Shape", {"sine", "triangle", "saw", "square", "random"}, d.lfoShape), [](P &p, double x) { p.lfoShape = (AnalogSynth::LfoShape)(int)x; }});
                v.push_back({num("lfo.rate", "Rate", "Hz", 0.01, 30, d.lfoRate, true), [](P &p, double x) { p.lfoRate = x; }});
                v.push_back({choice("lfo.sync", "Sync", {"free", "4 bars", "2 bars", "1/1", "1/2", "1/4", "1/8", "1/16", "1/32", "1/2D", "1/4D", "1/8D", "1/16D", "1/2T", "1/4T", "1/8T", "1/16T"}, d.lfoSync), [](P &p, double x) { p.lfoSync = (int)x; }});
                v.push_back({num("lfo.fade", "Fade In", "ms", 0, 5000, d.lfoFade), [](P &p, double x) { p.lfoFade = x; }});
                v.push_back({num("lfo.pitch", "To Pitch", "st", -24, 24, d.lfoPitch), [](P &p, double x) { p.lfoPitch = x; }});
                v.push_back({num("lfo.cutoff", "To Cutoff", "oct", -4, 4, d.lfoCutoff), [](P &p, double x) { p.lfoCutoff = x; }});
                v.push_back({num("lfo.amp", "To Level", "", 0, 1, d.lfoAmp), [](P &p, double x) { p.lfoAmp = x; }});
                v.push_back({num("lfo.width", "To Pulse Width", "", 0, 0.45, d.lfoWidth), [](P &p, double x) { p.lfoWidth = x; }});
                v.push_back({choice("voice.mode", "Mode", {"poly", "mono", "legato"}, d.mode), [](P &p, double x) { p.mode = (AnalogSynth::Mode)(int)x; }});
                v.push_back({num("voice.glide", "Glide", "ms", 0, 2000, d.glide), [](P &p, double x) { p.glide = x; }});
                v.push_back({num("voice.bend", "Bend Range", "st", 0, 24, d.bendRange, false, true), [](P &p, double x) { p.bendRange = x; }});
                v.push_back({num("voice.drift", "Drift", "", 0, 1, d.drift), [](P &p, double x) { p.drift = x; }});
                v.push_back({choice("voice.phase", "Phase", {"free", "reset"}, d.phase), [](P &p, double x) { p.phase = (AnalogSynth::Phase)(int)x; }});
                v.push_back({num("vibrato.depth", "Vibrato", "st", 0, 2, d.vibrato), [](P &p, double x) { p.vibrato = x; }});
                v.push_back({num("vibrato.rate", "Vibrato Rate", "Hz", 0.1, 20, d.vibratoRate, true), [](P &p, double x) { p.vibratoRate = x; }});
                v.push_back({num("volume", "Volume", "dB", -60, 6, d.volumeDb), [](P &p, double x) { p.volumeDb = x; }});
                v.push_back({num("velocity", "Velocity", "", 0, 1, d.velocity), [](P &p, double x) { p.velocity = x; }});
                return v;
            }();
            return b;
        }

        class AnalogDevice : public Device
        {
        public:
            explicit AnalogDevice(const DeviceType &t) : Device(t), mP(mSynth.params()) { applyAll(); }
            void process(Sample *const *io, int channels, int frames) override { mSynth.render(io, channels, frames); }
            void noteOn(int n, int v) override { mSynth.noteOn(n, v); }
            void noteOff(int n) override { mSynth.noteOff(n); }
            void allNotesOff() override { mSynth.allNotesOff(); }
            void pitchBend(double a) override { mSynth.pitchBend(a); }
            void modWheel(double a) override { mSynth.modWheel(a); }
            void setTransport(const Transport &t) override { mSynth.setTransport(t.sample, t.samplesPerBeat, t.beatOffset); }
            void reset() override { mSynth.reset(); }
            int activeVoices() const override { return mSynth.activeVoices(); }
            int latency() const override { return AnalogSynth::kLatency; } // the half-band's delay (A5)

        protected:
            void apply(int i, double v) override
            {
                analogBindings()[i].set(mP, v);
                mSynth.setParams(mP);
            }

        private:
            AnalogSynth mSynth;
            AnalogSynth::Params mP;
        };

        // ── Drum Factory (REQ-drumfactory-4): a sample drawn by hand, played in tune ──

        const std::vector<Binding<DrumFactory::Params>> &drumFactoryBindings()
        {
            using P = DrumFactory::Params;
            static const std::vector<Binding<P>> b = [] {
                P d;
                d.root = DrumFactory::kicks()[0].root();
                std::vector<Binding<P>> v;
                v.push_back({num("root", "Root", "", 12, 96, d.root, false, true), [](P &p, double x) { p.root = (int)x; }});
                v.push_back({num("tune", "Tune", "ct", -100, 100, d.tune), [](P &p, double x) { p.tune = x; }});
                v.push_back({num("fade.start", "Fade Start", "ms", 0, 4000, d.fadeStart), [](P &p, double x) { p.fadeStart = x; }});
                v.push_back({num("fade.length", "Fade Length", "ms", 0, 4000, d.fadeLength), [](P &p, double x) { p.fadeLength = x; }});
                v.push_back({choice("fade.shape", "Fade Shape", {"smooth", "linear", "fast", "slow"}, d.fadeShape), [](P &p, double x) { p.fadeShape = (DrumFactory::FadeShape)(int)x; }});
                v.push_back({num("volume", "Volume", "dB", -60, 6, d.volumeDb), [](P &p, double x) { p.volumeDb = x; }});
                v.push_back({num("velocity", "Velocity", "", 0, 1, d.velocity), [](P &p, double x) { p.velocity = x; }});
                return v;
            }();
            return b;
        }

        class DrumFactoryDevice : public Device
        {
        public:
            explicit DrumFactoryDevice(const DeviceType &t) : Device(t), mP(mDrum.params()) { applyAll(); }
            void process(Sample *const *io, int channels, int frames) override { mDrum.render(io, channels, frames); }
            void noteOn(int n, int v) override { mDrum.noteOn(n, v); }
            void reset() override { mDrum.reset(); }
            int activeVoices() const override { return mDrum.activeVoices(); }
            void setSample(const float *x, long long frames, int channels, double rate) override
            {
                // a host's recording, made mono (the channels' mean)
                std::vector<float> mono((size_t)std::max(0LL, frames));
                for (long long i = 0; i < frames; ++i)
                {
                    double s = 0.0;
                    for (int c = 0; c < channels; ++c) s += x[(size_t)(i * channels + c)];
                    mono[(size_t)i] = (float)(s / std::max(1, channels));
                }
                mDrum.setSample(mono.data(), frames, rate);
            }
            bool sampleData(std::vector<float> &mono, double &rate) const override
            {
                mono = mDrum.sample();
                rate = mDrum.sampleRate();
                return true;
            }

        protected:
            void apply(int i, double v) override
            {
                drumFactoryBindings()[(size_t)i].set(mP, v);
                mDrum.setParams(mP);
            }

        private:
            DrumFactory mDrum;
            DrumFactory::Params mP;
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
        /** REQ-trueposition-6: True Position as a device — the input's channels averaged into the one source it places, the
         *  two ears out (a mono host hears their average). */
        class TruePositionDevice : public Device
        {
        public:
            explicit TruePositionDevice(const DeviceType &t) : Device(t) { applyAll(); }
            void process(Sample *const *io, int channels, int frames) override
            {
                if (channels <= 0) return;
                for (int i = 0; i < frames; ++i)
                {
                    Sample x = 0.0;
                    for (int c = 0; c < channels; ++c) x += io[c][i];
                    x /= (Sample)channels;
                    Sample l = 0.0, r = 0.0;
                    mTp.process(x, l, r);
                    if (channels == 1) io[0][i] = 0.5 * (l + r);
                    else
                    {
                        io[0][i] = l;
                        io[1][i] = r;
                        for (int c = 2; c < channels; ++c) io[c][i] = 0.5 * (l + r);
                    }
                }
            }
            void reset() override { mTp.reset(); }
            const TruePosition &engine() const { return mTp; }

        protected:
            void apply(int i, double v) override
            {
                switch (i)
                {
                case 0: case 1: case 2: mTp.setRoomSize(i, v); break;
                case 3: case 4: case 5: mTp.setSourcePosition(i - 3, v); break;
                case 6: mTp.setDry(v); break;
                case 7: mTp.setWet(v); break;
                case 8: mTp.setReverb(v); break;
                case 9: mTp.setDecayMs(v); break;
                case 10: mTp.setLowCut(v); break;
                case 11: mTp.setHighCut(v); break;
                default: mTp.setKeepGain(v >= 0.5); break;
                }
            }

        private:
            TruePosition mTp;
        };

        /** REQ-prism-7: Prism as a device — parameter 0 its mode, 1 its output gain, then six a band: on, shape, freq,
         *  gain, q, hears. Channels 0 and 1 are the pair it works on (one channel: all mid); any others pass. */
        class PrismDevice : public Device
        {
        public:
            explicit PrismDevice(const DeviceType &t) : Device(t) { applyAll(); }
            void process(Sample *const *io, int channels, int frames) override
            {
                if (channels <= 0) return;
                for (int i = 0; i < frames; ++i)
                {
                    Sample l = io[0][i], r = channels > 1 ? io[1][i] : l;
                    mEq.process(l, r);
                    if (channels == 1) io[0][i] = 0.5 * (l + r);
                    else
                    {
                        io[0][i] = l;
                        io[1][i] = r;
                    }
                }
            }
            void reset() override { mEq.reset(); }
            int latency() const override { return mEq.latency(); }
            bool spectrum(float *db, int points) const override
            {
                mEq.spectrum(db, points);
                return true;
            }

        protected:
            void apply(int i, double v) override
            {
                if (i == 0) { mEq.setMode(v >= 0.5 ? Prism::Fir : Prism::Iir); return; }
                if (i == 1) { mEq.setOutputDb(v); return; }
                const int band = (i - 2) / 6;
                switch ((i - 2) % 6)
                {
                case 0: mEq.setOn(band, v >= 0.5); break;
                case 1: mEq.setShape(band, (Prism::Shape)(int)std::lround(v)); break;
                case 2: mEq.setFrequency(band, v); break;
                case 3: mEq.setGainDb(band, v); break;
                case 4: mEq.setQ(band, v); break;
                default: mEq.setHears(band, (Prism::Hears)(int)std::lround(v)); break;
                }
            }

        private:
            Prism mEq;
        };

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

        // ── Pulsar (REQ-pulsar-1…8): the analog synth's voice, a wavetable layer, a rack, and what moves them ──
        //
        // A COMPOSITION (rule 1): every sound here is a registry device that already exists — the voice is "analog",
        // the layer "wavetable", each slot of the rack one effect — created by the registry and driven through the
        // Device face, so Pulsar can never drift from them. What Pulsar adds is the wiring: the order, a switch per
        // slot, which of a child's parameters a synth's panel should carry, and a modulation matrix — two LFOs, four
        // macros and the mod wheel moving any continuous parameter on a grid counted from `reset`.
        // instrument/README.md ## Pulsar (P1)–(P9).
        struct PulsarParam
        {
            const char *suffix;                 // "<slot>.<suffix>" is Pulsar's name for it
            const char *label;
            std::vector<const char *> targets;  // the child's parameters it writes (the first one's spec is its own)
            double def;                         // NaN: the child's default
        };
        struct PulsarSlot
        {
            const char *prefix, *title, *type;
            int chain;                          // its place in the signal's order (the list is in PARAMETER order: frozen)
            std::vector<PulsarParam> params;
        };
        const std::vector<PulsarSlot> &pulsarSlots()
        {
            const double same = std::nan("");
            // PARAMETER order — a plugin's parameter id is its index, so a slot is only ever appended (REQ-vst-3).
            // The signal's order is `chain`: grit and bits before the voice of it, a filter over that, dynamics before
            // the beat's pump, the moving effects, then space, tone and width.
            static const std::vector<PulsarSlot> slots = {
                {"dist", "Distortion", "drive", 0, {{"drive", "Drive", {"drive"}, 6.0}, {"tone", "Tone", {"tone"}, 8000.0}, {"level", "Level", {"level"}, -6.0}}},
                {"vowel", "Vowel", "vowel", 2, {{"vowel", "Vowel", {"vowel"}, same}, {"resonance", "Resonance", {"resonance"}, same}, {"mix", "Mix", {"mix"}, same}}},
                {"comp", "Multiband", "multiband", 4, {{"threshold", "Threshold", {"low.threshold", "mid.threshold", "high.threshold"}, -24.0},
                                                       {"ratio", "Ratio", {"low.ratio", "mid.ratio", "high.ratio"}, 4.0},
                                                       {"gain", "Makeup", {"output"}, 6.0}}},
                {"pump", "Pump", "shaper", 5, {{"rate", "Rate", {"rate"}, 2.0}, {"shape", "Shape", {"shape"}, same}, {"depth", "Depth", {"depth"}, same}}},
                {"chorus", "Chorus", "chorus", 8, {{"rate", "Rate", {"rate"}, 0.6}, {"depth", "Depth", {"depth"}, same}, {"mix", "Mix", {"mix"}, 0.4}}},
                {"delay", "Delay", "delay", 9, {{"time", "Time", {"time"}, same}, {"feedback", "Feedback", {"feedback"}, same}, {"tone", "Tone", {"tone"}, same}, {"mix", "Mix", {"mix"}, 0.25}}},
                {"reverb", "Reverb", "reverb", 10, {{"size", "Size", {"size"}, same}, {"decay", "Decay", {"decay"}, 2400.0}, {"highcut", "High Cut", {"highcut"}, same}, {"mix", "Mix", {"mix"}, same}}},
                {"tone", "Tone", "eq", 11, {{"low", "Low", {"lowshelf.gain"}, same}, {"high", "High", {"highshelf.gain"}, same}}},
                // REQ-pulsar-5 (2026-12-02): five more
                {"crush", "Crusher", "bitcrusher", 1, {{"bits", "Bits", {"bits"}, same}, {"rate", "Sample Rate", {"rate"}, 12000.0}, {"mix", "Mix", {"mix"}, same}}},
                {"fxfilter", "FX Filter", "filter", 3, {{"mode", "Mode", {"mode"}, same}, {"cutoff", "Cutoff", {"cutoff"}, same}, {"res", "Resonance", {"res"}, same}, {"mix", "Mix", {"mix"}, same}}},
                {"phaser", "Phaser", "phaser", 6, {{"rate", "Rate", {"rate"}, same}, {"depth", "Depth", {"depth"}, same}, {"feedback", "Feedback", {"feedback"}, same}, {"mix", "Mix", {"mix"}, same}}},
                {"flanger", "Flanger", "flanger", 7, {{"rate", "Rate", {"rate"}, same}, {"depth", "Depth", {"depth"}, same}, {"feedback", "Feedback", {"feedback"}, same}, {"mix", "Mix", {"mix"}, same}}},
                {"width", "Width", "imager", 12, {{"width", "Width", {"width"}, 140.0}}},
            };
            return slots;
        }

        /** REQ-pulsar-6: the wavetable layer's controls — Pulsar's name, its label, the wavetable device's parameter. */
        struct PulsarLayerParam { const char *suffix, *label, *target; double def; };
        const std::vector<PulsarLayerParam> &pulsarLayer()
        {
            const double same = std::nan("");
            static const std::vector<PulsarLayerParam> v = {
                {"table", "Table", "osc1.table", same}, {"position", "Position", "osc1.position", 0.3}, {"posenv", "Env to Position", "osc1.posenv", same},
                {"octave", "Octave", "osc1.octave", same}, {"semi", "Semitone", "osc1.semi", same}, {"fine", "Fine", "osc1.fine", same},
                {"level", "Level", "osc1.level", 0.7}, {"voices", "Unison", "osc1.voices", same}, {"detune", "Detune", "osc1.detune", same},
                {"spread", "Spread", "osc1.width", same}, {"cutoff", "Cutoff", "filter.cutoff", 20000.0}, {"res", "Resonance", "filter.res", 0.0},
                {"env", "Envelope", "filter.env", 0.0},
            };
            return v;
        }
        /** … and the voice's parameters the layer follows, so the two are one instrument: the envelopes, the keys'
         *  behaviour, the level. (Same names in both types; the test holds their ranges equal.) */
        const std::vector<const char *> &pulsarMirrors()
        {
            static const std::vector<const char *> v = {"amp.attack", "amp.decay", "amp.sustain", "amp.release", "fenv.attack", "fenv.decay", "fenv.sustain",
                                                        "fenv.release", "voice.mode", "voice.glide", "voice.bend", "vibrato.depth", "vibrato.rate", "volume", "velocity"};
            return v;
        }
        constexpr int kPulsarLfos = 2, kPulsarMacros = 4, kPulsarMods = 8, kPulsarEnvs = 3, kPulsarPoints = 8;
        /** The matrix's sources, in an order that only grows (a host stores the index): the first eight, then
         *  (REQ-pulsar-9) a third LFO and three envelopes. */
        const std::vector<std::string> &pulsarSources()
        {
            static const std::vector<std::string> v = {"none", "lfo 1", "lfo 2", "macro 1", "macro 2", "macro 3", "macro 4", "mod wheel", "lfo 3", "env 1", "env 2", "env 3"};
            return v;
        }
        const DeviceType &typeIn(const std::vector<DeviceType> &all, const std::string &n)
        {
            for (const auto &t : all)
                if (t.name == n) return t;
            return all.front(); // unreachable: every child is a type registered above Pulsar
        }

        /** Pulsar's parameters, in an order that only ever grows: the analog synth's, by its names; the slots; then
         *  (REQ-pulsar-6…8) the wavetable layer, two LFOs, four macros, the matrix. */
        const std::vector<DeviceType> &partTypes();                 // Pulsar's parts (below the classes they make)
        std::unique_ptr<Device> createPart(const std::string &name);

        std::vector<ParamSpec> pulsarSpecs(const std::vector<DeviceType> &all)
        {
            std::vector<ParamSpec> out = specsOf(analogBindings());
            for (const auto &sl : pulsarSlots())
            {
                const DeviceType &child = typeIn(all, sl.type);
                out.push_back(choice(std::string(sl.prefix) + ".on", "On", {"off", "on"}, 0));
                for (const auto &sp : sl.params)
                {
                    ParamSpec spec = child.params[(size_t)child.paramIndex(sp.targets.front())];
                    spec.name = std::string(sl.prefix) + "." + sp.suffix;
                    spec.label = sp.label;
                    if (!std::isnan(sp.def)) spec.def = sp.def;
                    out.push_back(spec);
                }
            }
            const DeviceType &wt = typeIn(all, "wavetable");
            out.push_back(choice("wt.on", "On", {"off", "on"}, 0));
            for (const auto &lp : pulsarLayer())
            {
                ParamSpec spec = wt.params[(size_t)wt.paramIndex(lp.target)];
                spec.name = std::string("wt.") + lp.suffix;
                spec.label = lp.label;
                if (!std::isnan(lp.def)) spec.def = lp.def;
                out.push_back(spec);
            }
            ParamSpec sync;
            for (const auto &p : out)
                if (p.name == "lfo.sync") sync = p;
            for (int k = 0; k < kPulsarLfos; ++k)
            {
                const std::string l = "lfo" + std::to_string(k + 1); // the matrix's LFOs are 1, 2, 3; the voice's own is `lfo`
                out.push_back(choice(l + ".shape", "Shape", {"sine", "triangle", "saw down", "saw up", "square", "random", "custom"}, 0));
                out.push_back(num(l + ".rate", "Rate", "Hz", 0.01, 30, k == 0 ? 2.0 : 0.25, true));
                sync.name = l + ".sync";
                out.push_back(sync);
            }
            // what the matrix may move: every continuous parameter so far, by its own name
            // — but three: the voice's volume and the Tone's two shelves ramp a write over the CALL that follows it, so
            // moved mid-render they would make the samples depend on how a host cuts time (measured: 18 864, 18 944 and
            // 7 656 of 19 200 samples differ). A level that moves is the LFO's "To Level" and the Pump; the test walks
            // every destination left.
            std::vector<std::string> dests = {"none"};
            for (const auto &p : out)
                if (!p.isChoice() && !p.integer && p.name != "volume" && p.name != "tone.low" && p.name != "tone.high") dests.push_back(p.name);
            for (int k = 0; k < kPulsarMacros; ++k) out.push_back(num("macro." + std::to_string(k + 1), "Macro " + std::to_string(k + 1), "", 0, 1, 0));
            for (int k = 0; k < kPulsarMods; ++k)
            {
                const std::string m = "mod" + std::to_string(k + 1);
                out.push_back(choice(m + ".source", "Source", pulsarSources(), 0));
                out.push_back(choice(m + ".dest", "Destination", dests, 0));
                out.push_back(num(m + ".amount", "Amount", "", -1, 1, 0));
            }
            // REQ-pulsar-9 (appended): a third LFO, and three envelopes of the keys — sources only
            sync.name = "lfo3.sync";
            out.push_back(choice("lfo3.shape", "Shape", {"sine", "triangle", "saw down", "saw up", "square", "random", "custom"}, 0));
            out.push_back(num("lfo3.rate", "Rate", "Hz", 0.01, 30, 0.5, true));
            out.push_back(sync);
            for (int k = 0; k < kPulsarEnvs; ++k)
            {
                const std::string e = "env" + std::to_string(k + 1);
                out.push_back(num(e + ".attack", "Attack", "ms", 0, 10000, 5.0, true));
                out.push_back(num(e + ".decay", "Decay", "ms", 0, 10000, 300.0, true));
                out.push_back(num(e + ".sustain", "Sustain", "", 0, 1, 0.0));
                out.push_back(num(e + ".release", "Release", "ms", 0, 10000, 200.0, true));
            }
            // REQ-pulsar-10 (appended): each LFO's own curve, for its shape "custom" — up to eight points, drawn by hand
            static const double px[kPulsarPoints] = {0.0, 0.25, 0.75, 1.0, 1.0, 1.0, 1.0, 1.0}, py[kPulsarPoints] = {0.0, 1.0, -1.0, 0.0, 0.0, 0.0, 0.0, 0.0};
            for (int k = 0; k < kPulsarLfos + 1; ++k)
            {
                const std::string l = "lfo" + std::to_string(k + 1);
                out.push_back(num(l + ".points", "Points", "", 2, kPulsarPoints, 4, false, true));
                for (int q = 0; q < kPulsarPoints; ++q)
                {
                    out.push_back(num(l + ".p" + std::to_string(q + 1) + "x", "Point " + std::to_string(q + 1) + " X", "", 0, 1, px[q]));
                    out.push_back(num(l + ".p" + std::to_string(q + 1) + "y", "Point " + std::to_string(q + 1) + " Y", "", -1, 1, py[q]));
                }
            }
            return out;
        }

        class PulsarDevice : public Device
        {
        public:
            static constexpr int kChunk = 256, kChannels = 8;
            static constexpr int kMod = 64;         // samples between the matrix's updates, counted from `reset` (P7)

            explicit PulsarDevice(const DeviceType &t)
                : Device(t), mVoice(createPart("analog")), mLayer(createPart("wavetable"))
            {
                const size_t n = t.params.size();
                mRoutes.assign(n, Route{});
                mAcc.assign(n, 0.0);
                mModLast.assign(n, 0.0);
                mTouched.assign(n, 0);
                mWas.assign(n, 0);
                const DeviceType &lt = mLayer->type();
                // the voice's parameters, by index — and the layer's of the same name, where it follows the voice
                const int voiceParams = mVoice->paramCount();
                for (int i = 0; i < voiceParams; ++i)
                {
                    mRoutes[(size_t)i].kind = Route::Voice;
                    mRoutes[(size_t)i].a = i;
                    for (const char *m : pulsarMirrors())
                        if (t.params[(size_t)i].name == m) mRoutes[(size_t)i].b = lt.paramIndex(m);
                }
                int at = voiceParams;
                for (const auto &slot : pulsarSlots())
                {
                    Fx fx;
                    fx.device = createPart(slot.type);
                    fx.chain = slot.chain;
                    const int k = (int)mFx.size();
                    mRoutes[(size_t)at].kind = Route::Switch;
                    mRoutes[(size_t)at++].a = k;
                    for (const auto &sp : slot.params)
                    {
                        Route &r = mRoutes[(size_t)at++];
                        r.kind = Route::Fx;
                        r.a = k;
                        for (const char *target : sp.targets) r.targets.push_back(fx.device->type().paramIndex(target));
                    }
                    mFx.push_back(std::move(fx));
                }
                for (int k = 0; k < (int)mFx.size(); ++k) mOrder.push_back(k);
                std::sort(mOrder.begin(), mOrder.end(), [this](int a, int b) { return mFx[(size_t)a].chain < mFx[(size_t)b].chain; });
                mRoutes[(size_t)at++].kind = Route::LayerSwitch;
                for (const auto &lp : pulsarLayer())
                {
                    mRoutes[(size_t)at].kind = Route::Layer;
                    mRoutes[(size_t)at++].a = lt.paramIndex(lp.target);
                }
                // the layer is the voice's second source, not a second instrument: only its first oscillator, no noise, its
                // filter not following the keys (the panel's Cutoff is what is heard)
                mLayer->setParam("osc2.level", 0.0);
                mLayer->setParam("noise", 0.0);
                mLayer->setParam("filter.keytrack", 0.0);
                mLfoAt = at;
                at += 3 * kPulsarLfos;
                mMacroAt = at;
                at += kPulsarMacros;
                mModAt = at;
                mLfo3At = at + 3 * kPulsarMods;
                mEnvAt = mLfo3At + 3;
                mCurveAt = mEnvAt + 4 * kPulsarEnvs;
                // a destination's choice → the parameter of that name ("none" → −1)
                for (const auto &name : t.params[(size_t)(mModAt + 1)].choices) mDest.push_back(t.paramIndex(name));
                for (auto &b : mScratch) b.assign(kChunk, 0.0);
                for (auto &b : mLayerBus) b.assign(kChunk, 0.0);
                mRate = (double)AudioConfig::instance().sampleRate();
                applyAll();
            }

            void process(Sample *const *io, int channels, int frames) override
            {
                const int ch = std::min(channels, (int)kChannels);
                Sample *bus[kChannels], *lbus[kChannels];
                for (int c = 0; c < ch; ++c) { bus[c] = mScratch[(size_t)c].data(); lbus[c] = mLayerBus[(size_t)c].data(); }
                for (int done = 0; done < frames;)
                {
                    // a piece never crosses the matrix's grid, so a modulated value changes on the same sample however a
                    // host cuts time (P7)
                    const int toGrid = kMod - (int)(mClock % kMod);
                    const int n = std::min({(int)kChunk, frames - done, toGrid});
                    if (mClock % kMod == 0) tick(done);
                    for (int c = 0; c < ch; ++c) std::fill(bus[c], bus[c] + n, 0.0);
                    if (mHasTransport)
                    {
                        Transport t = mTransport;
                        t.sample += done;
                        mVoice->setTransport(t);
                        for (auto &fx : mFx) fx.device->setTransport(t);
                    }
                    mVoice->process(bus, ch, n);
                    if (mLayerOn || mLayerTail > 0)
                    {
                        // the layer, as late as the voice is (its half-band's delay), so the two start together (P5)
                        for (int c = 0; c < ch; ++c) std::fill(lbus[c], lbus[c] + n, 0.0);
                        if (mLayerOn) mLayer->process(lbus, ch, n);
                        for (int c = 0; c < ch; ++c)
                        {
                            auto &line = mDelay[(size_t)c];
                            int w = mDelayAt;
                            for (int i = 0; i < n; ++i)
                            {
                                const Sample y = line[(size_t)w];
                                line[(size_t)w] = lbus[c][i];
                                bus[c][i] += y;
                                w = (w + 1) % AnalogSynth::kLatency;
                            }
                        }
                        mDelayAt = (mDelayAt + n) % AnalogSynth::kLatency;
                        if (!mLayerOn) mLayerTail = std::max(0, mLayerTail - n); // switched off: the line empties, then rests
                    }
                    for (int k : mOrder)
                        if (mFx[(size_t)k].on) mFx[(size_t)k].device->process(bus, ch, n);
                    for (int c = 0; c < ch; ++c)
                        for (int i = 0; i < n; ++i) io[c][done + i] += bus[c][i];
                    mClock += n;
                    done += n;
                }
                mTransport.sample += frames;
            }
            void noteOn(int n, int v) override
            {
                // REQ-pulsar-9: the envelopes are the KEYS' — every key struck starts them again from where they are
                if (n >= 0 && n < 128 && !mKey[(size_t)n]) { mKey[(size_t)n] = 1; ++mHeld; }
                for (auto &e : mEnv) e.stage = 1;
                // a note struck ON a grid point (the first of a render above all) starts from the matrix's values, not
                // from the values the matrix is about to replace
                if (mClock % kMod == 0) tick(0);
                mVoice->noteOn(n, v);
                if (mLayerOn) mLayer->noteOn(n, v);
            }
            void noteOff(int n) override
            {
                if (n >= 0 && n < 128 && mKey[(size_t)n]) { mKey[(size_t)n] = 0; --mHeld; }
                if (mHeld == 0) releaseEnvs(); // … and the last key up lets them go
                mVoice->noteOff(n);
                mLayer->noteOff(n);
            }
            void allNotesOff() override
            {
                mKey.fill(0);
                mHeld = 0;
                releaseEnvs();
                mVoice->allNotesOff();
                mLayer->allNotesOff();
            }
            void pitchBend(double a) override { mVoice->pitchBend(a); mLayer->pitchBend(a); }
            void modWheel(double a) override { mVoice->modWheel(a); mLayer->modWheel(a); mWheel = a; }
            void setTransport(const Transport &t) override { mTransport = t; mHasTransport = true; }
            void reset() override
            {
                mVoice->reset();
                mLayer->reset();
                for (auto &fx : mFx) fx.device->reset();
                for (auto &line : mDelay) line.fill(0.0);
                mDelayAt = 0;
                mLayerTail = 0;
                mClock = 0;
                mKey.fill(0);
                mHeld = 0;
                for (auto &e : mEnv) e = Env{};
                mEnvClock = -1;
            }
            int activeVoices() const override { return std::max(mVoice->activeVoices(), mLayerOn ? mLayer->activeVoices() : 0); }
            int latency() const override { return mVoice->latency(); } // the rack adds none: no slot holds a latent effect

        protected:
            void apply(int i, double v) override
            {
                // a parameter the matrix is moving: the matrix writes it at its next grid point, from this new base
                if (mWas[(size_t)i]) return;
                route(i, v);
            }

        private:
            struct Fx
            {
                std::unique_ptr<Device> device;
                bool on = false;
                int chain = 0;
            };
            struct Route
            {
                enum Kind { Local, Voice, Switch, Fx, LayerSwitch, Layer } kind = Local;
                int a = 0, b = -1;         // Voice: its index, and the layer's of the same name; Switch / Fx: the slot; Layer: its index
                std::vector<int> targets;  // Fx: the child's parameters
            };
            /** Push a value into the children — the base on a write, a modulated one from the matrix. */
            void route(int i, double v)
            {
                const Route &r = mRoutes[(size_t)i];
                switch (r.kind)
                {
                case Route::Voice:
                    mVoice->setParam(r.a, v);
                    if (r.b >= 0) mLayer->setParam(r.b, v);
                    break;
                case Route::Switch:
                {
                    Fx &fx = mFx[(size_t)r.a];
                    const bool on = v >= 0.5;
                    if (fx.on && !on) fx.device->reset(); // a slot switched off forgets its tail: on again it starts clean
                    fx.on = on;
                    break;
                }
                case Route::Fx:
                    for (int target : r.targets) mFx[(size_t)r.a].device->setParam(target, v);
                    break;
                case Route::LayerSwitch:
                {
                    const bool on = v >= 0.5;
                    if (mLayerOn && !on)
                    {
                        mLayer->reset();
                        mLayerTail = AnalogSynth::kLatency;
                    }
                    mLayerOn = on;
                    break;
                }
                case Route::Layer: mLayer->setParam(r.a, v); break;
                case Route::Local: break; // an LFO's, a macro's, the matrix's own: read at the grid
                }
            }
            struct Env
            {
                double level = 0.0, from = 0.0; // … and where its release began
                int stage = 0;                  // 0 at rest · 1 attack · 2 decay and sustain · 3 release
            };
            void releaseEnvs()
            {
                for (auto &e : mEnv)
                    if (e.stage != 0) { e.stage = 3; e.from = e.level; }
            }
            /** (P10) the envelopes, one grid step on — once a grid point, however often `tick` is asked for it. */
            void stepEnvs()
            {
                if (mEnvClock == mClock) return;
                mEnvClock = mClock;
                const double ms = 1000.0 * kMod / mRate;
                for (int k = 0; k < kPulsarEnvs; ++k)
                {
                    Env &e = mEnv[(size_t)k];
                    const double a = param(mEnvAt + 4 * k), d = param(mEnvAt + 4 * k + 1), s = param(mEnvAt + 4 * k + 2), r = param(mEnvAt + 4 * k + 3);
                    if (e.stage == 1)
                    {
                        e.level = a <= ms ? 1.0 : std::min(1.0, e.level + ms / a);
                        if (e.level >= 1.0) e.stage = 2;
                    }
                    else if (e.stage == 2) e.level = d <= ms ? s : std::max(s, e.level - (1.0 - s) * ms / d);
                    else if (e.stage == 3)
                    {
                        e.level = r <= ms ? 0.0 : std::max(0.0, e.level - e.from * ms / r);
                        if (e.level <= 0.0) e.stage = 0;
                    }
                }
            }
            /** (P8) an LFO's value, −1 … 1, at the grid point `done` frames into this block. */
            double lfo(int k, int done) const
            {
                const int at = k < kPulsarLfos ? mLfoAt + 3 * k : mLfo3At;
                const int shape = (int)param(at), sync = (int)param(at + 2);
                double cycles;
                if (sync > 0)
                {
                    const double beat = mHasTransport ? mTransport.beatOffset + (double)(mTransport.sample + done) / mTransport.samplesPerBeat
                                                      : (double)mClock / (mRate * 0.5); // no song: 120 bpm from `reset`, as the voice's LFO
                    cycles = beat / AnalogSynth::kSyncBeats[sync];
                }
                else cycles = param(at + 1) * (double)mClock / mRate;
                const double whole = std::floor(cycles), p = cycles - whole;
                switch (shape)
                {
                case 0: return std::sin(6.283185307179586 * p);
                case 1: return 1.0 - 4.0 * std::fabs(p - 0.5);        // from −1, up to 1 at the half, back
                case 2: return 1.0 - 2.0 * p;                         // saw down: the peak first
                case 3: return 2.0 * p - 1.0;
                case 4: return p < 0.5 ? 1.0 : -1.0;
                case 6:
                {
                    // (P11) its own curve: the points in order (an x behind its neighbour is held at it), one cycle wide
                    const int base = mCurveAt + k * (1 + 2 * kPulsarPoints), n = std::clamp((int)param(base), 2, (int)kPulsarPoints);
                    double xs[kPulsarPoints], ys[kPulsarPoints];
                    for (int q = 0; q < n; ++q)
                    {
                        xs[q] = param(base + 1 + 2 * q);
                        if (q > 0 && xs[q] < xs[q - 1]) xs[q] = xs[q - 1];
                        ys[q] = param(base + 2 + 2 * q);
                    }
                    return std::clamp(monotoneCurve(xs, ys, n, p), -1.0, 1.0);
                }
                default:
                {
                    // random: one value a cycle, the same for the same cycle on every machine
                    uint32_t h = (uint32_t)(long long)whole * 2654435761u + (uint32_t)k * 40503u + 0x9E3779B9u;
                    h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
                    return (double)(h & 0xFFFFFF) / 8388607.5 - 1.0;
                }
                }
            }
            /** (P7) the matrix, at a grid point: each destination's base moved, in its own taper, by its slots' sum. */
            void tick(int done)
            {
                stepEnvs();
                bool any = false;
                for (int k = 0; k < kPulsarMods; ++k)
                {
                    const int source = (int)param(mModAt + 3 * k), dest = mDest[(size_t)param(mModAt + 3 * k + 1)];
                    const double amount = param(mModAt + 3 * k + 2);
                    if (source <= 0 || dest < 0 || amount == 0.0) continue;
                    double s;
                    if (source <= kPulsarLfos) s = lfo(source - 1, done);
                    else if (source <= kPulsarLfos + kPulsarMacros) s = param(mMacroAt + source - 1 - kPulsarLfos);
                    else if (source == 7) s = mWheel;
                    else if (source == 8) s = lfo(2, done);
                    else s = mEnv[(size_t)(source - 9)].level; // 0 … 1
                    mAcc[(size_t)dest] += amount * s;
                    mTouched[(size_t)dest] = 1;
                    any = true;
                }
                if (!any && !mAnyWas) return;
                mAnyWas = any;
                const auto &specs = type().params;
                for (size_t i = 0; i < specs.size(); ++i)
                {
                    if (mTouched[i])
                    {
                        const double n = std::clamp(normalizedFromValue(specs[i], param((int)i)) + mAcc[i], 0.0, 1.0);
                        const double v = valueFromNormalized(specs[i], n);
                        if (!mWas[i] || v != mModLast[i]) route((int)i, v);
                        mModLast[i] = v;
                        mWas[i] = 1;
                        mTouched[i] = 0;
                        mAcc[i] = 0.0;
                    }
                    else if (mWas[i])
                    {
                        route((int)i, param((int)i)); // let go: its own value again
                        mWas[i] = 0;
                    }
                }
            }

            std::unique_ptr<Device> mVoice, mLayer;
            std::vector<Fx> mFx;
            std::vector<int> mOrder;                 // the slots in the signal's order
            std::vector<Route> mRoutes;              // per Pulsar parameter
            std::vector<int> mDest;                  // a destination choice → a parameter (−1: none)
            std::vector<double> mAcc, mModLast;
            std::vector<char> mTouched, mWas;
            int mLfoAt = 0, mMacroAt = 0, mModAt = 0, mLfo3At = 0, mEnvAt = 0, mCurveAt = 0;
            std::array<Env, kPulsarEnvs> mEnv{};
            std::array<char, 128> mKey{};
            int mHeld = 0;
            long long mEnvClock = -1;
            bool mLayerOn = false, mAnyWas = false;
            int mLayerTail = 0;
            std::array<std::vector<Sample>, kChannels> mScratch, mLayerBus;
            std::array<std::array<Sample, AnalogSynth::kLatency>, kChannels> mDelay{};
            int mDelayAt = 0;
            long long mClock = 0;                    // samples since `reset`
            double mRate = 48000.0, mWheel = 0.0;
            Transport mTransport;
            bool mHasTransport = false;
        };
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
                DeviceType analog; // REQ-analog-6
                analog.name = "analog"; analog.label = "Analog Synth"; analog.kind = DeviceKind::Instrument;
                analog.summary = "A virtual-analog polysynth: two alias-free oscillators with the JP-8000's seven-voice unison, a sub and "
                                 "noise, a four-pole ladder filter that drives and self-oscillates, capacitor-curved envelopes, a "
                                 "pitch envelope, an LFO that can follow the beat; 16 voices at twice the sample rate.";
                analog.params = specsOf(analogBindings());
                analog.groupLabels = {{"osc1", "Oscillator 1"}, {"osc2", "Oscillator 2"}, {"sub", "Sub & Noise"}, {"filter", "Filter"},
                                      {"fenv", "Filter Envelope"}, {"amp", "Amp Envelope"}, {"penv", "Pitch Envelope"}, {"lfo", "LFO"},
                                      {"voice", "Voice"}, {"vibrato", "Vibrato"}, {"", "Output"}};
                analog.create = [](const DeviceType &self) -> std::unique_ptr<Device> { return std::make_unique<AnalogDevice>(self); };
                v.push_back(analog);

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

    const std::vector<DeviceType> &DeviceRegistry::types()
    {
        // REQ-device-14 (2026-12-03): the instruments the library offers — Pulsar and Drum Factory, nothing else; AMENDED
        // (REQ-trueposition-6, 2026-12-04): and one effect, True Position
        static const std::vector<DeviceType> all = [] {
            std::vector<DeviceType> v;
            DeviceType pulsar;
            pulsar.name = "pulsar"; pulsar.label = "Pulsar"; pulsar.kind = DeviceKind::Instrument;
            pulsar.summary = "The analog synth's voice — two supersaw oscillators, a sub, noise, the ladder filter, three envelopes, a "
                             "beat-locked LFO — with a wavetable layer beside it, through a rack of thirteen effects each with a "
                             "switch; two more LFOs, four macros and the mod wheel move any continuous parameter through an "
                             "eight-slot matrix.";
            pulsar.params = pulsarSpecs(partTypes());
            pulsar.groupLabels = {{"osc1", "Oscillator 1"}, {"osc2", "Oscillator 2"}, {"sub", "Sub & Noise"}, {"filter", "Filter"},
                                  {"fenv", "Filter Envelope"}, {"amp", "Amp Envelope"}, {"penv", "Pitch Envelope"}, {"lfo", "LFO"},
                                  {"voice", "Voice"}, {"vibrato", "Vibrato"}, {"", "Output"}};
            for (const auto &slot : pulsarSlots()) pulsar.groupLabels.push_back({slot.prefix, slot.title});
            for (auto &g : pulsar.groupLabels)
                if (g.first == "lfo") g.second = "Voice LFO"; // each voice's own, with its four fixed targets; the matrix's are LFO 1 … 3
            pulsar.groupLabels.insert(pulsar.groupLabels.end(), {{"wt", "Wavetable"}, {"lfo1", "LFO 1"}, {"lfo2", "LFO 2"}, {"lfo3", "LFO 3"}, {"macro", "Macros"},
                                                                 {"env1", "Env 1"}, {"env2", "Env 2"}, {"env3", "Env 3"}});
            for (int k = 0; k < kPulsarMods; ++k) pulsar.groupLabels.push_back({"mod" + std::to_string(k + 1), "Mod " + std::to_string(k + 1)});
            // REQ-device-13: four pages — everything a sound is built from and moved by on the first; each voice's own
            // movers and the output; the matrix; the rack in the signal's order
            for (const char *g : {"sub", "osc1", "osc2", "wt", "filter", "amp", "env1", "env2", "env3", "lfo1", "lfo2", "lfo3", "macro", "voice"})
                pulsar.groupPages.push_back({g, "Main"});
            for (const char *g : {"lfo", "fenv", "penv", "vibrato", ""}) pulsar.groupPages.push_back({g, "Voice"});
            for (int k = 0; k < kPulsarMods; ++k) pulsar.groupPages.push_back({"mod" + std::to_string(k + 1), "Matrix"});
            {
                std::vector<const PulsarSlot *> chain;
                for (const auto &slot : pulsarSlots()) chain.push_back(&slot);
                std::sort(chain.begin(), chain.end(), [](const PulsarSlot *a, const PulsarSlot *b) { return a->chain < b->chain; });
                for (const PulsarSlot *slot : chain) pulsar.groupPages.push_back({slot->prefix, "FX"});
            }
            pulsar.create = [](const DeviceType &self) -> std::unique_ptr<Device> { return std::make_unique<PulsarDevice>(self); };
            v.push_back(pulsar);

            DeviceType drumFactory; // REQ-drumfactory-4
            drumFactory.name = "drumfactory"; drumFactory.label = "Drum Factory"; drumFactory.kind = DeviceKind::Instrument;
            drumFactory.summary = "A drum you draw: one sample — drawn by hand, edited, or rendered from a kick recipe — tuned to a "
                                  "root note and played resampled from it, so it sits in the song's key; a fade-out applied as it "
                                  "plays; eight voices.";
            drumFactory.params = specsOf(drumFactoryBindings());
            drumFactory.takesSample = true;
            drumFactory.groupLabels = {{"", "Output"}, {"fade", "Fade"}};
            drumFactory.create = [](const DeviceType &self) -> std::unique_ptr<Device> { return std::make_unique<DrumFactoryDevice>(self); };
            v.push_back(drumFactory);

            // REQ-trueposition-6 (user request 2026-12-04: "bring it to arstro and solaris using artboard and native dsp of
            // arstro"): True Position — the one effect offered beside the two instruments (amends REQ-device-14)
            DeviceType tp;
            tp.name = "trueposition"; tp.label = "True Position"; tp.kind = DeviceKind::Effect;
            tp.summary = "A sound placed in a room: heard by two ears at the room's centre — straight from where it is, from its "
                         "six images in the walls, and through a reverb — each path delayed by its length over the speed of "
                         "sound, quieter by its distance and shadowed by the head.";
            tp.params = {num("room.x", "Width", "m", 1, 40, 2), num("room.y", "Height", "m", 1, 40, 2), num("room.z", "Depth", "m", 1, 40, 2),
                         num("source.x", "Left / Right", "", -1, 1, 0.6), num("source.y", "Down / Up", "", -1, 1, 0.6),
                         num("source.z", "Back / Front", "", -1, 1, 0.6),
                         num("mix.dry", "Dry", "", 0, 1, 1), num("mix.wet", "Wet", "", 0, 1, 0.5),
                         num("reverb.mix", "Reverb", "", 0, 1, 0.5), num("reverb.decay", "Decay", "ms", 1000, 6000, 1000),
                         num("cut.low", "Low Cut", "Hz", 20, 10000, 200, true), num("cut.high", "High Cut", "Hz", 10000, 20000, 19000, true),
                         choice("keepgain", "Keep Gain", {"off", "on"}, 0)};
            tp.groupLabels = {{"room", "Room"}, {"source", "Source"}, {"mix", "Mix"}, {"reverb", "Reverb"}, {"cut", "Cut"}, {"", "Gain"}};
            tp.create = [](const DeviceType &self) -> std::unique_ptr<Device> { return std::make_unique<TruePositionDevice>(self); };
            v.push_back(tp);

            // REQ-prism-7 (user request 2026-12-04: "now start from EQ — the name will be Prism by arstro"): the equaliser
            // — a second effect (amends REQ-device-14)
            DeviceType prism;
            prism.name = "prism"; prism.label = "Prism"; prism.kind = DeviceKind::Effect;
            prism.summary = "An equaliser of up to 24 bands — bell, shelves, cuts, notch — each hearing the whole signal, its "
                            "mid or its side; worked as IIR (no latency) or as FIR (linear phase). A band is there when it is "
                            "on; every setting of every band is a parameter.";
            prism.params = {choice("mode", "Mode", {"iir", "fir"}, 0), num("gain", "Output", "dB", -24, 24, 0)};
            prism.groupLabels = {{"", "Prism"}};
            for (int b = 1; b <= Prism::kBands; ++b)
            {
                const std::string g = "band" + std::to_string(b);
                prism.params.push_back(choice(g + ".on", "On", {"off", "on"}, 0));
                prism.params.push_back(choice(g + ".shape", "Shape", {"bell", "lowshelf", "highshelf", "lowcut", "highcut", "notch"}, 0));
                prism.params.push_back(num(g + ".freq", "Frequency", "Hz", 20, 20000, 1000, true));
                prism.params.push_back(num(g + ".gain", "Gain", "dB", -24, 24, 0));
                prism.params.push_back(num(g + ".q", "Q", "", 0.1, 18, 0.7071, true));
                prism.params.push_back(choice(g + ".hears", "Hears", {"stereo", "mid", "side"}, 0));
                prism.groupLabels.push_back({g, "Band " + std::to_string(b)});
            }
            prism.create = [](const DeviceType &self) -> std::unique_ptr<Device> { return std::make_unique<PrismDevice>(self); };
            v.push_back(prism);

            return v;
        }();
        return all;
    }

    const DeviceType *DeviceRegistry::find(const std::string &name)
    {
        for (const auto &t : types())
            if (t.name == name) return &t;
        return nullptr;
    }

    const DeviceType *DeviceRegistry::part(const std::string &name)
    {
        for (const auto &t : partTypes())
            if (t.name == name) return &t;
        return nullptr;
    }

    std::unique_ptr<Device> DeviceRegistry::create(const std::string &name)
    {
        const DeviceType *t = find(name);
        return t ? t->create(*t) : nullptr;
    }
}
