#include "DrumFactory.h"
#include "../base/AudioConfig.h"
#include <algorithm>
#include <cmath>

namespace arstro
{
    namespace
    {
        constexpr double kTau = 6.283185307179586;
        double hzOf(double note) { return 440.0 * std::pow(2.0, (note - 69.0) / 12.0); }
        /** A breakpoint curve, straight between its points, held before the first and after the last. */
        double curve(const std::vector<std::pair<double, double>> &pts, double t)
        {
            if (pts.empty()) return 0.0;
            if (t <= pts.front().first) return pts.front().second;
            for (size_t i = 1; i < pts.size(); ++i)
                if (t <= pts[i].first)
                {
                    const auto &a = pts[i - 1], &b = pts[i];
                    const double w = std::max(1e-9, b.first - a.first);
                    return a.second + (b.second - a.second) * (t - a.first) / w;
                }
            return pts.back().second;
        }
    }

    const std::vector<DrumFactory::Kick> &DrumFactory::kicks()
    {
        // every kind of kick a person starts from (REQ-drumfactory-3): (ms, note) pitch, (ms, level) level
        static const std::vector<Kick> k = {
            {"808 Long", "trap", 900, {{0, 60}, {18, 41}, {70, 33}, {900, 33}}, {{0, 0}, {2, 1}, {260, .75}, {900, 0}}, .15, .35, .05},
            {"Punchy House", "house", 330, {{0, 69}, {10, 52}, {45, 40}, {110, 36}, {330, 36}}, {{0, 0}, {1, 1}, {90, .6}, {330, 0}}, .45, .2, .1},
            {"Trap Short", "trap", 260, {{0, 62}, {14, 43}, {60, 36}, {260, 36}}, {{0, 0}, {1, 1}, {70, .7}, {260, 0}}, .25, .45, .05},
            {"Techno Rumble", "techno", 480, {{0, 65}, {12, 47}, {80, 38}, {150, 35}, {480, 35}}, {{0, 0}, {1, 1}, {60, .55}, {220, .5}, {480, 0}}, .3, .55, .2},
            {"Hardstyle", "hard", 420, {{0, 84}, {30, 58}, {120, 43}, {170, 41}, {420, 41}}, {{0, 0}, {1, 1}, {200, .9}, {420, 0}}, .5, .95, .35},
            {"Dubstep Thump", "dubstep", 380, {{0, 72}, {8, 50}, {50, 41}, {110, 38}, {380, 38}}, {{0, 0}, {1, 1}, {110, .65}, {380, 0}}, .55, .4, .12},
            {"Big Room", "edm", 520, {{0, 79}, {16, 55}, {70, 41}, {130, 38}, {520, 38}}, {{0, 0}, {1, 1}, {140, .8}, {520, 0}}, .6, .7, .25},
            {"Psy Kick", "psytrance", 210, {{0, 70}, {6, 52}, {28, 43}, {60, 41}, {210, 41}}, {{0, 0}, {1, 1}, {40, .7}, {150, .25}, {210, 0}}, .5, .3, .08},
            {"Sub Drop", "fx", 1400, {{0, 57}, {400, 45}, {1100, 26}, {1400, 26}}, {{0, 0}, {30, 1}, {900, .7}, {1400, 0}}, 0, .15, 0},
            {"DnB Snap", "dnb", 220, {{0, 76}, {6, 55}, {30, 45}, {70, 41}, {220, 41}}, {{0, 0}, {1, 1}, {50, .55}, {220, 0}}, .7, .3, .18},
            {"Acoustic Felt", "live", 300, {{0, 58}, {9, 47}, {40, 41}, {80, 40}, {300, 40}}, {{0, 0}, {2, 1}, {45, .45}, {300, 0}}, .6, .05, .3},
            {"Lo-fi Soft", "lofi", 360, {{0, 55}, {20, 43}, {90, 38}, {140, 37}, {360, 37}}, {{0, 0}, {6, 1}, {120, .6}, {360, 0}}, .08, .1, .02},
        };
        return k;
    }

    std::vector<float> DrumFactory::renderKick(const Kick &k, double rate)
    {
        const long long n = (long long)std::llround(k.lengthMs * rate / 1000.0);
        std::vector<float> y((size_t)std::max(0LL, n));
        double phase = 0.0;
        uint32_t seed = 0x9E3779B9u;                  // the click's noise: the same every time (a render is pure)
        const double g = 1.0 + k.drive * 7.0, norm = std::tanh(g);
        for (long long i = 0; i < n; ++i)
        {
            const double t = 1000.0 * (double)i / rate; // ms
            phase += hzOf(curve(k.pitch, t)) / rate;    // (D1) the phase follows the pitch curve
            const double p = kTau * phase;
            double s = std::sin(p) + k.tone * (0.5 * std::sin(2.0 * p) + 0.33 * std::sin(3.0 * p)); // (D2)
            seed = seed * 1664525u + 1013904223u;
            s += k.click * ((double)(seed >> 8) / 8388607.5 - 1.0) * std::exp(-t / 2.5) * 1.2;   // (D3) a burst, 2.5 ms
            s *= curve(k.level, t);
            y[(size_t)i] = (float)(std::clamp(std::tanh(s * g) / norm, -1.0, 1.0) * 0.9);          // (D4) never past 0.9
        }
        return y;
    }

