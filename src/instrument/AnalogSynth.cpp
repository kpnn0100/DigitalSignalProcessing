#include "AnalogSynth.h"
#include "../base/AudioConfig.h"
#include <algorithm>
#include <cmath>

// Math: instrument/README.md ## AnalogSynth — the (A·) tags below are its equations.

namespace arstro
{
    constexpr double AnalogSynth::kSyncBeats[];

    namespace
    {
        constexpr double kPi = 3.14159265358979323846;
        constexpr double kHeadroom = 0.25;   // (A13) the level the mix meets the ladder's tanh at
        constexpr double kOvershoot = 1.3;   // (A15) where an attack aims
        constexpr double kMaxFeedback = 4.4; // (A11) k at resonance 1: 4 is the edge of oscillation, the rest lets it grow
        constexpr double kDriftCents = 12.0; // (A21) the widest a voice wanders at drift 1
        // (A6) Szabo's seven voices, as shares of the fundamental at full detune
        constexpr double kSeven[7] = {-0.11002313, -0.06288439, -0.01952356, 0.0, 0.01991221, 0.06216538, 0.10745242};

        double fsNow() { return std::max(8000.0, (double)AudioConfig::instance().sampleRate()); }
        double midiHz(double p) { return 440.0 * std::exp2((p - 69.0) / 12.0); }

        // (A2) the four-point polynomial band-limited step: 2·(the cubic B-spline's running integral − the step it
        // replaces), x the distance from the step in samples; t in [0,1) the phase, dt its move a sample (dt < ¼)
        inline double blep(double t, double dt)
        {
            double x;
            if (t < 2.0 * dt) x = t / dt;
            else if (t > 1.0 - 2.0 * dt) x = (t - 1.0) / dt;
            else return 0.0;
            if (x < -1.0) { const double u = 2.0 + x; return u * u * u * u / 12.0; }
            if (x < 0.0) return 1.0 + 4.0 * x / 3.0 - 2.0 * x * x * x / 3.0 - x * x * x * x / 4.0;
            if (x < 1.0) return -1.0 + 4.0 * x / 3.0 - 2.0 * x * x * x / 3.0 + x * x * x * x / 4.0;
            const double u = 2.0 - x;
            return -u * u * u * u / 12.0;
        }
        // (A3) its integral, for a corner
        inline double blamp(double t, double dt)
        {
            double x;
            if (t < 2.0 * dt) x = t / dt;
            else if (t > 1.0 - 2.0 * dt) x = (t - 1.0) / dt;
            else return 0.0;
            const double x2 = x * x, x4 = x2 * x2;
            if (x < -1.0) { const double u = 2.0 + x; return u * u * u * u * u / 60.0; }
            if (x < 0.0) return 7.0 / 15.0 + x + 2.0 * x2 / 3.0 - x4 / 6.0 - x4 * x / 20.0;
            if (x < 1.0) return 7.0 / 15.0 - x + 2.0 * x2 / 3.0 - x4 / 6.0 + x4 * x / 20.0;
            const double u = 2.0 - x;
            return u * u * u * u * u / 60.0;
        }
        inline double wrap(double t) { return t - std::floor(t); }

        inline double wave(int w, double t, double dt, double width)
        {
            switch (w)
            {
            case AnalogSynth::Saw: return 2.0 * t - 1.0 - blep(t, dt);
            case AnalogSynth::Pulse: // (A2) two steps; its mean taken away so the width moves no DC
                return (t < width ? 1.0 : -1.0) + blep(t, dt) - blep(wrap(t + 1.0 - width), dt) - (2.0 * width - 1.0);
            case AnalogSynth::Triangle: // (A3) corners at 0 (the slope turns by +8) and ½ (−8); blamp is twice the residual
                return (t < 0.5 ? 4.0 * t - 1.0 : 3.0 - 4.0 * t) + 4.0 * dt * (blamp(t, dt) - blamp(wrap(t + 0.5), dt));
            default: return std::sin(2.0 * kPi * t);
            }
        }

