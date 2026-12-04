# Arstro DSP — Requirements

The requirement surface for this repo (`arstro.dsp.implement` skill, rule 5). Every
implementation task traces to an ID here. If code and this file disagree about intent, this
file is wrong and must be corrected — never silently implement something the text doesn't say.

Format: `REQ-<module>-<n>` · one-line statement · **Source**.

---

## Existing modules (seeded, high-level — see `docs/design.md` Layers table and each
`src/*/README.md` for the full per-module contract; not re-derived line-by-line here)

- `REQ-base-1` — One config authority (`AudioConfig::instance()`); no processor stores its own
  sample rate/channel count/buffer size. **Source:** `docs/design.md` SOLID rules.
- `REQ-base-2` — Parameters/targets are shared across channels and smoothed once per frame;
  running state (filter memory, phase, delay lines) is per-channel, resized in
  `onChannelCountChanged()`. **Source:** `docs/design.md`, `src/base/SignalProcessor.h`.
- `REQ-base-3` — New behavior is added by subclassing `SignalProcessor` / `SignalGenerator` /
  `Block`; the base contract is closed for modification (OCP). **Source:** `docs/design.md`.
- `REQ-synth-1` — 8-voice fixed polyphony, oldest-voice stealing by sample-count age (not
  wall-clock). **Source:** `src/synth/VoiceManager.h`.
- `REQ-synth-2` — Effects are applied once to the *summed* voice output (one shared chain:
  Compressor → Overdrive → Chorus → Repeater → Reverb), not per-voice. **Source:**
  `src/synth/README.md`, `src/synth/SynthEngine.cpp`.
- `REQ-effects-1` — New effects compose existing primitives where the behavior is fully
  described by wiring them (e.g. Chorus = per-channel `Delay` + internal LFO), rather than
  reimplementing delay/oscillation math. **Source:** `src/effects/Chorus.cpp`,
  `arstro.dsp.implement` rule 1.

---

## Piano physical-modeling voice (this task)

**Source for all `REQ-piano-*` below:** user request "implement me a piano core engine
inherit from SignalGenerator ... implement all 7 anatomy", referencing the 7-stage piano
anatomy: (1) hammer-string excitation, (2) string vibration, (3) bridge/soundboard, (4)
sympathetic resonance, (5) dampers, (6) pedals, (7) secondary mechanical noises.

- `REQ-piano-1` — A `PianoVoice` class inherits `SignalGenerator` (not `SignalProcessor`
  directly), fits the existing property/channel/envelope contract, and is playable via
  `noteOn(velocity)` / `noteOff()` at a given `setFrequency(hz)`.
- `REQ-piano-2` — **Hammer-string excitation** is a nonlinear, hysteretic felt-contact model
  (not a fixed excitation curve/table): contact dissipates energy, and contact force depends on
  impact velocity.
  **Amended 2026-07-27 (M9.3) — the hysteresis is a fading-memory relaxation, not a
  load/unload branch.** The original wording ("loading and unloading follow different force
  laws") described the M0 stand-in: a hard `v ≥ 0`/`v < 0` stiffness switch, whose energy loss
  is a fixed fraction independent of how the note was struck. Real felt is **rate- and
  history-dependent** (Stulov): a single force law `F = K·(uᵖ − ε·h)` where `h` is a
  relaxed (low-passed) memory of past compression `uᵖ` with time constant `τ`
  (`dh/dt = (uᵖ − h)/τ`). Loading outruns the memory (stiff); unloading is opposed by it
  (softer, dissipative); and because the memory fills on the timescale `τ`, the size and shape
  of the hysteresis loop **depend on the strike speed** — which the branch model cannot do. Still
  a normalised signal-level model (not SI-calibrated felt), still dissipative, still
  velocity-dependent. See README §6.
- `REQ-piano-3` — **String vibration** is represented by a bank of inharmonic partials (stiff
  string: partial frequencies deviate from exact harmonics per an inharmonicity coefficient),
  each partial independently damped (frequency-dependent loss), and each note has 2+ detuned
  unison strings so beating emerges from superposition. **Multi-stage (double) decay must
  likewise emerge from the superposition of physically distinct vibrational modes, never from
  a scripted amplitude envelope.**
  **Amended 2026-07-25 (M4).** The original text named *unison detuning* as the mechanism for
  multi-stage decay. Measured, it is not: two strings 0.6 cents apart produce audible beating
  but essentially a single decay slope, because both unison strings couple to the bridge the
  same way. The real mechanism is the string's **two transverse polarisations** — vertical
  (in the hammer's plane, strongly bridge-coupled, fast decay) and horizontal (weakly coupled,
  slow decay) — whose superposition gives the prompt-sound → aftersound envelope. The
  requirement's *intent* (emergent, not hand-authored) is unchanged and still binding: the
  polarisation split adds a second physical degree of freedom with its own decay, not a
  hand-drawn envelope over the output. Unison detuning keeps its (real) role: beating.
  **Amended again 2026-07-26 (M6).** "Each note has 2+ detuned unison strings" is now false for
  the bottom octave *by design*: `README ## 11.5` grades the unison count the way a real
  stringing scale does — 1 (single wound) for A0…A1, 2 for A#1…F2, 3 above. Requiring 2+ strings
  on every note would require the model to be wrong about the bass, where real pianos are
  single-strung. The requirement now reads: **notes are strung 1–3 per note following the
  instrument's stringing scale, and where 2+ strings are present they are detuned so beating
  emerges from superposition.** The single-strung bass is not left without multi-stage decay —
  the two polarisations above supply it, which is exactly the division of mechanisms this
  requirement's previous amendment established.
- `REQ-piano-4` — **Strike position** (where the hammer hits the string) measurably shapes
  timbre: partials near multiples of `1/strikePositionFraction` are suppressed, matching the
  real comb-filter effect of off-center excitation.
- `REQ-piano-5` — **Bridge/soundboard coupling**: all strings feed a shared resonant
  bridge/soundboard stage (not radiated directly); this stage is the last stage before the
  voice's audible output and is itself a small modal resonator bank, not a hand-tuned
  filter with no physical basis.
  **Note 2026-07-27 (M10).** Through M9 the "not radiated directly / last stage" clause was
  only *partly* met — the raw string was output directly and the board added in parallel. M10
  adds a broadband **radiativity** path to the board and a `body` mix routing the string through
  it in series, so the board can be (at `body = 1`) the actual last stage. `body` is a live
  control; its default is the largest value keeping the M1–M9 acceptance criteria intact, with
  the rest left to the ear (README §8.2).
- `REQ-piano-6` — **Sympathetic resonance**: energy present at the shared bridge/soundboard
  measurably re-excites *other* strings whose partials are near that frequency, without a
  hand-authored per-note-pair coupling table (coupling emerges from shared-bus feedback into
  frequency-selective resonators).
- `REQ-piano-7` — **Damper model**: on `noteOff()` (with sustain not held), string damping
  increases over a short, non-instantaneous engagement window (not an instant mute), audibly
  shortening decay versus sustain-held or actively-playing notes.
  **Amended 2026-07-27 (M9.1) — top-octave exception.** A real piano has no dampers on the top
  ~1.5–2 octaves, so this applies only *below* a cutoff `f_nodamp = √(f(88)·f(89)) ≈ 1357 Hz`
  (geometric mean of MIDI 88/89): a note above it has no damper and **always rings**, its
  `noteOff()` engaging neither the damper ramp nor the damper-release noise. This is a
  refinement of the model, not a reversal — the damped majority still behaves exactly as above.
  See README §7.1.
- `REQ-piano-8` — **Pedals**: sustain (holds dampers off for all voices), sostenuto (holds
  dampers off only for voices already sounding at the moment it's engaged), and una corda
  (audibly softer/mellower tone via reduced hammer excitation) are all controllable and each
  produces a measurable change in the rendered signal.
- `REQ-piano-9` — **Secondary mechanical noises**: a hammer-strike transient (broadband
  "thump") and a damper-engagement transient are present in the output, distinct from the
  tonal partials, at low amplitude relative to the note.
- `REQ-piano-10` — A test harness (CLI + WAV render, following the existing
  `apps/kitchen_sink` pattern) lets a human audition the voice's sound without needing the
  full `SynthEngine`/ParamId wiring.
- `REQ-piano-11` — Every equation used by the implementation (hammer contact ODE, partial
  frequency/damping formulas, resonator discretization, damper ramp, pedal effect) is written
  down in `src/physical/README.md` **before** being coded, per `arstro.dsp.implement` rule 2/3.

### Explicit scope boundaries (not omissions — decided and written down so they can't be
silently reintroduced as bugs or silently promised as done)

- `REQ-piano-12` — Polyphony for the piano voice is bounded (matches `REQ-synth-1`'s existing
  8-voice convention in the demo engine); simultaneous full 88-key coupling is out of scope.
  (**AMENDED (REQ-inst-piano-1, 2026-10-15):** 16 voices in the library's `PianoEngine`, stolen
  longest-released first, never-struck voices seated — see REQ-inst-piano-1.)
  **Consequence, found during implementation:** a bounded pool means voices *will* be reused
  for new notes. `StringResonator`/`StringPartialBank` expose `reset()` (zeroes resonator
  history), which `PianoVoice::noteOn()` always calls before retuning — reusing a voice
  without resetting first feeds stale history through newly-set coefficients and produces a
  large spurious transient (measured and fixed during `apps/piano_demo` integration; covered
  by the existing unit tests since `noteOn()` is exercised everywhere). `PianoEngine`'s voice
  allocator also prefers a never-used voice over reusing an active one before falling back to
  age-based stealing, for the same reason.
  **Second consequence, found via `examples/piano` interactive play (user report: "without
  sustain on, the sound is broken... right now all notes just have the same sound"):**
  resetting history isn't sufficient on its own — `reset()` must also recompute each
  partial's *decay coefficients* from the cleared damper value. `PianoEngine::noteOnMidi()`
  calls `setFrequency()` (recomputes coefficients from the *current* damper state) before
  `noteOn()` (where `reset()` runs), so a voice reused from a previously fully-damped note
  briefly carried that note's short-decay/high-input-gain coefficients into the new strike —
  measured up to a ~20–40× amplitude spike, reproducible without sustain (damper engaged)
  and absent with sustain held (damper never engages) or with the shared `PianoBridge`
  disabled (confirms this is single-voice, not a sympathetic-coupling instability). Fixed:
  `reset()` now ends by recomputing effective decay from the just-zeroed damper value; see
  `src/physical/README.md` §7's addendum for the full mechanism. Regression coverage:
  `PianoVoice_reused_voice_after_damper_engaged_stays_bounded` (synthTests.cpp),
  `StringPartialBank_reset_recomputes_decay_coefficients` (coverageTests.cpp),
  `piano_voice_reuse_bounded` (tests/run_integration.py). Separately, sympathetic feedback
  (`REQ-piano-6`) is now also gated by `(1 − damper)` in `PianoVoice` — a real damper mutes
  a string's response to any driving, not only its own decay — see `README.md` §8's addendum;
  this alone did not fix the reported bug but is a genuine physical-correctness improvement
  found during the same investigation.
- `REQ-piano-13` — The physical simulation (hammer + string + bridge state) runs once per
  output frame (computed on channel 0, replicated to other channels) — the voice is a mono
  physical source. Stereo width, if added later, belongs at the bridge/output stage (as
  `Reverb` already does for its own width), not by duplicating hammer/string physics per
  channel.
- `REQ-piano-14` — Room acoustics / radiation directivity / convolution with a measured
  impulse response are out of scope; the bridge/soundboard stage (`REQ-piano-5`) is the final
  physical stage modeled.
- `REQ-piano-15` — ~~Longitudinal string vibration and phantom partials are out of scope (a
  documented sub-detail of `REQ-piano-3`'s "string vibration" stage, not a missing anatomy
  stage in itself).~~
  **Amended 2026-07-26 (M7) — now IN scope, and required.** The original text was written
  before the model had been listened to. The user's report after M0–M6 is that bass notes still
  read as a *bass-guitar-like* plucked string rather than a piano: the low register lacks the
  metallic **growl/clang** that is one of the most recognisable things about a real piano's
  bottom octaves. That character is not a refinement of the transverse series — it is a
  physically distinct family of modes, so no amount of tuning `REQ-piano-3`'s stage can produce
  it, and calling it a "sub-detail" of that stage was the mistake.
  The requirement now reads: **each string carries longitudinal modes at
  `f_long,m ≈ m·(1/2L)·√(E/ρ)`, driven by tension modulation — which depends on the *square* of
  transverse displacement, so the coupling generates energy at `2·f_i` and `f_i ± f_j`. The
  resulting partials must be genuinely *phantom*: measurable at frequencies where the
  transverse series `f_n` predicts no partial at all, growing with strike velocity, and absent
  at near-zero velocity.** As with `REQ-piano-3`'s multi-stage decay, the intent is that this
  emerge from a nonlinear coupling between two physical mode families — never from added
  synthetic partials at hand-picked frequencies. Strong in the bass and negligible in the
  treble, as on a real instrument.
- `REQ-piano-16` — ~~Una corda's real mechanism (hammer shifts to strike fewer of the unison
  strings) is approximated as a reduced hammer excitation gain + reduced contact hardness,
  not literal dynamic unison-count switching mid-performance.~~
  **Amended 2026-07-27 (M9.4) — now the real mechanism, not the gain approximation.** The
  gain-reduction stand-in (`kUnaCordaGain`) is replaced by modelling what the soft pedal
  physically does: the hammer shifts laterally and strikes a **subset** of the note's unison
  strings — a trichord's 3→2, a bichord's 2→1, a single-strung bass note unchanged. The
  **un-struck string is then driven only through the shared bridge** (sympathetically,
  `REQ-piano-6`), not by the hammer — silent entirely if there is no bridge. The audible "softer"
  now emerges from coupling the hammer to fewer strings (its energy is shared over the nominal
  unison count but delivered to a subset, so the directly-driven energy is `S/U` of normal —
  measured 0.66× for a trichord); the softer-felt contact (`kUnaCordaStiffness`) is retained as a
  real effect. `kUnaCordaGain` is **deleted**, as `voicingGain`/`registerGain` were once their
  real physics arrived. Applied at note-on (which subset is struck is fixed for the note), not
  switched mid-sustain. **Documented limitation:** the model reproduces "softer" but not the real
  instrument's *mellowing* — dropping a unison string removes low-frequency chorusing, which
  slightly outweighs the softer felt, so the net timbre is marginally brighter. Faithful mellowing
  would need strong inter-unison bridge coupling (out of scope here). `REQ-piano-8`'s
  "softer/mellower" is satisfied by the softer half. See README §9.
- `REQ-piano-18` — **Tension modulation (attack pitch glide).** A struck string's transverse
  motion raises its average tension, and tension sets pitch, so a note must start slightly
  **sharp** and glide down to its nominal pitch as the vibration decays. **Source:**
  `docs/piano-physics-plan.md` §M8. The rise must (a) be driven by the *square* of the
  transverse amplitude — the same slope-square quantity `REQ-piano-15` couples to the
  longitudinal modes, whose static (DC) part is exactly this tension rise — so the glide grows
  with strike velocity and vanishes at near-zero velocity; (b) shift every partial by the same
  fraction (a uniform re-tune of the series, not a detune of the fundamental alone); and (c) be
  strong in the bass and negligible in the treble, as on a real instrument. Like
  `REQ-piano-3`'s multi-stage decay and `REQ-piano-15`'s phantom partials, the intent is that
  the glide *emerge* from the tension–amplitude physics, never from a scripted pitch envelope.
  Added 2026-07-27 (M8) — no requirement previously covered it (rule 5 requires a written
  requirement before the work; there is no conflict, only a gap).
- `REQ-piano-19` — **Duplex / aliquot scale (treble shimmer).** The short, un-struck string
  segments beyond the bridge (front/rear duplex), tuned on the treble so their pitch coincides
  with an upper partial of the speaking string, must ring **sympathetically** — driven by the
  speaking string through the shared bridge, never struck directly — and add a high, sustained
  shimmer that (a) carries energy at the tuned aliquot frequencies, (b) **sustains past** the
  bridge-damped speaking partial at that frequency (higher `Q`), and (c) is present in the treble
  and negligible in the bass. **Source:** `docs/piano-physics-plan.md` §M9.2. Like the
  longitudinal/tension mechanisms it must *emerge* from a driven resonant segment, not be
  painted on as synthetic partials at hand-picked frequencies. Added 2026-07-27 (M9.2) — no
  requirement previously covered it (a gap, not a conflict).

### Performance

- `REQ-piano-17` — The piano voice must render **faster than real time by a factor of ≥ 4**
  with the full `PianoEngine` voice pool (8 voices) sounding at 48 kHz, measured offline on
  the development machine. **Source:** `docs/piano-physics-plan.md` §M0 — the interactive
  `examples/piano` app drives a live ALSA thread, so anything approaching 1× real time risks
  audible underruns, and the planned physics upgrades (M2 raises the partial count ~5×, M4
  doubles resonators on low partials) multiply the cost. This is a *gate*, not an aspiration:
  a milestone that breaches it is not done until it is optimised or its scope is cut, with
  the decision recorded in `docs/piano-physics-progress.md`. Measured by `tools/piano_bench.cpp`
  (target `piano_bench`); each milestone re-runs it and records the figure in the ledger.

## Parallel & accelerated compute

**Source:** user request (2026-07-26) — "suggest me architecture for using multithreading in DSP
lib and gpu computing that if someone want to adapt to their platform only need to implement the
adapter; for now implement for linux", prompted by the interactive app feeling laggy. Design and
the measurements behind it: [`parallel-architecture.md`](parallel-architecture.md).

- `REQ-compute-1` — **Latency and throughput are separate requirements.** Perceived lag is set by
  the output buffer, not by DSP cost; measured, the engine used 17–20 % of the real-time budget at
  every block size while the app still lagged (a 50 ms ALSA buffer). Parallelism is therefore
  specified as *headroom for growth*, never as the remedy for latency, and no parallel work may be
  justified by a latency argument.
- `REQ-compute-2` — **The porting seam is `base/platform/Platform.h` and stays there.** Adapting
  the library to a new platform must require implementing `platform::Thread` (and `Mutex`) and
  nothing else. No engine, module, or the compute layer itself may contain an OS call. A platform
  with no threads at all must remain fully functional via the serial executor.
- `REQ-compute-3` — **Parallel rendering must not change the audio.** Rendering a given input
  through the serial executor and through any parallel executor must produce **bit-identical**
  output. This requires shards over disjoint state and summation in fixed shard order (float
  addition is not associative, so completion-order summation would make output depend on thread
  timing). Verified by a unit test that runs both executors in one binary and compares exactly.
- `REQ-compute-4` — **Nothing on the audio thread allocates or blocks unboundedly.** The
  executor's dispatch path takes a plain function pointer plus a `void*` context (not
  `std::function`, which heap-allocates when it captures) and performs no allocation.
  **Amended 2026-07-26 during implementation.** The original text also said the dispatch path
  "takes no mutex", extending `docs/design.md`'s "audio thread never locks" rule to fan-out/join.
  That was written before the handshake was built, and it is the wrong rule for this path. An
  all-atomic handshake was implemented first and proved subtly racy: a worker waking late for job
  N would claim against job N+1's cursor with a stale snapshot, and its final failed claim still
  advanced the cursor, skipping a shard of the new job so `run()` waited forever. The requirement
  now reads: **shard claiming — the hot path, executed once per shard — must be lock-free; the
  dispatch/join handshake may take a short mutex, provided it is never held while DSP work runs
  and never held by a thread that can be descheduled mid-computation.** The design rule it
  extends is unchanged in intent — the audio thread must never wait on a lock held by a slow
  or lower-priority thread — and this handshake cannot, because every critical section is a
  handful of integer operations.