    DrumFactory::DrumFactory()
    {
        // a fresh one sounds: the first kick, at the library's rate, tuned to its root
        const double rate = (double)AudioConfig::instance().sampleRate();
        const auto y = renderKick(kicks()[0], rate);
        setSample(y.data(), (long long)y.size(), rate);
        mParams.root = kicks()[0].root();
        setParams(mParams);
    }

    void DrumFactory::setParams(const Params &p)
    {
        mParams = p;
        mLevel = std::pow(10.0, p.volumeDb / 20.0);
    }

    void DrumFactory::setSample(const float *mono, long long frames, double rate)
    {
        rate = rate > 0.0 ? rate : 48000.0;
        const long long n = std::clamp(frames, 0LL, (long long)(kMaxSeconds * rate));
        mSample.assign(mono, mono + n);
        mRate = rate;
        for (auto &v : mVoices) v.on = false; // what was sounding was the old sound
    }

    double DrumFactory::fadeGain(FadeShape s, double x)
    {
        x = std::clamp(x, 0.0, 1.0);
        const double r = 1.0 - x; // (D6) what is left of the fade
        switch (s)
        {
        case Linear: return r;
        case Fast: return r * r * r;
        case Slow: return 1.0 - x * x * x;
        default: return r * r * (3.0 - 2.0 * r);
        }
    }

    double DrumFactory::stepFor(int note, double outRate) const
    {
        // (D5) the sample's own rate against the output's, and the key against the root (and the tune)
        return mRate / outRate * std::pow(2.0, ((double)(note - mParams.root) + mParams.tune / 100.0) / 12.0);
    }

    double DrumFactory::gainAt(double pos) const
    {
        if (mParams.fadeLength <= 0.0) return 1.0;
        const double ms = 1000.0 * pos / mRate;
        if (ms <= mParams.fadeStart) return 1.0;
        return fadeGain(mParams.fadeShape, (ms - mParams.fadeStart) / mParams.fadeLength);
    }

    void DrumFactory::noteOn(int note, int velocity)
    {
        if (velocity <= 0 || mSample.empty()) return;
        // the same key restarts its voice; else a free one; else the oldest
        Voice *v = nullptr;
        for (auto &x : mVoices)
            if (x.on && x.note == note) v = &x;
        if (!v)
            for (auto &x : mVoices)
                if (!x.on) { v = &x; break; }
        if (!v)
        {
            v = &mVoices[0];
            for (auto &x : mVoices)
                if (x.age < v->age) v = &x;
        }
        const double vel = std::clamp(velocity / 127.0, 0.0, 1.0);
        v->on = true;
        v->note = note;
        v->pos = 0.0;
        v->step = stepFor(note, (double)AudioConfig::instance().sampleRate());
        v->gain = 1.0 - mParams.velocity + mParams.velocity * vel;
        v->age = ++mAge;
    }

    void DrumFactory::reset()
    {
        for (auto &v : mVoices) v.on = false;
    }

    int DrumFactory::activeVoices() const
    {
        int n = 0;
        for (const auto &v : mVoices) n += v.on ? 1 : 0;
        return n;
    }

    void DrumFactory::render(Sample *const *out, int channels, int frames)
    {
        const long long n = (long long)mSample.size();
        for (auto &v : mVoices)
        {
            if (!v.on) continue;
            for (int i = 0; i < frames; ++i)
            {
                const long long j = (long long)v.pos;
                if (j + 1 >= n || (mParams.fadeLength > 0.0 && 1000.0 * v.pos / mRate >= mParams.fadeStart + mParams.fadeLength)) { v.on = false; break; }
                // four-point cubic (Catmull-Rom) between the samples
                const double f = v.pos - (double)j;
                const double y0 = j > 0 ? mSample[(size_t)(j - 1)] : mSample[(size_t)j], y1 = mSample[(size_t)j], y2 = mSample[(size_t)(j + 1)],
                             y3 = j + 2 < n ? mSample[(size_t)(j + 2)] : y2;
                const double s = y1 + 0.5 * f * (y2 - y0 + f * (2.0 * y0 - 5.0 * y1 + 4.0 * y2 - y3 + f * (3.0 * (y1 - y2) + y3 - y0)));
                const double o = s * gainAt(v.pos) * v.gain * mLevel;
                for (int c = 0; c < channels; ++c) out[c][i] += (Sample)o;
                v.pos += v.step;
            }
        }
    }
}
