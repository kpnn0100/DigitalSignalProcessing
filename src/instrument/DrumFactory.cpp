#include "DrumFactory.h"
#include "../base/AudioConfig.h"
#include "../equalizer/Biquad.h"
#include <cstdint>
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

    namespace
    {
        using Kick = DrumFactory::Kick;
        using Pts = std::vector<std::pair<double, double>>;

        // ── REQ-drumfactory-7: each family written by what a person would say of it; the first twelve as they were ──

        /** A kick: from `start` down to `end` (notes) in `sweep` ms, the body held to `len`; `hold` its level at a third. */
        Kick kick(const char *name, const char *tag, double len, double start, double end, double sweep, double hold, double click, double drive, double tone, const char *kind = "Kick")
        {
            Kick k{name, tag, len, {{0, start}, {sweep * 0.18, end + (start - end) * 0.38}, {sweep * 0.6, end + (start - end) * 0.08}, {sweep, end}, {len, end}},
                   {{0, 0}, {1, 1}, {len * 0.33, hold}, {len, 0}}, click, drive, tone};
            k.kind = kind;
            return k;
        }
        /** A snare: a short body on `note` under a band of noise that outlasts it. */
        Kick snare(const char *name, const char *tag, double len, double note, double body, double noise, double lo, double hi, double click, double drive, double tone = 0.2)
        {
            Kick k{name, tag, len, {{0, note + 9}, {12, note + 1}, {30, note}, {len, note}}, {{0, 0}, {1, 1}, {len * 0.22, .32}, {len * 0.55, 0}, {len, 0}}, click, drive, tone};
            k.kind = "Snare";
            k.body = body;
            k.noise = noise;
            k.noiseLevel = {{0, 0}, {1, 1}, {len * 0.25, .55}, {len * 0.6, .16}, {len, 0}};
            k.noiseLow = lo;
            k.noiseHigh = hi;
            return k;
        }
        /** A clap: no body — bursts of noise a few ms apart (hands that do not land together), then its room. */
        Kick clap(const char *name, const char *tag, double len, int bursts, double gap, double lo, double hi, double drive)
        {
            Kick k{name, tag, len, {{0, 60}, {len, 60}}, {{0, 0}, {len, 0}}, 0, drive, 0};
            k.kind = "Clap";
            k.body = 0;
            k.noise = 1;
            for (int i = 0; i < bursts; ++i)
            {
                k.noiseLevel.push_back({i * gap, i == 0 ? 0.0 : 0.15});
                k.noiseLevel.push_back({i * gap + 0.8, 1.0});
            }
            const double t0 = (bursts - 1) * gap + 0.8;
            k.noiseLevel.push_back({t0 + (len - t0) * 0.25, .4});
            k.noiseLevel.push_back({len, 0});
            k.noiseLow = lo;
            k.noiseHigh = hi;
            return k;
        }
        /** A hat or a cymbal: the metal ring on `note` and noise, over `lo` Hz; `hold` how much is left at a third. */
        Kick hat(const char *name, const char *tag, const char *kind, double len, double note, double metal, double noise, double lo, double hi, double hold, double drive = 0.1)
        {
            Kick k{name, tag, len, {{0, note}, {len, note}}, {{0, 0}, {len, 0}}, 0, drive, 0};
            k.kind = kind;
            k.body = 0;
            k.metal = metal;
            k.noise = noise;
            k.noiseLevel = {{0, 0}, {0.6, 1}, {len * 0.33, hold}, {len, 0}};
            k.noiseLow = lo;
            k.noiseHigh = hi;
            return k;
        }
        /** A tuned percussion: a body that barely sweeps (a tom, a conga, a block, a bell with `tone`). */
        Kick perc(const char *name, const char *tag, const char *kind, double len, double note, double bend, double hold, double click, double drive, double tone, double noise = 0.0)
        {
            Kick k{name, tag, len, {{0, note + bend}, {len * 0.12, note + bend * 0.2}, {len * 0.3, note}, {len, note}}, {{0, 0}, {1, 1}, {len * 0.33, hold}, {len, 0}}, click, drive, tone};
            k.kind = kind;
            k.noise = noise;
            if (noise > 0)
            {
                k.noiseLevel = {{0, 0}, {1, 1}, {len * 0.15, .25}, {len * 0.4, 0}, {len, 0}};
                k.noiseLow = 1500;
                k.noiseHigh = 9000;
            }
            return k;
        }
    }

    const std::vector<std::string> &DrumFactory::kinds()
    {
        static const std::vector<std::string> k = {"Kick", "808", "Snare", "Clap", "Hat", "Cymbal", "Tom", "Perc", "FX"};
        return k;
    }

    const std::vector<DrumFactory::Kick> &DrumFactory::kicks()
    {
        // every kind of drum a person starts from (REQ-drumfactory-3, -7): (ms, note) pitch, (ms, level) level. The first
        // twelve are the first kicks, as they were (a song may have been started from one by its place).
        static const std::vector<Kick> k = [] {
            std::vector<Kick> v = {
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
            v[0].kind = "808";
            v[8].kind = "FX";
            // ── kicks: name, tag, ms, from, to, sweep ms, hold, click, drive, tone ──
            for (const Kick &x : {
                     kick("Punchy Tight", "punchy", 240, 72, 38, 60, .5, .6, .3, .1), kick("Punchy Deep", "punchy", 300, 70, 35, 80, .6, .5, .3, .08),
                     kick("Punchy Click", "punchy", 220, 76, 40, 50, .45, .9, .25, .12), kick("Punchy Round", "punchy", 280, 66, 37, 90, .65, .3, .2, .05),
                     kick("Punchy Hard", "punchy", 260, 78, 39, 55, .6, .7, .6, .2), kick("Punchy Dry", "punchy", 180, 71, 41, 45, .4, .55, .25, .1),
                     kick("Punchy Fat", "punchy", 340, 68, 34, 100, .75, .4, .45, .1), kick("Punchy Pop", "punchy", 250, 74, 43, 50, .5, .65, .15, .15),
                     kick("Dubstep Slam", "dubstep", 420, 80, 38, 70, .7, .7, .6, .2), kick("Dubstep Sub", "dubstep", 520, 66, 33, 120, .8, .35, .35, .05),
                     kick("Dubstep Crack", "dubstep", 340, 86, 41, 45, .55, .95, .5, .25), kick("Dubstep Heavy", "dubstep", 460, 74, 36, 90, .8, .6, .75, .18),
                     kick("Dubstep Knock", "dubstep", 300, 77, 43, 40, .5, .8, .4, .3), kick("Riddim Thud", "dubstep", 360, 70, 39, 65, .7, .5, .65, .12),
                     kick("House Classic", "house", 320, 67, 36, 85, .6, .4, .2, .08), kick("House Deep", "house", 400, 62, 33, 120, .7, .2, .15, .04),
                     kick("House Tech", "house", 280, 70, 38, 60, .55, .55, .3, .12), kick("Garage Bump", "house", 260, 64, 40, 70, .5, .35, .2, .1),
                     kick("Techno Hard", "techno", 380, 72, 36, 70, .75, .5, .8, .25), kick("Techno Dub", "techno", 520, 60, 31, 160, .7, .15, .3, .05),
                     kick("Techno Punch", "techno", 300, 75, 38, 50, .6, .65, .5, .15), kick("Industrial", "techno", 400, 82, 37, 60, .8, .8, .95, .4),
                     kick("Trap Boom", "trap", 700, 64, 31, 110, .8, .25, .4, .05), kick("Trap Knock", "trap", 300, 69, 38, 55, .6, .55, .5, .1),
                     kick("Future Bass Kick", "edm", 300, 76, 40, 60, .6, .6, .35, .15), kick("Festival Kick", "edm", 480, 81, 38, 75, .8, .65, .75, .28),
                     kick("Hardcore", "hard", 380, 88, 43, 110, .9, .55, 1.0, .4), kick("Rawstyle", "hard", 460, 86, 40, 150, .92, .5, 1.0, .5),
                     kick("DnB Punch", "dnb", 200, 78, 43, 40, .5, .75, .35, .2), kick("Jungle Kick", "dnb", 240, 72, 45, 50, .5, .6, .2, .25),
                     kick("Psy Fast", "psytrance", 170, 72, 43, 35, .55, .5, .3, .08), kick("Trance Kick", "edm", 340, 74, 37, 70, .65, .55, .4, .12),
                     kick("Acoustic Tight", "live", 240, 60, 43, 45, .4, .7, .05, .35), kick("Acoustic Open", "live", 420, 57, 38, 70, .5, .5, .05, .3),
                     kick("Lo-fi Dusty", "lofi", 320, 58, 39, 100, .55, .15, .25, .04), kick("Lo-fi Thump", "lofi", 280, 61, 36, 90, .6, .1, .15, .02),
                     kick("Electro 80s", "retro", 300, 66, 41, 50, .5, .45, .1, .1), kick("Drum Machine 9", "retro", 420, 68, 36, 75, .7, .5, .3, .08),
                     kick("Drum Machine 8", "retro", 600, 58, 34, 60, .75, .2, .1, .02), kick("Minimal Tick", "minimal", 160, 70, 45, 30, .35, .6, .1, .1),
                 })
                v.push_back(x);
            // ── 808s: long, tuned, to play as a bass ──
            for (const Kick &x : {
                     kick("808 Short", "trap", 450, 58, 33, 60, .7, .15, .3, .04, "808"), kick("808 Distorted", "trap", 900, 62, 33, 70, .8, .2, .85, .15, "808"),
                     kick("808 Clean Sub", "trap", 1100, 50, 33, 50, .85, 0, .1, 0, "808"), kick("808 Punch", "trap", 700, 68, 33, 55, .75, .5, .45, .08, "808"),
                     kick("808 Growl", "trap", 800, 60, 33, 80, .85, .2, 1.0, .35, "808"), kick("808 Deep", "trap", 1300, 52, 28, 90, .85, .1, .25, .02, "808"),
                     kick("808 Slide Down", "trap", 900, 57, 33, 500, .8, .1, .35, .05, "808"), kick("808 Mid", "trap", 650, 64, 40, 60, .7, .25, .4, .08, "808"),
                     kick("808 Phonk", "phonk", 750, 66, 36, 70, .85, .4, .95, .3, "808"), kick("808 Soft", "lofi", 850, 54, 33, 80, .7, .05, .15, .02, "808"),
                 })
                v.push_back(x);
            // ── snares: name, tag, ms, body note, body, noise, band low, high, click, drive ──
            for (const Kick &x : {
                     snare("Snare Tight", "pop", 180, 57, .7, .8, 1200, 9000, .4, .2), snare("Snare Fat", "pop", 260, 52, .9, .8, 800, 8000, .3, .35),
                     snare("Snare Crack", "rock", 200, 60, .6, 1.0, 2000, 12000, .7, .3), snare("Snare Deep", "rock", 300, 49, .9, .7, 600, 7000, .3, .3),
                     snare("Dubstep Snare", "dubstep", 320, 55, 1.0, 1.0, 900, 10000, .6, .6), snare("Dubstep Smack", "dubstep", 280, 58, .9, 1.0, 1500, 12000, .8, .75),
                     snare("Riddim Snare", "dubstep", 240, 56, .8, .9, 1200, 9000, .5, .85), snare("Trap Snare", "trap", 200, 59, .5, 1.0, 2500, 14000, .6, .25),
                     snare("Trap Snap", "trap", 150, 62, .35, 1.0, 3500, 15000, .8, .2), snare("808 Snare", "retro", 220, 57, .6, .7, 1500, 8000, .2, .1),
                     snare("909 Snare", "retro", 240, 55, .7, .9, 1000, 10000, .3, .2), snare("House Snare", "house", 210, 58, .5, .9, 1800, 11000, .4, .15),
                     snare("Techno Snare", "techno", 190, 60, .4, 1.0, 2200, 12000, .5, .5), snare("DnB Snare", "dnb", 200, 61, .9, .9, 1000, 11000, .7, .4),
                     snare("Jungle Snare", "dnb", 230, 63, .8, .8, 1400, 9000, .5, .3), snare("Future Bass Snare", "edm", 300, 57, .8, 1.0, 1300, 13000, .6, .45),
                     snare("Festival Snare", "edm", 340, 54, 1.0, 1.0, 1000, 12000, .7, .65), snare("Lo-fi Snare", "lofi", 220, 56, .6, .6, 900, 5000, .15, .2),
                     snare("Acoustic Snare", "live", 260, 55, .7, .75, 700, 9000, .5, .08, .4), snare("Brush Snare", "live", 300, 55, .25, .7, 2000, 7000, .05, .02),
                     snare("Piccolo Snare", "live", 170, 64, .7, .8, 1800, 12000, .6, .1, .35), snare("Rim Snare", "pop", 140, 66, .8, .45, 2500, 9000, .9, .15, .5),
                     snare("Noise Snare", "minimal", 160, 60, .1, 1.0, 3000, 14000, .2, .1), snare("Gated Snare", "retro", 380, 53, .9, 1.0, 700, 9000, .5, .5),
                 })
                v.push_back(x);
            // ── claps: name, tag, ms, bursts, gap ms, band low, high, drive ──
            for (const Kick &x : {
                     clap("Clap Classic", "house", 260, 3, 9, 900, 9000, .2), clap("Clap Tight", "pop", 160, 3, 6, 1500, 11000, .2),
                     clap("Clap Big", "edm", 420, 4, 11, 700, 8000, .35), clap("Clap Trap", "trap", 200, 3, 7, 2000, 13000, .3),
                     clap("Clap 808", "retro", 300, 4, 10, 1000, 7000, .1), clap("Clap Dry", "minimal", 120, 2, 8, 1800, 10000, .15),
                     clap("Clap Wide", "edm", 360, 5, 8, 800, 12000, .4), clap("Snap", "pop", 90, 1, 0, 2500, 9000, .1),
                     clap("Clap Dubstep", "dubstep", 320, 4, 9, 1000, 12000, .7), clap("Clap Lo-fi", "lofi", 240, 3, 12, 800, 5000, .25),
                 })
                v.push_back(x);
            // ── hats: name, tag, kind, ms, ring's note, metal, noise, band low, high, hold ──
            for (const Kick &x : {
                     hat("Closed Hat", "pop", "Hat", 70, 82, .6, .7, 6000, 16000, .2), hat("Closed Tight", "house", "Hat", 45, 84, .5, .8, 8000, 18000, .15),
                     hat("Closed Soft", "lofi", "Hat", 80, 80, .4, .5, 5000, 11000, .25), hat("Closed 808", "retro", "Hat", 60, 79, 1.0, .1, 6500, 15000, .2),
                     hat("Closed 909", "retro", "Hat", 75, 83, .8, .5, 7000, 17000, .25), hat("Closed Trap", "trap", "Hat", 50, 86, .6, .8, 9000, 19000, .15),
                     hat("Closed Dubstep", "dubstep", "Hat", 65, 84, .7, .9, 7500, 18000, .2, .5), hat("Closed Noise", "minimal", "Hat", 40, 84, 0, 1.0, 9000, 18000, .15),
                     hat("Closed Dark", "techno", "Hat", 70, 76, .8, .5, 4000, 9000, .2), hat("Closed Bright", "edm", "Hat", 55, 88, .5, .9, 10000, 20000, .15),
                     hat("Pedal Hat", "live", "Hat", 110, 80, .5, .6, 5000, 12000, .35), hat("Shaker Hat", "house", "Hat", 90, 84, .1, 1.0, 6000, 14000, .5),
                     hat("Open Hat", "pop", "Hat", 420, 82, .7, .7, 6000, 16000, .5), hat("Open Short", "house", "Hat", 240, 83, .6, .8, 7000, 17000, .45),
                     hat("Open Long", "edm", "Hat", 700, 82, .7, .7, 6000, 16000, .55), hat("Open 808", "retro", "Hat", 500, 79, 1.0, .1, 6500, 15000, .55),
                     hat("Open 909", "retro", "Hat", 460, 83, .8, .5, 7000, 17000, .5), hat("Open Trap", "trap", "Hat", 300, 86, .6, .8, 9000, 19000, .45),
                     hat("Open Dark", "techno", "Hat", 380, 76, .8, .5, 4000, 9000, .5), hat("Open Sizzle", "dubstep", "Hat", 520, 85, .5, 1.0, 8000, 19000, .6, .4),
                 })
                v.push_back(x);
            // ── cymbals ──
            for (const Kick &x : {
                     hat("Crash", "pop", "Cymbal", 1800, 78, .7, .8, 3500, 16000, .45), hat("Crash Dark", "rock", "Cymbal", 2000, 73, .8, .6, 2500, 10000, .45),
                     hat("Crash Bright", "edm", "Cymbal", 1600, 82, .6, .9, 5000, 19000, .4), hat("Ride", "live", "Cymbal", 1200, 80, 1.0, .25, 4000, 12000, .35),
                     hat("Ride Bell", "live", "Cymbal", 900, 84, 1.0, .05, 2500, 9000, .4), hat("Splash", "pop", "Cymbal", 600, 85, .6, .8, 6000, 18000, .35),
                     hat("China", "rock", "Cymbal", 1100, 75, 1.0, .7, 3000, 12000, .4, .6), hat("Noise Crash", "dubstep", "Cymbal", 2200, 80, .1, 1.0, 3000, 17000, .5, .3),
                 })
                v.push_back(x);
            // ── toms and tuned percussion: name, tag, kind, ms, note, bend, hold, click, drive, tone, (noise) ──
            for (const Kick &x : {
                     perc("Tom Low", "live", "Tom", 420, 43, 9, .5, .4, .1, .2), perc("Tom Mid", "live", "Tom", 360, 48, 9, .5, .4, .1, .2),
                     perc("Tom High", "live", "Tom", 300, 53, 9, .45, .45, .1, .2), perc("Tom Floor", "live", "Tom", 520, 38, 8, .55, .35, .1, .15),
                     perc("808 Tom Low", "retro", "Tom", 500, 45, 5, .6, .1, .05, .02), perc("808 Tom High", "retro", "Tom", 400, 55, 5, .55, .1, .05, .02),
                     perc("Electro Tom", "retro", "Tom", 380, 50, 14, .5, .3, .3, .1), perc("Dubstep Tom", "dubstep", "Tom", 440, 46, 12, .6, .5, .6, .2),
                     perc("Rimshot", "pop", "Perc", 70, 81, 3, .2, 1.0, .2, .5, .3), perc("Sidestick", "live", "Perc", 60, 86, 2, .2, .9, .05, .6, .15),
                     perc("Clave", "latin", "Perc", 90, 96, 0, .25, .3, 0, .1), perc("Wood Block", "latin", "Perc", 80, 84, 1, .25, .5, .05, .3),
                     perc("Cowbell", "retro", "Perc", 320, 77, 0, .4, .4, .5, 1.0), perc("Conga Low", "latin", "Perc", 260, 55, 4, .4, .5, .05, .2),
                     perc("Conga High", "latin", "Perc", 200, 62, 4, .35, .6, .05, .2), perc("Bongo", "latin", "Perc", 160, 67, 3, .3, .6, .05, .25),
                     perc("Timbale", "latin", "Perc", 240, 69, 2, .35, .8, .1, .5, .15), perc("Bell", "pop", "Perc", 900, 88, 0, .4, .2, 0, .9),
                     perc("Triangle", "live", "Perc", 1100, 100, 0, .5, .15, 0, .3), perc("Blip", "minimal", "Perc", 60, 93, 0, .5, 0, 0, 0),
                 })
                v.push_back(x);
            v.push_back(hat("Shaker", "latin", "Perc", 130, 84, 0, 1.0, 5000, 13000, .6));
            v.back().noiseLevel = {{0, 0}, {35, 1}, {70, .5}, {130, 0}};
            v.push_back(hat("Tambourine", "pop", "Perc", 260, 88, .7, .8, 6000, 17000, .4));
            v.push_back(hat("Cabasa", "latin", "Perc", 100, 84, 0, 1.0, 7000, 16000, .5));
            // ── effects ──
            for (const Kick &x : {
                     kick("Laser Zap", "fx", 260, 108, 48, 200, .6, 0, .2, .2, "FX"), kick("Zap Short", "fx", 120, 112, 60, 90, .5, 0, .1, .1, "FX"),
                     kick("Sub Boom", "fx", 2200, 52, 24, 600, .85, .1, .3, 0, "FX"), kick("Impact", "fx", 1600, 74, 28, 300, .8, .9, .7, .2, "FX"),
                     kick("Pitch Dive", "fx", 900, 96, 36, 800, .8, 0, .15, .1, "FX"), kick("Tom Fall", "fx", 700, 72, 40, 600, .7, .2, .3, .15, "FX"),
                 })
                v.push_back(x);
            {
                Kick r = hat("Noise Riser", "fx", "FX", 2000, 84, 0, 1.0, 1500, 18000, .3); // it swells: the level climbs to its end
                r.noiseLevel = {{0, 0}, {1400, .45}, {1950, 1}, {2000, 0}};
                v.push_back(r);
                Kick d = hat("Noise Down", "fx", "FX", 1500, 84, 0, 1.0, 800, 16000, .4);
                v.push_back(d);
                Kick w = hat("White Burst", "fx", "FX", 300, 84, 0, 1.0, 300, 18000, .3, .5);
                v.push_back(w);
                Kick st = clap("Static Crackle", "fx", 400, 9, 40, 2500, 14000, .3);
                st.kind = "FX";
                v.push_back(st);
            }
            return v;
        }();
        return k;
    }

    std::vector<float> DrumFactory::renderKick(const Kick &k, double rate)
    {
        const long long n = (long long)std::llround(k.lengthMs * rate / 1000.0);
        std::vector<float> y((size_t)std::max(0LL, n));
        double phase = 0.0;
        uint32_t seed = 0x9E3779B9u;                  // the click's noise: the same every time (a render is pure)
        uint32_t nseed = 0x51ED270Bu;                 // … and the noise layer's own
        const double g = 1.0 + k.drive * 7.0, norm = std::tanh(g);
        // (D7) the noise layer's band: a high-pass at noiseLow, then a low-pass at noiseHigh — two poles each (RBJ, Q = 1/√2)
        const bool layer = k.noise > 0.0 || k.metal > 0.0;
        const double nyq = 0.45 * rate;
        const Biquad::Coeffs hp = Biquad::design(Biquad::HighPass, std::clamp(k.noiseLow, 20.0, nyq), 0.7071, 0.0, rate);
        const Biquad::Coeffs lp = Biquad::design(Biquad::LowPass, std::clamp(k.noiseHigh, 40.0, nyq), 0.7071, 0.0, rate);
        double h1 = 0, h2 = 0, l1 = 0, l2 = 0; // each filter's state (transposed direct form II)
        // (D8) the metal ring: six square partials at the ratios of a drum machine's cymbal, on the pitch curve
        static const double kRatio[6] = {1.0, 1.4471, 1.6170, 1.9265, 2.5028, 2.6637};
        double mph[6] = {0, 0, 0, 0, 0, 0};
        const auto &nenv = k.noiseLevel.empty() ? k.level : k.noiseLevel;
        for (long long i = 0; i < n; ++i)
        {
            const double t = 1000.0 * (double)i / rate; // ms
            const double hz = hzOf(curve(k.pitch, t));
            phase += hz / rate;                         // (D1) the phase follows the pitch curve
            const double p = kTau * phase;
            double s = k.body * (std::sin(p) + k.tone * (0.5 * std::sin(2.0 * p) + 0.33 * std::sin(3.0 * p))); // (D2)
            seed = seed * 1664525u + 1013904223u;
            s += k.click * ((double)(seed >> 8) / 8388607.5 - 1.0) * std::exp(-t / 2.5) * 1.2;   // (D3) a burst, 2.5 ms
            s *= curve(k.level, t);
            if (layer)
            {
                nseed = nseed * 1664525u + 1013904223u;
                double x = k.noise * ((double)(nseed >> 8) / 8388607.5 - 1.0);
                if (k.metal > 0.0)
                {
                    double m = 0.0;
                    for (int q = 0; q < 6; ++q)
                    {
                        mph[q] += hz * kRatio[q] / rate;
                        mph[q] -= std::floor(mph[q]);
                        m += mph[q] < 0.5 ? 1.0 : -1.0;
                    }
                    x += k.metal * m / 6.0 * 1.6;
                }
                const double a = hp.b0 * x + h1;      // the high-pass
                h1 = hp.b1 * x - hp.a1 * a + h2;
                h2 = hp.b2 * x - hp.a2 * a;
                const double b = lp.b0 * a + l1;      // the low-pass
                l1 = lp.b1 * a - lp.a1 * b + l2;
                l2 = lp.b2 * a - lp.a2 * b;
                s += b * curve(nenv, t);
            }
            y[(size_t)i] = (float)(std::clamp(std::tanh(s * g) / norm, -1.0, 1.0) * 0.9);          // (D4) never past 0.9
        }
        // (D9) a quiet recipe (a band of noise is far under a sine's level) is brought up to 0.8: every drum starts loud enough
        float peak = 0.0f;
        for (float x : y) peak = std::max(peak, std::fabs(x));
        if (peak > 0.0f && peak < 0.6f)
            for (float &x : y) x *= 0.8f / peak;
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
