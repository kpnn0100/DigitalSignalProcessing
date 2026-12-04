#include "SpectrumTap.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace arstro
{
    namespace
    {
        constexpr double kPi = 3.14159265358979323846;
    }

    SpectrumTap::SpectrumTap()
    {
        mRing.reset(new std::atomic<float>[kSize]);
        clear();
    }

    void SpectrumTap::clear()
    {
        for (int i = 0; i < kSize; ++i) mRing[(size_t)i].store(0.0f, std::memory_order_relaxed);
    }

    double SpectrumTap::hz(int i, int points) { return 20.0 * std::pow(1000.0, points > 1 ? (double)i / (double)(points - 1) : 0.0); }

    // (P12) the last kSize samples, Hann-windowed, transformed; each point the strongest bin it covers
    void SpectrumTap::read(float *db, int points) const
    {
        if (!db || points <= 0) return;
        const int n = kSize;
        std::vector<std::complex<double>> x((size_t)n);
        const int at = mPos.load(std::memory_order_relaxed);
        for (int i = 0; i < n; ++i)
            x[(size_t)i] = std::complex<double>((double)mRing[(size_t)((at + i) % n)].load(std::memory_order_relaxed) * (0.5 - 0.5 * std::cos(2.0 * kPi * i / n)), 0.0);
        mFft.forward(x.data());
        const double fs = std::max(1.0, mRate.load(std::memory_order_relaxed));
        const double scale = 4.0 / n; // a full-scale sine reads 0 dB: 2/N for one side, 2 for the Hann window's gain of ½
        const double ratio = std::pow(1000.0, points > 1 ? 1.0 / (points - 1) : 0.0);
        auto power = [&](int k) { return k >= 0 && k <= n / 2 ? std::norm(x[(size_t)k]) : 0.0; };
        for (int i = 0; i < points; ++i)
        {
            const double bin = hz(i, points) * n / fs, half = 0.5 * bin * (ratio - 1.0);
            double p;
            if (half < 0.5) // narrower than a bin: between the two it lies in
            {
                const int k = (int)std::floor(bin);
                const double t = bin - k;
                p = power(k) * (1.0 - t) + power(k + 1) * t;
            }
            else
            {
                p = 0.0;
                for (int k = (int)std::ceil(bin - half); k <= (int)std::floor(bin + half); ++k) p = std::max(p, power(k));
            }
            db[i] = (float)(10.0 * std::log10(std::max(p * scale * scale, 1e-12)));
        }
    }
}
