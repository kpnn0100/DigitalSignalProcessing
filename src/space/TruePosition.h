/*
 *  Arstro DSP Library — TruePosition: a sound placed in a room (REQ-trueposition-1…6).
 *
 *  The JUCE plugin True Position (kpnn0100, 2023) on the library's channel-aware primitives: one mono input heard by
 *  two ears at the centre of a box-shaped room — straight from the source, from its six first-order wall images, and
 *  through the library's reverb. Each path is a fractional delay of its length over the speed of sound, a 1/distance
 *  gain and a head shadow. The model and every constant: src/space/README.md ## Math, (T1)–(T11).
 *
 *  Composed, not rewritten: the delay is `Delay` (one shared line, fourteen reads a sample), the shadow and the cuts
 *  are `Biquad`s, the tail is `Reverb`. What is new is the geometry that sets them.
 */
#pragma once
#include "../base/Sample.h"
#include "../equalizer/Biquad.h"
#include "../reverb/Reverb.h"
#include "../simpleProcessor/Delay.h"
#include <array>

namespace arstro
{
    class TruePosition
    {
    public:
        // (T1)–(T11)'s constants — the original plugin's, and where it had none, ours (README says which)
        static constexpr Sample kSpeedOfSound = 343.0;  // m/s
        static constexpr Sample kEarDistance = 0.20;    // m, the ears on the x axis either side of the listener
        static constexpr Sample kShadowHz = 500.0;      // the head shadow's low-pass
        static constexpr Sample kMinShadow = 0.5, kMaxShadow = 1.0;
        static constexpr Sample kShadowDegree = 150.0;  // where the left ear hears most clearly (the right: 180 − this)
        static constexpr Sample kMinDistance = 0.1;     // m: no path is shorter (T4)
        static constexpr Sample kMaxDistance = 160.0;   // m: the longest image path in a 40 m room is under 139 m
        static constexpr Sample kGlideMs = 20.0;        // (T10) a moved source glides there: its delays bend (Doppler)
        static constexpr int kTaps = 7;                 // the direct path, then the six walls' images

        TruePosition();

        // the original plugin's parameters, in its units
        void setRoomSize(int axis, Sample metres);      // 1 … 40
        void setSourcePosition(int axis, Sample p);     // −1 … 1: −1 the wall at 0, 1 the wall at the room's size
        void setDry(Sample g);                          // the direct path's gain
        void setWet(Sample g);                          // the reflections' gain
        void setReverb(Sample g);                       // the reverb's gain
        void setDecayMs(Sample ms);                     // the reverb's RT60
        void setLowCut(Sample hz);                      // the reflections' and the reverb's high-pass
        void setHighCut(Sample hz);                     // … and low-pass
        void setKeepGain(bool keep);                    // the louder ear's direct path at unity, whatever the distance

        /** One frame: mono in, two ears out. */
        void process(Sample x, Sample &left, Sample &right);
        /** Silence everywhere, every glide at its target. */
        void reset();

        // ── the geometry, readable (tests, a face) ──
        struct Path
        {
            Sample distance[2] = {0, 0};   // m, to each ear
            Sample delay[2] = {0, 0};      // samples
            Sample gain[2] = {0, 0};       // linear, (T4) — before keep gain
            Sample shadow[2] = {1, 1};     // ρ, (T5)
        };
        const Path &target(int tap) const { return mTarget[(size_t)tap]; }
        const Path &current(int tap) const { return mNow[(size_t)tap]; }
        Sample keepGainFactor() const { return mKeep; } // (T6) o
        Sample reverbSizeMs() const { return mReverbMs; } // (T8)
        Sample roomSize(int axis) const { return mRoom[(size_t)axis]; }
        Sample sourcePosition(int axis) const { return mPos[(size_t)axis]; }
        /** (T5): the share of an ear's sound that is not shadowed, for a source at `degree` on the XZ plane. */
        static Sample shadowRatio(Sample degree, int ear);

    private:
        void update();
        void ensureRate();
        std::array<Sample, 3> mRoom{{2.0, 2.0, 2.0}}, mPos{{0.6, 0.6, 0.6}};
        Sample mDry = 1.0, mWet = 0.5, mRev = 0.5, mDecay = 1000.0, mLow = 200.0, mHigh = 19000.0;
        bool mKeepGain = false, mFirst = true;
        Sample mKeep = 1.0, mReverbMs = 10.0, mRate = 0.0, mGlide = 1.0;
        std::array<Path, kTaps> mTarget{}, mNow{};
        Delay mLine;
        std::array<std::array<Biquad, 2>, kTaps> mShadow;
        std::array<Biquad, 2> mLowCut, mHighCut;
        Reverb mReverbFx;
    };
}
