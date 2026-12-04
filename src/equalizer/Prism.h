/*
 *  Arstro DSP Library — Prism: an equaliser of up to 24 bands, each hearing the whole signal, its mid or its side,
 *  worked as IIR (the biquads themselves) or as FIR (the same curve, linear phase) — REQ-prism-1…7.
 *
 *  The user (2026-12-04): "now start from EQ — the name will be Prism by arstro — eq by band (dynamic add band), eq mid
 *  or side, expose all param so that i can link a band amplitude [to] a side chain using formula of solaris"; then:
 *  "add feature for kind of processing, iir or fir … also show the output audio spectrum in the background".
 *
 *  A COMPOSITION, mostly. A band is a `Biquad` (RBJ, equalizer/README.md (B1)–(B10)) — two of them, one on the mid and
 *  one on the side — and the FIR kernel is those same biquads' magnitudes (B9) sampled, transformed back by `FFT` and
 *  windowed. What is new here is small: the mid/side matrix, a band's fade in and out, the kernel's design and the
 *  partitioned convolution that runs it, and the analyser's read of what comes out. The math is equalizer/README.md
 *  ## Math, (P1)–(P12).
 *
 *  Two channels in, two out (a mono host passes the one signal as both: it is all mid). Not a SignalProcessor: its
 *  bands hear a MATRIX of the channels, which that interface's one-channel `process` cannot say.
 *
 *  Nothing is allocated while it plays, except once when the sample rate changes (the kernel's size follows it).
 */
#pragma once
#include "Biquad.h"
#include "../spectral/FFT.h"
#include "../spectral/SpectrumTap.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <complex>
#include <memory>
#include <vector>

namespace arstro
{
    class Prism
    {
    public:
        static constexpr int kBands = 24;
        static constexpr int kPartitions = 8;        // (P8) the kernel in eight blocks
        static constexpr Sample kFadeMs = 10.0;      // (P5) a band's fade in and out, and the output gain's glide

        enum Shape { Bell = 0, LowShelf, HighShelf, LowCut, HighCut, Notch, kShapes };
        enum Hears { Stereo = 0, Mid, Side };
        enum Mode { Iir = 0, Fir };

        struct Band
        {
            bool on = false;
            Shape shape = Bell;
            Sample hz = 1000.0, gainDb = 0.0, q = 0.7071;
            Hears hears = Stereo;
        };

        Prism();

        void setMode(Mode mode);
        Mode mode() const { return mMode; }
        void setOutputDb(Sample db);
        void setOn(int band, bool on);
        void setShape(int band, Shape shape);
        void setFrequency(int band, Sample hz);   // 20 … 20000
        void setGainDb(int band, Sample db);      // −24 … 24 (a bell and the shelves)
        void setQ(int band, Sample q);            // 0.1 … 18
        void setHears(int band, Hears hears);
        const Band &band(int band) const { return mBands[(size_t)std::clamp(band, 0, kBands - 1)]; }

        /** The biquad a shape is. */
        static Biquad::Type typeOf(Shape shape);
        /** (P2) what one band does at `hz`, in dB — on or not. */
        static Sample bandDb(const Band &band, Sample hz, Sample sampleRate);
        /** (P3) the curve the mid (`Mid`) or the side (`Side`) is given at `hz`, in dB: the bands that are on and hear
         *  it, summed. The designed curve — what the IIR mode plays exactly and the FIR mode approximates (P7). */
        Sample responseDb(Hears channel, Sample hz) const;

        /** Samples the output lags the input: 0 as IIR; the kernel's centre plus one block as FIR (P10). */
        int latency() const { return mMode == Fir ? mN / 2 + mB : 0; }
        int kernelSize() const { return mN; }
        int blockSize() const { return mB; }

        void process(Sample &left, Sample &right);
        /** Clear the memory: the biquads, the convolution's history, the analyser. */
        void reset();

        /** (P12) what comes out, now: `points` levels in dB (0 = a full-scale sine), at `spectrumHz(i, points)`. From
         *  any thread (it reads a ring the audio thread writes); it allocates, so not from the audio thread. */
        void spectrum(float *db, int points) const;
        /** 20 Hz … 20 kHz, equal ratios. */
        static Sample spectrumHz(int i, int points);
        /** … the same, as a handle a host may keep and read from another thread, whatever becomes of this Prism. */
        std::shared_ptr<const SpectrumTap> tap() const { return mTap; }

        // ── for tests ──
        Sample amount(int band, Hears path) const { return mAmount[path == Side ? 1 : 0][(size_t)band]; }

    private:
        using Complex = std::complex<double>;
        void ensureRate();
        void allocFir();
        bool hears(int band, int path) const; // path 0 the mid, 1 the side
        void push(int band);
        void runIir(Sample &m, Sample &s);
        void runFir(Sample &m, Sample &s);
        void block();
        void design(int slot);

        std::array<Band, kBands> mBands{};
        Mode mMode = Iir;
        Sample mRate = 0.0, mFade = 1.0, mGain = 1.0, mGainTarget = 1.0;

        // IIR: a band's biquad on each path, and how far in each is (P5)
        std::array<std::array<Biquad, kBands>, 2> mEq;
        std::array<std::array<Sample, kBands>, 2> mAmount{};

        // FIR (P6)–(P11)
        int mN = 0, mB = 0, mFill = 0, mHead = 0, mCur = 0, mQuietSide = 0;
        int mFirBuilt = 0;
        bool mDirty = false, mFirst = true;
        std::unique_ptr<FFT> mFftN, mFftB;                    // the kernel's size; two blocks
        std::vector<Sample> mCos1, mCos2, mWindow;            // cos ω_k, cos 2ω_k; the Hann window
        std::array<std::array<std::vector<Complex>, 2>, 2> mKernel; // [slot][path]: its partitions' spectra
        std::array<bool, 2> mSame{{true, true}};              // [slot]: the side's kernel is the mid's
        std::array<std::vector<Complex>, 2> mX;               // [path]: the last kPartitions input spectra
        std::array<std::vector<Sample>, 2> mPrev, mIn, mOut;  // [path]: a block each
        std::vector<Complex> mWork, mAcc;

        // the analyser (P12)
        std::shared_ptr<SpectrumTap> mTap = std::make_shared<SpectrumTap>();
    };
}