        uint32_t xorshift(uint32_t &s)
        {
            s ^= s << 13; s ^= s >> 17; s ^= s << 5;
            return s;
        }
        double unit(uint32_t &s) { return (double)(xorshift(s) >> 8) / 16777216.0; } // [0,1)
        double hashUnit(uint32_t x) // a value in [−1,1) for an integer: the LFO's random steps
        {
            x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
            return (double)(x >> 8) / 8388608.0 - 1.0;
        }
        // (A15)–(A16) a time (ms) → the share of the way covered each step at `rate`
        double coef(double ms, double rate, double span)
        {
            if (ms <= 0.0) return 1.0;
            return 1.0 - std::exp(-span / (ms * 0.001 * rate));
        }

        struct EnvState
        {
            enum Stage { Idle, Attack, Decay, Release } stage = Idle;
            double level = 0.0;
            void on() { stage = Attack; }
            void off() { if (stage != Idle) stage = Release; }
            // (A15)–(A16)
            inline double tick(double ca, double cd, double cr, double sustain)
            {
                switch (stage)
                {
                case Attack:
                    level += (kOvershoot - level) * ca;
                    if (level >= 1.0) { level = 1.0; stage = Decay; }
                    break;
                case Decay: level += (sustain - level) * cd; break;
                case Release:
                    level -= level * cr;
                    if (level < 1e-4) { level = 0.0; stage = Idle; }
                    break;
                default: break;
                }
                return level;
            }
        };
    }

    struct AnalogSynth::Voice
    {
        bool active = false, held = false;
        int note = 60, velocity = 100;
        long age = 0;
        double vel = 1.0;                         // the level velocity gives
        double pFrom = 60, pTo = 60;              // (A20) the glide
        int glideLeft = 0, glideTotal = 0;
        double pitch = 60;                        // what it plays now, semitones
        double phase[2][kUnison] = {{0}}, inc[2][kUnison] = {{0}};
        double hpA[2] = {0, 0}, hpX[2][2] = {{0}}, hpY[2][2] = {{0}}; // (A9) per oscillator, per channel
        double subPhase = 0, subInc = 0;
        double width[2] = {0.5, 0.5};
        Noise noise;
        double drift[2] = {0, 0}, driftTo[2] = {0, 0}, offset[2] = {0, 0}; // (A21)
        uint32_t seed = 1;
        double s[2][4] = {{0}};                   // (A10) the ladder's four states, per channel
        double g = 0, gStep = 0;                  // its coefficient, ramped across a grid cell
        EnvState amp, fenv;
        double penv = 0.0;                        // (A17)
        double lfoPhase = 0.0, lfoAge = 0.0, lfo = 0.0; // free phase (cycles), seconds since the note, its value now
        double ampMod = 1.0;
    };

    AnalogSynth::AnalogSynth()
    {
        for (int i = 0; i < kVoices; ++i)
        {
            mVoices.push_back(std::make_unique<Voice>());
            mVoices.back()->noise.setSeed(0xA5A50000u + (uint32_t)i);
        }
        // (A4) the half-band: a Kaiser-windowed sinc at a quarter of the 2× rate
        const int c = (kTaps - 1) / 2;
        auto bessel0 = [](double x) {
            double sum = 1.0, term = 1.0;
            for (int k = 1; k < 30; ++k) { term *= (x / (2.0 * k)) * (x / (2.0 * k)); sum += term; }
            return sum;
        };
        const double beta = 8.0;
        double total = 0.0;
        for (int j = 0; j < kTaps; ++j)
        {
            const int n = j - c;
            const double sinc = n == 0 ? 0.5 : std::sin(0.5 * kPi * n) / (kPi * n);
            const double r = (double)n / c;
            mHalf[(size_t)j] = sinc * bessel0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / bessel0(beta);
            total += mHalf[(size_t)j];
        }
        for (auto &h : mHalf) h /= total;
        setParams(mParams);
    }

    AnalogSynth::~AnalogSynth() = default;

    // ── the formulas ────────────────────────────────────────────────────────────────────────

    double AnalogSynth::detuneCurve(double x) // (A7)
    {
        x = std::clamp(x, 0.0, 1.0);
        static const double c[12] = {10028.7312891634, -50818.8652045924, 111363.4808729368, -138150.6761080548,
                                     106649.6679158292, -53046.9642751875, 17019.9518580080, -3425.0836591318,
                                     404.2703938388, -24.1878824391, 0.6717417634, 0.0030115596};
        double y = 0.0;
        for (double k : c) y = y * x + k;
        return std::max(0.0, y);
    }