- `REQ-compute-5` — **Parallelism is opt-in and bounded by the dependency graph.** The default
  executor is serial. Workers are clamped to `min(shardCount, hardware_concurrency)` because
  Amdahl's law yields nothing beyond the shard count (measured serial fraction `s = 0.133` for the
  piano graph → a 7.5× ceiling however many cores are added). Below a documented block-size floor
  (~64 frames) fan-out overhead exceeds the gain and the executor must run serially.
- `REQ-compute-6` — **GPU/accelerator support is specified as a separate, narrower interface, and
  is not claimed until it is testable.** A GPU cannot execute a C++ function pointer, so it is not
  served by `ParallelExecutor`; it requires a fixed kernel contract (advance M resonators over B
  samples). No accelerator backend ships without a toolchain to compile and test it — this machine
  has an integrated GPU but no OpenCL/CUDA/Vulkan SDK, so §4 of the design doc records the
  analysis, the attack/decay decomposition that would make it viable, and the verdict that this
  workload is latency-bound rather than throughput-bound. An untested backend is worse than none,
  because it looks like a feature.

---

## Solaris instruments & effects — D1: filters and primitives

**Source for every entry below:** the user's request of 2026-10-08 for the Solaris DAW — *"make me
some basic instruments: Drum Machine, Basic Synth with 2 OSC; and some basic filters: Compressor,
EQ, Reverb, …; make sure all the core of those instruments and basic filters is in dsp"*
(Solaris `R-DSP-1`, `R-INST`, `R-FX`, in `apps/solaris/REQUIREMENTS.md` of the umbrella).

- `REQ-eq-1` — A `Biquad` implements the RBJ cookbook's seven shapes (low-pass, high-pass,
  band-pass with 0 dB peak, notch, peaking, low shelf, high shelf) as one TDF-II section with
  per-channel state; frequency, Q and gain are smoothed properties so a sweep does not click; its
  closed-form magnitude response is available for curves and tests. Math: `src/equalizer/README.md`
  (B1)–(B10).
- `REQ-eq-2` — A `ParametricEQ` is seven switchable Biquad bands in series (low cut, low shelf,
  three peaks, high shelf, high cut), **transparent when fresh** (every gain 0 dB, cuts off).
  Composition only — no new math.
- `REQ-svf-1` — A `StateVariableFilter` gives low-, band-, high-pass and notch from one TPT state,
  resonance 0..1 mapped to Q 0.707..32, stable at full resonance; its response equals the
  bilinear-prewarped analog prototype. Math: (S1)–(S6).
- `REQ-svf-2` — The SVF can be swept every sample with a caller-supplied cutoff (`tick`), with no
  property smoothing in the way — the synth's filter envelope and the drum voices need it.
  (**AMENDED (Solaris D-4, 2026-10-15):** "no smoothing" holds for the resonance too — `tick` rings with the
  resonance written LAST, at once. It read the smoothed value, which only the block path advances, so a
  resonance set after the filter was made never arrived: the Basic Synth's Resonance did nothing (two renders
  at 0 and 0.9 were identical). Guarded by `SVF_tick_follows_a_resonance_set_after_it_was_made` and
  `BasicSynth_resonance_is_heard`.)
- `REQ-noise-1` — `Noise` is seeded, deterministic (same seed → same samples everywhere), uniform
  on [−1, 1); no clock, no global state.
- `REQ-decay-1` — `DecayEnvelope`: an optional linear attack from the current level, then an
  exponential fall whose `decay` is the time to −60 dB; finished below −80 dB; can be choked.

## Solaris instruments & effects — D2: instruments

**Source:** the same request (Solaris `R-INST-1/2`).

- `REQ-inst-1` — An `Instrument` interface for a host: `noteOn(note, velocity)`, `noteOff`,
  `allNotesOff`, `reset`, `render` that ADDS into the host's buffers, `activeVoices`. No time stamps:
  the host splits blocks at note events for sample accuracy. Deterministic from a `reset()`.
- `REQ-synth2-1` — `BasicSynth`: two oscillators (waveform, octave, semitone, cents, level, unison
  voices + detune) and noise → one resonant filter (LP/BP/HP/notch) → an amplitude ADSR, in that
  order; 16 voices. A composition of `Oscillator`, `StateVariableFilter`, `ADSREnvelope`, `Noise`.
- `REQ-synth2-2` — Pitch is equal-tempered from A4 = 440 Hz, moved by each oscillator's octave,
  semitones and cents (instrument/README.md (Y1), (Y2)).
- `REQ-synth2-3` — The filter has its own ADSR; the envelope and key tracking move the cutoff in
  octaves (Y3), clamped to 20 Hz…20 kHz.
