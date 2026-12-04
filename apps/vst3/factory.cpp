/*
 *  Arstro DSP Library — the VST3 factory, compiled once per plugin (its identity from arstro_vst3_plugin).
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
// A plugin's identity is its instrument's (2026-12-04: each arstro instrument is one folder — in the umbrella,
// apps/solaris/instrument/<name>/vst3/ — and declares its plugin with arstro_vst3_plugin(… TYPE NAME CATEGORY PROCESSOR
// CONTROLLER), its frozen ids written there). Kinds 3, 4, 5 were Pulsar, Drum Factory and True Position: their ids moved
// unchanged to their folders.
#if !defined(ARSTRO_PLUGIN_TYPE) || !defined(ARSTRO_PLUGIN_NAME) || !defined(ARSTRO_PLUGIN_CATEGORY) || \
    !defined(ARSTRO_PLUGIN_PROCESSOR) || !defined(ARSTRO_PLUGIN_CONTROLLER)
#error "a plugin is declared by arstro_vst3_plugin(<target> <bundle> TYPE … NAME … CATEGORY … PROCESSOR … CONTROLLER …)"
#endif
static const arstro::vst3::PluginId kId{ARSTRO_PLUGIN_TYPE, FUID(ARSTRO_PLUGIN_PROCESSOR), FUID(ARSTRO_PLUGIN_CONTROLLER)};

static FUnknown *createProcessor(void *) { return static_cast<Vst::IAudioProcessor *>(new arstro::vst3::Processor(kId)); }
static FUnknown *createController(void *) { return static_cast<Vst::IEditController *>(new arstro::vst3::Controller(kId)); }

BEGIN_FACTORY_DEF("arstro", "", "")
    DEF_CLASS2(INLINE_UID_FROM_FUID(kId.processor), PClassInfo::kManyInstances, kVstAudioEffectClass, ARSTRO_PLUGIN_NAME,
               Vst::kDistributable, Vst::PlugType::ARSTRO_PLUGIN_CATEGORY, "1.0.0", kVstVersionString, createProcessor)
    DEF_CLASS2(INLINE_UID_FROM_FUID(kId.controller), PClassInfo::kManyInstances, kVstComponentControllerClass,
               ARSTRO_PLUGIN_NAME " Controller", 0, "", "1.0.0", kVstVersionString, createController)
END_FACTORY