    double AnalogSynth::unisonOffset(int k, int n) // (A6)
    {
        if (n <= 1) return 0.0;
        if (n == 7) return kSeven[k];
        const double u = 2.0 * k / (n - 1.0) - 1.0; // −1 … +1
        return (u < 0 ? -1.0 : 1.0) * 0.11 * std::pow(std::abs(u), 1.55);
    }

    double AnalogSynth::centreGain(double x) { return -0.55366 * x + 0.99785; }                  // (A8)
    double AnalogSynth::sideGain(double x) { return -0.73764 * x * x + 1.2841 * x + 0.044372; } // (A8)

    void AnalogSynth::buildTable(const Osc &o, OscTable &t) const
    {
        const int n = std::clamp(o.unison, 1, kUnison);
        t.n = n;
        const double curve = detuneCurve(o.detune), blend = std::clamp((double)o.blend, 0.0, 1.0);
        const int sides = n - (n % 2);
        double power = 0.0;
        for (int k = 0; k < n; ++k)
        {
            const double off = unisonOffset(k, n);
            const bool centre = (n % 2 == 1) && k == n / 2;
            t.off[k] = off * curve;
            // (A8) six sides in the JP-8000: a different count shares the same total power
            t.gain[k] = n == 1 ? 1.0 : (centre ? centreGain(blend) : sideGain(blend) * std::sqrt(6.0 / std::max(1, sides)));
            power += t.gain[k] * t.gain[k];
            // (A9b) the sides alternate left and right, the wider the further out
            const double u = n == 1 ? 0.0 : 2.0 * k / (n - 1.0) - 1.0;
            const double pan = centre ? 0.0 : std::clamp((double)o.spread, 0.0, 1.0) * std::abs(u) * ((k % 2) ? 1.0 : -1.0);
            const double th = (pan + 1.0) * kPi / 4.0;
            t.panL[k] = std::cos(th) * std::sqrt(2.0);
            t.panR[k] = std::sin(th) * std::sqrt(2.0);
        }
        const double norm = 1.0 / std::sqrt(std::max(1e-9, power)); // one voice's power, however many play
        for (int k = 0; k < n; ++k) t.gain[k] *= norm;
    }

    Sample AnalogSynth::cutoffFor(int note, int velocity, Sample env, Sample lfo) const // (A12)
    {
        const double oct = mParams.envAmount * env + mParams.keytrack * (note - 60) / 12.0 +
                           mParams.velCutoff * velocity / 127.0 + mParams.lfoCutoff * lfo;
        return (Sample)std::clamp((double)mParams.cutoff * std::exp2(oct), 20.0, std::min(20000.0, 0.45 * fsNow()));
    }

    void AnalogSynth::setParams(const Params &p)
    {
        mParams = p;
        buildTable(p.osc1, mTable[0]);
        buildTable(p.osc2, mTable[1]);
        const double r2 = 2.0 * fsNow(), rc = fsNow() / kControl;
        const double up = std::log(kOvershoot / (kOvershoot - 1.0)), down = std::log(1000.0);
        mAttackC = coef(p.ampEnv.attack, r2, up);
        mDecayC = coef(p.ampEnv.decay, r2, down);
        mReleaseC = coef(p.ampEnv.release, r2, down);
        mFAttackC = coef(p.filterEnv.attack, rc, up);
        mFDecayC = coef(p.filterEnv.decay, rc, down);
        mFReleaseC = coef(p.filterEnv.release, rc, down);
        mPitchC = coef(p.pitchDecay, rc, down);
        mGain = std::pow(10.0, p.volumeDb / 20.0);
        if (mGainNow < 0 || activeVoices() == 0) mGainNow = mGain; // nothing sounding: nothing to ease
    }

    void AnalogSynth::setTransport(long long sample, double samplesPerBeat, double beatOffset)
    {
        mSongAt = sample;
        mSongBase = mPos;
        mSamplesPerBeat = std::max(1.0, samplesPerBeat);
        mBeatOffset = beatOffset;
    }

