#include "TruePosition.h"
#include "../base/AudioConfig.h"
#include <algorithm>
#include <cmath>

namespace arstro
{
    namespace
    {
        constexpr Sample kPi = 3.14159265358979323846;
        constexpr Sample kButterworthQ = 0.70710678118654752;
    }

    TruePosition::TruePosition()
    {
        for (auto &ear : mShadow)
            for (auto &b : ear)
            {
                b.setType(Biquad::LowPass);
                b.setFrequency(kShadowHz);
                b.setQ(kButterworthQ);
            }
        for (auto &b : mLowCut) { b.setType(Biquad::HighPass); b.setQ(kButterworthQ); }
        for (auto &b : mHighCut) { b.setType(Biquad::LowPass); b.setQ(kButterworthQ); }
        mReverbFx.setMix(1.0); // (T8) the tail alone: the direct path is the dry
        setLowCut(mLow);
        setHighCut(mHigh);
        setDecayMs(mDecay);
        ensureRate();
        update();
    }

    void TruePosition::ensureRate()
    {
        const Sample fs = AudioConfig::instance().sampleRate();
        if (fs == mRate) return;
        mRate = fs;
        mLine.setMaxDelay((int)std::ceil(kMaxDistance / kSpeedOfSound * fs) + 2); // (T4): the longest path, and the read's +1
        mGlide = 1.0 - std::exp(-1000.0 / (kGlideMs * fs));                        // (T10)
        mFirst = true;
        update();
    }

    // (T5) the head shadow: 1 where the ear faces, 0 behind it, linear in the angle between — then onto [ρmin, ρmax]
    Sample TruePosition::shadowRatio(Sample degree, int ear)
    {
        const Sample facing = ear == 0 ? kShadowDegree : 180.0 - kShadowDegree;
        Sample d = std::fmod(degree - facing, 360.0);
        if (d > 180.0) d -= 360.0;
        if (d <= -180.0) d += 360.0;
        const Sample r = 1.0 - std::fabs(d) / 180.0;
        return kMinShadow + (kMaxShadow - kMinShadow) * r;
    }

    void TruePosition::update()
    {
        // (T1) the room, the listener at its centre, the ears either side on x; (T2) the source
        std::array<Sample, 3> listener{}, source{};
        for (int a = 0; a < 3; ++a)
        {
            listener[(size_t)a] = 0.5 * mRoom[(size_t)a];
            source[(size_t)a] = 0.5 * (std::clamp(mPos[(size_t)a], (Sample)-1.0, (Sample)1.0) + 1.0) * mRoom[(size_t)a];
        }
        std::array<std::array<Sample, 3>, 2> ears{listener, listener};
        ears[0][0] -= 0.5 * kEarDistance;
        ears[1][0] += 0.5 * kEarDistance;
        Sample longest = 0.0, shortest = 1e300;
        for (int k = 0; k < kTaps; ++k)
        {
            // (T3) tap 0 the source; 1 … 6 its image in the wall at 0 (−S) and at the size (2L − S), x, then y, then z
            std::array<Sample, 3> s = source;
            if (k > 0)
            {
                const int axis = (k - 1) / 2;
                s[(size_t)axis] = (k - 1) % 2 == 0 ? -source[(size_t)axis] : 2.0 * mRoom[(size_t)axis] - source[(size_t)axis];
            }
            Path &p = mTarget[(size_t)k];
            for (int e = 0; e < 2; ++e)
            {
                const Sample dx = s[0] - ears[(size_t)e][0], dy = s[1] - ears[(size_t)e][1], dz = s[2] - ears[(size_t)e][2];
                // (T4) its length (never under kMinDistance, never over kMaxDistance), its delay and its 1/r gain
                const Sample d = std::clamp(std::sqrt(dx * dx + dy * dy + dz * dz), kMinDistance, kMaxDistance - 1.0);
                p.distance[e] = d;
                p.delay[e] = d / kSpeedOfSound * mRate;
                p.gain[e] = 1.0 / d;
                // (T5) where it comes from on the XZ plane, seen from the ear
                Sample deg = std::atan2(dz, dx) * 180.0 / kPi;
                if (deg < 0.0) deg += 360.0;
                if (dx == 0.0 && dz == 0.0) deg = 0.0;
                p.shadow[e] = shadowRatio(deg, e);
                if (k > 0)
                {
                    longest = std::max(longest, p.delay[e]);
                    shortest = std::min(shortest, p.delay[e]);
                }
            }
        }
        // (T6) keep gain: the louder ear's direct path at unity — that factor on every path
        mKeep = mKeepGain ? 1.0 / std::max(mTarget[0].gain[0], mTarget[0].gain[1]) : 1.0;
        // (T8) the reverb's size: the longest reflection plus the spread between the reflections
        const Sample ms = 1000.0 / mRate;
        mReverbMs = std::clamp((longest + (longest - shortest)) * ms, (Sample)10.0, (Sample)300.0);
        mReverbFx.setDelayInMs(mReverbMs);
        if (mFirst) mNow = mTarget; // (T10) nothing heard yet: nothing to glide from — a render starts where it is set
    }

