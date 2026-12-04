#include "Prism.h"
#include "../base/AudioConfig.h"
#include <algorithm>
#include <cmath>

namespace arstro
{
    namespace
    {
        constexpr double kPi = 3.14159265358979323846;
        constexpr int kBaseKernel = 4096; // (P6) the kernel at 44.1 / 48 kHz; doubled per doubling of the rate
    }

    Prism::Prism()
    {
        mRing.reset(new std::atomic<float>[kSpectrumSize]);
        for (int i = 0; i < kSpectrumSize; ++i) mRing[(size_t)i].store(0.0f, std::memory_order_relaxed);
        for (int b = 0; b < kBands; ++b) push(b);
        ensureRate();
    }

    Biquad::Type Prism::typeOf(Shape shape)
    {
        switch (shape)
        {
        case LowShelf: return Biquad::LowShelf;
        case HighShelf: return Biquad::HighShelf;
        case LowCut: return Biquad::HighPass;
        case HighCut: return Biquad::LowPass;
        case Notch: return Biquad::Notch;
        default: return Biquad::Peak;
        }
    }

    // (P2) one band: the biquad its shape is, at its settings
    Sample Prism::bandDb(const Band &band, Sample hz, Sample sampleRate)
    {
        return Biquad::magnitudeDb(Biquad::design(typeOf(band.shape), band.hz, band.q, band.gainDb, sampleRate), hz, sampleRate);
    }

    bool Prism::hears(int band, int path) const
    {
        const Band &b = mBands[(size_t)band];
        return b.on && (b.hears == Stereo || (path == 0 ? b.hears == Mid : b.hears == Side));
    }

    // (P3) the curve a path is given
    Sample Prism::responseDb(Hears channel, Sample hz) const
    {
        const Sample fs = mRate > 0 ? mRate : 48000.0;
        Sample db = 0.0;
        for (int b = 0; b < kBands; ++b)
            if (hears(b, channel == Side ? 1 : 0)) db += bandDb(mBands[(size_t)b], hz, fs);
        return db;
    }

    void Prism::push(int band)
    {
        const Band &b = mBands[(size_t)band];
        for (auto &path : mEq)
        {
            Biquad &q = path[(size_t)band];
            if (mFirst) q.setSmoothEnable(false); // nothing heard yet: a setting is where it is, not glided to
            if (q.type() != typeOf(b.shape)) q.setType(typeOf(b.shape));
            q.setFrequency(b.hz);
            q.setQ(b.q);
            q.setGainDb(b.gainDb);
            if (mFirst) q.setSmoothEnable(true);
        }
        mDirty = true;
    }

    void Prism::setMode(Mode mode)
    {
        if (mode == mMode) return;
        mMode = mode;
        if (mode == Fir && mRate > 0) allocFir(); // the first choice of FIR allocates: a mode is chosen, not swept
        reset();                                  // the other path starts clean
    }
    void Prism::setOutputDb(Sample db) { mGainTarget = std::pow(10.0, std::clamp(db, (Sample)-24.0, (Sample)24.0) / 20.0); }
    void Prism::setOn(int band, bool on)
    {
        if (band < 0 || band >= kBands) return;
        mBands[(size_t)band].on = on;
        mDirty = true;
    }
    void Prism::setShape(int band, Shape shape)
    {
        if (band < 0 || band >= kBands) return;
        mBands[(size_t)band].shape = (Shape)std::clamp((int)shape, 0, (int)kShapes - 1);
        push(band);
    }
    void Prism::setFrequency(int band, Sample hz)
    {
        if (band < 0 || band >= kBands) return;
        mBands[(size_t)band].hz = std::clamp(hz, (Sample)20.0, (Sample)20000.0);
        push(band);
    }
    void Prism::setGainDb(int band, Sample db)
    {
        if (band < 0 || band >= kBands) return;
        mBands[(size_t)band].gainDb = std::clamp(db, (Sample)-24.0, (Sample)24.0);
        push(band);
    }
    void Prism::setQ(int band, Sample q)
    {
        if (band < 0 || band >= kBands) return;
        mBands[(size_t)band].q = std::clamp(q, (Sample)0.1, (Sample)18.0);
        push(band);
    }
    void Prism::setHears(int band, Hears h)
    {
        if (band < 0 || band >= kBands) return;
        mBands[(size_t)band].hears = (Hears)std::clamp((int)h, 0, 2);
        mDirty = true;
    }