    double AnalogSynth::songBeat() const { return mBeatOffset + (double)(mSongAt + (mPos - mSongBase)) / mSamplesPerBeat; }

    // ── notes ───────────────────────────────────────────────────────────────────────────────

    void AnalogSynth::start(Voice &v, int note, int velocity, bool glideFrom, Sample from)
    {
        const bool fresh = !v.active;
        v.note = note; v.velocity = velocity;
        v.vel = 1.0 - mParams.velocity + mParams.velocity * velocity / 127.0;
        v.age = ++mClock;
        v.held = true;
        v.pTo = note;
        v.pFrom = glideFrom ? (double)from : (double)note;
        v.glideTotal = glideFrom ? (int)std::ceil(mParams.glide * 0.001 * fsNow() / kControl) : 0;
        v.glideLeft = v.glideTotal;
        if (fresh)
        {
            v.seed = xorshift(mSeed) | 1u;
            for (int o = 0; o < 2; ++o)
            {
                for (int k = 0; k < kUnison; ++k) v.phase[o][k] = mParams.phase == Free ? unit(v.seed) : 0.0; // (A9a)
                v.hpX[o][0] = v.hpX[o][1] = v.hpY[o][0] = v.hpY[o][1] = 0.0;
                v.offset[o] = (unit(v.seed) * 2.0 - 1.0) * 0.4;  // (A21) where this note sits within the drift
                v.drift[o] = v.driftTo[o] = 0.0;
            }
            v.subPhase = 0.0;
            for (auto &ch : v.s) for (double &x : ch) x = 0.0;
            v.amp = EnvState{};
            v.fenv = EnvState{};
        }
        v.active = true;
        v.amp.on();
        v.fenv.on();
        v.penv = mParams.pitchEnv;
        v.lfoPhase = 0.0;
        v.lfoAge = 0.0;
        control(v);
        v.gStep = 0.0;
    }

    void AnalogSynth::noteOn(int note, int velocity)
    {
        note = std::clamp(note, 0, 127);
        velocity = std::clamp(velocity, 1, 127);
        if (mParams.mode != Poly) { monoOn(note, velocity); return; }
        Voice *pick = nullptr;
        for (auto &v : mVoices) if (v->active && v->note == note) { pick = v.get(); break; }
        if (!pick) for (auto &v : mVoices) if (!v->active) { pick = v.get(); break; }
        if (!pick) // (A22) the longest-released, else the oldest
        {
            for (auto &v : mVoices) if (!v->held && (!pick || v->age < pick->age)) pick = v.get();
            if (!pick) for (auto &v : mVoices) if (!pick || v->age < pick->age) pick = v.get();
        }
        start(*pick, note, velocity, false, 0);
    }

    void AnalogSynth::monoOn(int note, int velocity) // (A20)
    {
        for (int i = 0; i < mStackSize; ++i)
            if (mStack[i] == note) { std::copy(mStack + i + 1, mStack + mStackSize, mStack + i); --mStackSize; break; }
        if (mStackSize == 16) { std::copy(mStack + 1, mStack + 16, mStack); --mStackSize; }
        mStack[mStackSize++] = note;
        Voice &v = *mVoices[0];
        const bool sounding = v.active && v.held;
        if (sounding && mParams.mode == Legato)
        {
            v.pFrom = v.pitch; v.pTo = note; v.note = note;
            v.glideTotal = (int)std::ceil(mParams.glide * 0.001 * fsNow() / kControl);
            v.glideLeft = v.glideTotal;
            return;
        }
        start(v, note, velocity, v.active && mParams.glide > 0, (Sample)v.pitch);
    }

    void AnalogSynth::monoOff(int note)
    {
        const bool top = mStackSize > 0 && mStack[mStackSize - 1] == note;
        for (int i = 0; i < mStackSize; ++i)
            if (mStack[i] == note) { std::copy(mStack + i + 1, mStack + mStackSize, mStack + i); --mStackSize; break; }
        Voice &v = *mVoices[0];
        if (!top || !v.active) return;
        if (mStackSize > 0) // back to the key now on top, sliding, never striking
        {
            v.pFrom = v.pitch; v.pTo = mStack[mStackSize - 1]; v.note = mStack[mStackSize - 1];
            v.glideTotal = (int)std::ceil(mParams.glide * 0.001 * fsNow() / kControl);
            v.glideLeft = v.glideTotal;
        }
        else { v.held = false; v.amp.off(); v.fenv.off(); }
    }

