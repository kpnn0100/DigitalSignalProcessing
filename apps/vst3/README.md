# apps/vst3 — the generic VST3 wrapper (each arstro instrument declares its own plugin)

> **2026-12-04 — the plugins are the instruments' own.** This folder is now the GENERIC wrapper: `factory.cpp` +
> `RegistryPlugin.cpp`, the SDK's libraries, its validator and editor host, and the function an instrument declares its
> plugin with — `arstro_vst3_plugin(<target> <bundle> TYPE <name> NAME "<Name> by arstro" CATEGORY <kInstrumentSynth|kFxEQ|…>
> PROCESSOR <4 hex words> CONTROLLER <4 hex words> SOURCES <its catalog> LIBS <its library>)`. The instruments, their
> plugins and their frozen ids live in the arstro umbrella's `apps/solaris/instrument/<name>/vst3/plugin.cmake` (Pulsar,
> Drum Factory and True Position kept the ids of kinds 3, 4, 5; Prism is new), with the validator and equivalence tests.
> Built from this repo alone, no plugin is built: the library offers no instrument (REQ-device-14 amended). What follows
> is the history of how the wrapper came to be.


`ArstroBasicSynth.vst3`, `ArstroDrumMachine.vst3` and `ArstroPulsar.vst3` (REQ-pulsar-4): the library's own
`BasicSynth`, `DrumMachine` and `pulsar` (the analog voice through its rack), created by `DeviceRegistry::create`,
behind Steinberg's VST3 interfaces. No sound lives
here (REQ-vst-2). Requirements: `docs/requirements.md` REQ-device-7, REQ-vst-1…5; Solaris R-VST.

## Build, test, install

```bash
# once per machine — the SDK lives outside this repo (MIT since 3.8)
git clone --recursive --depth 1 --shallow-submodules --branch v3.8.1_build_84 \
    https://github.com/steinbergmedia/vst3sdk ~/sdk/vst3sdk

cmake -S . -B build                          # finds ~/sdk/vst3sdk, or -DVST3_SDK_ROOT=… / $VST3_SDK_ROOT
cmake --build build -j
ctest --test-dir build -R vst3               # the SDK's validator on both + vst3_equivalence
cmake --build build --target vst3_install    # copies both bundles to ~/.vst3, where hosts look
```