- `REQ-synth2-4` — Level = volume × velocity scaled by a sensitivity (Y4); the release tail is never
  cut (the oscillators' own envelopes are gates closed only when the amp envelope ends).
  (**AMENDED (Solaris D-8, 2026-10-15):** the velocity is the note's, set at its start; the VOLUME is applied as
  each block renders, ramped linearly across the block from where the last ended — set or automated while a note
  sounds, it moves that note, without a step (it was baked into the note at its start: a riser's swell, one long
  note, was silently ignored). The Sampler's level likewise (REQ-inst-sampler-1). Guarded by **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  `Volume_and_level_move_a_sounding_note` — a stepped volume seen red.)
- `REQ-synth2-5` — Voice allocation: same note retriggers its voice, else an idle voice, else the
  oldest note is stolen (Y5).
- `REQ-inst-expr-1` — **The wheels** (source: Solaris R-MIDI-3, 2026-10-16): `Instrument` / `Device` take
  `pitchBend(−1…+1)` and `modWheel(0…1)`, between blocks; each instrument its own range and meaning — the Basic
  Synth bends ± `voice.bend` semitones (default 2) and the wheel is its vibrato; the Sampler bends its rate ± `bend`;
  a kit and the piano ignore both. Guarded by `Synth_pitch_bend_moves_every_note_by_its_range`,
  `Synth_mod_wheel_is_vibrato`, `Sampler_bends_its_rate`, `Expression_reaches_the_instruments_through_the_registry`,
  `glide_and_bend`.
- `REQ-synth2-7` — **Bend and vibrato in the Basic Synth** (Solaris R-MIDI-3): (Y9) on an absolute control grid
  (Y7), so a render is the same however a host chops time (`Synth_expression_is_the_same_however_time_is_chopped`);
  no allocation (`Expression_does_not_allocate`). Parameters appended (`voice.bend`, `vibrato.depth`, `.rate`).
- `REQ-synth2-8` — **Mono / legato and glide** (Solaris R-INST-6): `voice.mode` poly · mono · legato, `voice.glide`
  ms — one voice, the keys held as a stack, a constant-time slide linear in semitones; legato does not strike again
  while a key is held (Y8), (Y10). Guarded by `Synth_legato_glides_without_a_new_attack` (the midpoint to a control
  step; no new attack in legato, a new one in mono; back to the key held) and `glide_and_bend` (an independent
  zero-crossing measure: 220.0 → 309.8 (Eb4 311.1) → 440.0 Hz; bent 493.9).
- `REQ-synth2-6` — **Stereo unison** (source: Solaris R-INST-1 amended, user request 2026-10-15: *"make an edm
  song, edm require more advance sound"*). Each oscillator has a WIDTH in cents (`osc1/2.width`, 0…50, default
  0): the `Oscillator`'s per-channel detune offset, the channels detuned apart by it, so a unison spreads across
  the stereo field. Unison voices start at spread phases — voice v at frac(v/φ), the same on every channel —
  not all at zero (aligned detuned saws spike at the attack: 7.8× the sustained level, measured; spread 0.9×).
  No width is mono-identical; one voice starts at 0 as before. Guarded by
  `BasicSynth_unison_is_wide_and_does_not_flam` (the aligned start seen red).
- `REQ-drum-6` — **Crash 49 and ride 51** (source: Solaris R-INST-2 amended, user request 2026-10-15, the EDM **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  song: the kit had no cymbal for a drop). Each with tune, decay, tone, level and pan; (K12) the crash, the hats'
  six squares and more noise through a 3.5 kHz band and a 5 kHz sheen, a burst over a long wash (1800 ms); (K13)
  the ride, a two-square bell in a 3 kHz band (decay/3) over a metal-and-noise wash above 8 kHz (1200 ms). Last in
  the pad order, so every older pad keeps its index and its keys. Guarded by
  `DrumMachine_crash_and_ride_ring_as_cymbals` (level, T60 within 15 %, the crash bright, the ride's bell) and the
  every-pad test.
- `REQ-drum-1` — `DrumMachine`: ten pads on the GM drum notes (kick 36, rim 37, snare 38, clap 39, **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  low tom 41, closed hat 42, mid tom 45, open hat 46, high tom 48, cowbell 56), each synthesized
  from `Phasor`, `Noise`, `StateVariableFilter`, `DecayEnvelope` — no sample files. A `Phasor`
  primitive is added because a per-sample pitch sweep through `Oscillator` costs ten `pow`s a sample.
- `REQ-drum-2` — The kick and toms sweep their pitch down exponentially to a fundamental set by **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  `tune` (kick: 48·2^(tune/12) Hz) (K1), (K2).
- `REQ-drum-3` — Each pad has tune (semitones), decay (T60, ms), tone (0..1, per-pad meaning), level **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  (dB), pan (balance law, unity at centre).
- `REQ-drum-4` — The closed hat chokes the open hat (−60 dB in 8 ms) (K6). **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
- `REQ-drum-5` — Deterministic: every pad's noise is seeded from its index and `reset()` reseeds, **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  so a pattern from a reset renders the same bytes.

## Solaris instruments & effects — D3: the device registry

**Source:** the same request (Solaris `R-DSP-2`, `R-FX-1…5`).

- `REQ-device-1` — Every instrument and effect has ONE description, a `DeviceType` in the
  `DeviceRegistry`: name, label, kind, summary, and per parameter its name, label, unit, range,
  default, choices and integer/log hints. Instruments' defaults are read from the instruments.
- `REQ-device-2` — A `Device` is the uniform face: `process` (effect in place, instrument adds),
  notes, `reset`, `activeVoices`, parameters by index or name in engineering units. Every write is
  clamped/rounded per its spec, a non-finite value becomes the default, an unknown index or name
  changes nothing.
- `REQ-device-3` — The registry holds: `synth`, `drums`, `compressor`, `eq`, `reverb`, `delay`,
  `chorus`, `drive`, `filter`. The effects wrap the existing modules unchanged.
- `REQ-device-4` — Robust at every corner: every parameter of every type at its minimum and at its
  maximum renders finite samples.
- `REQ-device-5` — **No allocation on the audio path.** Once a device has processed one block (a
  host warms it), `process`, `noteOn` and `noteOff` allocate nothing — a host's audio thread must
  not (Solaris R-PLAY-2). `BasicSynth` sizes its per-channel noise generators and a 4096-frame
  scratch block in its constructor. Guarded by a counting `operator new` in the unit-test binary
  (`BasicSynth_render_does_not_allocate…`, `Device_process_does_not_allocate_once_warm`).
- `REQ-device-6` — **A kit names its keys.** `DeviceType::noteNames` lists, ascending, the notes of an **AMENDED (REQ-device-14, 2026-12-03): no type offered names its keys now (Drum Factory plays one sound by pitch); the field stays for a kit to come.**
  instrument whose keys mean something and what each is — the Drum Machine's ten pads ("Kick" 36 …
  "Cowbell" 56), taken from its own pad table, so a host's piano roll can label them; empty for a
  melodic instrument and for effects. Guarded by `DeviceRegistry_names_the_drum_kits_keys`.
- `REQ-device-7` — **A parameter's normalised and text faces are the library's, once** (source: Solaris
  R-VST-3/4, 2026-10-09). `normalizedFromValue` / `valueFromNormalized` map a spec's value to 0…1 and
  back — linear; logarithmic for a `logScale` spec with min > 0; DISCRETE for an integer or a choice by
  VST3's convention (steps = max − min or choices − 1; k / steps; back min(steps, ⌊n·(steps+1)⌋)) —
  and `paramToText` / `paramFromText` give its text (a choice's name, else the suite's canonical
  number: shortest round trip, at least one decimal). A VST3 plugin, Solaris's service and its `.slp`
  all use these, so they agree to the last digit. Guarded by `ParamSpec_normalised_and_text_faces_round_trip`
  (every registry parameter: discrete steps exact both ways and owning equal slices, continuous round
  trip < 1e-12, a log taper's middle at the geometric mean, the default's text exact, nonsense refused).

- `REQ-device-8` — **A device reports its latency** (source: Solaris R-MIX-17, the audit of
  2026-10-09: the master limiter's lookahead put a whole render 96 samples late). `Device::latency()` is
  the number of samples its output lags its input at its CURRENT parameters — the `limiter`'s lookahead
  L (`Limiter::latency()`, 96 at its 2 ms default and 48 kHz), the `saturator`'s oversampling (15, REQ-fx-saturator-1), **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  the `convolution`'s partition (256, REQ-fx-convolution-1), the `pitch` shifter's taps' mean delay (1 + half its **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  window, REQ-fx-pitch-1), 0 for every other type — so a host can **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  delay every other path by it (plugin delay compensation). A write that moves it (`lookahead`) is seen
  by the next read. Guarded by `Device_reports_its_latency_and_lags_by_exactly_it` (every type's default,
  the limiter at 0 / 1 / 5 / 10 ms, and a click through the Device face arriving exactly `latency()`
  samples late).
- `REQ-device-9` — **A kit's keys are joined to their parameters** (source: Solaris R-VST-7, the Drum **AMENDED (REQ-device-14, 2026-12-03): as REQ-device-6: no kit is offered now.**
  Machine editor's pads, 2026-10-09; and Solaris D-3: a pad was `closed-hat` to a note and `chat` to an
  address). `DeviceType::notePrefixes` lists, for the same keys as `noteNames` and in the same order, the
  prefix of the parameters that shape each (42 → `chat`: `chat.tune` … `chat.pan`), from the kit's own
  pad table (`DrumMachine::padName`); empty for a melodic instrument. A name is for a person, a prefix for
  an address — this joins them. Guarded by `DeviceRegistry_joins_a_kits_keys_to_their_parameters`.

- `REQ-device-10` — **An instrument's parameter groups are titled** (source: Solaris R-UI-12, user request
  2026-10-15: an analog face with sections). A group is the prefix before a parameter's dot, "" the
  parameters with none; `DeviceType::groupLabels` titles each (Basic Synth: Oscillator 1, Oscillator 2,
  Filter, Filter Envelope, Amplifier, Mix & Output; Drum Machine: each pad's name — the same join as
  REQ-device-9 — and Output; Sampler: Sampler). Every group of every instrument is titled. Guarded by
  `DeviceRegistry_titles_every_instruments_parameter_groups`.

## Solaris instruments & effects — D4: VST3 (Solaris R-VST, 2026-10-09)

- `REQ-vst-1` — **The SDK is outside the repo.** Steinberg's `vst3sdk` v3.8.1_build_84 (MIT licence,
  read at install) at `VST3_SDK_ROOT` (default `~/sdk/vst3sdk`); with none, `apps/vst3` says so and
  builds nothing, and `arstro_dsp` never depends on it. Its sources are compiled with this build's
  CMake (the SDK's own needs 3.25), from the SDK's own source lists.
- `REQ-vst-2` — **Basic Synth and Drum Machine are VST3 instruments wrapping the library's own
  classes** (`apps/vst3`: one generic processor + controller, built per registry type; bundles
  `ArstroBasicSynth.vst3`, `ArstroDrumMachine.vst3`; class ids frozen in `factory.cpp`).
- `REQ-vst-3` — **Their parameters are the registry's**: id = index in the type, title / unit / steps /
  default from the spec, mapped by REQ-device-7; a block is split at every note and parameter point at
  its sample offset; a note-on at velocity 0 is a note-off.
- `REQ-vst-4` — **State is text**: `arstro-device 1`, `type=<t>`, `<name>=<paramToText>` per parameter;
  another type's state is refused, an unknown name skipped.
- `REQ-vst-5` — **Verified**: the SDK's validator passes both (47/47 each, `vst3_validate_synth|drums`);
  `vst3_equivalence` hosts each bundle offline and equals the device rendered Solaris's way (warm-up
  included) sample for sample — every synth parameter moved, notes mid-block, the cutoff automated
  mid-block, 100-sample blocks — not silence, and its state reads back as the registry's text.