    void AnalogSynth::noteOff(int note)
    {
        if (mParams.mode != Poly) { monoOff(note); return; }
        for (auto &v : mVoices)
            if (v->active && v->held && v->note == note) { v->held = false; v->amp.off(); v->fenv.off(); }
    }

    void AnalogSynth::allNotesOff()
    {
        mStackSize = 0;
        for (auto &v : mVoices) if (v->active) { v->held = false; v->amp.off(); v->fenv.off(); }
    }

    void AnalogSynth::reset()
    {
        for (int i = 0; i < kVoices; ++i)
        {
            Voice &v = *mVoices[(size_t)i];
            v = Voice();
            v.noise.setSeed(0xA5A50000u + (uint32_t)i);
        }
        for (auto &h : mHist) h.fill(0.0);
        mHistAt = 0;
        mQuiet = kTaps;
        mClock = 0; mPos = 0; mSongAt = 0; mSongBase = 0;
        mSeed = 0x1234ABCDu;
        mStackSize = 0;
        mGainNow = mGain;
    }

    int AnalogSynth::activeVoices() const
    {
        int n = 0;
        for (auto &v : mVoices) n += v->active;
        return n;
    }

    void AnalogSynth::pitchBend(Sample a) { mBend = std::clamp(a, (Sample)-1.0, (Sample)1.0); }
    void AnalogSynth::modWheel(Sample a) { mMod = std::clamp(a, (Sample)0.0, (Sample)1.0); }
    Sample AnalogSynth::voicePitch(int v) const
    {
        return (v >= 0 && v < kVoices && mVoices[(size_t)v]->active) ? (Sample)mVoices[(size_t)v]->pitch : (Sample)-1.0;
    }

    // ── modulation, at a grid point ─────────────────────────────────────────────────────────

    double AnalogSynth::lfoValue(const Voice &v) const // (A18)
    {
        double cycles = v.lfoPhase;
        if (mParams.lfoSync > 0 && mParams.lfoSync < kSyncCount) cycles = songBeat() / kSyncBeats[mParams.lfoSync];
        const double t = wrap(cycles);
        switch (mParams.lfoShape)
        {
        case LfoTriangle: return t < 0.25 ? 4.0 * t : (t < 0.75 ? 2.0 - 4.0 * t : 4.0 * t - 4.0);
        case LfoSaw: return 1.0 - 2.0 * t;
        case LfoSquare: return t < 0.5 ? 1.0 : -1.0;
        case LfoRandom: return hashUnit((uint32_t)(long long)std::floor(cycles) * 2654435761u + (mParams.lfoSync > 0 ? 0u : v.seed));
        default: return std::sin(2.0 * kPi * t);
        }
    }