    void Prism::ensureRate()
    {
        const Sample fs = AudioConfig::instance().sampleRate();
        if (fs == mRate) return;
        mRate = fs;
        mFade = 1.0 - std::exp(-1000.0 / (kFadeMs * fs)); // (P5)
        // (P6) the kernel's length keeps its resolution in Hz as the rate doubles
        int n = kBaseKernel;
        while (n < 16384 && fs > 50000.0 * (n / kBaseKernel)) n *= 2;
        mN = n;
        mB = n / kPartitions;
        mFirBuilt = 0;
        if (mMode == Fir) allocFir();
    }

    // the FIR mode's memory, for this rate's kernel — only a Prism that is asked for FIR holds it (about 1 MB)
    void Prism::allocFir()
    {
        if (mFirBuilt == mN) return;
        mFirBuilt = mN;
        mFftN = std::make_unique<FFT>(mN);
        mFftB = std::make_unique<FFT>(2 * mB);
        mCos1.resize((size_t)mN / 2 + 1);
        mCos2.resize((size_t)mN / 2 + 1);
        for (int k = 0; k <= mN / 2; ++k)
        {
            const double w = 2.0 * kPi * k / mN;
            mCos1[(size_t)k] = std::cos(w);
            mCos2[(size_t)k] = std::cos(2.0 * w);
        }
        mWindow.resize((size_t)mN);
        for (int i = 0; i < mN; ++i) mWindow[(size_t)i] = 0.5 - 0.5 * std::cos(2.0 * kPi * i / mN); // (P7) Hann
        for (auto &slot : mKernel)
            for (auto &k : slot) k.assign((size_t)(kPartitions * 2 * mB), Complex(0, 0));
        for (auto &x : mX) x.assign((size_t)(kPartitions * 2 * mB), Complex(0, 0));
        for (auto *v : {&mPrev, &mIn, &mOut})
            for (auto &c : *v) c.assign((size_t)mB, 0.0);
        mWork.assign((size_t)mN, Complex(0, 0));
        mAcc.assign((size_t)(2 * mB), Complex(0, 0));
        mFill = mHead = mCur = 0;
        mQuietSide = kPartitions + 1;
        design(mCur);
        mDirty = false;
    }

    void Prism::reset()
    {
        for (auto &path : mEq)
            for (auto &q : path) q.reset();
        for (auto &x : mX) std::fill(x.begin(), x.end(), Complex(0, 0));
        for (auto *v : {&mPrev, &mIn, &mOut})
            for (auto &c : *v) std::fill(c.begin(), c.end(), 0.0);
        mFill = 0;
        mQuietSide = kPartitions + 1;
        mFirst = true;
        for (int i = 0; i < kSpectrumSize; ++i) mRing[(size_t)i].store(0.0f, std::memory_order_relaxed);
    }

    // (P4) the IIR mode: each path through the biquads of the bands that hear it; (P5) each mixed in by how far in it is
    void Prism::runIir(Sample &m, Sample &s)
    {
        for (int p = 0; p < 2; ++p)
        {
            Sample &x = p == 0 ? m : s;
            for (int b = 0; b < kBands; ++b)
            {
                Sample &a = mAmount[(size_t)p][(size_t)b];
                const Sample to = hears(b, p) ? 1.0 : 0.0;
                if (a == 0.0 && to == 0.0) continue;
                a += (to - a) * mFade;
                if (to == 0.0 && a < 1e-5)
                {
                    a = 0.0;
                    mEq[(size_t)p][(size_t)b].reset(); // gone: it comes back clean
                    continue;
                }
                const Sample y = mEq[(size_t)p][(size_t)b].out(x, 0);
                x += a * (y - x);
            }
        }
    }

