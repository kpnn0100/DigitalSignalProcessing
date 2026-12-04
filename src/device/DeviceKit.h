#pragma once
/*
 *  Arstro DSP Library — DeviceKit: what a Device is made with (REQ-device-15).
 *
 *  The registry's own effect parts and every instrument's device (each in its own folder, outside this library — the
 *  arstro umbrella's apps/solaris/instrument/<name>/device/) describe their parameters with these: a numeric spec, a
 *  choice, a parameter bound to its DSP object, and the per-channel run of a SignalProcessor.
 */
#include "Device.h"
#include "../base/AudioConfig.h"
#include "../base/SignalProcessor.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace arstro
{
    namespace devicekit
    {
        // (R1) dB → linear amplitude
        inline double lin(double db) { return std::pow(10.0, db / 20.0); }

        inline ParamSpec num(const std::string &name, const std::string &label, const std::string &unit, double lo,
                      double hi, double def, bool logScale = false, bool integer = false)
        {
            ParamSpec p;
            p.name = name; p.label = label; p.unit = unit;
            p.min = lo; p.max = hi; p.def = def;
            p.logScale = logScale; p.integer = integer;
            return p;
        }
        inline ParamSpec choice(const std::string &name, const std::string &label, std::vector<std::string> values, int def)
        {
            ParamSpec p;
            p.name = name; p.label = label;
            p.choices = std::move(values);
            p.min = 0; p.max = (double)p.choices.size() - 1; p.def = def;
            return p;
        }

        /** One parameter and how it reaches its DSP object. */
        template <class T> struct Binding
        {
            ParamSpec spec;
            std::function<void(T &, double)> set;
        };
        template <class T> std::vector<ParamSpec> specsOf(const std::vector<Binding<T>> &b)
        {
            std::vector<ParamSpec> out;
            for (const auto &x : b) out.push_back(x.spec);
            return out;
        }

        /** Run every channel the library is configured for through a per-sample processor. Channel by
         *  channel, as the library's own block path does (reverb/README.md "why decorrelation"). */
        inline void runChannels(SignalProcessor &p, Sample *const *io, int channels, int frames)
        {
            const int n = std::min(channels, AudioConfig::instance().channelCount());
            for (int c = 0; c < n; ++c) p.processBlock(io[c], frames, c);
        }

    }
}
