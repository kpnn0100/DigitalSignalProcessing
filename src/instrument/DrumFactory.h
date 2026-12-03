/*
 *  Arstro DSP Library — DrumFactory: a drum you drew, played in tune (REQ-drumfactory-1…4).
 *
 *  The sound is ONE sample — drawn by hand, edited, or rendered from a kick recipe — and the note it is tuned to (its
 *  root). A key plays it resampled by 2^((key − root)/12), so a kick drawn to end on F sits on F and follows the song.
 *  A fade-out is applied as it plays, in the SAMPLE's time, so it is kept apart from the samples (and stays at the
 *  same place in the sound however it is transposed). Eight voices; a key struck again while its voice sounds restarts
 *  it. The sample is copied in (`setSample`, never on the audio thread); `render` allocates nothing.
 *
 *  The kick recipes are a pitch curve (ms → MIDI note), a level curve (ms → 0 … 1), a click, a drive and a little
 *  harmonic tone — rendered to a sample once, as the starting point a person then draws over. Math:
 *  instrument/README.md ## DrumFactory (D1)–(D6).
 */
#pragma once
#include "Instrument.h"
#include <array>
#include <string>
#include <utility>
#include <vector>

namespace arstro
{
    class DrumFactory : public Instrument
    {
    public:
        enum FadeShape { Smooth = 0, Linear, Fast, Slow };
        struct Params
        {
            int root = 33;           // MIDI note the sample is tuned to (A1)
            double tune = 0.0;       // cents, −100 … +100
            double fadeStart = 0.0;  // ms into the sample
            double fadeLength = 0.0; // ms; 0 = no fade
            FadeShape fadeShape = Smooth;
            double volumeDb = -6.0;
            double velocity = 0.5;   // 0 … 1: how much velocity scales the level
        };
        struct Kick
        {
            std::string name, tag;
            double lengthMs;
            std::vector<std::pair<double, double>> pitch; // (ms, MIDI note), ascending in ms
            std::vector<std::pair<double, double>> level; // (ms, 0 … 1)
            double click, drive, tone;
            // REQ-drumfactory-7 (appended: the first twelve recipes are written without them) — what makes a snare, a
            // hat, a clap: a NOISE layer with its own envelope and band, a METAL ring (six square partials at a
            // cymbal's inharmonic ratios, on the pitch curve), and how much of the tonal body there is
            std::string kind = "Kick";                             // its category: Kick, 808, Snare, Clap, Hat, Cymbal, Tom, Perc, FX
            double body = 1.0;                                     // the tonal body's level (0: none)
            double noise = 0.0;                                    // the noise layer's level
            std::vector<std::pair<double, double>> noiseLevel;     // (ms, 0 … 1); empty: the body's `level`
            double noiseLow = 20.0, noiseHigh = 20000.0;           // its band, Hz (a high-pass then a low-pass, two poles each)
            double metal = 0.0;                                    // the ring's level, through the same envelope and band
            int root() const { return (int)(pitch.back().second + 0.5); } // the note the kick's body ends on
            bool tuned() const { return body > 0.0 && noise < 0.4 && metal == 0.0; } // its body can be measured on a note
        };

        static constexpr int kVoices = 8;
        static constexpr double kMaxSeconds = 4.0;

        DrumFactory();
        void setParams(const Params &p);
        const Params &params() const { return mParams; }
        /** The sound, mono, recorded at `rate` Hz — at most kMaxSeconds (the rest is cut). COPIED: never on the audio thread. */
        void setSample(const float *mono, long long frames, double rate);
        const std::vector<float> &sample() const { return mSample; }
        double sampleRate() const { return mRate; }

        void noteOn(int note, int velocity) override;
        void noteOff(int note) override {}       // a drum plays to its end (or its fade)
        void allNotesOff() override {}
        void reset() override;
        void render(Sample *const *out, int channels, int frames) override;
        int activeVoices() const override;

        // ── the recipes and the pieces of the math, for tests and for an editor that draws them ──
        static const std::vector<Kick> &kicks();
        /** REQ-drumfactory-7: the recipes' categories, in the order a list shows them. */
        static const std::vector<std::string> &kinds();
        /** (D1)–(D4): a kick's sample at `rate` Hz, peak ≤ 0.9. */
        static std::vector<float> renderKick(const Kick &k, double rate);
        /** (D6): the fade's gain at `x` ∈ [0, 1] of its length (1 at its start, 0 at its end). */
        static double fadeGain(FadeShape s, double x);
        /** (D5): the step through the sample per output sample, for `note`. */
        double stepFor(int note, double outRate) const;

    private:
        struct Voice
        {
            bool on = false;
            int note = 0;
            double pos = 0.0, step = 1.0, gain = 0.0;
            long long age = 0;
        };
        double gainAt(double pos) const;       // the fade, at a position in the sample
        Params mParams;
        std::vector<float> mSample;
        double mRate = 48000.0;
        std::array<Voice, kVoices> mVoices{};
        long long mAge = 0;
        double mLevel = 0.5;                   // the volume, linear
    };
}