    // (P6)–(P7) the FIR kernel of each path: the curve's magnitude on the kernel's grid, back to time with no phase,
    // turned to its centre and windowed
    void Prism::design(int slot)
    {
        bool split = false; // a band on that hears only the mid or only the side: the two paths part
        for (int b = 0; b < kBands; ++b) split = split || (mBands[(size_t)b].on && mBands[(size_t)b].hears != Stereo);
        mSame[(size_t)slot] = !split;
        for (int p = 0; p < (split ? 2 : 1); ++p)
        {
            std::array<Biquad::Coeffs, kBands> c;
            int n = 0;
            for (int b = 0; b < kBands; ++b)
                if (hears(b, p))
                {
                    const Band &band = mBands[(size_t)b];
                    c[(size_t)n++] = Biquad::design(typeOf(band.shape), band.hz, band.q, band.gainDb, mRate);
                }
            for (int k = 0; k <= mN / 2; ++k)
            {
                // (B9) with the squares multiplied out: only cos ω and cos 2ω, both tabled
                const Sample c1 = mCos1[(size_t)k], c2 = mCos2[(size_t)k];
                Sample power = 1.0;
                for (int i = 0; i < n; ++i)
                {
                    const Biquad::Coeffs &q = c[(size_t)i];
                    const Sample num = q.b0 * q.b0 + q.b1 * q.b1 + q.b2 * q.b2 + 2.0 * (q.b0 * q.b1 + q.b1 * q.b2) * c1 + 2.0 * q.b0 * q.b2 * c2;
                    const Sample den = 1.0 + q.a1 * q.a1 + q.a2 * q.a2 + 2.0 * (q.a1 + q.a1 * q.a2) * c1 + 2.0 * q.a2 * c2;
                    power *= std::max(num, (Sample)0.0) / std::max(den, (Sample)1e-30);
                }
                const double a = std::sqrt((double)power);
                mWork[(size_t)k] = Complex(a, 0.0);
                if (k > 0 && k < mN / 2) mWork[(size_t)(mN - k)] = Complex(a, 0.0);
            }
            mFftN->inverse(mWork.data()); // real and even: the zero-phase impulse, centred on 0
            std::vector<Complex> &out = mKernel[(size_t)slot][(size_t)p];
            for (int part = 0; part < kPartitions; ++part)
            {
                Complex *h = out.data() + (size_t)(part * 2 * mB);
                for (int i = 0; i < mB; ++i)
                {
                    const int at = part * mB + i;                                              // h[n] = h₀[n − N/2] · w[n]
                    h[i] = Complex(mWork[(size_t)((at + mN / 2) % mN)].real() * mWindow[(size_t)at], 0.0);
                    h[mB + i] = Complex(0, 0);
                }
                mFftB->forward(h); // (P8)
            }
        }
    }

    // (P8)–(P9) one block: the newest two blocks' spectrum joins the line; every partition meets the block it is due
    void Prism::block()
    {
        bool fade = false;
        if (mDirty)
        {
            design(1 - mCur);
            mDirty = false;
            fade = true;
        }
        mHead = (mHead + 1) % kPartitions;
        const int two = 2 * mB;
        for (int p = 0; p < 2; ++p)
        {
            Complex *x = mX[(size_t)p].data() + (size_t)(mHead * two);
            bool quiet = true;
            for (int i = 0; i < mB; ++i)
            {
                x[i] = Complex(mPrev[(size_t)p][(size_t)i], 0.0);
                x[mB + i] = Complex(mIn[(size_t)p][(size_t)i], 0.0);
                quiet = quiet && mIn[(size_t)p][(size_t)i] == 0.0;
                mPrev[(size_t)p][(size_t)i] = mIn[(size_t)p][(size_t)i];
            }
            if (p == 1)
            {
                // a side that has been silent for the whole kernel gives silence: most sources are mono
                mQuietSide = quiet ? std::min(mQuietSide + 1, kPartitions + 1) : 0;
                if (mQuietSide > kPartitions)
                {
                    std::fill(x, x + two, Complex(0, 0));
                    std::fill(mOut[1].begin(), mOut[1].end(), 0.0);
                    continue;
                }
            }
            mFftB->forward(x);
            for (int pass = 0; pass < (fade ? 2 : 1); ++pass)
            {
                const int slot = pass == 0 ? mCur : 1 - mCur;
                const Complex *h = mKernel[(size_t)slot][(size_t)(mSame[(size_t)slot] ? 0 : p)].data();
                std::fill(mAcc.begin(), mAcc.end(), Complex(0, 0));
                for (int k = 0; k < kPartitions; ++k)
                {
                    const Complex *xk = mX[(size_t)p].data() + (size_t)(((mHead - k + kPartitions) % kPartitions) * two);
                    const Complex *hk = h + (size_t)(k * two);
                    for (int i = 0; i < two; ++i) mAcc[(size_t)i] += xk[i] * hk[i];
                }
                mFftB->inverse(mAcc.data());
                Sample *out = mOut[(size_t)p].data();
                if (pass == 0)
                    for (int i = 0; i < mB; ++i) out[i] = mAcc[(size_t)(mB + i)].real();
                else // (P9) a changed curve: the old kernel's block fades into the new one's
                    for (int i = 0; i < mB; ++i)
                    {
                        const Sample w = (Sample)(i + 1) / (Sample)mB;
                        out[i] += (mAcc[(size_t)(mB + i)].real() - out[i]) * w;
                    }
            }
        }
        if (fade) mCur = 1 - mCur;
    }