With no SDK the configure step prints `arstro VST3: no SDK at …` and builds none of this. The SDK's
own CMake needs 3.25, so `CMakeLists.txt` compiles the SDK's sources itself — from the SDK's own lists
(`cmake/modules/SMTG_VST3_SDK.cmake`, the validator's `CMakeLists.txt`) — and none of its global
settings reach the rest of the build. Bundles land in `build/vst3/<Name>.vst3/Contents/x86_64-linux/`.

## What a host sees

| | |
|---|---|
| classes | an audio processor (category `Instrument` + `Synth`, or `Instrument` + `Drum`) and its controller, vendor "Arstro", `kDistributable` |
| buses | one event input (notes), one stereo audio output; any other arrangement refused |
| sample sizes | 32- and 64-bit |
| parameters | one per registry parameter: id = its index in the type, title = its label, unit, steps (an integer's range or a choice's count − 1), default — all from the spec; normalised by `normalizedFromValue` / `valueFromNormalized` (REQ-device-7); a choice is a list |
| timing | the block is split at every note and every parameter point at its sample offset; a note-on at velocity 0 is a note-off |
| tempo | the host's tempo and musical position each block, for an LFO or a pump locked to the beat (REQ-vst-8): the host's beat while it plays, a count at its tempo while it is stopped; a host that says no tempo is told nothing |
| state | text: `arstro-device 1`, `type=<t>`, `<name>=<value>` per parameter (the values a Solaris `.slp` stores); another type's state is refused, an unknown name skipped |
| notes from its editor | `arstro.note` messages (`pitch`, `velocity`, 0 = off) to the processor, played at the next block (REQ-vst-7) — the editor's pads |
| editor | built from this repo alone: none — the host draws its generic parameter view. Built in the arstro umbrella: Solaris's own, in the Arstro look (`apps/solaris/plugins`, R-VST-7), through the seam in `Editor.h` (REQ-vst-6) |

## The editor seam (REQ-vst-6)

`Controller::createView("editor")` returns `createEditor(*this)` when the build defines
`ARSTRO_VST3_EDITOR` — the umbrella compiles its editor into the plugin targets and sets it — and
nothing otherwise. An editor uses only `Controller::type()`, `plainValue(i)` and `editBegin` /
`editPerform` / `editEnd` (engineering units; `editPerform` normalises by `normalizedFromValue` and
tells the host), so it can never disagree with the parameters' mapping. `vst3_editorhost <bundle>` —
the SDK's editor host, built here when X11 is found — opens a plugin's editor in a real host window.

## Frozen ids

`factory.cpp` holds each plugin's processor and controller class ids. A host saves them in every
project that uses the plugin: **never change them**. A parameter's id is its index in the registry
type — so a new parameter is APPENDED to its type, never inserted (a host's automation is keyed by it).


**2026-12-04 (REQ-trueposition-7):** kind 5, **True Position by arstro** (`ArstroTruePosition.vst3`, category
`Fx|Spatial`) — processor 4B3969F0-8DFD4B15-86B192E2-F0443C6B, controller 172AA1D8-811A4AD9-838CD93E-B4CD1122. FROZEN.
The first EFFECT this wrapper builds: a registry type whose kind is Effect gets a stereo input bus and no note input,
accepts only stereo in / stereo out, and its block is the input bus's samples (a mono bus on both sides) worked on in
place — an instrument's is silence it adds into. `vst3_equivalence` feeds it two tones and checks it sample for sample
against the device (the reference quantises its input to 32-bit float, as a host's bus carries it).

## The audio thread

`setupProcessing` allocates (the device, two scratch buffers, the change list); `process` does not. `setActive`
(not the audio thread) applies the state given so far, renders one block of silence and resets — Solaris's warm-up,
which finishes the ramps an effect inside an instrument starts on a write (REQ-vst-8). A
state the host sets from its UI thread is handed over under a mutex the audio thread only `try_lock`s.
Parameters the host reads back (`getState`) are atomics written by `process`.

## Verified

- `vst3_validate_pulsar`, `vst3_validate_drumfactory` — the SDK's validator: 0 failed, each.
- `vst3_equivalence` — an offline host loads each bundle, sets its state as text, plays notes landing
  mid-block and a parameter automated mid-block at 100-sample blocks; the device rendered the way
  Solaris renders it (warm-up included) gives the same floats — 0 of 96 000 differ — and is not
  silence; the state reads back as the registry's text. A wrapper that ignores the notes' sample
  offsets fails it (95 998 differ).
- Pulsar in `vst3_equivalence`: its whole rack on, a supersaw chord released into the delay and the reverb, the
  cutoff and the reverb's mix automated off the block's grid — 0 of 96 000 samples differ from the device. Without
  the warm-up on activation 95 926 differ (seen).
- Pulsar's parameters grew from 91 to 161 (REQ-pulsar-5…8) at the END of its list: every id a host stored still
  means what it meant.
- **2026-12-02 (REQ-vst-9, -10):** Basic Synth and Drum Machine are no longer built as plugins (their ids are retired
  in `factory.cpp`); what this file says of "both" plugins above is history — the one bundle is `ArstroPulsar.vst3`.
  The processor reports the device's latency to the host.
- **2026-12-02 (REQ-drumfactory-5, REQ-vst-11):** `ArstroDrumFactory.vst3` — "Drum Factory by arstro" (kind 4). A type
  that holds a sound carries it in its state (`sample.rate=`, `sample.data=`, util/SampleText.h) and takes its
  editor's drawn sound as message `arstro.sample`. Pulsar is listed as "Pulsar by arstro"; the vendor is "arstro".
  `vst3_equivalence`: Drum Factory with a drawn sweep in its state, five notes off the grid, its fade automated —
  0 of 96 000 samples differ; its state reads back with the sound in it.
