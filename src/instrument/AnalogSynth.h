/*
 *  Arstro DSP Library — AnalogSynth: a virtual-analog polysynth (REQ-analog-1…5).
 *
 *      Osc 1 (≤ 7 unison) ─ HP at f0 ┐
 *      Osc 2 (≤ 7 unison) ─ HP at f0 ┼─ mix ─▶ drive ─▶ 4-pole ZDF ladder ─▶ × amp env × velocity × volume ─▶ out
 *      Sub ─────────────────────────┤                  ▲ cutoff · 2^(env + key + velocity + LFO)
 *      Noise ───────────────────────┘
 *
 *  Why not a composition of `Oscillator`, `StateVariableFilter` and `ADSREnvelope` as BasicSynth is (rule 1): each of
 *  the three is the thing being replaced. `Oscillator` starts its unison voices in phase, has five of them and no
 *  measured detune law; the state-variable filter is two poles with no drive; `ADSREnvelope` moves in straight lines.
 *  An analog voice is band-limited steps at twice the rate, a ladder whose feedback is solved inside the sample, and
 *  envelopes that charge like a capacitor — different math, written here once. `Noise` IS reused.
 *
 *  The whole voice runs at 2× the sample rate and is decimated by a half-band filter (kLatency samples of delay, which
 *  a host compensates). Every modulated value is re-set on an ABSOLUTE grid of kControl samples counted from `reset`,
 *  so a render is the same however a host chops time. Math: instrument/README.md ## AnalogSynth (A1)–(A22).
 */
#pragma once
#include "Instrument.h"
#include "../generator/Noise.h"
#include <array>
#include <memory>
#include <vector>

namespace arstro
{
    class AnalogSynth : public Instrument
    {
    public:
        enum Wave { Saw = 0, Pulse, Triangle, Sine };
        enum FilterMode { LowPass24 = 0, LowPass12, BandPass12, HighPass12, Off }; // Off: the mix goes straight to the amp
        enum Mode { Poly = 0, Mono, Legato };
        enum LfoShape { LfoSine = 0, LfoTriangle, LfoSaw, LfoSquare, LfoRandom };
        enum Phase { Free = 0, Reset };

        struct Osc
        {
            Wave wave = Saw;
            int octave = 0;        // −3 … +3
            Sample semi = 0.0;     // −12 … +12 semitones
            Sample fine = 0.0;     // −100 … +100 cents
            Sample level = 0.8;    // 0 … 1
            Sample width = 0.5;    // the pulse's width, 0.05 … 0.95
            int unison = 1;        // 1 … 7 voices
            Sample detune = 0.3;   // 0 … 1 — the JP-8000's knob (A7)
            Sample blend = 0.5;    // 0 … 1 — centre against sides (A8)
            Sample spread = 0.7;   // 0 … 1 — the sides left and right
        };
        struct Env
        {
            Sample attack, decay, sustain, release; // ms, ms, 0 … 1, ms
        };
        struct Params
        {
            Osc osc1{};
            Osc osc2{Saw, 0, 0.0, 0.0, 0.0, 0.5, 1, 0.3, 0.5, 0.7};
            Phase phase = Free;                // unison voices start at random phases, or all at zero
            Sample subLevel = 0.0;             // 0 … 1
            int subOctave = -1;                // −1 or −2, under oscillator 1
            Wave subWave = Sine;               // Sine or Pulse (a square)
            Sample noise = 0.0;                // 0 … 1
            FilterMode filterMode = LowPass24;
            Sample cutoff = 20000.0;           // Hz
            Sample resonance = 0.0;            // 0 … 1: from 0.91 the ladder sings at its cutoff (A11)
            Sample drive = 0.0;                // dB into the ladder's tanh, 0 … 24
            Sample envAmount = 0.0;            // octaves the filter envelope opens it by (−8 … +8)
            Sample keytrack = 0.0;             // 0 … 1: the cutoff follows the note
            Sample velCutoff = 0.0;            // octaves at full velocity (0 … 4)
            Env filterEnv{3.0, 400.0, 0.5, 300.0};
            Env ampEnv{3.0, 300.0, 0.8, 250.0};
            Sample pitchEnv = 0.0;             // semitones the note starts away from itself (−24 … +24)
            Sample pitchDecay = 80.0;          // ms to come home (to 1/1000 of the way)
            LfoShape lfoShape = LfoSine;
            Sample lfoRate = 5.0;              // Hz, when not locked to the beat
            int lfoSync = 0;                   // 0 free, else an index into kSyncBeats
            Sample lfoFade = 0.0;              // ms the LFO takes to come in after a note starts
            Sample lfoPitch = 0.0;             // semitones
            Sample lfoCutoff = 0.0;            // octaves
            Sample lfoAmp = 0.0;               // 0 … 1: how far the level dips
            Sample lfoWidth = 0.0;             // 0 … 0.45: the pulse width's swing
            Mode mode = Poly;
            Sample glide = 0.0;                // ms
            Sample bendRange = 2.0;            // semitones at full bend
            Sample drift = 0.15;               // 0 … 1: each voice wanders (A21)
            Sample vibrato = 0.5;              // semitones at full mod wheel
            Sample vibratoRate = 5.5;          // Hz
            Sample volumeDb = -12.0;           // −60 … +6
            Sample velocity = 0.6;             // 0 … 1: how much velocity scales the level
        };

