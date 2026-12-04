#pragma once
/*
 *  SpectrumTap — what a device's output sounds like now, for a face that draws it (REQ-prism-6).
 *
 *  A ring of the last kSize samples that ONE thread writes (the one that renders) and any other reads: every sample an
 *  atomic, so a read is never a race — it may catch a ring part old, part new, which a spectrum drawn sixty times a
 *  second does not show. A device hands it out as a shared_ptr, so a host may keep reading it after the device (an
 *  engine swapped out) is gone: it then holds the last sound, and no dangling pointer.
 *
 *  The math is src/equalizer/README.md (P12).
 */
#include "FFT.h"
#include <atomic>
#include <memory>

namespace arstro
{
    class SpectrumTap
    {
    public:
        static constexpr int kSize = 4096;

        SpectrumTap();
        /** The thread that renders: one sample, and the rate it is at. Allocates nothing. */
        void write(float x)
        {
            const int at = mPos.load(std::memory_order_relaxed);
            mRing[(size_t)at].store(x, std::memory_order_relaxed);
            mPos.store((at + 1) % kSize, std::memory_order_relaxed);
        }
        void setRate(double sampleRate) { mRate.store(sampleRate, std::memory_order_relaxed); }
        void clear();
        /** (P12) `points` levels in dB (0 = a full-scale sine) at `hz(i, points)`. Any thread but the one that renders
         *  (it allocates its work). */
        void read(float *db, int points) const;
        /** 20 Hz … 20 kHz, equal ratios. */
        static double hz(int i, int points);

    private:
        std::unique_ptr<std::atomic<float>[]> mRing;
        std::atomic<int> mPos{0};
        std::atomic<double> mRate{48000.0};
        FFT mFft{kSize};
    };
}
