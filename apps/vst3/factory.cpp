/*
 *  Arstro DSP Library — the VST3 factory, compiled once per plugin (ARSTRO_VST3_KIND).
 *
 *  The class ids below are FROZEN: a host stores them in every project that uses the plugin, so a
 *  changed id is a plugin that went missing. A new instrument gets new ids; these never move.
 */
#include "RegistryPlugin.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

using namespace Steinberg;

// RETIRED 2026-12-02 (REQ-vst-9) — never reuse these ids, nor kinds 1 and 2: a host's project may still name them.
//   kind 1 "Arstro Basic Synth"  processor 9FEB6596-B6B044A4-A46AC1C4-145CD7D7  controller 0E6DE505-B9E5455A-83F919C0-3761CB37
//   kind 2 "Arstro Drum Machine" processor C571AC11-A3B84436-82B6CF3C-B7034761  controller 83323770-4C5449F7-A61A5CF9-6C85C214
#if ARSTRO_VST3_KIND == 3
#define ARSTRO_PLUGIN_NAME "Pulsar by arstro" // the name a host lists (R-VST-11); its ids unchanged
#define ARSTRO_PLUGIN_CATEGORY Vst::PlugType::kInstrumentSynth
static const arstro::vst3::PluginId kId{"pulsar", FUID(0x8E07A5BA, 0x6087428B, 0x8AE5F8BD, 0x4CE3DF1A),
                                        FUID(0xF204DAC2, 0x24E14018, 0xA9B4EBF6, 0x280F24DE)};
#elif ARSTRO_VST3_KIND == 4
#define ARSTRO_PLUGIN_NAME "Drum Factory by arstro"
#define ARSTRO_PLUGIN_CATEGORY Vst::PlugType::kInstrumentDrum
static const arstro::vst3::PluginId kId{"drumfactory", FUID(0x713B2EB4, 0x274347E4, 0x93C65131, 0x0E6CD48E),
                                        FUID(0x4F4D2828, 0x22C64941, 0x8F3C36FC, 0x10D9BADD)};
#elif ARSTRO_VST3_KIND == 5
#define ARSTRO_PLUGIN_NAME "True Position by arstro" // REQ-trueposition-7: the user's JUCE plugin, ported — an effect
#define ARSTRO_PLUGIN_CATEGORY Vst::PlugType::kFxSpatial
static const arstro::vst3::PluginId kId{"trueposition", FUID(0x4B3969F0, 0x8DFD4B15, 0x86B192E2, 0xF0443C6B),
                                        FUID(0x172AA1D8, 0x811A4AD9, 0x838CD93E, 0xB4CD1122)};
#else
#error "ARSTRO_VST3_KIND must be 3 (Pulsar), 4 (Drum Factory) or 5 (True Position) — 1 and 2 are retired"
#endif

static FUnknown *createProcessor(void *) { return static_cast<Vst::IAudioProcessor *>(new arstro::vst3::Processor(kId)); }
static FUnknown *createController(void *) { return static_cast<Vst::IEditController *>(new arstro::vst3::Controller(kId)); }

BEGIN_FACTORY_DEF("arstro", "", "")
    DEF_CLASS2(INLINE_UID_FROM_FUID(kId.processor), PClassInfo::kManyInstances, kVstAudioEffectClass, ARSTRO_PLUGIN_NAME,
               Vst::kDistributable, ARSTRO_PLUGIN_CATEGORY, "1.0.0", kVstVersionString, createProcessor)
    DEF_CLASS2(INLINE_UID_FROM_FUID(kId.controller), PClassInfo::kManyInstances, kVstComponentControllerClass,
               ARSTRO_PLUGIN_NAME " Controller", 0, "", "1.0.0", kVstVersionString, createController)
END_FACTORY