    void AnalogSynth::control(Voice &v)
    {
        const double fs = fsNow(), cell = kControl / fs;
        // (A20) the glide: linear in semitones, constant time
        double p = v.pTo;
        if (v.glideLeft > 0)
        {
            p = v.pTo - (v.pTo - v.pFrom) * v.glideLeft / std::max(1, v.glideTotal);
            --v.glideLeft;
        }
        // (A18) the LFO, fading in
        const double fade = mParams.lfoFade > 0 ? std::min(1.0, v.lfoAge / (mParams.lfoFade * 0.001)) : 1.0;
        v.lfo = lfoValue(v) * fade;
        v.lfoPhase += mParams.lfoRate * cell;
        v.lfoAge += cell;
        // (A19) the wheels, (A17) the pitch envelope
        p += mBend * mParams.bendRange + v.lfo * mParams.lfoPitch + v.penv;
        if (mMod > 0) p += mMod * mParams.vibrato * std::sin(2.0 * kPi * mParams.vibratoRate * (double)mPos / fs);
        v.penv -= v.penv * mPitchC;
        v.pitch = p;
        const Osc *osc[2] = {&mParams.osc1, &mParams.osc2};
        for (int o = 0; o < 2; ++o)
        {
            // (A21) the drift: a slow random walk toward a new random place a few times a second
            if (mParams.drift > 0)
            {
                if (unit(v.seed) < 6.0 * cell) v.driftTo[o] = unit(v.seed) * 2.0 - 1.0;
                v.drift[o] += (v.driftTo[o] - v.drift[o]) * std::min(1.0, 3.0 * cell);
            }
            const double cents = mParams.drift * kDriftCents * (v.drift[o] * 0.6 + v.offset[o]);
            const double f = midiHz(p + 12.0 * osc[o]->octave + osc[o]->semi + (osc[o]->fine + cents) / 100.0); // (A1)
            for (int k = 0; k < mTable[o].n; ++k)
                v.inc[o][k] = std::min(0.24, f * (1.0 + mTable[o].off[k]) / (2.0 * fs)); // (A6)
            v.hpA[o] = mTable[o].n > 1 ? std::exp(-2.0 * kPi * std::min(f, 0.2 * fs) / (2.0 * fs)) : -1.0; // (A9)
            v.width[o] = std::clamp((double)osc[o]->width + mParams.lfoWidth * v.lfo, 0.05, 0.95);
        }
        v.subInc = std::min(0.24, midiHz(p + 12.0 * (mParams.osc1.octave + mParams.subOctave)) / (2.0 * fs));
        // (A12) the cutoff → (A10) g, ramped to across the cell
        const double env = v.fenv.tick(mFAttackC, mFDecayC, mFReleaseC, mParams.filterEnv.sustain);
        const double g = std::tan(kPi * cutoffFor(v.note, v.velocity, (Sample)env, (Sample)v.lfo) / (2.0 * fs));
        v.gStep = (g - v.g) / (2.0 * kControl);
        if (v.g <= 0.0) { v.g = g; v.gStep = 0.0; }
        v.ampMod = 1.0 - mParams.lfoAmp * (0.5 - 0.5 * v.lfo);
    }

    // ── a voice, at twice the rate ──────────────────────────────────────────────────────────

    void AnalogSynth::renderVoice(Voice &v, int n2)
    {
        const Osc *osc[2] = {&mParams.osc1, &mParams.osc2};
        const double k = kMaxFeedback * std::clamp((double)mParams.resonance, 0.0, 1.0); // (A11)
        const bool bypass = mParams.filterMode == Off;
        const double din = std::pow(10.0, mParams.drive / 20.0);
        const double in = kHeadroom * din * (1.0 + 0.5 * k), outGain = 1.0 / (kHeadroom * std::sqrt(din)); // (A13)
        const double sustain = mParams.ampEnv.sustain;
        const bool subOn = mParams.subLevel > 0, noiseOn = mParams.noise > 0;
        for (int i = 0; i < n2; ++i)
        {
            double x[2] = {0.0, 0.0};
            for (int o = 0; o < 2; ++o)
            {
                if (osc[o]->level <= 0) continue;
                const OscTable &t = mTable[o];
                double l = 0.0, r = 0.0;
                for (int u = 0; u < t.n; ++u)
                {
                    double ph = v.phase[o][u];
                    const double y = wave(osc[o]->wave, ph, v.inc[o][u], v.width[o]) * t.gain[u];
                    ph += v.inc[o][u];
                    v.phase[o][u] = ph >= 1.0 ? ph - 1.0 : ph;
                    l += y * t.panL[u];
                    r += y * t.panR[u];
                }
                if (v.hpA[o] >= 0) // (A9) the unison's sum, high-passed at the fundamental
                {
                    const double yl = v.hpA[o] * (v.hpY[o][0] + l - v.hpX[o][0]), yr = v.hpA[o] * (v.hpY[o][1] + r - v.hpX[o][1]);
                    v.hpX[o][0] = l; v.hpX[o][1] = r; v.hpY[o][0] = yl; v.hpY[o][1] = yr;
                    l = yl; r = yr;
                }
                x[0] += l * osc[o]->level;
                x[1] += r * osc[o]->level;
            }
            if (subOn)
            {
                const double y = wave(mParams.subWave == Sine ? Sine : Pulse, v.subPhase, v.subInc, 0.5) * mParams.subLevel;
                v.subPhase += v.subInc;
                if (v.subPhase >= 1.0) v.subPhase -= 1.0;
                x[0] += y; x[1] += y;
            }
            if (noiseOn)
            {
                const double y = v.noise.next() * mParams.noise;
                x[0] += y; x[1] += y;
            }
            // (A10) the ladder: the feedback resolved inside the sample
            v.g += v.gStep;
            const double g = v.g, G = g / (1.0 + g), a = 1.0 / (1.0 + g);
            const double G2 = G * G, G3 = G2 * G, G4 = G2 * G2;
            const double amp = v.amp.tick(mAttackC, mDecayC, mReleaseC, sustain) * v.vel * v.ampMod;
            for (int c = 0; c < 2; ++c)
            {
                if (bypass) { mBus[(size_t)c][(size_t)i] += x[c] * amp; continue; }
                double *s = v.s[c];
                const double S = a * (G3 * s[0] + G2 * s[1] + G * s[2] + s[3]);
                const double u = std::tanh((x[c] * in - k * S) / (1.0 + k * G4)); // (A11), (A13)
                double y1, y2, y3, y4, w;
                w = (u - s[0]) * G; y1 = w + s[0]; s[0] = y1 + w;
                w = (y1 - s[1]) * G; y2 = w + s[1]; s[1] = y2 + w;
                w = (y2 - s[2]) * G; y3 = w + s[2]; s[2] = y3 + w;
                w = (y3 - s[3]) * G; y4 = w + s[3]; s[3] = y4 + w + 1e-20;
                double y; // (A14)
                switch (mParams.filterMode)
                {
                case LowPass12: y = y2; break;
                case BandPass12: y = 2.0 * (y1 - y2); break;
                case HighPass12: y = u - 2.0 * y1 + y2; break;
                default: y = y4; break;
                }
                mBus[(size_t)c][(size_t)i] += y * outGain * amp;
            }
        }
        if (v.amp.stage == EnvState::Idle) v.active = false;
    }

