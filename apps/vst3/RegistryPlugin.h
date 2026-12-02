/*
 *  Arstro DSP Library — a registry instrument as a VST3 plugin (REQ-vst-1…4; Solaris R-VST-2…4).
 *
 *  A THIN wrapper: the sound is the library's own class, created by `DeviceRegistry::create` — the
 *  same object Solaris renders — and every parameter is the registry's spec. Nothing here knows a
 *  synth from a drum machine; `factory.cpp` is compiled once per plugin with the registry type and
 *  its frozen class ids.
 *
 *  - Parameters: one per registry parameter, its id = its index in the type (frozen: a host stores
 *    it), title / unit / steps / default from the spec, normalised by `normalizedFromValue` /
 *    `valueFromNormalized` (REQ-device-7) — the one mapping the library has.
 *  - Processing: an event bus in (notes), a stereo bus out. A block is split at every note and
 *    every parameter point at its sample offset, so each lands on its exact sample — as Solaris's
 *    engine splits at note events. No warm-up block: Solaris warms every device so an EFFECT's
 *    smoothed parameters settle, but an instrument writes its parameters straight through, so its
 *    first block is already Solaris's (the equivalence test renders Solaris's way, warm-up included).
 *  - State: text, `arstro-device 1`, `type=<t>`, then `<name>=<text>` per parameter — the registry's
 *    text (`paramToText`), the values a `.slp` stores — and, for a type that holds a sound (`takesSample`: Drum
 *    Factory), `sample.rate=<Hz>` and `sample.data=<base64 of 16-bit little-endian mono>` (REQ-vst-11).
 *  - The audio thread never allocates or blocks: buffers are sized in `setupProcessing`, a state
 *    arriving from the host's UI thread is picked up with a `try_lock`.
 */
