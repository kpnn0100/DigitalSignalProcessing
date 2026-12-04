# Arstro DSP — Design Overview

> Design surface for the Arstro DSP library. Kept in sync with the code by the
> `arstro.dsp.implement.sync` skill (V-model: doc → design → code → unit test →
> integration test, all moving together).

## What this is

A modular, channel-aware Digital Signal Processing library (namespace `arstro`) and an
ESP32-targeted polyphonic synth built on top of it. Sources live under `src/`. The buildable,
tested core is the **synth subset** declared in [`../src/synth_dsp.h`](../src/synth_dsp.h).
The legacy `src/spatial/` modules and the libsndfile demo (`apps/wav_demo/`) are not part of
the verified build here.

## Layers

| Layer | Home (under `src/`) | Responsibility |
|-------|------|----------------|
| Config | `base/AudioConfig` | Single source of truth: sample rate, buffer size, channel count, bit depth. |
| Core | `base/SignalProcessor` | Per-sample dispatch `process(in, ch)` + smoothing schedule. |
| Params | `base/SmoothedParameter`, `ParameterSet` | Click-free parameter ramps (extracted from the core for SRP). |
| Composites | `base/Block`, `FeedbackBlock` | Per-channel chains; serial/parallel routing; feedback. |
| Sources | `base/SignalGenerator` → `generator/Oscillator`; `generator/Noise`, `generator/Phasor`, `generator/Wavetable` | Enveloped sound sources (own their ADSR); seeded noise and a bare phase accumulator as plain primitives; a wavetable — frames band-limited at nine levels by the FFT, read with no alias and moved through by a position — one more waveform of `Oscillator` (REQ-wavetable-1/2). |
| Modules | `simpleProcessor/`, `equalizer/`, `reverb/`, `effects/`, `envelope/` | Concrete processors — incl. `equalizer/Biquad` + `ParametricEQ` (RBJ EQ), `effects/Compressor` (with a sidechain key) and `effects/Limiter` (brickwall, lookahead; a true-peak mode through the meters' interpolator), `effects/MultibandCompressor` (Linkwitz-Riley bands, each a Compressor — REQ-fx-multiband-1), `effects/Gate` (a gate and downward expander with hold, keyable — REQ-fx-gate-1), `effects/TransientShaper` (attack and sustain by a fast envelope against two slow ones — REQ-fx-transient-1), `effects/DeEsser` (a high-pass hears the sibilance, a dynamic high shelf or the whole sound turns it down — REQ-fx-deesser-1), `effects/Saturator` (four curves, 4× oversampled through the true-peak interpolator, 15 samples late — REQ-fx-saturator-1), `effects/Bitcrusher` (bits and a sample-and-hold rate — REQ-fx-bitcrusher-1), `effects/Vowel` (three formant band-passes morphing through A E I O U, each `Biquad::design`'s — REQ-fx-vowel-1), `effects/Shaper` (a volume shaped by the song's beat, its phase the host's transport — REQ-fx-shaper-1, REQ-device-12), `effects/Phaser` (first-order all-passes swept in log frequency, fed back — REQ-fx-phaser-1), `effects/Flanger` (a library Delay swept and fed back — REQ-fx-flanger-1), `effects/Imager` (mid/side width, mono below a frequency through Biquad LR4 — REQ-fx-imager-1), `effects/Convolver` (an impulse response by uniform partitioned FFT convolution, 256 late — REQ-fx-convolution-1), `effects/PitchShifter` (two crossfaded taps sweeping a Delay — REQ-fx-pitch-1), `effects/Vocoder` (a channel vocoder, the key the carrier — REQ-fx-vocoder-1), `meter/Tuner` (YIN, its readings — REQ-tuner-1, REQ-device-11), `equalizer/StateVariableFilter` (resonant, per-sample sweepable), `envelope/DecayEnvelope` (struck-sound T60 envelope). `space/TruePosition` (a sound placed in a room: a Delay read per path and ear, Biquad head shadows and cuts, the Reverb — the user's True Position plugin ported, REQ-trueposition-1…6; [`../src/space/README.md`](../src/space/README.md)). See [`../src/equalizer/README.md`](../src/equalizer/README.md). |
| Spectral | `spectral/` (`FFT`, `timeStretch`, `resample`) | A sound's length and pitch moved apart (REQ-stretch-1…3): a phase vocoder with identity phase locking whose time map copies each attack whole (the meters' onsets), the pitch by a band-limited resampler (REQ-resample-1); the FFT under it (REQ-fft-1). Done once over a whole sound, off any audio thread; deterministic. See [`../src/spectral/README.md`](../src/spectral/README.md). |
| Resample | `resample/` (`SincKernel`, `AdaptiveResampler`, `FillController`) | One sound held to another device's clock (REQ-resample-2/3): a streaming windowed-sinc reader whose step may change every block with no click (REQ-resample-1's kernel, shared), and a PI loop on a buffer's fill whose integral is the drift between two crystals. Allocation-free once built — a host's audio threads run them; the buffer, threads and time stamps are the host's. See [`../src/resample/README.md`](../src/resample/README.md). |
| Analysis | `analysis/` (`stft`/`istft`, `separateHarmonicPercussive`, `transcribe`, `detectChords`) | What a whole sound holds (REQ-analysis-1…4): an exact STFT; harmonic / percussive separation by median filtering with soft masks; a monophonic melody's notes by YIN (the tuner's, `meter/Yin`, shared) split at the onsets; chords by chroma against the 24 triads, smoothed by Viterbi. Done once over a whole sound, off any audio thread; deterministic. See [`../src/analysis/README.md`](../src/analysis/README.md). |
| Meters | `meter/` (`LoudnessMeter`, `TruePeakMeter`, `CorrelationMeter`, `SpectrumAnalyser`; `detectOnsets`) | Analysis, not processing: BS.1770-4 loudness (K-weighted, gated), a 4× true peak, stereo correlation, a 1/6-octave spectrum — allocation-free, for a host's audio thread; and, done once over a whole sound off any audio thread, where its sounds begin (REQ-onset-1) and how fast they come back — its tempo (REQ-tempo-1). See [`../src/meter/README.md`](../src/meter/README.md). |
| Output | `output/` (`OutputBlock`, `Dither`) | Where a float signal becomes integers: `OutputBlock` packs the UART frames; `Dither` is TPDF dither onto a bit depth for a host writing a file (REQ-out-dither-1). See [`../src/output/README.md`](../src/output/README.md). |
| Physical modeling | `physical/` | Struck-string synthesis (piano): modal resonators, nonlinear hammer contact, shared bridge/sympathetic coupling. See [`../src/physical/README.md`](../src/physical/README.md) for the full math. Not sample playback. |
| Engine | `synth/SynthEngine`, `VoiceManager`, `Voice` | Polyphony → shared effects → output (the ESP32 firmware synth). |
| Devices | `device/Device`, `DeviceRegistry` | Every instrument and effect behind one face; every parameter described once (name, unit, range, default, choices) — what a host reads instead of restating; its normalised 0…1 and its text derived once (`ParamMapping`). See [`../src/device/README.md`](../src/device/README.md). |
| VST3 plugins | `apps/vst3` (`Processor`, `Controller`, `RegistryParameter`) | Basic Synth and Drum Machine as VST3 instruments, wrapping the registry's devices; built only when the SDK is present. See [`../apps/vst3/README.md`](../apps/vst3/README.md). |
| Instruments | `instrument/Instrument` → (`AnalogSynth` and `DrumFactory` moved 2026-12-04 to their instruments' folders in the arstro umbrella) `BasicSynth` (virtual analog at 2× the rate: band-limited oscillators, the JP-8000's unison, a zero-delay-feedback ladder, capacitor envelopes — REQ-analog-1…6), `BasicSynth` (its oscillators may play a wavetable, its position moved by the filter envelope — the registry's "wavetable", REQ-wavetable-3), `DrumMachine`, `FMSynth` (four sine operators by phase modulation, eight algorithms — REQ-fm-1…3), `Bass808` (a tuned bass drum: a sine punched down to the note, gliding between held notes, decay, click, drive, tone — composed of Phasor, DecayEnvelope, Noise and Biquad's design; REQ-808-1/2), `Guitar` (a plucked string: the piano's modal string released from rest by `StringPartialBank::pluck`, a three-mode body, a palm mute, eight strings — REQ-guitar-1/2), `GranularSampler` (a recorded sound as a cloud of Hann-windowed grains on a fixed schedule — REQ-granular-1/2), `MultiSampler` with `Sfz` (a recorded instrument of many sounds read from SFZ text — regions by key, velocity, round robin, chance; the host reads the files — REQ-multisample-1…3), `Sampler` (plays a host-decoded recording), `Piano` (the physical `PianoEngine` of `physical/`, REQ-inst-piano-1) | Note-driven sources a host (the Solaris DAW) plays: blocks added into the host's buffers, host-side sample-accurate splitting. See [`../src/instrument/README.md`](../src/instrument/README.md).; the registry's `pulsar` composes `analog` with eight registry effects — no class here (REQ-pulsar-1) |
| Devices | `device/` | `Device`, `DeviceRegistry::part()` (the building blocks as devices), `DeviceKit.h`. **The library offers no instrument** (REQ-device-14 amended 2026-12-04): a host defines `DeviceRegistry::types()`/`find()`/`create()` — its catalog. The VST3 wrapper (`apps/vst3`) is generic: an instrument declares its plugin with `arstro_vst3_plugin`. |
| Compute | `compute/` | Block-grain work scheduling: `ParallelExecutor` (interface) + `SerialExecutor` (default) + `ThreadPoolExecutor`, selected via `ComputeConfig`. No OS calls — built on the platform adapter. See [`parallel-architecture.md`](parallel-architecture.md). |
| Platform | `base/platform/` | Thin thread/mutex adapter (the only OS-specific code). |

See [`architecture.puml`](architecture.puml) for the class diagram (render with PlantUML).

## Key design rules (and the SOLID rationale)

- **One config authority (DIP).** Nothing stores its own sample rate / channel count;
  everything reads `AudioConfig::instance()`.
- **Shared params, per-channel state (LSP).** Parameters/targets are shared across channels
  and smoothed once per frame; running state (filter memory, oscillator phase, delay lines)
  is per-channel, resized in `onChannelCountChanged()`. Every processor honors
  `out(in, channel)` identically.
- **Smoothing is its own concern (SRP).** `SignalProcessor` decides *when* a ramp advances;
  `ParameterSet`/`SmoothedParameter` know *how* a value ramps. (This was inlined in the base
  before v1.0.0 — extracting it is the headline refactor.)
- **Extend by subclassing (OCP).** New waveforms/effects are new `SignalProcessor` /
  `SignalGenerator` subclasses; the base contract is closed for modification.
- **Audio thread never locks.** Control changes cross threads via `LockFreeQueue` (SPSC),
  drained at block boundaries.

## Concurrency

One audio (render) thread + one control (comms) thread. Graph construction happens before the
audio thread starts. Multi-core rendering splits the voice pool into disjoint **shards**
(`renderVoiceShard(shard, shardCount, frames)`, generalising the original two-way
`renderVoiceHalf`), then sums + runs shared effects single-core (`finishBlock`).

`renderBlockBytesParallel()` drives that split through `ComputeConfig::instance().executor()`.
Three rules govern it, and all three are requirements (`REQ-compute-*`) rather than conventions:

- **Parallel output is bit-identical to serial.** Shards touch disjoint state and `finishBlock`
  sums the accumulators in fixed shard order — float addition is not associative, so
  completion-order summation would make the audio depend on thread timing. Asserted by both a
  unit test and an integration check.
- **Parallelism is opt-in and off by default.** Measured, it does not yet pay for `SynthEngine`'s
  oscillator voices (break-even at 512 frames, 0.68× at 64) — a block is simply too little work
  to amortise fan-out. It is headroom for heavier graphs, not a free win.
- **Latency ≠ throughput.** Threads buy throughput; perceived lag is set by the output buffer.
  Adding threads to fix lag makes it worse.

Porting: implement `platform::Thread` and nothing else. A platform with no threads uses
`SerialExecutor` and is fully functional.

## Verification

- **Unit:** `bash unittest/buildSynthTests.sh` (dependency-free `MiniTest.h`). Split into
  behavioural tests (`synthTests.cpp`) and branch/guard coverage (`coverageTests.cpp`) —
  **100% line coverage** of every synth-path source (verified with `g++ --coverage` + `gcov`).
- **Integration:** `python3 tests/run_integration.py` (builds a WAV-emitting C++ harness,
  asserts feature behavior numerically — see [`../tests/`](../tests/)).
- **Both at once:** `cmake -S . -B build && cmake --build build && (cd build && ctest)`.