    void TruePosition::setRoomSize(int axis, Sample metres)
    {
        if (axis < 0 || axis > 2) return;
        mRoom[(size_t)axis] = std::clamp(metres, (Sample)1.0, (Sample)40.0);
        update();
    }
    void TruePosition::setSourcePosition(int axis, Sample p)
    {
        if (axis < 0 || axis > 2) return;
        mPos[(size_t)axis] = std::clamp(p, (Sample)-1.0, (Sample)1.0);
        update();
    }
    void TruePosition::setDry(Sample g) { mDry = g; }
    void TruePosition::setWet(Sample g) { mWet = g; }
    void TruePosition::setReverb(Sample g) { mRev = g; }
    void TruePosition::setDecayMs(Sample ms)
    {
        mDecay = ms;
        mReverbFx.setDecayInMs(ms);
    }
    void TruePosition::setLowCut(Sample hz)
    {
        mLow = hz;
        for (auto &b : mLowCut) b.setFrequency(hz);
        mReverbFx.setLowCutFrequency(hz);
    }
    void TruePosition::setHighCut(Sample hz)
    {
        mHigh = hz;
        for (auto &b : mHighCut) b.setFrequency(hz);
        mReverbFx.setHighCutFrequency(hz);
    }
    void TruePosition::setKeepGain(bool keep)
    {
        mKeepGain = keep;
        update();
    }

    void TruePosition::reset()
    {
        for (int i = 0; i < (int)(kMaxDistance / kSpeedOfSound * std::max(mRate, (Sample)1.0)) + 4; ++i) mLine.write(0.0);
        for (auto &ear : mShadow)
            for (auto &b : ear) b.reset();
        for (auto &b : mLowCut) b.reset();
        for (auto &b : mHighCut) b.reset();
        mNow = mTarget;
        mFirst = true;
    }

    void TruePosition::process(Sample x, Sample &left, Sample &right)
    {
        ensureRate();
        mFirst = false; // from here a move is heard: it glides
        mLine.write(x);
        Sample out[2] = {0.0, 0.0}, wet[2] = {0.0, 0.0};
        for (int k = 0; k < kTaps; ++k)
        {
            Path &now = mNow[(size_t)k];
            const Path &to = mTarget[(size_t)k];
            for (int e = 0; e < 2; ++e)
            {
                // (T10) every path's length, gain and shadow glide to where the geometry now puts them
                now.delay[e] += (to.delay[e] - now.delay[e]) * mGlide;
                now.gain[e] += (to.gain[e] - now.gain[e]) * mGlide;
                now.shadow[e] += (to.shadow[e] - now.shadow[e]) * mGlide;
                // (T7) the path: x[n − D] · g, then (T5) its shadow — the old Block's average of its two branches
                const Sample u = mLine.read(now.delay[e]) * now.gain[e];
                const Sample rho = now.shadow[e];
                const Sample y = 0.5 * (rho * u + 2.0 * (1.0 - rho) * mShadow[(size_t)k][(size_t)e].out(u, 0));
                if (k == 0) out[e] += y;
                else wet[e] += y;
            }
        }
        // (T9) the mix: the direct path, the reflections through the cuts, the reverb — all by keep gain's o
        const int channels = AudioConfig::instance().channelCount();
        Sample tail[2];
        tail[0] = mReverbFx.out(x, 0);
        tail[1] = channels >= 2 ? mReverbFx.out(x, 1) : tail[0];
        for (int e = 0; e < 2; ++e)
        {
            const Sample w = mHighCut[(size_t)e].out(mLowCut[(size_t)e].out(wet[e], 0), 0);
            out[e] = mKeep * (mDry * out[e] + mWet * w + mRev * tail[e]);
        }
        left = out[0];
        right = out[1];
    }
}