        static constexpr int kVoices = 16;
        static constexpr int kUnison = 7;
        static constexpr int kControl = 16;    // samples between modulation updates, counted from `reset`
        static constexpr int kTaps = 63;       // the half-band decimator
        static constexpr int kLatency = 15;    // its delay, in output samples (A5)
        /** The LFO's lengths when locked to the beat, in beats: index 1 … (index 0 is "free"). */
        static constexpr double kSyncBeats[] = {0, 16, 8, 4, 2, 1, 0.5, 0.25, 0.125, 3, 1.5, 0.75, 0.375, 4.0 / 3, 2.0 / 3, 1.0 / 3, 1.0 / 6};
        static constexpr int kSyncCount = 17;

        AnalogSynth();
        ~AnalogSynth() override;
        void setParams(const Params &p);
        const Params &params() const { return mParams; }
        /** Where the song is: the absolute sample the next render starts at, and the tempo — for an LFO locked to the
         *  beat (as Device::Transport). Without it the song is taken to start at `reset`, at 120 bpm. */
        void setTransport(long long sample, double samplesPerBeat, double beatOffset);

        void noteOn(int note, int velocity) override;
        void noteOff(int note) override;
        void allNotesOff() override;
        void reset() override;
        void render(Sample *const *out, int channels, int frames) override;
        int activeVoices() const override;
        void pitchBend(Sample amount) override;   // −1 … +1: ± bendRange semitones
        void modWheel(Sample amount) override;    // 0 … 1: the vibrato's depth

        // The formulas, for tests and for a host that draws them.
        /** (A7) the JP-8000's detune curve: the knob 0 … 1 → the widest voice's offset as a share of 0.11 f. */
        static double detuneCurve(double knob);
        /** (A6) voice `k` of `n`'s frequency offset as a share of f at full detune (0 for the centre). */
        static double unisonOffset(int k, int n);
        /** (A8) the centre's and each side's gain at `blend`, before normalising. */
        static double centreGain(double blend);
        static double sideGain(double blend);
        /** (A12) the cutoff a voice on `note` at `velocity` uses at filter-envelope value `env` and LFO value `lfo`. */
        Sample cutoffFor(int note, int velocity, Sample env, Sample lfo) const;
        /** The pitch voice `v` plays now (semitones) — for tests; −1 when silent. */
        Sample voicePitch(int v) const;

    private:
        struct Voice;
        struct OscTable { int n = 1; double off[kUnison], gain[kUnison], panL[kUnison], panR[kUnison]; };
        void buildTable(const Osc &o, OscTable &t) const;
        void control(Voice &v);                    // a voice's modulated values, at a grid point
        void renderVoice(Voice &v, int n2);        // n2 samples at 2× into mBus
        void start(Voice &v, int note, int velocity, bool glideFrom, Sample from);
        void monoOn(int note, int velocity);
        void monoOff(int note);
        double lfoValue(const Voice &v) const;
        double songBeat() const;

        std::vector<std::unique_ptr<Voice>> mVoices;
        Params mParams;
        OscTable mTable[2];
        std::array<double, kTaps> mHalf{};         // the half-band's taps
        std::array<std::array<double, kTaps>, 2> mHist{}; // its history, a ring per channel
        int mHistAt = 0;
        int mQuiet = kTaps;      // (A23) zeros written into the history since the last sound: kTaps or more, it is all zeros
        std::array<std::array<double, 2 * kControl>, 2> mBus{}; // one grid cell at 2×, both channels
        double mAttackC = 1, mDecayC = 1, mReleaseC = 1, mFAttackC = 1, mFDecayC = 1, mFReleaseC = 1, mPitchC = 1;
        double mGain = 0.25, mGainNow = -1;        // the volume, and where its ramp is
        long mClock = 0;
        long long mPos = 0;                        // samples rendered since `reset`
        long long mSongAt = 0;                     // the song's sample at mPos = mSongBase
        long long mSongBase = 0;
        double mSamplesPerBeat = 24000.0, mBeatOffset = 0.0;
        Sample mBend = 0.0, mMod = 0.0;
        uint32_t mSeed = 0x1234ABCDu;              // the next note's random phases and offsets
        int mStack[16] = {0};
        int mStackSize = 0;
    };
}
