#include "RegistryPlugin.h"
#include "Editor.h"
#include "base/AudioConfig.h"
#include "util/SampleText.h"
#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/vst/utility/stringconvert.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace arstro
{
namespace vst3
{
    using namespace Steinberg;
    using namespace Steinberg::Vst;

    namespace
    {
        std::string readAll(IBStream *s)
        {
            std::string out;
            char buf[512];
            int32 got = 0;
            while (s && s->read(buf, (int32)sizeof buf, &got) == kResultOk && got > 0) out.append(buf, (size_t)got);
            return out;
        }
        bool writeAll(IBStream *s, const std::string &text)
        {
            int32 put = 0;
            return s && s->write(const_cast<char *>(text.data()), (int32)text.size(), &put) == kResultOk && put == (int32)text.size();
        }
    }

    std::string stateText(const DeviceType &t, const std::vector<double> &values, const std::vector<float> *sample, double rate)
    {
        std::string s = "arstro-device 1\ntype=" + t.name + "\n";
        for (size_t i = 0; i < t.params.size() && i < values.size(); ++i) s += t.params[i].name + "=" + paramToText(t.params[i], values[i]) + "\n";
        if (sample && t.takesSample) s += sampleText(*sample, rate);
        return s;
    }

    std::string sampleText(const std::vector<float> &mono, double rate)
    {
        char r[64];
        std::snprintf(r, sizeof r, "%.17g", rate);
        return std::string("sample.rate=") + r + "\nsample.data=" + encodePcm16(mono) + "\n"; // the library's one codec (util/SampleText.h)
    }

    bool readSample(const std::string &text, std::vector<float> &mono, double &rate)
    {
        const auto r = text.find("\nsample.rate="), d = text.find("\nsample.data=");
        if (r == std::string::npos || d == std::string::npos) return false;
        rate = std::atof(text.c_str() + r + 13);
        if (!(rate > 0.0)) return false;
        const size_t from = d + 13, end = text.find('\n', from);
        return decodePcm16(text.substr(from, end == std::string::npos ? std::string::npos : end - from), mono);
    }

    bool readState(const DeviceType &t, const std::string &text, std::vector<double> &values)
    {
        std::istringstream in(text);
        std::string line;
        if (!std::getline(in, line) || line != "arstro-device 1") return false;
        if (!std::getline(in, line) || line != "type=" + t.name) return false; // a drum kit's state is not a synth's
        std::vector<double> next = values;
        while (std::getline(in, line))
        {
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const int i = t.paramIndex(line.substr(0, eq));
            if (i < 0) continue; // a later version's parameter: skipped, the rest still load
            double v = 0;
            if (paramFromText(t.params[(size_t)i], line.substr(eq + 1), v)) next[(size_t)i] = v;
        }
        values.swap(next);
        return true;
    }

    // ── the processor ───────────────────────────────────────────────────────────────────────

    Processor::Processor(const PluginId &id) : mType(DeviceRegistry::find(id.type))
    {
        setControllerClass(id.controller);
        const size_t n = mType ? mType->params.size() : 0;
        mValues.reset(new std::atomic<double>[n]);
        for (size_t i = 0; i < n; ++i) mValues[i].store(mType->params[i].def);
    }

    tresult PLUGIN_API Processor::initialize(FUnknown *context)
    {
        const tresult r = AudioEffect::initialize(context);
        if (r != kResultOk) return r;
        if (!mType) return kResultFalse;
        // REQ-trueposition-7: an effect takes the track's sound in and gives it back; an instrument plays notes
        if (mType->kind == DeviceKind::Effect) addAudioInput(STR16("Stereo In"), SpeakerArr::kStereo);
        addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);
        if (mType->kind != DeviceKind::Effect) addEventInput(STR16("Notes"), 1);
        return kResultOk;
    }

    tresult PLUGIN_API Processor::setBusArrangements(SpeakerArrangement *inputs, int32 numIns, SpeakerArrangement *outputs, int32 numOuts)
    {
        // an instrument: no audio in, one stereo out — nothing else; an effect: stereo in, stereo out (REQ-trueposition-7)
        if (mType && mType->kind == DeviceKind::Effect)
        {
            if (numIns == 1 && numOuts == 1 && inputs[0] == SpeakerArr::kStereo && outputs[0] == SpeakerArr::kStereo)
                return AudioEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
            return kResultFalse;
        }
        if (numIns == 0 && numOuts == 1 && outputs[0] == SpeakerArr::kStereo) return AudioEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
        return kResultFalse;
    }

    tresult PLUGIN_API Processor::canProcessSampleSize(int32 symbolicSampleSize)
    {
        return symbolicSampleSize == kSample32 || symbolicSampleSize == kSample64 ? kResultTrue : kResultFalse;
    }

    void Processor::makeDevice()
    {
        auto device = DeviceRegistry::create(mType->name);
        for (int i = 0; i < (int)mType->params.size(); ++i) device->setParam(i, mValues[i].load());
        if (mType->takesSample)
        {
            // REQ-vst-11: the sound the state gave, or — none given — the device's own, kept for getState
            std::lock_guard<std::mutex> g(mSampleLock);
            if (mHasSample) device->setSample(mSample.data(), (long long)mSample.size(), 1, mSampleRate);
            else mHasSample = device->sampleData(mSample, mSampleRate);
        }
        std::lock_guard<std::mutex> d(mDeviceLock);
        mDevice = std::move(device);
    }

    tresult PLUGIN_API Processor::setupProcessing(ProcessSetup &setup)
    {
        // not on the audio thread: the one place this plugin allocates
        AudioConfig &cfg = AudioConfig::instance();
        if (cfg.sampleRate() != (Sample)setup.sampleRate) cfg.setSampleRate((Sample)setup.sampleRate);
        const size_t n = (size_t)std::max<int32>(setup.maxSamplesPerBlock, 1);
        mRate = setup.sampleRate;
        mRendered = 0;
        mL.assign(n, 0.0);
        mR.assign(n, 0.0);
        mChanges.clear();
        mChanges.reserve(kMaxChanges);
        makeDevice();
        return AudioEffect::setupProcessing(setup);
    }

    tresult PLUGIN_API Processor::setActive(TBool state)
    {
        if (state && !mDevice) return kResultFalse; // setupProcessing first
        // Solaris's warm-up, done here (not the audio thread): the state the host has set goes in, then a block of
        // silence finishes every ramp an EFFECT inside the instrument starts on a write (Pulsar's rack, REQ-pulsar-4;
        // a plain instrument writes straight through and has none), then the reset. vst3_equivalence renders the
        // reference the way Solaris does and matches to the sample.
        if (mDevice && state)
        {
            {
                std::lock_guard<std::mutex> g(mPendingLock);
                if (mPendingSet)
                    for (int i = 0; i < (int)mPending.size(); ++i)
                    {
                        mDevice->setParam(i, mPending[(size_t)i]);
                        mValues[(size_t)i].store(mDevice->param(i));
                    }
                mPendingSet = false;
            }
            std::vector<Sample> l(128, 0.0), r(128, 0.0);
            Sample *io[2] = {l.data(), r.data()};
            mDevice->process(io, 2, 128);
        }
        if (mDevice) mDevice->reset();
        return AudioEffect::setActive(state);
    }

    void Processor::apply(const Change &c)
    {
        switch (c.kind)
        {
        case 0:
            mDevice->setParam(c.index, c.value);
            mValues[(size_t)c.index].store(mDevice->param(c.index));
            break;
        case 1:
            if (c.value <= 0.0) mDevice->noteOff(c.index); // a note-on at velocity 0 is a note-off (MIDI's rule)
            else mDevice->noteOn(c.index, (int)c.value);
            break;
        default:
            mDevice->noteOff(c.index);
            break;
        }
    }

    void Processor::render(int from, int n)
    {
        if (n <= 0) return;
        Sample *io[2] = {mL.data() + from, mR.data() + from};
        if (mBeatKnown) mDevice->setTransport({mBeatSample + from, mSamplesPerBeat, mBeatOffset}); // REQ-vst-8
        mDevice->process(io, 2, n);
    }

    tresult PLUGIN_API Processor::process(ProcessData &data)
    {
        if (!mDevice) return kResultFalse;
        // REQ-vst-11: a sound being handed over holds the device for a moment — never waited for: this block is silence
        std::unique_lock<std::mutex> held(mDeviceLock, std::try_to_lock);
        if (!held.owns_lock())
        {
            if (data.numOutputs > 0)
                for (int32 c = 0; c < data.outputs[0].numChannels; ++c)
                {
                    if (data.symbolicSampleSize == kSample64) std::fill(data.outputs[0].channelBuffers64[c], data.outputs[0].channelBuffers64[c] + data.numSamples, 0.0);
                    else std::fill(data.outputs[0].channelBuffers32[c], data.outputs[0].channelBuffers32[c] + data.numSamples, 0.0f);
                }
            return kResultOk;
        }
        // a state the host set from its UI thread: taken when free, never waited for
        if (mPendingLock.try_lock())
        {
            if (mPendingSet)
            {
                for (int i = 0; i < (int)mPending.size(); ++i)
                {
                    mDevice->setParam(i, mPending[(size_t)i]);
                    mValues[(size_t)i].store(mDevice->param(i));
                }
                mPendingSet = false;
            }
            mPendingLock.unlock();
        }
        // every parameter point and note, at its sample offset
        mChanges.clear();
        const int32 frames = std::max<int32>(0, std::min<int32>(data.numSamples, (int32)mL.size()));
        if (IParameterChanges *pc = data.inputParameterChanges)
            for (int32 q = 0; q < pc->getParameterCount(); ++q)
                if (IParamValueQueue *queue = pc->getParameterData(q))
                {
                    const ParamID id = queue->getParameterId();
                    if (id >= (ParamID)mType->params.size()) continue;
                    for (int32 k = 0; k < queue->getPointCount() && (int)mChanges.size() < kMaxChanges; ++k)
                    {
                        int32 at = 0;
                        ParamValue norm = 0;
                        if (queue->getPoint(k, at, norm) != kResultOk) continue;
                        mChanges.push_back(Change{std::clamp<int32>(at, 0, frames), 0, (int)id, valueFromNormalized(mType->params[id], norm)});
                    }
                }
        if (IEventList *ev = data.inputEvents)
            for (int32 k = 0; k < ev->getEventCount() && (int)mChanges.size() < kMaxChanges; ++k)
            {
                Event e{};
                if (ev->getEvent(k, e) != kResultOk) continue;
                const int32 at = std::clamp<int32>(e.sampleOffset, 0, frames);
                if (e.type == Event::kNoteOnEvent)
                    mChanges.push_back(Change{at, 1, e.noteOn.pitch, (double)std::clamp<long>(std::lround(e.noteOn.velocity * 127.0f), 0, 127)});
                else if (e.type == Event::kNoteOffEvent)
                    mChanges.push_back(Change{at, 2, e.noteOff.pitch, 0.0});
            }
        // the editor's notes (REQ-vst-7): at the block's start, in the order they were played
        for (unsigned t = mLiveTail.load(std::memory_order_relaxed), h = mLiveHead.load(std::memory_order_acquire); t != h && (int)mChanges.size() < kMaxChanges; ++t)
        {
            const LiveNote &n = mLive[t % kLiveNotes];
            mChanges.push_back(Change{0, n.velocity > 0 ? 1 : 2, n.pitch, (double)n.velocity});
            mLiveTail.store(t + 1, std::memory_order_release);
        }
        std::stable_sort(mChanges.begin(), mChanges.end(), [](const Change &a, const Change &b) { return a.offset < b.offset; });

        // REQ-vst-8: where the host's song is, for a device that follows its beat (an LFO or a pump locked to it).
        // Playing, the beat is the host's own (its quarter-note position at the block's start); stopped, the host's
        // position stands still, so the beat runs on from the samples this plugin has rendered — a held chord still
        // pumps. A host that says no tempo is told nothing, and the device keeps its own count (as before).
        mBeatKnown = false;
        if (const ProcessContext *ctx = data.processContext)
            if ((ctx->state & ProcessContext::kTempoValid) && ctx->tempo > 0.0 && mRate > 0.0)
            {
                const bool rolling = (ctx->state & ProcessContext::kPlaying) && (ctx->state & ProcessContext::kProjectTimeMusicValid);
                mBeatKnown = true;
                mSamplesPerBeat = mRate * 60.0 / ctx->tempo;
                mBeatSample = rolling ? 0 : mRendered;
                mBeatOffset = rolling ? ctx->projectTimeMusic : 0.0;
            }
        mRendered += frames;

        // the block, split at each change (an instrument ADDS into silence; an effect works on the track's sound)
        std::fill(mL.begin(), mL.begin() + frames, 0.0);
        std::fill(mR.begin(), mR.begin() + frames, 0.0);
        if (mType->kind == DeviceKind::Effect && data.numInputs > 0 && data.inputs[0].numChannels > 0)
        {
            const AudioBusBuffers &in = data.inputs[0];
            const int32 last = in.numChannels - 1;
            for (int32 i = 0; i < frames; ++i)
            {
                mL[(size_t)i] = data.symbolicSampleSize == kSample64 ? in.channelBuffers64[0][i] : (Sample)in.channelBuffers32[0][i];
                mR[(size_t)i] = data.symbolicSampleSize == kSample64 ? in.channelBuffers64[std::min<int32>(1, last)][i] : (Sample)in.channelBuffers32[std::min<int32>(1, last)][i];
            }
        }
        int pos = 0;
        for (const Change &c : mChanges)
        {
            render(pos, c.offset - pos);
            pos = std::max(pos, (int)c.offset);
            apply(c);
        }
        render(pos, frames - pos);

        if (data.numOutputs < 1 || data.outputs[0].numChannels < 2 || frames == 0) return kResultOk;
        AudioBusBuffers &out = data.outputs[0];
        if (data.symbolicSampleSize == kSample64)
            for (int32 i = 0; i < frames; ++i) { out.channelBuffers64[0][i] = mL[(size_t)i]; out.channelBuffers64[1][i] = mR[(size_t)i]; }
        else
            for (int32 i = 0; i < frames; ++i) { out.channelBuffers32[0][i] = (float)mL[(size_t)i]; out.channelBuffers32[1][i] = (float)mR[(size_t)i]; }
        out.silenceFlags = 0;
        return kResultOk;
    }

    uint32 PLUGIN_API Processor::getLatencySamples()
    {
        if (mDevice) return (uint32)std::max(0, mDevice->latency());
        auto probe = DeviceRegistry::create(mType->name); // asked before setupProcessing: the type's, at its defaults
        return probe ? (uint32)std::max(0, probe->latency()) : 0;
    }

    tresult PLUGIN_API Processor::setState(IBStream *state)
    {
        std::vector<double> v((size_t)mType->params.size());
        for (size_t i = 0; i < v.size(); ++i) v[i] = mValues[i].load();
        const std::string text = readAll(state);
        if (!readState(*mType, text, v)) return kResultFalse;
        for (size_t i = 0; i < v.size(); ++i) mValues[i].store(mType->params[i].clamp(v[i]));
        std::vector<float> mono;
        double rate = 0.0;
        if (mType->takesSample && readSample(text, mono, rate)) takeSample(mono, rate);
        std::lock_guard<std::mutex> g(mPendingLock);
        mPending = v;
        mPendingSet = true;
        return kResultOk;
    }

    tresult PLUGIN_API Processor::getState(IBStream *state)
    {
        std::vector<double> v((size_t)mType->params.size());
        for (size_t i = 0; i < v.size(); ++i) v[i] = mValues[i].load();
        std::lock_guard<std::mutex> g(mSampleLock);
        return writeAll(state, stateText(*mType, v, mHasSample ? &mSample : nullptr, mSampleRate)) ? kResultOk : kResultFalse;
    }

    void Processor::takeSample(const std::vector<float> &mono, double rate)
    {
        {
            std::lock_guard<std::mutex> g(mSampleLock);
            mSample = mono;
            mSampleRate = rate;
            mHasSample = true;
        }
        if (!mDevice) return; // given to the device when it is made (makeDevice)
        std::lock_guard<std::mutex> d(mDeviceLock); // not the audio thread: it may allocate here
        mDevice->setSample(mono.data(), (long long)mono.size(), 1, rate);
    }

    tresult PLUGIN_API Processor::notify(IMessage *message)
    {
        if (message && std::strcmp(message->getMessageID(), "arstro.sample") == 0)
        {
            // REQ-vst-11: the editor's drawn sound
            IAttributeList *a = message->getAttributes();
            const void *data = nullptr;
            uint32 bytes = 0;
            double rate = 0.0;
            if (!a || a->getBinary("data", data, bytes) != kResultOk || a->getFloat("rate", rate) != kResultOk || !(rate > 0.0)) return kInvalidArgument;
            std::vector<float> mono(bytes / sizeof(float));
            if (!mono.empty()) std::memcpy(mono.data(), data, mono.size() * sizeof(float));
            takeSample(mono, rate);
            return kResultOk;
        }
        if (!message || std::strcmp(message->getMessageID(), "arstro.note") != 0) return AudioEffect::notify(message);
        int64 pitch = -1, velocity = 0;
        IAttributeList *a = message->getAttributes();
        if (!a || a->getInt("pitch", pitch) != kResultOk || a->getInt("velocity", velocity) != kResultOk || pitch < 0 || pitch > 127)
            return kInvalidArgument;
        const unsigned h = mLiveHead.load(std::memory_order_relaxed);
        if (h - mLiveTail.load(std::memory_order_acquire) >= (unsigned)kLiveNotes) return kResultFalse; // full: dropped, never waited for
        mLive[h % kLiveNotes] = LiveNote{(int)pitch, (int)std::clamp<int64>(velocity, 0, 127)};
        mLiveHead.store(h + 1, std::memory_order_release);
        return kResultOk;
    }

    // ── the controller ──────────────────────────────────────────────────────────────────────

    Controller::Controller(const PluginId &id) : mType(DeviceRegistry::find(id.type)) {}

    tresult PLUGIN_API Controller::initialize(FUnknown *context)
    {
        const tresult r = EditController::initialize(context);
        if (r != kResultOk) return r;
        if (!mType) return kResultFalse;
        for (size_t i = 0; i < mType->params.size(); ++i) parameters.addParameter(new RegistryParameter(mType->params[i], (ParamID)i));
        if (mType->takesSample)
            if (auto d = DeviceRegistry::create(mType->name)) d->sampleData(mSample, mSampleRate); // until a state says otherwise
        return kResultOk;
    }

    IPlugView *PLUGIN_API Controller::createView(FIDString name)
    {
#if ARSTRO_VST3_EDITOR
        if (name && FIDStringsEqual(name, ViewType::kEditor)) return createEditor(*this);
#else
        (void)name;
#endif
        return nullptr; // built alone: the host draws its generic parameter view
    }

    double Controller::plainValue(int i) const
    {
        if (i < 0 || i >= (int)mType->params.size()) return 0.0;
        return valueFromNormalized(mType->params[(size_t)i], const_cast<Controller *>(this)->getParamNormalized((ParamID)i));
    }

    void Controller::editBegin(int i) { beginEdit((ParamID)i); }

    void Controller::editPerform(int i, double plain)
    {
        if (i < 0 || i >= (int)mType->params.size()) return;
        const ParamValue n = normalizedFromValue(mType->params[(size_t)i], plain);
        setParamNormalized((ParamID)i, n); // the controller's own copy, then the host (and through it the processor)
        performEdit((ParamID)i, n);
    }

    void Controller::editEnd(int i) { endEdit((ParamID)i); }

    void Controller::playNote(int pitch, int velocity)
    {
        // through the host to the processor (the plugin's two halves talk only by messages)
        IPtr<IMessage> m = owned(allocateMessage());
        if (!m) return; // no host to carry it: nothing is heard, nothing breaks
        m->setMessageID("arstro.note");
        m->getAttributes()->setInt("pitch", pitch);
        m->getAttributes()->setInt("velocity", velocity);
        sendMessage(m);
    }

    void Controller::setSample(const std::vector<float> &mono, double rate)
    {
        mSample = mono;
        mSampleRate = rate;
        ++mSampleRev;
        IPtr<IMessage> m = owned(allocateMessage());
        if (!m) return;
        m->setMessageID("arstro.sample");
        m->getAttributes()->setBinary("data", mono.data(), (uint32)(mono.size() * sizeof(float)));
        m->getAttributes()->setFloat("rate", rate);
        sendMessage(m);
    }

    tresult PLUGIN_API Controller::setComponentState(IBStream *state)
    {
        std::vector<double> v(mType->params.size());
        for (size_t i = 0; i < v.size(); ++i) v[i] = mType->params[i].def;
        const std::string text = readAll(state);
        if (!readState(*mType, text, v)) return kResultFalse;
        for (size_t i = 0; i < v.size(); ++i) setParamNormalized((ParamID)i, normalizedFromValue(mType->params[i], v[i]));
        std::vector<float> mono;
        double rate = 0.0;
        if (mType->takesSample && readSample(text, mono, rate))
        {
            mSample.swap(mono);
            mSampleRate = rate;
            ++mSampleRev; // an open editor redraws it
        }
        return kResultOk;
    }

    // ── a parameter ─────────────────────────────────────────────────────────────────────────

    RegistryParameter::RegistryParameter(const ParamSpec &spec, ParamID id) : mSpec(spec)
    {
        StringConvert::convert(spec.label, info.title);
        StringConvert::convert(spec.label, info.shortTitle);
        StringConvert::convert(spec.unit, info.units);
        info.id = id;
        info.stepCount = paramSteps(spec);
        info.defaultNormalizedValue = normalizedFromValue(spec, spec.def);
        info.unitId = kRootUnitId;
        info.flags = ParameterInfo::kCanAutomate | (spec.isChoice() ? ParameterInfo::kIsList : 0);
        setNormalized(info.defaultNormalizedValue);
    }

    void RegistryParameter::toString(ParamValue valueNormalized, String128 string) const
    {
        StringConvert::convert(paramToText(mSpec, valueFromNormalized(mSpec, valueNormalized)), string);
    }

    bool RegistryParameter::fromString(const TChar *string, ParamValue &valueNormalized) const
    {
        std::string t = StringConvert::convert(string);
        // "900 Hz" as well as "900": the unit a host may echo back is allowed
        if (!mSpec.unit.empty() && t.size() > mSpec.unit.size() && t.compare(t.size() - mSpec.unit.size(), mSpec.unit.size(), mSpec.unit) == 0)
            t.erase(t.size() - mSpec.unit.size());
        while (!t.empty() && t.back() == ' ') t.pop_back();
        while (!t.empty() && t.front() == ' ') t.erase(t.begin());
        double v = 0;
        if (!paramFromText(mSpec, t, v)) return false;
        valueNormalized = normalizedFromValue(mSpec, v);
        return true;
    }

    ParamValue RegistryParameter::toPlain(ParamValue valueNormalized) const { return valueFromNormalized(mSpec, valueNormalized); }
    ParamValue RegistryParameter::toNormalized(ParamValue plainValue) const { return normalizedFromValue(mSpec, plainValue); }
}
}