- `REQ-vst-6` — **An editor seam** (source: Solaris R-VST-7, user request 2026-10-09: *"make the UI follow
  Arstro theme"*). The plugins' own editor is drawn by Artboard in the Arstro look, which this repo does
  not carry, so it is the umbrella's (`apps/solaris/plugins`) and is compiled INTO the plugins there,
  with `ARSTRO_VST3_EDITOR`: the controller's `createView("editor")` returns `createEditor(*this)`
  (`apps/vst3/Editor.h`). Built from this repo alone there is no editor — `createView` returns nothing
  and a host draws its generic view — so this repo still needs no window system. The editor reaches
  the plugin only through `Controller`: `type()`, `plainValue(i)`, and `editBegin` / `editPerform` /
  `editEnd` in engineering units, `editPerform` normalising by REQ-device-7 before telling the host.
  `vst3_editorhost` (the SDK's editor host, X11) is built beside the validator to open an editor in a real
  host window. Verified there: the validator passes both plugins with the editor linked in, and the
  umbrella's `solaris_plugin_editor` drives the editor over this controller (a drag → beginEdit once,
  performEdit = `normalizedFromValue` of the value chosen, endEdit at release).
- `REQ-vst-7` — **The editor plays notes through the processor** (source: Solaris R-VST-7, the Drum
  Machine's pads). `Controller::playNote(pitch, velocity)` sends the message `arstro.note` (ints `pitch`,
  `velocity`; 0 = its note-off) through the host's connection; `Processor::notify` queues it — a
  single-producer, single-consumer ring of 64, no lock, a full ring drops it, a pitch outside 0–127 is
  refused — and `process` plays it at the next block's start, in the order played. Without a host to carry
  the message nothing is heard and nothing breaks. Guarded by `vst3_equivalence` (the hosted Drum Machine:
  silence without the message, the kick with it; a pitch of 300 refused) and the umbrella's
  `solaris_plugin_editor` (a pad clicked in the editor, the processor and the controller connected by the
  SDK's host classes: heard at the next block).
- `REQ-fx-sidechain-1` — **The Compressor can listen to a key** (source: Solaris R-MIX-15 / R-EDM-3,
  2026-10-09). With `sidechain` on (a registry parameter, APPENDED so existing ids hold) its detector
  follows a key handed in before each block (`Device::setKey`; `DeviceType::takesKey`), the gain still
  on its input; no key = silence = no reduction. (C1)–(C4) in `src/effects/README.md`. Guarded by
  `Compressor_sidechain_ducks_on_the_key_not_the_input` (22.5 dB exactly as (C3) says) and
  `sidechain_pump` (a kick dips a bass 20.6 dB; 0.09 dB with no key).
- `REQ-fx-limiter-1` — **A brickwall limiter** (source: Solaris R-EDM-4): gain, ceiling, release, **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  lookahead (0…10 ms, its latency); channels linked; the output never above the ceiling BY
  CONSTRUCTION ((L1)–(L5)); a glide of at most 1/(L+1) a frame; transparent under the ceiling. Registry
  type `limiter`. Guarded by `Limiter_never_exceeds_its_ceiling_and_glides` and `limiter_ceiling`.
- `REQ-out-dither-1` — **TPDF dither** (source: Solaris R-EXPORT-1, 2026-10-16): `Dither` quantises float to a
  bit depth (2…24) with triangular dither of ±1 step — the error's mean 0 and power Δ²/4 whatever the signal; an exact
  zero passes (digital silence stays silence, (D0)); seeded;
  composed from `Noise`. (D1)–(D3), output/README. Guarded by the five `Dither_*` tests and `dither_triangular`.
- `REQ-fx-limiter-2` — **True-peak mode** (source: Solaris R-EDM-4a, 2026-10-16): `truePeak` off|on (off by **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  default: a song's sound does not change). On, the ceiling holds BETWEEN samples: detected through the meter's
  interpolator at 8× (every ⅛ sample — both grids a 4× BS.1770 meter may use), each frame's gain also meeting
  its ±8 neighbours' needs; latency L + 16. Measured: the TruePeakMeter never more than 10⁻⁵ dB over, an
  independent 8× interpolator −1.001 dBTP for a −1 ceiling. (L6). Guarded by
  `Limiter_true_peak_mode_holds_the_ceiling_between_samples` and `limiter_true_peak`.
- `REQ-inst-piano-1` — **The piano, a library instrument** (source: Solaris R-INST-5, user request 2026-10-15:
  *"if the instrument is not enough, make that instrument"* — a song for the piano). `PianoEngine` — the
  `PianoVoice` pool sharing one `PianoBridge` (REQ-piano-8/12) — moves from `apps/piano_demo` into
  `src/physical`, so the demo, the bench and a host share ONE engine; `Piano` (`src/instrument`) is it as an
  `Instrument` (REQ-inst-1), and registry type `piano` gives a host its voicing bank (hammer, strings, body —
  the engine's `Tune` rows, same ranges and defaults), the sustain and soft pedals and a volume. **AMENDS
  REQ-piano-12:** the pool is 16 voices (silent ones cost nothing, README ## 13, so the bench's 8-sounding
  budget, REQ-piano-17, is unchanged), and a voice is stolen in this order — never used, finished, the
  longest-RELEASED, and only then the oldest held — so a held note is never taken while a released one
  still rings (an arpeggio over a held bass keeps its bass). `reset()` silences every voice without
  allocating; velocity is `v / 127`. Guarded by `Piano_*` unit tests and the registry's every-entry tests.
- `REQ-vst-8` — **The host's tempo and position reach the device** (source: REQ-pulsar-4 — an LFO or a pump locked
  to the beat must follow the HOST's song, not a count of its own). Each block, when the host's `ProcessContext`
  says a tempo: playing with a musical position, the beat is the host's (`projectTimeMusic` at the block's start);
  stopped, it runs on from the samples the plugin has rendered at the host's tempo, so a held chord still pumps. A
  host that says no tempo is told nothing (the device counts as before; `vst3_equivalence` unchanged).
  **AMENDS the "no warm-up" note of REQ-vst-5 (Pulsar's rack, 2026-12-02):** on activation the plugin applies the
  state it was given, renders one block of silence and resets — Solaris's warm-up — because an EFFECT inside an
  instrument starts a ramp on a parameter write; without it Pulsar differed from the device in 95 926 of 96 000
  samples (seen), with it in none. A plain instrument has no ramp and is unchanged by it.
- `REQ-vst-9` — **Only Pulsar is a plugin** (source: user request, 2026-12-02: *"now remove all other plugin beside
  pulsar — we will now start to make every plugin from scratch"*). `ArstroBasicSynth.vst3` and `ArstroDrumMachine.vst3`
  are no longer built, tested or installed. **AMENDS REQ-vst-2 and -5** (which name those two). Their factory kinds
  (1, 2) and class ids are RETIRED — listed in `factory.cpp`, never reused: a host's project may still name them, and
  an id that came back as something else would load the wrong instrument. The registry types `synth` and `drums`
  are untouched (Solaris plays them); only their plugin wrappers are gone. The wrapper stays generic — the next
  plugin is a factory kind and a bundle name.
- `REQ-vst-10` — **A plugin reports its latency**: `getLatencySamples` is the device's `latency()` (Pulsar: 15), so a
  host compensates it as Solaris compensates the native device. Found by moving Solaris's hosting test to Pulsar:
  without it the hosted plugin is 15 samples behind the native instrument; with it they are equal to the bit.

- `REQ-inst-sampler-1` — **A sampler** (source: Solaris R-EDM-8, 2026-10-09): registry instrument
  `sampler` playing a host-decoded recording (`DeviceType::takesSample`, `Device::setSample` — the library
  never opens a file); chromatic (pitched by the key from its root, and by the file's rate against
  ours) or one-shot (as recorded, to its end); a span, reverse, an ADSR, level, velocity sensitivity;
  16 voices. (S1)–(S5) in `src/instrument/README.md`. Guarded by
  `Sampler_plays_its_sound_pitched_spanned_and_reversed` and `sampler_pitch`.
- `REQ-inst-sampler-2` — **A sampler's slices** (source: Solaris R-EDIT-1 "a Sampler kit", 2026-10-16): mode **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  `slices` cuts the span into `slices` equal parts (1..64, appended to the registry); the key root + k plays part k
  as recorded, to its end, a note-off ignored; a key outside them is silent. (S7). Guarded by
  `Sampler_slices_play_by_the_key` and `sampler_slices`.
- `REQ-onset-1` — **Onsets** (source: Solaris R-EDIT-1 `clip slice --transients`, 2026-10-16): `detectOnsets` finds
  where sounds begin in a whole recording — energy flux over a local median, a floor and a minimum gap, refined to
  the sample. (O1)–(O5) in `src/meter/README.md`. Guarded by `Onsets_are_found_where_sounds_begin` and
  `onsets_find_the_drums`.

- `REQ-tempo-1` — **A sound's tempo** (source: Solaris R-WARP-1 "its own BPM detected on import", 2026-10-16):
  `estimateTempo(mono, frames, rate, {minBpm, maxBpm, snap})` — a log-compressed, smoothed energy flux, its
  autocorrelation weighted toward 120 bpm, the peak between frames by a parabola; a loop within 0.5 % of a whole
  number of beats takes the tempo that makes it so; 0 when nothing rises. (B1)–(B5) in `src/meter/README.md`. Guarded
  by `Tempo_is_found` (133 → 132.95, 90 not 45 or 180, a 4-bar loop at 97 to its sample, a tone none) and
  `tempo_of_a_drum_groove` (the Drum Machine at 124 and 87 bpm, within 0.5).
- `REQ-fft-1` — **An FFT** (source: Solaris R-WARP-1, the time-stretcher's need, 2026-10-16): `FFT` — the DFT of 2^m
  points in place, forward and inverse, radix 2, twiddles computed once each; a size not a power of two is refused.
  (F1)–(F3) in `src/spectral/README.md`. Guarded by `FFT_is_the_DFT` (64 points against the sum to 1e-9, back to 1e-12).
- `REQ-stretch-1` — **A sound stretched, its pitch kept** (source: Solaris R-WARP-1, user request "implement all",
  2026-10-16): `timeStretch(channels, rate, {ratio})` — a phase vocoder (periodic Hann, overlap 4 or 8, the peak
  frequencies from the phases' travel over the actual hop, identity phase locking) making round(ratio·L) frames,
  ratio 0.25 … 4; at ratio 1 the sound itself. Deterministic. (P1)–(P5), (P7). Guarded by
  `Stretch_at_one_gives_the_sound_back` (to 1e-5), `Stretch_keeps_the_pitch` (440 Hz at ×1.5 and ×0.6 to 0.2 %, its level
  to 0.5 dB), `Stretch_is_the_same_twice`, `stretch_keeps_the_pitch`.
- `REQ-stretch-2` — **Its pitch moved, its length kept** (same source): `{semitones}` −24 … +24 — stretched 2^(s/12)
  further and read back that much faster through REQ-resample-1 (P8). Guarded by `Pitch_moves_and_the_length_stays`
  (+7 and −12 semitones to 0.2 %, the same length, the level to 0.5 dB), `pitch_moves_the_length_stays`.
- `REQ-stretch-3` — **Attacks kept** (same source — "with transient handling"): around each onset (REQ-onset-1, its
  sensitivity `transients`) the time map runs at slope 1 for up to half a window either side — the attack copied to
  ratio·onset, phases reset, no frame before it holding it. (P6). Guarded by `Transients_stay_where_they_begin` (bursts at
  twice their time within 1 ms, nothing of them in the 10 ms before: below −60 dB; a plain vocoder above −30 dB).
- `REQ-stretch-4` — **A time map** (source: Solaris R-TEMPO-1 — a warped clip under a tempo that changes, 2026-10-16):
  `StretchParams::map`, (output, input) frame anchors in place of a ratio; the attacks' zones placed where the map hears
  them, the stretch between them following the map's shape. (P9). Guarded by `Stretch_follows_a_time_map` (half a
  second as it was then the rest twice as long: 440 Hz in both; a swell heard at its mapped level, 0.25 and 0.875; bursts
  at 0.25 s and 1.0 s within 1 ms).
- `REQ-resample-1` — **A band-limited resampler** (same source): `resample(in, step, frames)` — a Kaiser-windowed sinc
  (16 zero crossings, β 8.6), its cutoff 1/step when reading faster. (R1)–(R3). Guarded by `Resample_is_band_limited`
  (a sine at half speed to 1e-4 in frequency and 0.05 dB; 5 kHz at double speed to 0.1 dB; 15 kHz, which would fold,
  below −60 dB).
- `REQ-wavetable-1` — **A wavetable read with nothing above Nyquist** (source: Solaris R-INST-7, the user's "implement
  all", 2026-10-16): `generator/Wavetable` — frames of 2048-point cycles, each band-limited by the FFT at nine levels
  of halving bandwidth (256 … 1 harmonics, 16 points a harmonic at least), read between two levels that both lie
  below Nyquist (never an alias), between points by Catmull-Rom and between frames linearly; one more waveform of
  `Oscillator` (`Table`), its position ramped a straight line per sample. (W1)–(W4), (W7). Guarded by
  `Wavetable_levels_keep_their_harmonics` (each level exactly its harmonics, one gain on all), `…_reads_with_nothing_
  above_nyquist` (a square, 32 harmonics, a hard-synced saw from 55 Hz to 14 kHz: under −76 dB off the harmonics;
  the fundamental the same at every pitch), `…_position_mixes_two_frames`, `…_position_ramps_a_straight_line`.
- `REQ-wavetable-2` — **Built-in tables, and tables from a sound** (same source): Basic, Pulse, Harmonics, Formant,
  Sync, Fold (32 frames each, from formulas, made once and shared); a mono sound cut into 2048-point cycles (at most
  256). (W5)–(W6). Guarded by `Wavetable_from_a_sound`.
- `REQ-wavetable-3` — **A wavetable synth** (same source): BasicSynth's oscillators may play a table (`Osc::table`,
  `position`, `posEnv` — appended, the Basic Synth plugin's ids unchanged), the position moved by the filter
  envelope on the 32-sample grid, a new note's from where its envelope starts; the registry's "wavetable" (two table
  oscillators, the built-ins or a sound given, `takesSample`). Guarded by `BasicSynth_plays_a_table_moved_by_its_
  envelope` (sine → square over a second: the third harmonic 0.008 → 0.333), `BasicSynth_plays_the_table_of_a_sound`;
  the registry's tests (every range, no allocation after warm-up); integration `wavetable_plays_its_note`.
- `REQ-fm-1` — **Four operators by phase modulation** (source: Solaris R-INST-8, "implement all", 2026-10-16): **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  `FMSynth` — each operator a sine at its ratio of the note (and fine cents), its phase moved by the operators above it
  (index 8 rad at level 1), its own ADSR and level, velocity-sensed; every operator from phase 0 at a note (key sync);
  pitch on the 32-sample grid (a render the same however chopped). (M1), (M2), (M5), (M6). Guarded by
  `FM_sidebands_are_bessel` (a carrier under one modulator of index 1: the sidebands J_n(1)/J_0(1) to 0.0003, nothing
  else above −140 dB), `FM_envelopes_and_velocity_shape_each_operator`, `FM_renders_the_same_however_chopped`,
  `FM_does_not_allocate`.
- `REQ-fm-2` — **Eight algorithms and feedback** (same source): the TX81Z's eight (serial, branched, stacked, parallel), **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  the carriers summed and shared (an algorithm does not change the loudness); operator 4 fed back on itself through
  the mean of its last two outputs (it does not chatter). (M2)–(M4). Guarded by `FM_algorithms_route_as_drawn`,
  `FM_feedback_brightens_operator_four` (no feedback: a sine; full: still a tone, 230 dB between its harmonics).
- `REQ-fm-3` — **The registry's "fm"** (same source): the algorithm, the feedback, each operator's ratio, fine, level, **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  envelope and velocity sense, the volume, bend and vibrato. Guarded by the registry's tests (every range, no
  allocation after warm-up); integration `fm_plays_bessel_sidebands` (1:1 at index 1: its harmonics the Bessel sums,
  to 0.01 %).
- `REQ-multisample-1` — **A recorded instrument of many sounds** (source: Solaris R-INST-9, "implement all", **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  2026-10-16): `MultiSampler` — every region a note and its velocity fall in plays (velocity layers), in turn
  (seq_length / seq_position) or by chance (lorand / hirand, drawn from a counter), each its own sound, root,
  transpose, tune, volume, balance pan, offset and end, loop (continuous, while held, none, one-shot) and ADSR;
  a group chokes the regions off by it; level by velocity squared (SFZ's amp_veltrack); 32 voices, the oldest stolen.
  (Z2)–(Z6). Guarded by `MultiSampler_velocity_layers_choose_their_sound` (each layer its sound; velocity 40 at
  0.5·(40/127)² exactly), `…_pitch_follows_the_key` (678.57 Hz to 0.15 Hz, a sound at 24 kHz played at 48),
  `…_round_robin_and_chance` (alternating; 517 of 1000; the same after a reset), `…_loops_one_shots_and_chokes`.
- `REQ-multisample-2` — **SFZ read** (same source): `parseSfz` — <control> (default_path), <global>, <group>, **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  <region>; a region's opcode its own, else its group's, else the global's; keys as numbers or names (c4 = 60, sharps,
  flats); comments; a value up to the next opcode (a path with spaces); what it does not read kept as a problem, said,
  not fatal; `sfzSounds` — the sounds named, each once. (Z1). Guarded by `Sfz_reads_regions_and_inherits`.
- `REQ-multisample-3` — **The registry's "multisample"** (same source): a definition and its named sounds through **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  `Device::setDefinition` / `setNamedSample` (`takesDefinition`; the library never opens a file); volume, velocity
  sense, bend range. Guarded by `MultiSampler_through_the_registry` (the names it asks for, its problems, no
  allocation once given); integration `multisample_chooses_by_velocity`.
- `REQ-granular-1` — **A sound as a cloud of grains** (source: Solaris R-INST-10, "implement all", 2026-10-16): **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  `GranularSampler` — a voice starts a grain every fs/density samples from its note (the same however chopped), each
  read from the position (scanned over time, sprayed) at the note's pitch against its root (sprayed in cents, the
  sound's rate counted), Hann-windowed, panned by spread; the cloud divided by its overlap's mean; an ADSR; spray drawn
  from a counter. (G1)–(G5). Guarded by `Granular_starts_grains_on_its_schedule` (25 in a second; blocks of 1, 128,
  777 identical), `…_pitch_and_place`, `…_cloud_is_near_its_level_and_never_clicks` (a steady sound's mean 0.500 at
  2.4 and 12 overlapping; the first sample 0), `…_spray_is_the_same_every_render`, `…_counts_its_sounds_rate`,
  `…_does_not_allocate`.
- `REQ-granular-2` — **The registry's "granular"** (same source): size, density, position, scan, spray, pitch, pitch **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  spray, spread, root, its ADSR, volume, velocity; `takesSample`. Guarded by the registry's tests; integration
  `granular_plays_its_pitch`.
- `REQ-808-1` — **A tuned bass drum** (source: Solaris R-INST-11, "implement all", 2026-10-16): `Bass808` — one voice, **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  its pitch the note, a punch above it falling to 1 % over its time, a linear glide between held notes (legato: no
  new attack; back to the key under on release), a damped decay (DecayEnvelope, a T60) choked over a release on let go,
  a click (seeded noise, 1.5 ms), a normalised tanh drive (0: linear), a low-pass tone; each hit from phase 0; the voice
  ends at its exact sample. A composition (Phasor, DecayEnvelope, Noise, Biquad::design). (B1)–(B6). Guarded by
  `Bass808_is_tuned_and_punched` (45 → 33.12 at 40 ms; 55 Hz), `…_glides_between_held_notes` (36.50 halfway),
  `…_decays_and_drives` (−60.0 dB at 900 ms; undriven a sine, driven its 3rd 0.33; its peak 1.0 either way),
  `…_clicks_the_same_and_renders_the_same_however_chopped` (blocks of 1, 128, 777; a re-hit identical),
  `…_does_not_allocate`.
- `REQ-808-2` — **The registry's "808"** (same source): punch, punch time, glide, attack, decay, release, click, **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  drive, tone, volume, velocity, bend range. Guarded by the registry's tests; integration `808_is_tuned`.
- `REQ-guitar-1` — **A plucked string** (source: Solaris R-INST-12, user request 2026-10-21: *"make me another future bass **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  banger … apply style from san holo, illenium"* — the style's clean guitar): `Guitar` — the piano's modal string
  (`StringPartialBank`) released from rest at a pluck position by a new initial condition, `StringPartialBank::pluck`
  (physical/README.md §14, (P1)–(P3): each partial from its peak at |sin(nπβ)|/n, the pick's release a one-pole
  roll-off), its ring by its pitch (T60_1 = sustain·(f_E2/f0)^0.5, empirical), a palm mute and a fret release on the
  damper, a three-mode body, eight strings, a bend at once. src/instrument/README.md (GT1)–(GT8). Guarded by
  `Guitar_pluck_sets_each_partial_as_a_released_string` (0.8090 and 0.5393 as the formula; the 5th 5·10⁻⁸ at β = 1/5),
  `…_pick_rounds_the_highs_as_a_one_pole` (−6.73 dB, as (P2)), `…_pluck_starts_at_rest_from_its_peak`,
  `…_is_tuned_and_plucked` (110 Hz; brighter by 1.147 as (GT3) says), `…_sustains_as_set_and_the_highs_die_first`,
  `…_mutes_and_releases`, `…_bends_and_renders_the_same_however_chopped` (blocks of 1, 128, 777),
  `…_ends_its_voices_and_steals_the_oldest`, `…_body_rings_its_modes`, `…_does_not_allocate`.
- `REQ-guitar-2` — **The registry's "guitar"** (same source): pluck position, pick, sustain, brightness, stiffness, body, **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  palm mute, release, volume, velocity, bend range. Guarded by the registry's tests; integration `guitar_plucked` (110 Hz;
  the 5th missing at a fifth of the string; the 2nd over the 1st 0.804 against 0.809; it rings down; a palm mute 20 dB
  under).
- `REQ-delay-1` — **A fractional delay interpolates** (source: Solaris D-18, found building the flanger, 2026-10-17):
  `Delay::read(D)` before a write, D = i + f, is (1 − f)·b[i] + f·b[i + 1] — between the samples D + 1 and D + 2 back,
  its gain |(1 − f) + f·e^(−jω)| never above 1; a whole D reads the sample it always did. src/simpleProcessor/README.md
  (DL1)–(DL3). **AMENDS** what the code did (extrapolation past the newer sample, |H| up to 1 + 2f): the `chorus` and
  the `delay` lose the treble it added. Guarded by `Delay_reads_between_samples`.
- `REQ-fx-multiband-1` — **A multiband compressor** (source: Solaris R-FX-6, "implement all", 2026-10-16):
  `MultibandCompressor` — three bands split by Linkwitz-Riley 4th-order crossovers (Biquad::design's Butterworth
  pairs), the low band through the upper crossover's all-pass so the three sum flat; each band its own library
  Compressor (threshold, ratio, gain), attack and release shared; an output gain; the registry's "multiband". The
  registry runs any effect's whole-frame `process`, `reset`, key and latency where it has them (found by member). (MB1)–
  (MB4). Guarded by `Multiband_at_ratio_one_is_flat` (40 Hz … 15 kHz within 0.0000 dB; the output gain),
  `Multiband_compresses_only_its_band` (60 Hz cut exactly as the Compressor alone, 17.30 dB; 5 kHz untouched),
  `Multiband_does_not_allocate`, and the integration check `multiband_bands` (flat to 0.000 dB at 1:1; the low band
  at 4:1 where (C1)–(C4) computed in Python put it, −12.51 dB, to 0.01).
- `REQ-fx-gate-1` — **A gate and a downward expander** (source: Solaris R-FX-7, "implement all", 2026-10-17): `Gate` **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  — below its threshold the signal is turned down by (L − T)·(R − 1) dB, never by more than its range (ratio 100: a
  gate; 2: a 2:1 expander); its level linked across channels (C2's detector, 1 ms / 50 ms) or a key's (keyed, it opens
  on another track); it HOLDS open `hold` ms after the level last stood at the threshold, then closes at its release;
  its gain smoothed in dB (attack opening, release closing); the registry's "gate" (`takesKey`). (GT1)–(GT5). Guarded
  by `Gate_passes_the_loud_and_shuts_the_quiet` (0.000 dB above; −79.9 dB below at 80 dB of range; 2:1 10 dB under
  → −10.000 dB; open within 0.6 dB 5 ms into a tone; a right-only tone carries the left), `Gate_holds_open_before_it_closes`,
  `Gate_keyed_opens_on_another_track`, and the integration check `gate_curve` (a square at −20 then −50 dBFS: 2:1
  → −10 dB in 16 bits; gated: silence).
- `REQ-fx-transient-1` — **A transient shaper** (source: Solaris R-FX-8, "implement all", 2026-10-17): **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  `TransientShaper` — more or less attack and more or less sustain, whatever the level: a fast envelope (1 ms / 100 ms)
  against two slow ones that follow it, one only up (30 ms), one only down (1 s); the rise and the fall in dB, each
  scaled by its amount (−100 … +100 %), are the gain, limited at ±24 dB; linked across channels; at 0 % the input to
  the bit; an output gain; the registry's "transient". (TS1)–(TS6). Guarded by `Transient_at_nothing_is_the_input_to_the_bit`,
  `Transient_attack_shapes_the_rise` and `Transient_sustain_shapes_the_fall` (each sample to the step's closed forms
  within 1e−9 dB; −100 % the mirror; the other amount does nothing), `Transient_steady_is_untouched` (a square: 0 dB;
  a 100 Hz sine within 0.2 dB), `Transient_is_linked`, `Transient_does_not_allocate`, and the integration check
  `transient_follows_its_closed_forms` (from the WAV, to 0.02 dB).
- `REQ-fx-deesser-1` — **A de-esser** (source: Solaris R-FX-9, "implement all", 2026-10-17): `DeEsser` — a Butterworth **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  high-pass at f hears the band; its level, linked, held at the threshold, never cut by more than the range; split: an
  RBJ high shelf at f, its gain the cut (the sound under f left as it is); wide: the whole sound turned down; nothing
  cut, the input to the bit; the registry's "deesser" (frequency, threshold, range, mode). (DE1)–(DE5). Guarded by
  `DeEsser_leaves_what_is_under_its_threshold` (to the bit, either mode), `DeEsser_holds_the_band_at_its_threshold`
  (the cut the threshold's distance from the detector's reading; at its range exactly; the shelf's response to 0.01
  dB, and moved with its corner), `DeEsser_split_spares_the_rest_wide_does_not`, `DeEsser_listens_where_it_is_told`,
  `DeEsser_is_linked`, `DeEsser_engages_without_a_click`, `DeEsser_does_not_allocate`, and the integration check
  `deesser_shelves_the_band` (the cookbook's shelf, written in Python, to 0.05 dB).
- `REQ-fx-saturator-1` — **A saturator, oversampled** (source: Solaris R-FX-10, "implement all", 2026-10-17):
  `Saturator` — a curve driven (soft tanh, hard clip, tube — tanh with a bias, its rest at 0 and slope 1 there, its DC
  blocked — or a sine folder), four times oversampled: up through the true-peak interpolator (REQ-meter-2's kernel,
  on-samples), down through a Kaiser sinc of the same kind, the path exactly 15 samples late — `latency()` says so
  (REQ-device-8) and the dry path is delayed to match; a mix; an output gain; the registry's "saturator". (SA1)–(SA6).
  Guarded by `Saturator_curves_are_their_formulas`, `Saturator_harmonics_are_the_curves` (each curve's Fourier series
  to 0.031 dB), `Saturator_keeps_its_aliases_down` (each 25 dB or more under its curve at the base rate),
  `Saturator_is_exactly_its_latency_late` (dry: the input 15 late to the bit; the paths aligned at any mix),
  `Saturator_tube_is_dc_free`, `Saturator_same_in_any_blocks`, `Saturator_does_not_allocate`, and the integration
  check `saturator_harmonics` (the curves' series written in Python, to 0.05 dB). `Overdrive` (tanh at the base rate)
  stays as it is: its sound is in songs.
- `REQ-fx-bitcrusher-1` — **A bitcrusher** (source: Solaris R-FX-10, "implement all", 2026-10-17): `Bitcrusher` —
  each sample rounded to 2^(bits−1) steps a side (1 … 24 bits); held for fs/rate samples, the phase carried (exactly
  `rate` values a second); its images and steps left in, on purpose; a mix; an output gain; the registry's
  "bitcrusher". (BC1)–(BC3). Guarded by `Bitcrusher_rounds_to_its_grid` (the grid exactly; SNR 6.02·b + 1.76 +
  20·log10 a to 0.5 dB at 8 and 12 bits), `Bitcrusher_holds_at_its_rate`, `Bitcrusher_dry_is_the_input`,
  `Bitcrusher_does_not_allocate`, and the integration check `bitcrusher_grid_and_hold`.
- `REQ-fx-vowel-1` — **A sound shaped like a voice saying a vowel** (source: Solaris R-FX-19, user request 2026-10-21):
  `Vowel` — three RBJ band-passes at a vowel's first three formants (Peterson & Barney's A E I O U), weighted 0, −4,
  −10 dB, morphing in log frequency as `vowel` moves 0 … 4, moved by `shift` semitones, narrowed by `resonance`, the
  vowel gliding (`glide` ms) with the bands redesigned as it moves; `mix`, `output`. The registry's "vowel". (VW1)–(VW5).
  Guarded by `Vowel_formants_are_the_table`, `Vowel_peaks_at_its_formants`, `Vowel_morphs_between_vowels`,
  `Vowel_glides_between_vowels`, `Vowel_dry_is_the_input`, `Vowel_same_in_any_blocks_and_does_not_allocate`;
  integration `vowel_formants`.
- `REQ-fx-shaper-1` — **A volume shaped by the song's beat** (source: Solaris R-FX-18, user request 2026-10-21): `Shaper`
  — a tempo-synced LFO a note value long (1/1 … 1/32, triplets, dotted) turning the sound down by `depth` in a shape
  (sine, triangle, saw down, saw up, square, pump), its phase the song's beat (REQ-device-12), the odd channels
  `stereo` of a cycle ahead, glided by `smooth` ms; the registry's "shaper". (SH1)–(SH5). Guarded by
  `Shaper_follows_the_song_beat`, `Shaper_shapes_open_and_close_on_the_beat`, `Shaper_rates_are_note_values`,
  `Shaper_stereo_offsets_the_odd_channels`, `Shaper_smooths_its_edges`, `Shaper_same_in_any_blocks_and_does_not_allocate`,
  `Shaper_device_follows_the_transport`; integration `shaper_on_the_grid`.
- `REQ-fx-phaser-1` — **A phaser** (source: Solaris R-FX-11, "implement all", 2026-10-17): `Phaser` — 2 … 12 first-order
  all-passes (the bilinear transform's, a = (t − 1)/(t + 1)), their break frequency swept by a sine in log frequency
  (centre, depth in octaves, rate; the odd channels `stereo` degrees ahead), fed back a sample on, mixed with the dry
  sound; the registry's "phaser". (PH1)–(PH5). Guarded by `Phaser_stage_is_an_allpass`, `Phaser_notches_where_the_phase_says`
  (still: each f_k cancels to the float floor at 4 and 8 stages; the break frequency at 0 dB; with feedback, every
  frequency the closed form's to 0.01 dB), `Phaser_sweeps_its_break` (to 1e−9), `Phaser_dry_is_the_input`,
  `Phaser_same_in_any_blocks_and_does_not_allocate`, and the integration check `phaser_notches`.
- `REQ-fx-flanger-1` — **A flanger** (source: Solaris R-FX-12, "implement all", 2026-10-17): `Flanger` — one library
  `Delay` per channel (REQ-delay-1), its length swept by a raised cosine from `delay` to `delay + depth` (rate; the odd
  channels `stereo` degrees ahead), what it reads fed back into what it writes (±0.95), mixed with the dry sound; the
  registry's "flanger". (FL1)–(FL4). Guarded by `Flanger_is_a_comb_where_it_stands` (still: notches to the float
  floor; with feedback the comb's closed form to 0.01 dB), `Flanger_sweeps_its_delay` (to 1e−9),
  `Flanger_fed_back_hard_stays_bounded`, `Flanger_dry_is_the_input`, `Flanger_same_in_any_blocks_and_does_not_allocate`,
  and the integration check `flanger_comb`.
- `REQ-fx-imager-1` — **A stereo imager** (source: Solaris R-FX-13, "implement all", 2026-10-17): `Imager` — each stereo
  pair as mid and side; the side scaled by the width (0 … 200 %: mono … doubled); mono below a frequency (on/off):
  the side through a Linkwitz-Riley high-pass and the mid through the matching all-pass (library Biquads, the
  multiband's crossover), so above it the image is the width's and below it mono; at 100 % with mono off, the input
  to the bit; the registry's "imager". (IM1)–(IM4). Guarded by `Imager_at_its_defaults_is_the_input`,
  `Imager_width_scales_the_side` (width 0 exactly (L + R)/2; 200 % the side doubled to 1e−15),
  `Imager_mono_below_its_frequency` (the side |HP|² to 0.01 dB, the mid whole; a hard-left tone stays left, −118 dB),
  `Imager_same_in_any_blocks_and_does_not_allocate`, and the integration check `imager_mid_side`.
- `REQ-fx-convolution-1` — **A convolution reverb** (source: Solaris R-FX-14, "implement all", 2026-10-17): `Convolver` —
  an impulse response handed in as a sample (`Device::setSample`; the registry's adapter now passes it to an effect
  that has `setSample`, found by member; the type `takesSample`), resampled to the engine's rate, cut at 10 s, made
  unit energy; convolved by uniform partitioned overlap-save (256-sample partitions, the library FFT): the wet exactly
  256 samples late, `latency()` says so (REQ-device-8), the dry delayed to match; a mono response for both channels,
  a stereo one each its own; a mix and a wet level; the registry's "convolution". (CV1)–(CV6). Guarded by
  `Convolver_is_the_convolution` (the direct sum to 1e−9), `Convolver_dry_and_without_a_response`,
  `Convolver_reads_its_response_at_its_rate` (24 kHz resampled; the 10 s cut), `Convolver_same_in_any_blocks_and_does_
  not_allocate`, `Convolution_device_takes_its_response` (through the Device face), and the integration check
  `convolution_echo`.
- `REQ-fx-pitch-1` — **A pitch shifter** (source: Solaris R-FX-15, "implement all", 2026-10-17): `PitchShifter` — two
  taps on one library `Delay` per channel, their delays sweeping a window at 1 − r samples a sample (r = 2^((st +
  ct/100)/12)), half a window apart, crossfaded sin²/cos² (each jumps only at its weight's zero; the two sum to 1);
  latency() 1 + W/2 (the taps' mean delay, REQ-device-8), the dry delayed to match; at no shift the input that late,
  exactly; the registry's "pitch" (semitones, cents, window, mix). (PS1)–(PS5). Real time — the phase vocoder
  (REQ-stretch-2) is offline. Guarded by `PitchShifter_moves_a_tone`, `PitchShifter_sweeps_its_taps`,
  `PitchShifter_unshifted_is_the_input_late`, `PitchShifter_crossfades_without_a_click`,
  `PitchShifter_same_in_any_blocks_and_does_not_allocate`, and the integration check `pitch_moves_a_tone`.
- `REQ-fx-vocoder-1` — **A vocoder** (source: Solaris R-FX-16, "implement all", 2026-10-17): `Vocoder` — a channel **RETIRED (REQ-device-14, 2026-12-03): the engine is deleted — the user removed every instrument and effect but Pulsar and Drum Factory.**
  vocoder: N log-spaced bands (4 … 32), each two RBJ band-pass sections (library Biquads); the strip's own sound the
  modulator, its band envelopes by (C2)'s follower; the KEY the carrier (`setKey`, the type `takesKey` — routed as the
  compressor's sidechain), band-passed alike, each band times the modulator's envelope there, summed; no key, silence;
  a mix with the modulator and an output gain; the registry's "vocoder". (VO1)–(VO5). Guarded by
  `Vocoder_without_a_key_is_silent` (and mix 0 the input to the bit; mix ½ exact), `Vocoder_bands_are_log_spaced`,
  `Vocoder_multiplies_its_two_sounds` (bilinear, to the bit), `Vocoder_speaks_in_the_carriers_pitch` (two bands off
  under the skirts' formula less 3 dB), `Vocoder_follows_the_modulators_envelope`,
  `Vocoder_same_in_any_blocks_and_does_not_allocate`, and the integration check `vocoder_speaks_through_the_carrier`.
- `REQ-device-11` — **A device's readings** (source: Solaris R-FX-17, Round 12, 2026-10-17): a `DeviceType` lists what
  it MEASURES — `readings` (name, label, unit), outputs never set — and `Device::reading(i)` is each one's value now,
  kept in atomics the thread that runs it writes and any thread reads; an effect's processor that has `reading(i)` is
  read through the registry's adapter (found by member); a device that measures nothing reads 0. Guarded by
  `Tuner_device_reads_through_its_face`.
- `REQ-device-12` — **A device knows where the song is** (source: Solaris R-FX-18, user request 2026-10-21: tracks in
  styles whose chords wobble on the beat): `Device::setTransport(Transport)` before a block — the absolute sample it
  starts at, the samples a beat lasts, the beat at the start of that tempo's line — so a device that follows the beat
  reads `offset + (sample + i)/samplesPerBeat` at its i-th frame, whole-sample arithmetic that is the same however a
  render is cut; a device that does not ignores it; an effect's processor that has `setTransport(sample, spb, offset)`
  is told through the registry's adapter (found by member). Guarded by `Shaper_device_follows_the_transport`.
- `REQ-device-13` — **A type may say which PAGE each parameter group is on** (source: REQ-pulsar-5…8 — an instrument
  with thirty-six groups does not fit one panel). `DeviceType::groupPages`: group prefix → page title, the pages in the
  order they first appear, the groups in the order a host should lay them out (a rack in its signal's order). Empty
  for every other type. A host shows a page at a time; the registry says nothing about how.
- `REQ-tuner-1` — **A tuner** (source: Solaris R-FX-17, "implement all", Round 12, 2026-10-17): `Tuner` (src/meter/) — **RETIRED as a device (REQ-device-14, 2026-12-03): the registry no longer offers it; the class stays (analysis uses it).**
  YIN over a 2048-sample window every 512: the difference function by the FFT's correlation and running energies,
  normalised by its running mean, the first dip under 0.15, a parabola through d itself; under −60 dBFS no pitch; its
  readings frequency (Hz, 0 none), note (the nearest, MIDI), cents (−50 … +50), level (dBFS) against a `reference` A4
  (415 … 466 Hz); the audio untouched; the registry's "tuner". (Y0)–(Y6). Guarded by `Tuner_reads_a_sine_to_a_cent`
  (55 … 1760 Hz within 0.2 cents — 0.06 measured), `Tuner_hears_the_fundamental` (a sawtooth; a weak fundamental),
  `Tuner_says_no_pitch_and_its_level`, `Tuner_against_its_reference`, `Tuner_passes_the_sound_untouched`,
  `Tuner_device_reads_through_its_face`, and the integration check `tuner_names_the_note`. (Y1)–(Y4) live in `meter/Yin` since
  2026-10-17, shared with REQ-analysis-3 — the same arithmetic, the tests unchanged.
- `REQ-analysis-1` — **An exact STFT** (source: Solaris R-ASSIST-1, "implement all", Round 22, 2026-10-17):
  `stft` / `istft` (src/analysis/Stft.h) — periodic Hann frames of N (a power of two) every N/4, centred on the first
  sample; the inverse windows again and divides by the windows' squares at each sample, so an untouched spectrum gives
  the sound back to rounding at any length; `fftSizeFor(rate, seconds)` the nearest power of two. (S1)–(S4). Guarded by
  `Stft_gives_the_sound_back`.
- `REQ-analysis-2` — **Harmonic / percussive separation** (same source): `separateHarmonicPercussive`
  (src/analysis/Separate.h) — the channels' sum's magnitude spectrogram median-filtered along time (17 frames) and
  frequency (17 bins), Wiener masks (p = 2) from the two applied to every channel; the halves sum back to the sound and
  the channels split alike. (H1)–(H4). Guarded by `Separation_splits_a_tone_from_its_hits` and the integration
  `separation_hears_tone_and_clicks`.
- `REQ-analysis-3` — **Monophonic transcription** (same source): `transcribe` (src/analysis/Transcribe.h) — YIN (the
  tuner's estimator, lifted into `meter/Yin` and shared — REQ-tuner-1 unchanged) every W/8 over a W ≈ 43 ms window, a
  −50 dBFS gate, the nearest semitone, a five-frame median, runs of a pitch at least 60 ms, split at the library's onsets
  (REQ-onset-1) and started at them; velocity from the loudest frame. (T1)–(T6). Guarded by `Yin_finds_a_period`,
  `Transcription_finds_a_melody` and the integration `transcription_of_a_synth_melody`.
- `REQ-analysis-4` — **Chords** (same source): `detectChords` (src/analysis/Chords.h) — a chromagram (110 Hz–4 kHz, a
  bin's power to its nearest pitch class by a triangle a semitone wide) averaged over the beats the caller gives, cosine
  against the 24 major and minor triads, "N" under 0.6 or in silence, a Viterbi path that pays 0.1 a change, equal beats
  merged; `chordName`. (C1)–(C6). Guarded by `Chords_of_a_progression` and the integration
  `chords_of_a_synth_progression`.
- `REQ-resample-2` — **A stream held to another clock** (source: Solaris R-DEV-2, user request 2026-10-08: *"handle
  multiple audio devices"*; discussion Round 11, 2026-10-17): `AdaptiveResampler` — interleaved, any channel count,
  read `step` input frames an output frame, the step free to change every block with no click (the read position
  carried, its phase continuous); REQ-resample-1's kernel (now `SincKernel`, shared — `resample` gives the same
  samples) at c = 1, 32 taps, its weights normalised; `inputNeeded` exact; a constant R-frame lookahead; no
  allocation once built. src/resample/README.md (A1)–(A5). Guarded by `AdaptiveResampler_at_step_one_is_the_input`
  (to 1e-17, any blocks), `…_reads_a_sine_at_its_step` (93 dB clean — the table's linear reading the bound),
  `…_bends_with_no_click` (a step changed every block, blocks of 1…512: 3e-6 from the ideal), `…_does_not_allocate`.
- `REQ-resample-3` — **The step that holds a buffer's fill** (same source): `FillController` — a PI loop on the fill
  (smoothed over 4 s; a minute's natural period, critically damped — gains from those, not tuned), its integral the
  drift in ppm (clamped at ±2000 with the step: no wind-up), a new target approached at 200 ppm (no kick), a run
  started from a known drift locked at once. (F1)–(F6). Guarded by `FillController_holds_two_crystals_together`
  (48 000 v 48 003 Hz and ±1000 ppm, unlike blocks, five simulated minutes: no underrun, the fill within 2 frames,
  the drift to 0.5 ppm, no waver), `…_rides_out_a_late_scheduler` (±1 ms in the fill's time: the drift to 3 ppm, a
  waver under 2 ppm RMS), `…_travels_to_a_new_target`, `…_starts_locked_with_a_known_drift`, `…_clamps_and_recovers`,
  `…_never_winds_up`; integration `follower_holds_the_clock` (a consumer 1000 ppm fast: 1 kHz at 1e-6 of where the
  producer's second puts it, at its level, 91 dB clean in 16 bits).

- `REQ-meter-1` — **Loudness by ITU-R BS.1770-4** (source: Solaris R-METER-1, user request 2026-10-16): K-weighting
  (the standard's pre-filter and RLB high-pass, designed at any rate so that 48 kHz is its table to 1e-9), momentary
  (400 ms), short-term (3 s) and integrated loudness in LUFS, gated absolutely (−70 LUFS) and relatively (−10 LU)
  over 400 ms blocks at 75 % overlap; a 0 dBFS 1 kHz sine in one channel reads −3.01 LUFS. Allocation-free after
  construction. (L1)–(L6) in `src/meter/README.md`.
- `REQ-meter-2` — **True peak**: 4× oversampled through a 64-tap Kaiser-windowed sinc interpolator in four
  normalised phases; never under the sample peak. (T1)–(T3). The interpolator is its own type
  (`TruePeakInterpolator`), shared with the Limiter's true-peak mode at 8× (REQ-fx-limiter-2).
- `REQ-meter-3` — **Stereo correlation**, −1 … +1, smoothed over 300 ms. (C1).
- `REQ-meter-4` — **A 1/6-octave spectrum**, 61 bands from 19.7 Hz to 20.2 kHz, each a `Biquad` band-pass (a
  composition), in dB re a full-scale sine. (S1), (S2).

## Analog synth (source: user request 2026-11-27 — *"the synth you use is scrap … create me a synth that replicate an analog synth … learn from serum, massive … physical base (math base) and follow music industrial standard"*)

- `REQ-analog-1` — **Oscillators free of audible aliasing.** `AnalogSynth`: two oscillators (saw, pulse with width,
  triangle, sine), a sub oscillator and white noise. Saw and pulse are corrected at every step by a two-point
  polynomial band-limited step, the triangle at every corner by its integral, and the whole voice runs at TWICE the
  sample rate and is brought down by a 63-tap half-band filter, its 15-sample delay reported. Measured: a 3 kHz saw's
  strongest alias is at least 70 dB under its fundamental. `instrument/README.md` (A1)–(A5).
- `REQ-analog-2` — **A supersaw as the JP-8000 made it** (Szabo 2010): up to seven unison voices an oscillator, free-
  running from random phases; their detune by Szabo's measured offsets and eleventh-order detune curve; the centre and
  side levels by his mix law, normalised to one voice's power; the sum high-passed at the note's fundamental; the
  sides spread left and right. (A6)–(A9).
- `REQ-analog-3` — **A four-pole ladder low-pass with zero-delay feedback** (Zavalishin's topology-preserving
  transform): four one-pole stages, the feedback resolved within the sample, a tanh at the input for the drive and to
  bound self-oscillation; 24 and 12 dB low-pass, 12 dB band-pass and high-pass from the stages; resonance to self-
  oscillation AT the cutoff; cutoff moved in octaves by its envelope, the key, the velocity and the LFO. (A10)–(A14).
- `REQ-analog-4` — **Envelopes that move as a capacitor charges**: amp and filter ADSRs whose attack aims past its
  peak and whose decay and release fall exponentially (the time named is the time to −60 dB); a pitch envelope
  (semitones, decaying to the note). (A15)–(A17).
- `REQ-analog-5` — **Modulation and voice**: an LFO (sine, triangle, saw, square, random; in Hz or locked to the
  song's beat; fading in; to pitch, cutoff, level and pulse width); the mod wheel's vibrato and the pitch wheel as the
  other instruments have them; poly, mono and legato with glide; a drift that lets each voice wander a few cents.
  Sixteen voices; the same notes from `reset` render the same samples however a host chops time; nothing is allocated
  after construction. (A18)–(A22).
- `REQ-analog-6` — **The registry's "analog"**: every parameter above with its unit and range, grouped (Oscillator 1,
  Oscillator 2, Sub & Noise, Filter, Filter Envelope, Amp Envelope, Pitch Envelope, LFO, Voice, Vibrato), its latency,
  and the song's beat handed to its LFO.

### Pulsar — the analog voice through its own rack (source: user request, 2026-12-02: *"make pulsa like an analog synth … a professional vst3 synth that can use for most of the case, focus on future bass, dubstep, melodic dubstep, festival trap"*)

- `REQ-analog-7` — **Silence costs nothing** (2026-12-04, from Solaris R-PERF-4: an idle Pulsar on a song's track took a
  core's tenth): with no voice active and the decimator's history all zeros, `render` does not run the 63-tap filter —
  its output is exactly zero — and only steps the volume's ease, so every render is the same samples however chopped
  (`instrument/README.md` (A23); test `Analog_silence_is_skipped_and_changes_nothing`).
- `REQ-pulsar-1` — **The registry's "pulsar" is a composition.** An instrument made only of devices the registry
  already has: the `analog` synth as its voice, then a rack of eight slots in signal order — Distortion (`drive`),
  Vowel (`vowel`), Multiband (`multiband`), Pump (`shaper`), Chorus (`chorus`), Delay (`delay`), Reverb (`reverb`),
  Tone (`eq`) — each created by `DeviceRegistry::create` and driven through the `Device` face. No oscillator, filter,
  envelope or effect is written for it (rule 1). Its parameters are the analog synth's, by its names and in its
  order, then for each slot `<slot>.on` (off / on, default off) and the controls a synth's panel should carry, each
  the child's own `ParamSpec` (range, unit, taper) under Pulsar's name, with a default chosen for a synth where the
  child's is an insert's. One Pulsar control may write several of a child's (the Multiband's Threshold and Ratio move
  all three bands). Listed with the instruments, after `analog`. Every group is titled.
- `REQ-pulsar-2` — **With every slot off it IS the analog synth, to the bit**; a slot on changes the sound; a slot
  switched off forgets its tail, so on again it starts clean. Its latency is the voice's (no slot holds a latent
  effect — which is why the distortion is `drive`, not the oversampled `saturator`).
- `REQ-pulsar-3` — **Deterministic and allocation-free**: the same notes give the same samples however a host cuts
  time, the whole rack on; `process` allocates nothing. The song's beat (`setTransport`) reaches the voice's LFO and
  the Pump at every piece it renders.
- `REQ-pulsar-4` — **A VST3 instrument**, `ArstroPulsar.vst3` ("Arstro Pulsar", Instrument + Synth), by the wrapper
  every registry instrument uses (REQ-vst-2…5): frozen class ids, parameters by index, state as text, the SDK's
  validator, and equality with the device sample for sample with the whole rack on.
- `REQ-pulsar-5` — **Thirteen slots, and it only grows at its end** (source: user request, 2026-12-02: *"add feature so
  that it can use for most case … refer xfer serum"*). Five more slots — Crusher (`bitcrusher`), FX Filter (`filter`),
  Phaser, Flanger, Width (`imager`) — placed in the SIGNAL where they belong (distortion, crusher, vowel, FX filter,
  multiband, pump, phaser, flanger, chorus, delay, reverb, tone, width) while their PARAMETERS come after the first
  release's ninety-one: a plugin's parameter id is its index (REQ-vst-3), so nothing that shipped moves.
- `REQ-pulsar-6` — **A wavetable layer**: the registry's `wavetable` as a second source under the same keys — its first
  oscillator (table, position, the envelope's pull on the position, tuning, unison, level) and its filter — following
  the voice's envelopes, mode, glide, bend, vibrato, volume and velocity (one value written to both), delayed by the
  voice's latency so the two start together, mixed before the rack. Off by default: REQ-pulsar-2 holds.
- `REQ-pulsar-7` — **A modulation matrix**: eight slots of source → destination × amount (−1 … 1). Sources: LFO 2,
  LFO 3, Macro 1 … 4, the mod wheel. A destination is ANY continuous parameter of Pulsar by its own name — except the
  voice's `volume` and the Tone's two shelves, which ramp a write over the call that follows it and so would make a
  render depend on how a host cuts time (measured: 18 864, 18 944 and 7 656 of 19 200 samples). A destination's value
  is its own (the base) moved in its own taper: `normalized(base) + Σ amount·source`, clamped, mapped back. The base
  stays what a host stores and a panel shows. Applied on a grid of 64 samples counted from `reset`, and at a note
  struck on a grid point, so the same notes give the same samples however time is cut; with no slot active nothing is
  written and REQ-pulsar-2 holds.
- `REQ-pulsar-8` — **Two global LFOs and four macros**: `lfo2`, `lfo3` — sine, triangle, saw down (the peak first), saw
  up, square, random (one value a cycle, the same on every machine) — in Hz from `reset`, or a note value on the song's
  beat (the voice's list); `macro.1 … 4`, 0 … 1, which a player or a host's automation moves. Neither makes sound: they
  are the matrix's sources.
- `REQ-pulsar-9` — **Envelopes of the keys, a third LFO, and LFOs numbered from one** (source: user request,
  2026-12-02: *"like serum where i can drag and drop lfo and env directly to filter … env1 2 3 should be in a tab … lfo
  too"*). Three more matrix sources `env 1 … 3` (`env1…3.attack|decay|sustain|release`): one envelope each for the
  whole instrument, 0 … 1, linear stages stepped on the matrix's grid — every key struck starts it again from where it
  is, the last key let go releases it. And `lfo3` (shape, rate, sync), source `lfo 3`. Parameters and source choices
  are APPENDED (a host's indices hold). **AMENDS REQ-pulsar-8, the day it was written:** the matrix's LFOs are named
  `lfo1`, `lfo2`, `lfo3` and their sources `lfo 1 … 3` (they were `lfo2`, `lfo3` / `lfo 2`, `lfo 3`, numbered after the
  voice's own `lfo`, which a panel now titles "Voice LFO"); same indices, new names — a state text written in those
  hours with `lfo2.*` now addresses the second LFO. The thirty presets were rewritten.
- `REQ-pulsar-10` — **An LFO plays a curve drawn by hand** (source: user request, 2026-12-02: *"LFO should be able to
  custom draw curve like curve in cosmo"*). A seventh shape, `custom`, for each of the matrix's three LFOs, and its
  curve: `<lfo>.points` (2 … 8) and `<lfo>.p1x`, `.p1y` … `.p8x`, `.p8y` (x 0 … 1 across one cycle, y −1 … 1). The
  curve is `functional/MonotoneCurve.h` — piecewise cubic Hermite with Fritsch–Carlson tangents: through every point,
  flat at a turning point, never outside two neighbours' values, a step where two points share an x; before the first
  point its value, after the last the last's; an x behind its neighbour is held at it. Header-only, so a panel draws
  the function the engine plays. Parameters appended; the shape's choice appended to its list.

### Drum Factory — a drum drawn by hand, played in tune (source: user request, 2026-12-02: *"Drum factory — where user can draw their own sample or edit existing sample — need some basic preset for all kind of kick — the goal of this is for user making their own sample that fit project and play the sample at correct tone"*; the umbrella's apps/drumfactory/REQUIREMENTS.md)

- `REQ-drumfactory-1` — **One sample, eight voices.** `DrumFactory` (instrument/DrumFactory.h): a mono sample at its own
  rate (at most 4 s), copied in by `setSample` (never on the audio thread); a key starts a voice that plays it to its
  end (a drum has no note-off); the same key again restarts its voice; a ninth steals the oldest. `render` allocates
  nothing; the same notes give the same samples however time is cut.
- `REQ-drumfactory-2` — **In tune from its root.** Parameter `root` (MIDI 12 … 96) is the note the sample is; a key
  plays it resampled by `2^((key − root + tune/100)/12)` and by the sample's rate against the output's (D5), four-point
  cubic between samples. A fade-out (`fade.start`, `fade.length` ms, `fade.shape` smooth / linear / fast / slow) is a
  gain applied in the SAMPLE's time (D6) — kept apart from the samples, at the same place in the sound at any key.
- `REQ-drumfactory-3` — **Every kind of kick to start from.** `kicks()`: twelve recipes (808 Long, Punchy House, Trap
  Short, Techno Rumble, Hardstyle, Dubstep Thump, Big Room, Psy Kick, Sub Drop, DnB Snap, Acoustic Felt, Lo-fi Soft)
  — a pitch curve, a level curve, click, drive, tone — rendered by `renderKick` (D1)–(D4), peak ≤ 0.9. **Each kick's
  body settles on its root and holds it** (the last two pitch points one note), so its root is its tone: measured
  within 0.01 cent of every root (the first draft glided to its end and missed by up to 60 cents — found by this test).
- `REQ-drumfactory-4` — **The registry's "drumfactory"**: `root`, `tune`, `fade.start`, `fade.length`, `fade.shape`,
  `volume`, `velocity`; `takesSample` (a host gives it a recording); a fresh one holds the first kick tuned to A1.
  `Device::sampleData` (new, on the Device face) gives a host the sound it holds — for a plugin's state, for a window.
- `REQ-drumfactory-5` — **A VST3 instrument**, `ArstroDrumFactory.vst3`, "Drum Factory by arstro" (factory kind 4,
  Instrument + Drum, new frozen ids), by the wrapper every plugin uses; equal to the device sample for sample with a
  drawn sound carried in its state.
- `REQ-drumfactory-6` — **A sound as text**: `util/SampleText.h` — mono 16-bit little-endian in base64, header-only,
  the one codec of a plugin's state and Solaris's `device draw`; lossy once, then exact.
- `REQ-vst-11` — **A plugin of a type that holds a sound carries it** (Drum Factory): its state adds `sample.rate=` and
  `sample.data=` (REQ-drumfactory-6); its editor's drawn sound goes to the processor as message `arstro.sample` (binary
  float32 `data`, float `rate`); the controller keeps a copy and a revision an editor redraws by. The processor hands a
  sound to the device under a lock the audio thread only try-locks — a block it cannot take is silence, never a wait.
  Plugins are named by their maker: "Pulsar by arstro", "Drum Factory by arstro", vendor "arstro" (ids unchanged).
- `REQ-drumfactory-7` — **Over a hundred drums, of every kind** (source: user request, 2026-12-03: *"add a lot more base
  preset, more like punchy kick, dubstep kick, hi hat, snare, need at least 100 kind of wave"*): a recipe gains a `kind`
  (`DrumFactory::kinds()`: Kick, 808, Snare, Clap, Hat, Cymbal, Tom, Perc, FX), a noise layer with its own envelope and
  band, a metal ring and a body level (README (D7)–(D9)); `kicks()` holds 157 — 50 kicks, 11 808s, 24 snares, 10 claps,
  20 hats, 8 cymbals, 8 toms, 15 percussion, 11 effects — the first twelve where they were. Tests
  (`drumFactoryTests.cpp`): every recipe finite, peak in (0.3, 0.9], names unique; a tuned one's body within 2 cents of
  its root; the counts; a kick crosses zero ~150 times a second, a snare thousands, a hat over ten thousand.


### The registry offers Pulsar and Drum Factory only (source: user request, 2026-12-03: *"remove all other plugin beside pulsar … we will now start to make every plugin from scratch"*, then *"you didn't remove every other plugin except pulsa and drum factory"*; asked, the user chose to delete the instruments fully and the effects too)

- **REQ-device-14** `DeviceRegistry::types()` lists exactly `pulsar` and `drumfactory`; `find` and `create` know no other name. **AMENDED (REQ-trueposition-6, 2026-12-04): and `trueposition`, the one effect — the user brought their True Position plugin into Arstro.** **AMENDED (REQ-prism-7, 2026-12-04): and `prism`, the equaliser — the first of the effects the user asked for to remake a song.**
  Pulsar's PARTS — the analog voice (`analog`), the wavetable layer (`wavetable`) and the thirteen effects of its rack
  (`drive`, `vowel`, `multiband`, `shaper`, `chorus`, `delay`, `reverb`, `eq`, `bitcrusher`, `filter`, `phaser`,
  `flanger`, `imager`) — are built exactly as before, from a private list, and are reached only through
  `DeviceRegistry::part(name)` (for tests measuring a part on its own); Pulsar's parameters, their ids and its sound
  are unchanged. Deleted with their registry entries, tests and math: FMSynth, Bass808, Guitar, GranularSampler,
  MultiSampler (and its SFZ reader), Sampler, DrumMachine, Convolver, DeEsser, Gate, Limiter, PitchShifter, Saturator,
  TransientShaper, Vocoder. Kept as library classes because something else uses them: BasicSynth (Pulsar's wavetable
  layer), Compressor (Pulsar's multiband; arstrobench), Piano (the piano app), the Tuner and YIN meters (analysis).
  Tests: `deviceTests.cpp` DeviceRegistry_offers_pulsar_and_drum_factory_only; every other device test runs over the
  two; the integration harness measures the parts through `part`.

### TruePosition — a sound placed in a room (source: user request, 2026-12-04: *"Here is my trueposition https://github.com/kpnn0100/TruePosition bring it to arstro and solaris using artboard and native dsp of arstro … the goal is porting from juce to arstro framework"*)

- **REQ-trueposition-1** **The room and the ears.** A box of 1 … 40 m a side; the listener at its centre, two ears 20 cm
  apart on x; the source at (p + 1)·L/2, p ∈ [−1, 1]³ — the original plugin's mapping (`src/space/README.md` (T1), (T2)).
- **REQ-trueposition-2** **Every path is a delay and a distance.** The direct path and the six first-order wall images
  (T3), each to each ear: delayed by its length over 343 m/s, quieter by 1/d (T4); no path under 10 cm.
- **REQ-trueposition-3** **The head shadows.** Each path's share above 500 Hz falls with how far it comes from behind the
  ear — the original's piecewise-linear shadow, the right ear the left's mirror (T5; the original's right ear was fixed by
  a bug, here mirrored).
- **REQ-trueposition-4** **The mix.** Dry (the direct path), wet (the reflections through a low cut and a high cut) and
  the library's reverb sized by the reflections (T7)–(T9); keep gain holds the louder ear's direct path at unity (T6).
- **REQ-trueposition-5** **A move is heard, not clicked.** Paths glide to a new geometry with τ = 20 ms (T10); before the
  first sample nothing glides.
- **REQ-trueposition-6** **A device.** Registry type `trueposition` (an Effect), its thirteen parameters the original's
  with its ranges and defaults; a stereo input averaged into the source; the same samples however a host cuts time; no
  allocation while playing. Amends REQ-device-14.
- **REQ-trueposition-7** **A VST3 plugin.** `ArstroTruePosition.vst3` ("True Position by arstro", `Fx|Spatial`, kind 5, frozen
  ids in `apps/vst3/README.md`): a stereo input bus worked on in place, stereo out; equal to the device sample for sample
  (`vst3_equivalence`, two tones in, the source moved and the room changed off the block's grid); passes the SDK's
  validator. Its editor is Solaris's True Position face (Solaris R-UI-28) when the umbrella builds it.

### Prism — an equaliser by band, mid or side, IIR or FIR (source: user request, 2026-12-04: *"now start from EQ — the name will be Prism by arstro — the feature: eq by band (dynamic add band), eq mid or side, expose all param so that i can link a band amplitude [to] a side chain using formula of solaris"*; then *"add feature for kind of processing, iir or fir … also show the output audio spectrum in the background so user can see what happening"*)

- **REQ-prism-1** **Bands.** Up to 24, each on or off, each one of six shapes — bell, low shelf, high shelf, low cut,
  high cut, notch — with a frequency (20 Hz … 20 kHz), a Q (0.1 … 18) and, for a bell and the shelves, a gain (±24 dB).
  A band is the RBJ biquad its shape is (P2). With no band on nothing is done to the sound. A band switched while it
  plays fades over τ = 10 ms (P5); a setting made before anything is heard is where the render starts.
- **REQ-prism-2** **Mid or side.** Each band hears the whole signal, its mid ((L + R)/2) or its side ((L − R)/2) (P1); a
  mid band leaves the side untouched and the reverse. One channel is all mid.
- **REQ-prism-3** **IIR.** The bands in series as biquads: exactly the curve (P3), no latency (P4).
- **REQ-prism-4** **FIR.** The same curve as a linear-phase kernel (P6)–(P8): symmetric about its centre, a latency of
  N/2 + B samples (2560 at 48 kHz) that the device reports (P10); within 0.05 dB of the curve from 200 Hz up and 0.5 dB
  below at N = 4096. A change of the curve cross-fades over one block (P9).
- **REQ-prism-5** **The curve is published.** `Prism::bandDb` and `responseDb` give a band's and a path's curve from the
  settings alone, so a face draws what is played (P2), (P3).
- **REQ-prism-6** **The output's spectrum.** `Device::spectrumTap()`: a handle (`SpectrumTap`) that gives the level of what
  comes out at `points` frequencies from 20 Hz to 20 kHz, 0 dB a full-scale sine — read from a thread that does not
  render, and valid for as long as the host holds it, whatever becomes of the device (P12). nullptr for every device
  that shows none.
- **REQ-prism-7** **A device.** Registry type `prism` (an Effect): `mode`, `gain`, and for N = 1 … 24 `bandN.on`,
  `.shape`, `.freq`, `.gain`, `.q`, `.hears` — every setting of every band a parameter, so a host can automate or bind
  any of them. "Add a band" is the first band that is off. The same samples however a host cuts time; no allocation
  while playing (the first choice of FIR allocates). Amends REQ-device-14.