    void Prism::runFir(Sample &m, Sample &s)
    {
        mIn[0][(size_t)mFill] = m;
        mIn[1][(size_t)mFill] = s;
        m = mOut[0][(size_t)mFill];
        s = mOut[1][(size_t)mFill];
        if (++mFill == mB)
        {
            block();
            mFill = 0;
        }
    }

    void Prism::process(Sample &left, Sample &right)
    {
        ensureRate();
        if (mFirst) // nothing heard yet: no fade, no glide, no cross-fade — a render starts where it is set
        {
            mFirst = false;
            for (int p = 0; p < 2; ++p)
                for (int b = 0; b < kBands; ++b) mAmount[(size_t)p][(size_t)b] = hears(b, p) ? 1.0 : 0.0;
            mGain = mGainTarget;
            if (mMode == Fir && mDirty)
            {
                design(mCur);
                mDirty = false;
            }
        }
        // (P1) the mid and the side
        Sample m = 0.5 * (left + right), s = 0.5 * (left - right);
        if (mMode == Iir) runIir(m, s);
        else runFir(m, s);
        mGain += (mGainTarget - mGain) * mFade;
        left = (m + s) * mGain;
        right = (m - s) * mGain;
        // (P12) the analyser hears what comes out — its mid
        const int at = mRingPos.load(std::memory_order_relaxed);
        mRing[(size_t)at].store((float)(m * mGain), std::memory_order_relaxed);
        mRingPos.store((at + 1) % kSpectrumSize, std::memory_order_relaxed);
    }

    Sample Prism::spectrumHz(int i, int points)
    {
        return 20.0 * std::pow(1000.0, points > 1 ? (Sample)i / (Sample)(points - 1) : 0.0);
    }

    // (P12) the last kSpectrumSize samples, Hann-windowed, transformed; each point the strongest bin it covers
    void Prism::spectrum(float *db, int points) const
    {
        if (!db || points <= 0) return;
        const int n = kSpectrumSize;
        std::vector<Complex> x((size_t)n);
        const int at = mRingPos.load(std::memory_order_relaxed);
        for (int i = 0; i < n; ++i)
            x[(size_t)i] = Complex((double)mRing[(size_t)((at + i) % n)].load(std::memory_order_relaxed) * (0.5 - 0.5 * std::cos(2.0 * kPi * i / n)), 0.0);
        mSpecFft.forward(x.data());
        const double fs = mRate > 0 ? mRate : 48000.0;
        const double scale = 4.0 / n; // a full-scale sine reads 0 dB: 2/N for one side, 2 for the Hann window's gain of ½
        const double ratio = std::pow(1000.0, points > 1 ? 1.0 / (points - 1) : 0.0);
        auto power = [&](int k) { return k >= 0 && k <= n / 2 ? std::norm(x[(size_t)k]) : 0.0; };
        for (int i = 0; i < points; ++i)
        {
            const double bin = spectrumHz(i, points) * n / fs, half = 0.5 * bin * (ratio - 1.0);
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