    void AnalogSynth::render(Sample *const *out, int channels, int frames)
    {
        int done = 0;
        while (done < frames)
        {
            const int inCell = (int)(mPos % kControl);
            const int n = std::min(frames - done, kControl - inCell);
            if (inCell == 0)
                for (auto &v : mVoices) if (v->active) control(*v);
            for (auto &b : mBus) std::fill(b.begin(), b.begin() + 2 * n, 0.0);
            bool sounding = false;
            for (auto &v : mVoices) if (v->active) { renderVoice(*v, 2 * n); sounding = true; }
            if (!sounding && mQuiet >= kTaps)
            {
                // (A23) nothing sounds and the decimator's history is all zeros: its output is exactly zero — only the
                // volume's ease goes on, a sample at a time as below, so a render is the same however it is chopped
                for (int i = 0; i < n; ++i) mGainNow += (mGain - mGainNow) * 0.01;
                mPos += n;
                done += n;
                continue;
            }
            mQuiet = sounding ? 0 : mQuiet + 2 * n;
            // (A4)–(A5) down to the sample rate; the volume ramped across the cell
            for (int i = 0; i < n; ++i)
            {
                mGainNow += (mGain - mGainNow) * 0.01; // the volume eased, a sample at a time: no step, however chopped
                double y[2];
                for (int c = 0; c < 2; ++c)
                {
                    auto &h = mHist[(size_t)c];
                    h[(size_t)mHistAt] = mBus[(size_t)c][(size_t)(2 * i)];
                    h[(size_t)((mHistAt + 1) % kTaps)] = mBus[(size_t)c][(size_t)(2 * i + 1)];
                    double acc = 0.0;
                    int at = (mHistAt + 1) % kTaps; // the newest
                    for (int j = 0; j < kTaps; ++j)
                    {
                        acc += mHalf[(size_t)j] * h[(size_t)at];
                        at = at == 0 ? kTaps - 1 : at - 1;
                    }
                    y[c] = acc * mGainNow;
                }
                mHistAt = (mHistAt + 2) % kTaps;
                if (channels >= 2) { out[0][done + i] += (Sample)y[0]; out[1][done + i] += (Sample)y[1]; }
                else if (channels == 1) out[0][done + i] += (Sample)(0.5 * (y[0] + y[1]));
            }
            mPos += n;
            done += n;
        }
    }
}