#pragma once
#include "device/Device.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace arstro
{
namespace vst3
{
    /** Which registry type a plugin wraps, and its class ids (frozen once shipped). */
    struct PluginId
    {
        const char *type;
        Steinberg::FUID processor, controller;
    };

    /** The state's text and its reader (unknown names are skipped; a different type is refused). */
    std::string stateText(const DeviceType &t, const std::vector<double> &values, const std::vector<float> *sample = nullptr, double rate = 0.0);
    bool readState(const DeviceType &t, const std::string &text, std::vector<double> &values);
    /** REQ-vst-11: a sound as the state's two lines, and back — 16-bit, so what comes back is the sound as stored. */
    std::string sampleText(const std::vector<float> &mono, double rate);
    bool readSample(const std::string &text, std::vector<float> &mono, double &rate);

    class Processor : public Steinberg::Vst::AudioEffect
    {
    public:
        explicit Processor(const PluginId &id);

        Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown *context) SMTG_OVERRIDE;
        Steinberg::tresult PLUGIN_API setBusArrangements(Steinberg::Vst::SpeakerArrangement *inputs, Steinberg::int32 numIns,
                                                         Steinberg::Vst::SpeakerArrangement *outputs, Steinberg::int32 numOuts) SMTG_OVERRIDE;
        Steinberg::tresult PLUGIN_API canProcessSampleSize(Steinberg::int32 symbolicSampleSize) SMTG_OVERRIDE;
        Steinberg::tresult PLUGIN_API setupProcessing(Steinberg::Vst::ProcessSetup &setup) SMTG_OVERRIDE;
        Steinberg::tresult PLUGIN_API setActive(Steinberg::TBool state) SMTG_OVERRIDE;
        Steinberg::tresult PLUGIN_API process(Steinberg::Vst::ProcessData &data) SMTG_OVERRIDE;
        /** REQ-vst-10: what the device lags by (Pulsar: its voice's half-band, 15 samples) — a host compensates it, as Solaris does for the native device. */
        Steinberg::uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE;
        Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream *state) SMTG_OVERRIDE;
        Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream *state) SMTG_OVERRIDE;
        /** REQ-vst-7: a note its editor plays (a pad clicked) — message `arstro.note`, ints `pitch` and
         *  `velocity` (0 = off) — queued for the audio thread, played at the next block's start. */
        Steinberg::tresult PLUGIN_API notify(Steinberg::Vst::IMessage *message) SMTG_OVERRIDE;
        /** REQ-vst-11: the sound an editor drew — message `arstro.sample`: binary `data` (float32 mono), float `rate`. */
        void takeSample(const std::vector<float> &mono, double rate);

        static constexpr int kMaxChanges = 2048; // notes + parameter points in one block; more are dropped
        static constexpr int kLiveNotes = 64;    // editor notes waiting for a block; more are dropped

    private:
        struct Change
        {
            Steinberg::int32 offset;
            int kind;   // 0 parameter, 1 note on, 2 note off
            int index;  // parameter index or pitch
            double value; // engineering value or velocity 0…127
        };
        void makeDevice();
        void apply(const Change &c);
        void render(int from, int n);

        const DeviceType *mType;
        std::unique_ptr<Device> mDevice;
        std::unique_ptr<std::atomic<double>[]> mValues; // what getState reports, written by process
        // REQ-vst-11: the sound, for a type that holds one — the processor's copy (what getState writes), and the device
        // it is handed to: the host's thread takes `mDeviceLock` to hand it over, the audio thread only try_locks it
        // (and plays silence for a block it could not take: a sound being replaced)
        std::vector<float> mSample;
        double mSampleRate = 0.0;
        bool mHasSample = false;
        std::mutex mSampleLock, mDeviceLock;
        std::vector<double> mPending;                   // a state from the host, waiting for the audio thread
        bool mPendingSet = false;
        std::mutex mPendingLock;
        std::vector<Sample> mL, mR;
        double mRate = 0.0, mSamplesPerBeat = 24000.0, mBeatOffset = 0.0; // REQ-vst-8: the host's tempo and position
        long long mBeatSample = 0, mRendered = 0;
        bool mBeatKnown = false;
        std::vector<Change> mChanges;
        // the editor's notes: one producer (the host's thread, `notify`), one consumer (`process`), no lock
        struct LiveNote { int pitch, velocity; };
        LiveNote mLive[kLiveNotes];
        std::atomic<unsigned> mLiveHead{0}, mLiveTail{0};
    };

    class Controller : public Steinberg::Vst::EditController
    {
    public:
        explicit Controller(const PluginId &id);
        Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown *context) SMTG_OVERRIDE;
        Steinberg::tresult PLUGIN_API setComponentState(Steinberg::IBStream *state) SMTG_OVERRIDE;
        /** REQ-vst-6: the plugin's own editor when one is linked in (Editor.h), else none — the host's view. */
        Steinberg::IPlugView *PLUGIN_API createView(Steinberg::FIDString name) SMTG_OVERRIDE;

        // ── what an editor uses (Editor.h): the type, the values, the host's edits — in engineering units ──
        const DeviceType &type() const { return *mType; }
        double plainValue(int index) const;            // the host's value, through the shared mapping
        void editBegin(int index);
        void editPerform(int index, double plain);     // normalised by `normalizedFromValue`, told to the host
        void editEnd(int index);
        /** REQ-vst-7: a note heard through the processor (an editor's pad) — velocity 0 is its note-off. */
        void playNote(int pitch, int velocity);
        /** REQ-vst-11: the sound (a type that holds one): what the host's state says, else the device's own; an editor's
         *  new one is kept here and sent to the processor (message `arstro.sample`); the revision moves with each. */
        const std::vector<float> &sample() const { return mSample; }
        double sampleRate() const { return mSampleRate; }
        int sampleRevision() const { return mSampleRev; }
        void setSample(const std::vector<float> &mono, double rate);

    private:
        const DeviceType *mType;
        std::vector<float> mSample;
        double mSampleRate = 0.0;
        int mSampleRev = 0;
    };

    /** A registry parameter as a VST3 parameter: the spec's mapping and text, both ways. */
    class RegistryParameter : public Steinberg::Vst::Parameter
    {
    public:
        RegistryParameter(const ParamSpec &spec, Steinberg::Vst::ParamID id);
        void toString(Steinberg::Vst::ParamValue valueNormalized, Steinberg::Vst::String128 string) const SMTG_OVERRIDE;
        bool fromString(const Steinberg::Vst::TChar *string, Steinberg::Vst::ParamValue &valueNormalized) const SMTG_OVERRIDE;
        Steinberg::Vst::ParamValue toPlain(Steinberg::Vst::ParamValue valueNormalized) const SMTG_OVERRIDE;
        Steinberg::Vst::ParamValue toNormalized(Steinberg::Vst::ParamValue plainValue) const SMTG_OVERRIDE;

    private:
        ParamSpec mSpec;
    };
}
}
