/*
 *  Arstro DSP Library — Device and DeviceRegistry: every instrument and effect behind one face,
 *  every parameter described ONCE (REQ-device-1…4).
 *
 *  A host (the Solaris DAW) does not know a `Compressor` from a `BasicSynth`. It knows a Device:
 *  process a block, take notes if it is an instrument, read and write parameters by index or by
 *  name. And it knows a DeviceType: the registry entry that says what the device is called, what
 *  kind it is, and — for every parameter — its name, label, unit, range, default and, for a
 *  choice, its values. That entry is the ONLY description of a parameter anywhere in the suite:
 *  Solaris's `.slp` keys, its command addresses, its generated API document and its UI's knobs are
 *  all read from it (Solaris R-DSP-2). A range restated somewhere else is a range that will drift.
 *
 *  Values are ENGINEERING units (Hz, dB, ms, semitones, 0..1) — a choice is its index — and every
 *  write is clamped to the spec's range, rounded if the spec is an integer or a choice, and a
 *  non-finite value becomes the default, so no input can put a device into a state its spec
 *  does not describe.
 */
#pragma once
#include "../base/Sample.h"
#include "../spectral/SpectrumTap.h"
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace arstro
{
    struct ParamSpec
    {
        std::string name;                 // "filter.cutoff" — the key a host stores
        std::string label;                // "Cutoff" — what a knob says
        std::string unit;                 // "Hz", "dB", "ms", "st", "ct", "oct", "" (a 0..1 amount or a choice)
        double min = 0.0, max = 1.0, def = 0.0;
        std::vector<std::string> choices; // non-empty → a choice; the value is the index
        bool integer = false;             // octave, unison voices
        bool logScale = false;            // a knob taper hint (frequencies, times)

        bool isChoice() const { return !choices.empty(); }
        /** The value a write of `v` actually stores. */
        double clamp(double v) const;
    };

    /*
     *  A parameter's TWO other faces, derived from its spec and nothing else (REQ-device-7):
     *
     *  - the normalised 0…1 a plugin host and a knob speak — linear over [min, max]; a `logScale`
     *    spec with min > 0 is logarithmic (equal ratios, equal travel); an integer or a choice is
     *    DISCRETE by VST3's convention: steps = max − min (an integer) or choices − 1, normalised
     *    k / steps, and back min(steps, ⌊n · (steps + 1)⌋), so every step owns an equal slice;
     *  - its text — the choice's name, else the shortest decimal that reads back to the same double
     *    with at least one decimal ("900.0", "0.35") — what a project file and a plugin's state store.
     *
     *  One copy, so a VST3 plugin, the Solaris service and its panel agree to the last digit.
     */
    int paramSteps(const ParamSpec &spec);
    double normalizedFromValue(const ParamSpec &spec, double value);
    double valueFromNormalized(const ParamSpec &spec, double normalized);
    std::string paramToText(const ParamSpec &spec, double value);
    /** A choice's name or a number (clamped); false (nothing written) when it is neither. */
    bool paramFromText(const ParamSpec &spec, const std::string &text, double &value);

    /** REQ-device-11: what a device MEASURES — an output, never set (a tuner's frequency). Read with
     *  `Device::reading`; the value a host shows with this unit. */
    struct ReadingSpec
    {
        std::string name;  // "frequency" — the key a host reads it by
        std::string label; // "Frequency"
        std::string unit;  // "Hz", "dB", "ct", "" (a number: a tuner's note is a MIDI number)
    };

    enum class DeviceKind { Instrument, Effect };

    class Device;

    struct DeviceType
    {
        std::string name;    // "synth" — the registry key
        std::string label;   // "Basic Synth"
        DeviceKind kind = DeviceKind::Effect;
        std::string summary;
        std::vector<ParamSpec> params;
        /** An instrument whose keys MEAN something (a kit's pads): note → its name, ascending.
         *  Empty for a melodic instrument. A host names its piano-roll keys from it (REQ-device-6). */
        std::vector<std::pair<int, std::string>> noteNames;
        /** …and, for the same keys, the prefix of the parameters that shape each one (a kit's pad: 42 →
         *  "chat", so `chat.tune`, `chat.decay`…), ascending. Empty for a melodic instrument. A key's NAME is
         *  for a person and its prefix for an address; this joins them (REQ-device-9). */
        std::vector<std::pair<int, std::string>> notePrefixes;
        /** A title per parameter group — a group is the prefix before a parameter's dot (`osc1` → "Oscillator
         *  1"), "" the parameters with none — for a host that draws a group as a section of a panel
         *  (REQ-device-10). Every group of an instrument is titled; a group with no entry is shown by its prefix. */
        std::vector<std::pair<std::string, std::string>> groupLabels;
        /** The PAGE a parameter group belongs to (`osc1` → "Osc"), for an instrument with more groups than one panel
         *  holds: a host shows a page at a time, in the order the pages first appear here (REQ-device-13). Empty for
         *  most: every group on the one panel. A group with no entry is on the first page. */
        std::vector<std::pair<std::string, std::string>> groupPages;
        /** It has a key input (a compressor's sidechain): a host hands it another track's audio
         *  through `Device::setKey` before each block (REQ-fx-sidechain-1). */
        bool takesKey = false;
        /** It plays a recorded sound (Drum Factory): a host decodes a file and hands the frames in
         *  through `Device::setSample` (REQ-inst-sampler-1). The library never opens a file. */
        bool takesSample = false;
        /** Its sample is a DEFINITION — text naming sounds (an SFZ file; REQ-multisample-3): a host reads the text,
         *  hands it in through `Device::setDefinition`, which says the sounds it names, and hands each in through
         *  `Device::setNamedSample`. `takesSample` too: a host gives it its file the same way. */
        bool takesDefinition = false;
        /** What it measures (REQ-device-11), in the order `Device::reading` numbers them; empty for most. */
        std::vector<ReadingSpec> readings;
        std::function<std::unique_ptr<Device>(const DeviceType &)> create;

        /** −1 when there is no such parameter. */
        int paramIndex(const std::string &name) const;
        /** −1 when there is no such reading. */
        int readingIndex(const std::string &name) const;
    };

    class Device
    {
    public:
        explicit Device(const DeviceType &type);
        virtual ~Device() = default;

        const DeviceType &type() const { return *mType; }
        bool isInstrument() const { return mType->kind == DeviceKind::Instrument; }

        int paramCount() const { return (int)mValues.size(); }
        double param(int index) const;
        /** Clamped per the spec; false when there is no such index (nothing changes). */
        bool setParam(int index, double value);
        /** False when there is no such name (nothing changes). */
        bool setParam(const std::string &name, double value);

        /** An effect transforms `io` in place; an instrument ADDS its sound into it. */
        virtual void process(Sample *const *io, int channels, int frames) = 0;
        virtual void noteOn(int note, int velocity) { (void)note; (void)velocity; }
        virtual void noteOff(int note) { (void)note; }
        virtual void allNotesOff() {}
        /** REQ-inst-expr-1: the pitch wheel, −1 … +1, and the mod wheel, 0 … 1 — an instrument with nothing to move
         *  ignores them (a kit, the piano, an effect). Between blocks, on the thread that renders. */
        virtual void pitchBend(double amount) { (void)amount; }
        virtual void modWheel(double amount) { (void)amount; }
        /** The key for the NEXT process() call (a type with `takesKey`): `channels` buffers of at
         *  least that many frames, valid until it returns; nullptr = silence. Others ignore it. */
        virtual void setKey(const Sample *const *key, int channels) { (void)key; (void)channels; }
        /** The sound to play (a type with `takesSample`): `frames` interleaved frames of `channels`
         *  floats recorded at `rate` Hz, COPIED — it allocates, so never on the audio thread. Others ignore it. */
        virtual void setSample(const float *interleaved, long long frames, int channels, double rate)
        {
            (void)interleaved; (void)frames; (void)channels; (void)rate;
        }
        /** REQ-drumfactory-4: the sound it holds now, mono, and its rate — for a host that saves it (a plugin's state)
         *  or draws it. False for a device that holds none (or does not say). */
        virtual bool sampleData(std::vector<float> &mono, double &rate) const { (void)mono; (void)rate; return false; }
        /** REQ-multisample-3 (a type with `takesDefinition`): its definition's text — the sounds it names (as written,
         *  each once), for the host to decode and hand in; what it could not read in `problems`. Allocates. */
        virtual std::vector<std::string> setDefinition(const std::string &text, std::vector<std::string> &problems)
        {
            (void)text; (void)problems;
            return {};
        }
        /** … one of those sounds, by its name as the definition writes it — COPIED, never on the audio thread. */
        virtual void setNamedSample(const std::string &name, const float *interleaved, long long frames, int channels, double rate)
        {
            (void)name; (void)interleaved; (void)frames; (void)channels; (void)rate;
        }
        /** REQ-device-12: where the song is, for a device that follows its beat (a shaper). `sample` is the absolute
         *  sample the NEXT process() call starts at; the beat at its i-th frame is
         *  `beatOffset + (sample + i) / samplesPerBeat` — on a steady tempo the same arithmetic however a render is cut
         *  into blocks, so a render stays byte-identical. Between blocks, on the thread that renders; others ignore it. */
        struct Transport
        {
            long long sample = 0;
            double samplesPerBeat = 24000.0; // 120 bpm at 48 kHz
            double beatOffset = 0.0;
        };
        virtual void setTransport(const Transport &t) { (void)t; }
        /** Clear all state: tails, voices, filter memory (a seek). */
        virtual void reset() = 0;
        /** Voices still sounding (instruments); 0 for an effect. */
        virtual int activeVoices() const { return 0; }
        /** Samples its output lags its input at its CURRENT parameters (REQ-device-8): a lookahead
         *  limiter's L, 0 for everything else. A host delays every other path by it so all signals
         *  meet in time (plugin delay compensation). It may change with a parameter (the limiter's
         *  `lookahead`); a host reads it again after such a write. */
        /** REQ-device-11: its reading `index` (its type's `readings`) now — written by the thread that runs it, read
         *  from any (the device keeps it in atomics). 0 for a device that measures nothing. */
        virtual double reading(int index) const { (void)index; return 0.0; }
        virtual int latency() const { return 0; }
        /** REQ-prism-6: what comes out of it now, for a host that draws it — a tap read from any thread but the one
         *  that renders, and kept as long as the host holds it (an engine swapped out leaves no dangling pointer).
         *  nullptr for a device that shows none. */
        virtual std::shared_ptr<const SpectrumTap> spectrumTap() const { return nullptr; }

    protected:
        /** Push one (already clamped) value into the DSP object. */
        virtual void apply(int index, double value) = 0;
        /** Push every value — the derived constructor's last line. */
        void applyAll();

    private:
        const DeviceType *mType;
        std::vector<double> mValues;
    };

    class DeviceRegistry
    {
    public:
        /** Every device type OFFERED, in a stable order (REQ-device-14, amended 2026-12-04). Not this library's: a HOST
         *  defines types(), find() and create() — its catalog of instruments, each built in its own folder from this
         *  library's building blocks (the arstro umbrella: apps/solaris/instrument/, its Catalog.cpp generated from
         *  ARSTRO_INSTRUMENTS). A program that asks for a device by name links a catalog. */
        static const std::vector<DeviceType> &types();
        /** nullptr when there is no such type. */
        static const DeviceType *find(const std::string &name);
        /** nullptr when there is no such type. */
        static std::unique_ptr<Device> create(const std::string &name);
        /** REQ-device-14: one of Pulsar's PARTS — "analog" (its voice), "wavetable" (its layer), an effect of its rack
         *  ("reverb", "eq", …) — for what tests Pulsar against them; nullptr otherwise. Not offered: never in `types()`. */
        static const DeviceType *part(const std::string &name);
    };
}
